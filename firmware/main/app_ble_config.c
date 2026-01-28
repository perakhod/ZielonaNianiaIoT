#include "app_ble_config.h"

#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "freertos/FreeRTOS.h"
#include "freertos/timers.h"

#include "esp_log.h"
#include "esp_bt.h"
#include "esp_bt_main.h"
#include "esp_gap_ble_api.h"
#include "esp_gatts_api.h"
#include "esp_gatt_common_api.h"

#include "app_config.h"
#include "app_mqtt.h"

static const char *TAG = "BLE_CFG";

// Visible name in BLE scanner apps (nRF Connect, etc.)
#define DEVICE_NAME "Zielona Niania"

// Custom UUIDs (scanner apps will still show "Unknown", but we add 0x2901 user descriptions)
#define WIFI_SETUP_SERVICE_UUID        0xFFF0
#define WIFI_SSID_CHAR_UUID            0xFFF1
#define WIFI_PASSWORD_CHAR_UUID        0xFFF2
#define WIFI_APPLY_CHAR_UUID           0xFFF3
#define WIFI_DEVICE_ID_CHAR_UUID       0xFFF4

// 5 minutes
#define BLE_CONFIG_TIMEOUT_MS 300000

extern void app_led_set_ble_mode(bool ble_on);
extern void app_on_new_wifi_credentials(const char *ssid, const char *pass);

enum {
    IDX_SVC = 0,
    IDX_CHAR_SSID_DECL,
    IDX_CHAR_SSID_VAL,
    IDX_CHAR_SSID_DESC,
    IDX_CHAR_PASS_DECL,
    IDX_CHAR_PASS_VAL,
    IDX_CHAR_PASS_DESC,
    IDX_CHAR_APPLY_DECL,
    IDX_CHAR_APPLY_VAL,
    IDX_CHAR_APPLY_DESC,
    IDX_CHAR_DEVICE_ID_DECL,
    IDX_CHAR_DEVICE_ID_VAL,
    IDX_CHAR_DEVICE_ID_DESC,
    IDX_NB,
};

static bool          s_inited = false;
static bool          s_ble_running = false;
static bool          s_adv_configured = false;

static bool          s_connected = false;
static uint16_t      s_conn_id = 0;
static esp_bd_addr_t s_peer_bda = {0};

static bool          s_forced_disconnect_timeout = false; // disconnect initiated by inactivity timer

// "Complete input" state: must write SSID + PASS + then APPLY
static bool          s_ssid_written = false;
static bool          s_pass_written = false;

static uint16_t      s_handle_table[IDX_NB];
static esp_gatt_if_t s_gatts_if = ESP_GATT_IF_NONE;

static TimerHandle_t s_wait_timer = NULL; // waiting for a connection
static TimerHandle_t s_data_timer = NULL; // waiting for complete input while connected

static app_wifi_config_t s_pending = {0};

static uint16_t uuid_service = WIFI_SETUP_SERVICE_UUID;
static uint16_t uuid_ssid    = WIFI_SSID_CHAR_UUID;
static uint16_t uuid_pass    = WIFI_PASSWORD_CHAR_UUID;
static uint16_t uuid_apply   = WIFI_APPLY_CHAR_UUID;
static uint16_t uuid_device_id = WIFI_DEVICE_ID_CHAR_UUID;

static const uint16_t uuid_primary_service = ESP_GATT_UUID_PRI_SERVICE;
static const uint16_t uuid_char_decl      = ESP_GATT_UUID_CHAR_DECLARE;

// Standard BLE descriptor: Characteristic User Description
static const uint16_t uuid_char_user_desc = 0x2901;

// SSID is READ+WRITE (optional, convenient for debugging)
// PASS is WRITE-only
// APPLY is WRITE-only
static const uint8_t prop_ssid_rw = ESP_GATT_CHAR_PROP_BIT_READ | ESP_GATT_CHAR_PROP_BIT_WRITE;
static const uint8_t prop_w       = ESP_GATT_CHAR_PROP_BIT_WRITE;
static const uint8_t prop_r       = ESP_GATT_CHAR_PROP_BIT_READ;

// Plain-language labels shown via descriptor 0x2901
static const uint8_t ssid_desc[]  = "Wi-Fi network name (SSID)";
static const uint8_t pass_desc[]  = "Wi-Fi password (write only)";
static const uint8_t apply_desc[] = "Apply / save Wi-Fi settings";
static const uint8_t device_id_desc[] = "Device MAC (read-only)";

static uint8_t ssid_val[APP_CONFIG_MAX_SSID_LEN + 1];
static uint8_t pass_val[APP_CONFIG_MAX_PASS_LEN + 1];
static uint8_t apply_val[1];
static uint8_t device_id_val[18];

static const esp_gatts_attr_db_t gatt_db[IDX_NB] = {
    [IDX_SVC] = {
        { ESP_GATT_AUTO_RSP },
        { ESP_UUID_LEN_16, (uint8_t *)&uuid_primary_service,
          ESP_GATT_PERM_READ, sizeof(uint16_t), sizeof(uint16_t), (uint8_t *)&uuid_service }
    },

    [IDX_CHAR_SSID_DECL] = {
        { ESP_GATT_AUTO_RSP },
        { ESP_UUID_LEN_16, (uint8_t *)&uuid_char_decl,
          ESP_GATT_PERM_READ, sizeof(uint8_t), sizeof(uint8_t), (uint8_t *)&prop_ssid_rw }
    },
    [IDX_CHAR_SSID_VAL] = {
        { ESP_GATT_AUTO_RSP },
        { ESP_UUID_LEN_16, (uint8_t *)&uuid_ssid,
          ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE, sizeof(ssid_val), 0, ssid_val }
    },
    [IDX_CHAR_SSID_DESC] = {
        { ESP_GATT_AUTO_RSP },
        { ESP_UUID_LEN_16, (uint8_t *)&uuid_char_user_desc,
          ESP_GATT_PERM_READ,
          sizeof(ssid_desc) - 1, sizeof(ssid_desc) - 1, (uint8_t *)ssid_desc }
    },

    [IDX_CHAR_PASS_DECL] = {
        { ESP_GATT_AUTO_RSP },
        { ESP_UUID_LEN_16, (uint8_t *)&uuid_char_decl,
          ESP_GATT_PERM_READ, sizeof(uint8_t), sizeof(uint8_t), (uint8_t *)&prop_w }
    },
    [IDX_CHAR_PASS_VAL] = {
        { ESP_GATT_AUTO_RSP },
        { ESP_UUID_LEN_16, (uint8_t *)&uuid_pass,
          ESP_GATT_PERM_WRITE, sizeof(pass_val), 0, pass_val }
    },
    [IDX_CHAR_PASS_DESC] = {
        { ESP_GATT_AUTO_RSP },
        { ESP_UUID_LEN_16, (uint8_t *)&uuid_char_user_desc,
          ESP_GATT_PERM_READ,
          sizeof(pass_desc) - 1, sizeof(pass_desc) - 1, (uint8_t *)pass_desc }
    },

    [IDX_CHAR_APPLY_DECL] = {
        { ESP_GATT_AUTO_RSP },
        { ESP_UUID_LEN_16, (uint8_t *)&uuid_char_decl,
          ESP_GATT_PERM_READ, sizeof(uint8_t), sizeof(uint8_t), (uint8_t *)&prop_w }
    },
    [IDX_CHAR_APPLY_VAL] = {
        { ESP_GATT_AUTO_RSP },
        { ESP_UUID_LEN_16, (uint8_t *)&uuid_apply,
          ESP_GATT_PERM_WRITE, sizeof(apply_val), sizeof(apply_val), apply_val }
    },
    [IDX_CHAR_APPLY_DESC] = {
        { ESP_GATT_AUTO_RSP },
        { ESP_UUID_LEN_16, (uint8_t *)&uuid_char_user_desc,
          ESP_GATT_PERM_READ,
          sizeof(apply_desc) - 1, sizeof(apply_desc) - 1, (uint8_t *)apply_desc }
    },

    [IDX_CHAR_DEVICE_ID_DECL] = {
        { ESP_GATT_AUTO_RSP },
        { ESP_UUID_LEN_16, (uint8_t *)&uuid_char_decl,
          ESP_GATT_PERM_READ, sizeof(uint8_t), sizeof(uint8_t), (uint8_t *)&prop_r }
    },
    [IDX_CHAR_DEVICE_ID_VAL] = {
        { ESP_GATT_AUTO_RSP },
        { ESP_UUID_LEN_16, (uint8_t *)&uuid_device_id,
          ESP_GATT_PERM_READ, sizeof(device_id_val), 0, device_id_val }
    },
    [IDX_CHAR_DEVICE_ID_DESC] = {
        { ESP_GATT_AUTO_RSP },
        { ESP_UUID_LEN_16, (uint8_t *)&uuid_char_user_desc,
          ESP_GATT_PERM_READ,
          sizeof(device_id_desc) - 1, sizeof(device_id_desc) - 1, (uint8_t *)device_id_desc }
    },
};

static esp_ble_adv_params_t adv_params = {
    .adv_int_min       = 0x20,
    .adv_int_max       = 0x40,
    .adv_type          = ADV_TYPE_IND,
    .own_addr_type     = BLE_ADDR_TYPE_PUBLIC,
    .channel_map       = ADV_CHNL_ALL,
    .adv_filter_policy = ADV_FILTER_ALLOW_SCAN_ANY_CON_ANY,
};

static esp_ble_adv_data_t adv_data = {
    .set_scan_rsp    = false,
    .include_name    = true,
    .include_txpower = false,
    .flag            = ESP_BLE_ADV_FLAG_GEN_DISC | ESP_BLE_ADV_FLAG_BREDR_NOT_SPT,
};

static void ble_setup_security(void)
{
    // Enable "Just Works" bonding to avoid auth failures on clients that auto-pair.
    esp_ble_auth_req_t auth_req = ESP_LE_AUTH_BOND;
    esp_ble_io_cap_t iocap = ESP_IO_CAP_NONE;
    uint8_t key_size = 16;
    uint8_t init_key = ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK;
    uint8_t resp_key = ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK;

    ESP_ERROR_CHECK(esp_ble_gap_set_security_param(ESP_BLE_SM_AUTHEN_REQ_MODE,
                                                   &auth_req, sizeof(auth_req)));
    ESP_ERROR_CHECK(esp_ble_gap_set_security_param(ESP_BLE_SM_IOCAP_MODE,
                                                   &iocap, sizeof(iocap)));
    ESP_ERROR_CHECK(esp_ble_gap_set_security_param(ESP_BLE_SM_MAX_KEY_SIZE,
                                                   &key_size, sizeof(key_size)));
    ESP_ERROR_CHECK(esp_ble_gap_set_security_param(ESP_BLE_SM_SET_INIT_KEY,
                                                   &init_key, sizeof(init_key)));
    ESP_ERROR_CHECK(esp_ble_gap_set_security_param(ESP_BLE_SM_SET_RSP_KEY,
                                                   &resp_key, sizeof(resp_key)));
}

static const char *disc_reason_str(uint8_t reason, bool timeout_forced)
{
    if (timeout_forced) return "timeout (no complete input)";
    if (reason == 0x13) return "user pressed Disconnect";
    if (reason == 0x16) return "device/local host terminated";
    if (reason == 0x08) return "link supervision timeout";
    return "other";
}

static void start_adv_if_ready(void)
{
    if (!s_ble_running) return;
    if (s_connected) return;

    if (s_adv_configured) {
        esp_ble_gap_start_advertising(&adv_params);
    } else {
        esp_ble_gap_config_adv_data(&adv_data);
    }
}

static void update_device_id_value(void)
{
    const char *device_id = mqtt_get_device_id();
    if (!device_id) return;
    size_t len = strnlen(device_id, sizeof(device_id_val) - 1);
    memset(device_id_val, 0, sizeof(device_id_val));
    memcpy(device_id_val, device_id, len);

    if (s_handle_table[IDX_CHAR_DEVICE_ID_VAL]) {
        esp_ble_gatts_set_attr_value(
            s_handle_table[IDX_CHAR_DEVICE_ID_VAL],
            len,
            device_id_val
        );
    }
}

static void wait_timeout_cb(TimerHandle_t t)
{
    (void)t;
    if (!s_ble_running) return;
    if (s_connected) return;
    ESP_LOGI(TAG, "TIMER: wait-connection timeout -> BLE OFF");
    ble_config_stop();
}

static void data_timeout_cb(TimerHandle_t t)
{
    (void)t;
    if (!s_ble_running) return;
    if (!s_connected) return;

    // Connected, but the user did not complete SSID+PASS+APPLY in time.
    ESP_LOGI(TAG, "TIMER: wait-input timeout -> disconnect");
    s_forced_disconnect_timeout = true;
    esp_ble_gatts_close(s_gatts_if, s_conn_id);
}

static void start_wait_window(void)
{
    if (!s_ble_running) return;

    if (!s_wait_timer) {
        s_wait_timer = xTimerCreate("ble_wait",
                                    pdMS_TO_TICKS(BLE_CONFIG_TIMEOUT_MS),
                                    pdFALSE, NULL, wait_timeout_cb);
    }
    if (s_wait_timer) {
        xTimerStop(s_wait_timer, 0);
        xTimerStart(s_wait_timer, 0);
        ESP_LOGI(TAG, "TIMER: wait-connection started (%d ms)", BLE_CONFIG_TIMEOUT_MS);
    }

    start_adv_if_ready();
}

static void start_data_window_once(void)
{
    if (!s_ble_running) return;
    if (!s_connected) return;

    if (!s_data_timer) {
        s_data_timer = xTimerCreate("ble_data",
                                    pdMS_TO_TICKS(BLE_CONFIG_TIMEOUT_MS),
                                    pdFALSE, NULL, data_timeout_cb);
    }
    if (s_data_timer) {
        xTimerStop(s_data_timer, 0);
        xTimerStart(s_data_timer, 0);
        ESP_LOGI(TAG, "TIMER: wait-input started (%d ms)", BLE_CONFIG_TIMEOUT_MS);
    }
}

static void gap_cb(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *param)
{
    switch (event) {
        case ESP_GAP_BLE_SEC_REQ_EVT:
            ESP_LOGI(TAG, "Security request -> accept");
            esp_ble_gap_security_rsp(param->ble_security.ble_req.bd_addr, true);
            break;

        case ESP_GAP_BLE_AUTH_CMPL_EVT: {
            const esp_ble_auth_cmpl_t *cmpl = &param->ble_security.auth_cmpl;
            if (cmpl->success) {
                ESP_LOGI(TAG, "Pairing complete");
            } else {
                ESP_LOGW(TAG, "Pairing failed (reason=0x%02X)", cmpl->fail_reason);
            }
            break;
        }

        case ESP_GAP_BLE_ADV_DATA_SET_COMPLETE_EVT:
            s_adv_configured = true;
            start_adv_if_ready();
            break;

        case ESP_GAP_BLE_ADV_START_COMPLETE_EVT:
            if (param->adv_start_cmpl.status == ESP_BT_STATUS_SUCCESS) {
                ESP_LOGI(TAG, "Advertising started");
            } else {
                ESP_LOGE(TAG, "Advertising start failed: %d", param->adv_start_cmpl.status);
            }
            break;

        case ESP_GAP_BLE_ADV_STOP_COMPLETE_EVT:
            ESP_LOGI(TAG, "Advertising stopped");
            break;

        default:
            break;
    }
}

static void handle_write(esp_ble_gatts_cb_param_t *param)
{
    uint16_t handle = param->write.handle;
    uint16_t len = param->write.len;
    const uint8_t *val = param->write.value;

    if (handle == s_handle_table[IDX_CHAR_SSID_VAL]) {
        size_t n = (len > APP_CONFIG_MAX_SSID_LEN) ? APP_CONFIG_MAX_SSID_LEN : len;
        memset(s_pending.ssid, 0, sizeof(s_pending.ssid));
        memcpy(s_pending.ssid, val, n);
        s_ssid_written = true;
        ESP_LOGI(TAG, "SSID written");

    } else if (handle == s_handle_table[IDX_CHAR_PASS_VAL]) {
        size_t n = (len > APP_CONFIG_MAX_PASS_LEN) ? APP_CONFIG_MAX_PASS_LEN : len;
        memset(s_pending.pass, 0, sizeof(s_pending.pass));
        memcpy(s_pending.pass, val, n);
        s_pass_written = true;
        ESP_LOGI(TAG, "PASS written (len=%u)", (unsigned)len);

    } else if (handle == s_handle_table[IDX_CHAR_APPLY_VAL]) {
        // "Complete input" requires SSID and PASS writes before APPLY
        if (!s_ssid_written || !s_pass_written) {
            ESP_LOGW(TAG, "APPLY ignored: need SSID+PASS before APPLY");
            return;
        }
        if (s_pending.ssid[0] == '\0') {
            ESP_LOGW(TAG, "APPLY ignored: SSID empty");
            return;
        }

        ESP_LOGI(TAG, "APPLY received -> credentials accepted -> BLE OFF");
        app_on_new_wifi_credentials(s_pending.ssid, s_pending.pass);

        // Security: after credentials are applied, stop BLE completely.
        ble_config_stop();
    }
}

static void gatts_cb(esp_gatts_cb_event_t event, esp_gatt_if_t gatts_if, esp_ble_gatts_cb_param_t *param)
{
    switch (event) {
        case ESP_GATTS_REG_EVT:
            s_gatts_if = gatts_if;
            esp_ble_gap_set_device_name(DEVICE_NAME);
            esp_ble_gap_config_adv_data(&adv_data);
            esp_ble_gatts_create_attr_tab(gatt_db, gatts_if, IDX_NB, 0);
            break;

        case ESP_GATTS_CREAT_ATTR_TAB_EVT:
            if (param->add_attr_tab.status == ESP_GATT_OK &&
                param->add_attr_tab.num_handle == IDX_NB) {
                memcpy(s_handle_table, param->add_attr_tab.handles, sizeof(s_handle_table));
                esp_ble_gatts_start_service(s_handle_table[IDX_SVC]);
                update_device_id_value();
            }
            break;

        case ESP_GATTS_WRITE_EVT:
            if (!param->write.is_prep) handle_write(param);
            break;

        case ESP_GATTS_CONNECT_EVT:
            s_connected = true;
            s_conn_id = param->connect.conn_id;
            memcpy(s_peer_bda, param->connect.remote_bda, sizeof(s_peer_bda));

            s_forced_disconnect_timeout = false;
            s_ssid_written = false;
            s_pass_written = false;
            memset(&s_pending, 0, sizeof(s_pending));

            ESP_LOGI(TAG, "Device connected: %02X:%02X:%02X:%02X:%02X:%02X",
                     s_peer_bda[0], s_peer_bda[1], s_peer_bda[2],
                     s_peer_bda[3], s_peer_bda[4], s_peer_bda[5]);

            if (s_wait_timer) xTimerStop(s_wait_timer, 0);
            start_data_window_once();
            break;

        case ESP_GATTS_DISCONNECT_EVT: {
            uint8_t reason = param->disconnect.reason;

            ESP_LOGI(TAG, "Disconnected (reason=0x%02X) -> %s",
                     reason, disc_reason_str(reason, s_forced_disconnect_timeout));

            s_connected = false;
            if (s_data_timer) xTimerStop(s_data_timer, 0);

            // Requirement: after ANY disconnect (user or timeout), BLE must be turned OFF.
            ble_config_stop();

            s_forced_disconnect_timeout = false;
            break;
        }

        default:
            break;
    }
}

static esp_err_t ble_init_once(void)
{
    if (s_inited) return ESP_OK;

    esp_bt_controller_mem_release(ESP_BT_MODE_CLASSIC_BT);

    esp_bt_controller_config_t bt_cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_bt_controller_init(&bt_cfg));
    ESP_ERROR_CHECK(esp_bt_controller_enable(ESP_BT_MODE_BLE));

    ESP_ERROR_CHECK(esp_bluedroid_init());
    ESP_ERROR_CHECK(esp_bluedroid_enable());
    ble_setup_security();

    ESP_ERROR_CHECK(esp_ble_gap_register_callback(gap_cb));
    ESP_ERROR_CHECK(esp_ble_gatts_register_callback(gatts_cb));
    ESP_ERROR_CHECK(esp_ble_gatts_app_register(0));

    s_inited = true;
    return ESP_OK;
}

void ble_config_start(void)
{
    if (s_ble_running) {
        if (s_connected) {
            // keep current session timer running; do not restart here
            ESP_LOGI(TAG, "BLE config already ON (connected)");
        } else {
            start_wait_window();
        }
        return;
    }

    ESP_ERROR_CHECK(ble_init_once());

    memset(&s_pending, 0, sizeof(s_pending));
    s_connected = false;
    s_forced_disconnect_timeout = false;
    s_ssid_written = false;
    s_pass_written = false;

    s_ble_running = true;
    app_led_set_ble_mode(true);

    ESP_LOGI(TAG, "BLE config ON (%d ms)", BLE_CONFIG_TIMEOUT_MS);
    update_device_id_value();
    start_wait_window();
}

void ble_config_stop(void)
{
    if (!s_ble_running) return;

    s_ble_running = false;

    if (s_wait_timer) {
        xTimerStop(s_wait_timer, 0);
        ESP_LOGI(TAG, "TIMER: wait-connection stopped");
    }
    if (s_data_timer) {
        xTimerStop(s_data_timer, 0);
        ESP_LOGI(TAG, "TIMER: wait-input stopped");
    }

    esp_ble_gap_stop_advertising();

    // Drop connection (if any). This may trigger DISCONNECT_EVT; guarded by s_ble_running.
    if (s_connected && s_gatts_if != ESP_GATT_IF_NONE) {
        esp_ble_gatts_close(s_gatts_if, s_conn_id);
    }

    s_connected = false;
    s_forced_disconnect_timeout = false;
    s_ssid_written = false;
    s_pass_written = false;

    app_led_set_ble_mode(false);
    ESP_LOGI(TAG, "BLE config OFF");
}

bool ble_config_is_running(void)
{
    return s_ble_running;
}
