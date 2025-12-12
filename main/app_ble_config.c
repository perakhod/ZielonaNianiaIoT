#include <string.h>
#include <stdbool.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/timers.h"

#include "esp_log.h"
#include "esp_bt.h"
#include "esp_bt_main.h"
#include "esp_gap_ble_api.h"
#include "esp_gatts_api.h"
#include "esp_gatt_common_api.h"

#include "app_ble_config.h"
#include "app_config.h"

static const char *TAG = "BLE_CFG";

#define GATTS_SERVICE_UUID     0xFFF0
#define GATTS_CHAR_SSID_UUID   0xFFF1
#define GATTS_CHAR_PASS_UUID   0xFFF2
#define GATTS_CHAR_APPLY_UUID  0xFFF3

enum {
    IDX_SVC = 0,
    IDX_CHAR_SSID_DECL,
    IDX_CHAR_SSID_VAL,
    IDX_CHAR_PASS_DECL,
    IDX_CHAR_PASS_VAL,
    IDX_CHAR_APPLY_DECL,
    IDX_CHAR_APPLY_VAL,
    IDX_NB,
};

static bool          s_ble_running   = false;
static uint16_t      s_handle_table[IDX_NB];
static uint16_t      s_conn_id       = 0xFFFF;
static esp_gatt_if_t s_gatts_if      = ESP_GATT_IF_NONE;
static app_wifi_config_t s_pending_cfg;

static TimerHandle_t s_ble_timeout_timer = NULL;
#define BLE_CONFIG_TIMEOUT_MS 60000

extern void app_led_set_ble_mode(bool ble_on);
extern void wifi_apply_config_and_connect(const char *ssid, const char *pass);

static uint16_t gatts_service_uuid    = GATTS_SERVICE_UUID;
static uint16_t gatts_char_ssid_uuid  = GATTS_CHAR_SSID_UUID;
static uint16_t gatts_char_pass_uuid  = GATTS_CHAR_PASS_UUID;
static uint16_t gatts_char_apply_uuid = GATTS_CHAR_APPLY_UUID;

static const uint16_t primary_service_uuid       = ESP_GATT_UUID_PRI_SERVICE;
static const uint16_t character_declaration_uuid = ESP_GATT_UUID_CHAR_DECLARE;

static const uint8_t char_prop_read_write = ESP_GATT_CHAR_PROP_BIT_READ | ESP_GATT_CHAR_PROP_BIT_WRITE;
static const uint8_t char_prop_write      = ESP_GATT_CHAR_PROP_BIT_WRITE;

static uint8_t ssid_val_def[APP_CONFIG_MAX_SSID_LEN + 1];
static uint8_t pass_val_def[APP_CONFIG_MAX_PASS_LEN + 1];
static uint8_t apply_val_def[1];

static const esp_gatts_attr_db_t gatt_db[IDX_NB] = {
    // Service
    [IDX_SVC] = {
        { ESP_GATT_AUTO_RSP },
        {
            ESP_UUID_LEN_16,
            (uint8_t *)&primary_service_uuid,
            ESP_GATT_PERM_READ,
            sizeof(uint16_t),
            sizeof(gatts_service_uuid),
            (uint8_t *)&gatts_service_uuid,
        },
    },
    // SSID decl
    [IDX_CHAR_SSID_DECL] = {
        { ESP_GATT_AUTO_RSP },
        {
            ESP_UUID_LEN_16,
            (uint8_t *)&character_declaration_uuid,
            ESP_GATT_PERM_READ,
            sizeof(uint8_t),
            sizeof(uint8_t),
            (uint8_t *)&char_prop_read_write,
        },
    },
    // SSID value
    [IDX_CHAR_SSID_VAL] = {
        { ESP_GATT_AUTO_RSP },
        {
            ESP_UUID_LEN_16,
            (uint8_t *)&gatts_char_ssid_uuid,
            ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE,
            sizeof(ssid_val_def),
            0,
            ssid_val_def,
        },
    },
    // PASS decl
    [IDX_CHAR_PASS_DECL] = {
        { ESP_GATT_AUTO_RSP },
        {
            ESP_UUID_LEN_16,
            (uint8_t *)&character_declaration_uuid,
            ESP_GATT_PERM_READ,
            sizeof(uint8_t),
            sizeof(uint8_t),
            (uint8_t *)&char_prop_read_write,
        },
    },
    // PASS value
    [IDX_CHAR_PASS_VAL] = {
        { ESP_GATT_AUTO_RSP },
        {
            ESP_UUID_LEN_16,
            (uint8_t *)&gatts_char_pass_uuid,
            ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE,
            sizeof(pass_val_def),
            0,
            pass_val_def,
        },
    },
    // APPLY decl
    [IDX_CHAR_APPLY_DECL] = {
        { ESP_GATT_AUTO_RSP },
        {
            ESP_UUID_LEN_16,
            (uint8_t *)&character_declaration_uuid,
            ESP_GATT_PERM_READ,
            sizeof(uint8_t),
            sizeof(uint8_t),
            (uint8_t *)&char_prop_write,
        },
    },
    // APPLY value
    [IDX_CHAR_APPLY_VAL] = {
        { ESP_GATT_AUTO_RSP },
        {
            ESP_UUID_LEN_16,
            (uint8_t *)&gatts_char_apply_uuid,
            ESP_GATT_PERM_WRITE,
            sizeof(apply_val_def),
            sizeof(apply_val_def),
            apply_val_def,
        },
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
    .set_scan_rsp  = false,
    .include_name  = true,
    .include_txpower = false,
    .min_interval  = 0x20,
    .max_interval  = 0x40,
    .flag          = ESP_BLE_ADV_FLAG_GEN_DISC | ESP_BLE_ADV_FLAG_BREDR_NOT_SPT,
};

static void ble_timeout_cb(TimerHandle_t xTimer)
{
    if (!s_ble_running) return;

    if (!s_pending_cfg.valid) {
        ESP_LOGI(TAG, "BLE config timeout, stopping BLE");
        ble_config_stop();
    }
}

static void gap_event_handler(esp_gap_ble_cb_event_t event,
                              esp_ble_gap_cb_param_t *param)
{
    switch (event) {
    case ESP_GAP_BLE_ADV_DATA_SET_COMPLETE_EVT:
        esp_ble_gap_start_advertising(&adv_params);
        break;
    default:
        break;
    }
}

static void handle_write_event(esp_ble_gatts_cb_param_t *param)
{
    uint16_t handle = param->write.handle;
    uint16_t len    = param->write.len;
    const uint8_t *value = param->write.value;

    if (handle == s_handle_table[IDX_CHAR_SSID_VAL]) {
        size_t copy_len = len > APP_CONFIG_MAX_SSID_LEN ? APP_CONFIG_MAX_SSID_LEN : len;
        memset(s_pending_cfg.ssid, 0, sizeof(s_pending_cfg.ssid));
        memcpy(s_pending_cfg.ssid, value, copy_len);
        ESP_LOGI(TAG, "SSID='%s'", s_pending_cfg.ssid);
    } else if (handle == s_handle_table[IDX_CHAR_PASS_VAL]) {
        size_t copy_len = len > APP_CONFIG_MAX_PASS_LEN ? APP_CONFIG_MAX_PASS_LEN : len;
        memset(s_pending_cfg.pass, 0, sizeof(s_pending_cfg.pass));
        memcpy(s_pending_cfg.pass, value, copy_len);
        ESP_LOGI(TAG, "PASS len=%u", (unsigned)copy_len);
    } else if (handle == s_handle_table[IDX_CHAR_APPLY_VAL]) {
        ESP_LOGI(TAG, "APPLY");

        if (s_pending_cfg.ssid[0] == '\0') {
            ESP_LOGW(TAG, "SSID is empty, ignore APPLY");
            return;
        }

        s_pending_cfg.valid = true;

        esp_err_t err = app_config_save_wifi(&s_pending_cfg);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Save WiFi failed: %s", esp_err_to_name(err));
            return;
        }

        wifi_apply_config_and_connect(s_pending_cfg.ssid, s_pending_cfg.pass);
        ble_config_stop();
    }
}

static void gatts_event_handler(esp_gatts_cb_event_t event,
                                esp_gatt_if_t gatts_if,
                                esp_ble_gatts_cb_param_t *param)
{
    switch (event) {
    case ESP_GATTS_REG_EVT:
        s_gatts_if = gatts_if;
        esp_ble_gap_set_device_name("ESP-32-WifiTest");
        esp_ble_gap_config_adv_data(&adv_data);
        esp_ble_gatts_create_attr_tab(gatt_db, gatts_if, IDX_NB, 0);
        break;

    case ESP_GATTS_CREAT_ATTR_TAB_EVT:
        if (param->add_attr_tab.status == ESP_GATT_OK &&
            param->add_attr_tab.num_handle == IDX_NB) {
            memcpy(s_handle_table, param->add_attr_tab.handles,
                   sizeof(s_handle_table));
            esp_ble_gatts_start_service(s_handle_table[IDX_SVC]);
        }
        break;

    case ESP_GATTS_WRITE_EVT:
        if (!param->write.is_prep) {
            handle_write_event(param);
        }
        break;

    case ESP_GATTS_CONNECT_EVT:
        s_conn_id = param->connect.conn_id;
        break;

    case ESP_GATTS_DISCONNECT_EVT:
        s_conn_id = 0xFFFF;
        esp_ble_gap_start_advertising(&adv_params);
        break;

    default:
        break;
    }
}

void ble_config_start(void)
{
    if (s_ble_running) return;

    ESP_LOGI(TAG, "Start BLE config");
    memset(&s_pending_cfg, 0, sizeof(s_pending_cfg));

    app_led_set_ble_mode(true);

    esp_bt_controller_mem_release(ESP_BT_MODE_CLASSIC_BT);

    esp_bt_controller_config_t bt_cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_bt_controller_init(&bt_cfg));
    ESP_ERROR_CHECK(esp_bt_controller_enable(ESP_BT_MODE_BLE));

    ESP_ERROR_CHECK(esp_bluedroid_init());
    ESP_ERROR_CHECK(esp_bluedroid_enable());

    ESP_ERROR_CHECK(esp_ble_gap_register_callback(gap_event_handler));
    ESP_ERROR_CHECK(esp_ble_gatts_register_callback(gatts_event_handler));
    ESP_ERROR_CHECK(esp_ble_gatts_app_register(0));

    if (s_ble_timeout_timer == NULL) {
        s_ble_timeout_timer = xTimerCreate("ble_cfg_timeout",
                                           pdMS_TO_TICKS(BLE_CONFIG_TIMEOUT_MS),
                                           pdFALSE,
                                           NULL,
                                           ble_timeout_cb);
    }
    if (s_ble_timeout_timer != NULL) {
        xTimerStop(s_ble_timeout_timer, 0);
        xTimerStart(s_ble_timeout_timer, 0);
    }

    s_ble_running = true;
}

void ble_config_stop(void)
{
    if (!s_ble_running) return;

    ESP_LOGI(TAG, "Stop BLE config");

    if (s_ble_timeout_timer != NULL) {
        xTimerStop(s_ble_timeout_timer, 0);
    }

    app_led_set_ble_mode(false);

    esp_ble_gap_stop_advertising();
    esp_bluedroid_disable();
    esp_bluedroid_deinit();
    esp_bt_controller_disable();
    esp_bt_controller_deinit();

    s_ble_running = false;
}
