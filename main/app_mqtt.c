#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <sys/time.h>
#include <inttypes.h>
#include "esp_log.h"
#include "esp_err.h"
#include "mqtt_client.h"
#include "app_mqtt.h"
#include "cJSON.h"
#include "driver/gpio.h"
#include "nvs.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "mbedtls/sha256.h"

static const char *TAG = "MQTT";
static esp_mqtt_client_handle_t client = NULL;
static char current_pump_state[8] = "off";
static float current_battery = 0.0f;

static mqtt_buzzer_cb_t s_buzzer_cb = NULL;
static mqtt_camera_cb_t s_camera_cb = NULL;

void mqtt_register_buzzer_cb(mqtt_buzzer_cb_t cb) { s_buzzer_cb = cb; }
void mqtt_register_camera_cb(mqtt_camera_cb_t cb) { s_camera_cb = cb; }

static char s_device_id[18] = {0};
static char s_user_hash[65] = {0};

// zmienić wartość 4 na odpowiedni pin dla pompy
#ifndef PUMP_GPIO
#define PUMP_GPIO 10
#endif
// zależy od podłączenia pompy: 1 jeśli aktywna wysoka, 0 jeśli aktywna niska
#ifndef PUMP_ACTIVE_HIGH
#define PUMP_ACTIVE_HIGH 1
#endif

#define NVS_NAMESPACE "mqtt_cfg"
#define NVS_KEY_TELEMETRY_INTERVAL "telemetry_interval_s"
#define NVS_KEY_SOIL_THRESHOLD "soil_threshold"
#define NVS_KEY_WATER_MIN "water_min"
#define NVS_KEY_TEMP_OFFSET "temp_offset"
#define NVS_KEY_HUMIDITY_OFFSET "humidity_offset"
#define NVS_KEY_LIGHT_THRESHOLD "light_threshold"
#define NVS_KEY_PUMP_MAX_SECONDS "pump_max_seconds"
#define NVS_KEY_BUTTON_MODE "button_mode"

#define DEFAULT_TELEMETRY_INTERVAL_S 10
#define DEFAULT_SOIL_THRESHOLD 50
#define DEFAULT_WATER_MIN 20
#define DEFAULT_TEMP_OFFSET 0
#define DEFAULT_HUMIDITY_OFFSET 0
#define DEFAULT_LIGHT_THRESHOLD 0
#define DEFAULT_PUMP_MAX_SECONDS 60

#define MIN_TEMP_OFFSET -50
#define MAX_TEMP_OFFSET 50
#define MIN_HUMIDITY_OFFSET -50
#define MAX_HUMIDITY_OFFSET 50
#define MAX_LIGHT_THRESHOLD 200000
#define MAX_PUMP_MAX_SECONDS 86400

#define BUTTON_MODE_MANUAL 0
#define BUTTON_MODE_TOGGLE_PUMP 1

typedef struct {
    int telemetry_interval_s;
    int soil_threshold;
    int water_min;
    int temp_offset;
    int humidity_offset;
    int light_threshold;
    int pump_max_seconds;
    int button_mode;
} app_config_t;

static app_config_t app_config = {
    .telemetry_interval_s = DEFAULT_TELEMETRY_INTERVAL_S,
    .soil_threshold = DEFAULT_SOIL_THRESHOLD,
    .water_min = DEFAULT_WATER_MIN,
    .temp_offset = DEFAULT_TEMP_OFFSET,
    .humidity_offset = DEFAULT_HUMIDITY_OFFSET,
    .light_threshold = DEFAULT_LIGHT_THRESHOLD,
    .pump_max_seconds = DEFAULT_PUMP_MAX_SECONDS,
    .button_mode = BUTTON_MODE_MANUAL,
};

static int64_t get_timestamp_s(void);

static void pump_gpio_init(void) {
#if APP_CAMERA_ONLY
    ESP_LOGI(TAG, "Pump GPIO init skipped (camera-only build)");
    return;
#else
    gpio_reset_pin(PUMP_GPIO);
    gpio_set_direction(PUMP_GPIO, GPIO_MODE_OUTPUT);
    gpio_set_level(PUMP_GPIO, PUMP_ACTIVE_HIGH ? 0 : 1);
    ESP_LOGI(TAG, "Pump GPIO initialized on pin %d", PUMP_GPIO);
#endif
}

static void pump_set_state(const char *state) {
#if APP_CAMERA_ONLY
    (void)state;
    ESP_LOGI(TAG, "Pump control ignored (camera-only build)");
    return;
#else
    int level = (strcmp(state, "on") == 0) ? 1 : 0;
    if (!PUMP_ACTIVE_HIGH) {
        level = !level;
    }
    gpio_set_level(PUMP_GPIO, level);
#endif
}

static const char *button_mode_to_string(int mode) {
    return mode == BUTTON_MODE_TOGGLE_PUMP ? "toggle_pump" : "manual";
}

static void init_identifiers(void) {
    uint8_t mac[6] = {0};
    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) == ESP_OK) {
        snprintf(s_device_id, sizeof(s_device_id),
                 "%02X:%02X:%02X:%02X:%02X:%02X",
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    } else {
        strncpy(s_device_id, "00:00:00:00:00:00", sizeof(s_device_id) - 1);
        s_device_id[sizeof(s_device_id) - 1] = '\0';
    }

    const char *user_id = CONFIG_APP_MQTT_USER_ID;
    unsigned char hash[32];
    if (user_id && user_id[0] != '\0' &&
        mbedtls_sha256((const unsigned char *)user_id, strlen(user_id), hash, 0) == 0) {
        for (size_t i = 0; i < sizeof(hash); ++i) {
            snprintf(&s_user_hash[i * 2], 3, "%02x", hash[i]);
        }
    } else {
        s_user_hash[0] = '\0';
    }

    ESP_LOGI(TAG, "Device ID (MAC): %s", s_device_id);
    if (s_user_hash[0] != '\0') {
        ESP_LOGI(TAG, "User hash: %s", s_user_hash);
    }
}

static void load_config_from_nvs(void) {
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGI(TAG, "No config in NVS, using defaults");
        return;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to open NVS (%s)", esp_err_to_name(err));
        return;
    }

    int32_t value = 0;
    err = nvs_get_i32(handle, NVS_KEY_TELEMETRY_INTERVAL, &value);
    if (err == ESP_OK && value > 0) {
        app_config.telemetry_interval_s = value;
    }

    err = nvs_get_i32(handle, NVS_KEY_SOIL_THRESHOLD, &value);
    if (err == ESP_OK) {
        app_config.soil_threshold = value;
    }

    err = nvs_get_i32(handle, NVS_KEY_WATER_MIN, &value);
    if (err == ESP_OK) {
        app_config.water_min = value;
    }

    err = nvs_get_i32(handle, NVS_KEY_TEMP_OFFSET, &value);
    if (err == ESP_OK) {
        app_config.temp_offset = value;
    }

    err = nvs_get_i32(handle, NVS_KEY_HUMIDITY_OFFSET, &value);
    if (err == ESP_OK) {
        app_config.humidity_offset = value;
    }

    err = nvs_get_i32(handle, NVS_KEY_LIGHT_THRESHOLD, &value);
    if (err == ESP_OK) {
        app_config.light_threshold = value;
    }

    err = nvs_get_i32(handle, NVS_KEY_PUMP_MAX_SECONDS, &value);
    if (err == ESP_OK && value > 0) {
        app_config.pump_max_seconds = value;
    }

    err = nvs_get_i32(handle, NVS_KEY_BUTTON_MODE, &value);
    if (err == ESP_OK && (value == BUTTON_MODE_MANUAL || value == BUTTON_MODE_TOGGLE_PUMP)) {
        app_config.button_mode = value;
    }

    nvs_close(handle);
    ESP_LOGI(TAG, "Config loaded: telemetry=%ds soil=%d water=%d",
             app_config.telemetry_interval_s,
             app_config.soil_threshold,
             app_config.water_min);
    ESP_LOGI(TAG, "Config loaded: temp_offset=%d humidity_offset=%d light_threshold=%d",
             app_config.temp_offset,
             app_config.humidity_offset,
             app_config.light_threshold);
    ESP_LOGI(TAG, "Config loaded: pump_max_seconds=%d button_mode=%s",
             app_config.pump_max_seconds,
             button_mode_to_string(app_config.button_mode));
}

static bool save_config_to_nvs(const app_config_t *cfg, char *err_msg, size_t err_len) {
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        snprintf(err_msg, err_len, "nvs open failed");
        return false;
    }

    err = nvs_set_i32(handle, NVS_KEY_TELEMETRY_INTERVAL, cfg->telemetry_interval_s);
    if (err != ESP_OK) {
        snprintf(err_msg, err_len, "nvs set telemetry failed");
        nvs_close(handle);
        return false;
    }

    err = nvs_set_i32(handle, NVS_KEY_SOIL_THRESHOLD, cfg->soil_threshold);
    if (err != ESP_OK) {
        snprintf(err_msg, err_len, "nvs set soil failed");
        nvs_close(handle);
        return false;
    }

    err = nvs_set_i32(handle, NVS_KEY_WATER_MIN, cfg->water_min);
    if (err != ESP_OK) {
        snprintf(err_msg, err_len, "nvs set water failed");
        nvs_close(handle);
        return false;
    }

    err = nvs_set_i32(handle, NVS_KEY_TEMP_OFFSET, cfg->temp_offset);
    if (err != ESP_OK) {
        snprintf(err_msg, err_len, "nvs set temp offset failed");
        nvs_close(handle);
        return false;
    }

    err = nvs_set_i32(handle, NVS_KEY_HUMIDITY_OFFSET, cfg->humidity_offset);
    if (err != ESP_OK) {
        snprintf(err_msg, err_len, "nvs set humidity offset failed");
        nvs_close(handle);
        return false;
    }

    err = nvs_set_i32(handle, NVS_KEY_LIGHT_THRESHOLD, cfg->light_threshold);
    if (err != ESP_OK) {
        snprintf(err_msg, err_len, "nvs set light failed");
        nvs_close(handle);
        return false;
    }

    err = nvs_set_i32(handle, NVS_KEY_PUMP_MAX_SECONDS, cfg->pump_max_seconds);
    if (err != ESP_OK) {
        snprintf(err_msg, err_len, "nvs set pump max failed");
        nvs_close(handle);
        return false;
    }

    err = nvs_set_i32(handle, NVS_KEY_BUTTON_MODE, cfg->button_mode);
    if (err != ESP_OK) {
        snprintf(err_msg, err_len, "nvs set button mode failed");
        nvs_close(handle);
        return false;
    }

    err = nvs_commit(handle);
    nvs_close(handle);
    if (err != ESP_OK) {
        snprintf(err_msg, err_len, "nvs commit failed");
        return false;
    }

    return true;
}

static const char *get_json_string(cJSON *root, const char *key) {
    cJSON *item = cJSON_GetObjectItemCaseSensitive(root, key);
    if (!cJSON_IsString(item) || item->valuestring == NULL) {
        return NULL;
    }
    return item->valuestring;
}

static bool parse_json_payload(const char *data, int len, cJSON **out_root,
                               char *err, size_t err_len) {
    if (!data || len <= 0) {
        snprintf(err, err_len, "empty payload");
        return false;
    }

    char *buf = calloc((size_t)len + 1, 1);
    if (!buf) {
        snprintf(err, err_len, "out of memory");
        return false;
    }
    memcpy(buf, data, (size_t)len);

    cJSON *root = cJSON_Parse(buf);
    free(buf);

    if (!root) {
        snprintf(err, err_len, "invalid json");
        return false;
    }

    *out_root = root;
    return true;
}

static void mqtt_publish_ack(const char *request_id, const char *status, const char *detail) {
    if (!client) {
        ESP_LOGW(TAG, "MQTT client not ready yet");
        return;
    }

    const char *safe_request_id = request_id ? request_id : "";
    const char *safe_detail = detail ? detail : "";
    char payload[192];
    int len = snprintf(payload, sizeof(payload),
                       "{ \"request_id\": \"%s\", \"status\": \"%s\", \"detail\": \"%s\" }",
                       safe_request_id, status, safe_detail);

    if (len <= 0 || len >= (int)sizeof(payload)) {
        ESP_LOGE(TAG, "Failed to build ack JSON");
        return;
    }

    int msg_id = esp_mqtt_client_publish(client,
                                         MQTT_TOPIC_ACK,
                                         payload,
                                         len,
                                         1,  // QoS 1
                                         0); // retain 0
    ESP_LOGI(TAG, "Ack published, msg_id=%d, payload=%s", msg_id, payload);
}

static void mqtt_publish_status(void) {
    if (!client) {
        ESP_LOGW(TAG, "MQTT client not ready yet");
        return;
    }

    char payload[128];
    int len;
    int msg_id;
    int64_t ts_s = get_timestamp_s();

    len = snprintf(payload, sizeof(payload),
                   "{ \"pump_state\": \"%s\", \"battery\": %.2f, \"ts\": %" PRId64 " }",
                   current_pump_state, current_battery, ts_s);

    if (len <= 0 || len >= (int)sizeof(payload)) {
        ESP_LOGE(TAG, "Failed to build status JSON");
        return;
    }

    msg_id = esp_mqtt_client_publish(client,
                                     MQTT_TOPIC_TELEMETRY_STATUS,
                                     payload,
                                     len,
                                     1,
                                     0);
    ESP_LOGI(TAG, "Status published, msg_id=%d, payload=%s",
             msg_id, payload);
}

static void mqtt_publish_value_float(const char *topic, float value) {
    if (!client) {
        ESP_LOGW(TAG, "MQTT client not ready yet");
        return;
    }

    char payload[128];
    int len;
    int msg_id;
    int64_t ts_s = get_timestamp_s();

    len = snprintf(payload, sizeof(payload),
                   "{ \"value\": %.2f, \"ts\": %" PRId64 " }",
                   value, ts_s);

    if (len <= 0 || len >= (int)sizeof(payload)) {
        ESP_LOGE(TAG, "Failed to build telemetry JSON");
        return;
    }

    msg_id = esp_mqtt_client_publish(client, topic, payload, len, 1, 0);
    ESP_LOGI(TAG, "Telemetry published, msg_id=%d, topic=%s", msg_id, topic);
}

static void mqtt_publish_value_int(const char *topic, int value) {
    if (!client) {
        ESP_LOGW(TAG, "MQTT client not ready yet");
        return;
    }

    char payload[128];
    int len;
    int msg_id;
    int64_t ts_s = get_timestamp_s();

    len = snprintf(payload, sizeof(payload),
                   "{ \"value\": %d, \"ts\": %" PRId64 " }",
                   value, ts_s);

    if (len <= 0 || len >= (int)sizeof(payload)) {
        ESP_LOGE(TAG, "Failed to build telemetry JSON");
        return;
    }

    msg_id = esp_mqtt_client_publish(client, topic, payload, len, 1, 0);
    ESP_LOGI(TAG, "Telemetry published, msg_id=%d, topic=%s", msg_id, topic);
}

static void mqtt_publish_kv_string(const char *topic, const char *key, const char *value) {
    if (!client) {
        ESP_LOGW(TAG, "MQTT client not ready yet");
        return;
    }

    const char *safe_value = value ? value : "";
    char payload[128];
    int len;
    int msg_id;
    int64_t ts_s = get_timestamp_s();

    len = snprintf(payload, sizeof(payload),
                   "{ \"%s\": \"%s\", \"ts\": %" PRId64 " }",
                   key, safe_value, ts_s);

    if (len <= 0 || len >= (int)sizeof(payload)) {
        ESP_LOGE(TAG, "Failed to build telemetry JSON");
        return;
    }

    msg_id = esp_mqtt_client_publish(client, topic, payload, len, 1, 0);
    ESP_LOGI(TAG, "Telemetry published, msg_id=%d, topic=%s", msg_id, topic);
}

static void handle_config_message(const char *data, int len) {
    cJSON *root = NULL;
    char err[64] = {0};

    if (!parse_json_payload(data, len, &root, err, sizeof(err))) {
        mqtt_publish_ack(NULL, "error", err);
        return;
    }

    const char *request_id = get_json_string(root, "request_id");
    if (!request_id) {
        mqtt_publish_ack(NULL, "error", "missing request_id");
        cJSON_Delete(root);
        return;
    }

    app_config_t next = app_config;
    bool changed = false;

    cJSON *telemetry = cJSON_GetObjectItemCaseSensitive(root, "telemetry_interval_s");
    if (telemetry) {
        if (!cJSON_IsNumber(telemetry) || telemetry->valueint <= 0) {
            mqtt_publish_ack(request_id, "error", "invalid telemetry_interval_s");
            cJSON_Delete(root);
            return;
        }
        next.telemetry_interval_s = telemetry->valueint;
        changed = true;
    }

    cJSON *soil = cJSON_GetObjectItemCaseSensitive(root, "soil_threshold");
    if (soil) {
        if (!cJSON_IsNumber(soil) || soil->valueint < 0 || soil->valueint > 100) {
            mqtt_publish_ack(request_id, "error", "invalid soil_threshold");
            cJSON_Delete(root);
            return;
        }
        next.soil_threshold = soil->valueint;
        changed = true;
    }

    cJSON *water = cJSON_GetObjectItemCaseSensitive(root, "water_min");
    if (water) {
        if (!cJSON_IsNumber(water) || water->valueint < 0 || water->valueint > 100) {
            mqtt_publish_ack(request_id, "error", "invalid water_min");
            cJSON_Delete(root);
            return;
        }
        next.water_min = water->valueint;
        changed = true;
    }

    cJSON *temp_offset = cJSON_GetObjectItemCaseSensitive(root, "temp_offset");
    if (temp_offset) {
        if (!cJSON_IsNumber(temp_offset) ||
            temp_offset->valueint < MIN_TEMP_OFFSET ||
            temp_offset->valueint > MAX_TEMP_OFFSET) {
            mqtt_publish_ack(request_id, "error", "invalid temp_offset");
            cJSON_Delete(root);
            return;
        }
        next.temp_offset = temp_offset->valueint;
        changed = true;
    }

    cJSON *humidity_offset = cJSON_GetObjectItemCaseSensitive(root, "humidity_offset");
    if (humidity_offset) {
        if (!cJSON_IsNumber(humidity_offset) ||
            humidity_offset->valueint < MIN_HUMIDITY_OFFSET ||
            humidity_offset->valueint > MAX_HUMIDITY_OFFSET) {
            mqtt_publish_ack(request_id, "error", "invalid humidity_offset");
            cJSON_Delete(root);
            return;
        }
        next.humidity_offset = humidity_offset->valueint;
        changed = true;
    }

    cJSON *light_threshold = cJSON_GetObjectItemCaseSensitive(root, "light_threshold");
    if (light_threshold) {
        if (!cJSON_IsNumber(light_threshold) ||
            light_threshold->valueint < 0 ||
            light_threshold->valueint > MAX_LIGHT_THRESHOLD) {
            mqtt_publish_ack(request_id, "error", "invalid light_threshold");
            cJSON_Delete(root);
            return;
        }
        next.light_threshold = light_threshold->valueint;
        changed = true;
    }

    cJSON *pump_max = cJSON_GetObjectItemCaseSensitive(root, "pump_max_seconds");
    if (pump_max) {
        if (!cJSON_IsNumber(pump_max) ||
            pump_max->valueint <= 0 ||
            pump_max->valueint > MAX_PUMP_MAX_SECONDS) {
            mqtt_publish_ack(request_id, "error", "invalid pump_max_seconds");
            cJSON_Delete(root);
            return;
        }
        next.pump_max_seconds = pump_max->valueint;
        changed = true;
    }

    cJSON *button_mode = cJSON_GetObjectItemCaseSensitive(root, "button_mode");
    if (button_mode) {
        if (!cJSON_IsString(button_mode) || button_mode->valuestring == NULL) {
            mqtt_publish_ack(request_id, "error", "invalid button_mode");
            cJSON_Delete(root);
            return;
        }
        if (strcmp(button_mode->valuestring, "toggle_pump") == 0) {
            next.button_mode = BUTTON_MODE_TOGGLE_PUMP;
        } else if (strcmp(button_mode->valuestring, "manual") == 0) {
            next.button_mode = BUTTON_MODE_MANUAL;
        } else {
            mqtt_publish_ack(request_id, "error", "unknown button_mode");
            cJSON_Delete(root);
            return;
        }
        changed = true;
    }

    if (!changed) {
        mqtt_publish_ack(request_id, "error", "no config fields");
        cJSON_Delete(root);
        return;
    }

    if (!save_config_to_nvs(&next, err, sizeof(err))) {
        mqtt_publish_ack(request_id, "error", err);
        cJSON_Delete(root);
        return;
    }

    app_config = next;
    ESP_LOGI(TAG, "CONFIG updated: telemetry=%ds soil=%d water=%d",
             app_config.telemetry_interval_s,
             app_config.soil_threshold,
             app_config.water_min);
    ESP_LOGI(TAG, "CONFIG updated: temp_offset=%d humidity_offset=%d light_threshold=%d",
             app_config.temp_offset,
             app_config.humidity_offset,
             app_config.light_threshold);
    ESP_LOGI(TAG, "CONFIG updated: pump_max_seconds=%d button_mode=%s",
             app_config.pump_max_seconds,
             button_mode_to_string(app_config.button_mode));
    mqtt_publish_ack(request_id, "ok", "");
    cJSON_Delete(root);
}

static void handle_command_message(const char *data, int len) {
    cJSON *root = NULL;
    char err[64] = {0};

    if (!parse_json_payload(data, len, &root, err, sizeof(err))) {
        mqtt_publish_ack(NULL, "error", err);
        return;
    }

    const char *request_id = get_json_string(root, "request_id");
    if (!request_id) {
        mqtt_publish_ack(NULL, "error", "missing request_id");
        cJSON_Delete(root);
        return;
    }

    const char *command = get_json_string(root, "command");
    if (!command) {
        mqtt_publish_ack(request_id, "error", "missing command");
        cJSON_Delete(root);
        return;
    }

    if (strcmp(command, "pump") == 0) {
        const char *state = get_json_string(root, "state");
        if (!state || (strcmp(state, "on") != 0 && strcmp(state, "off") != 0)) {
            mqtt_publish_ack(request_id, "error", "invalid pump state");
            cJSON_Delete(root);
            return;
        }

        strncpy(current_pump_state, state, sizeof(current_pump_state) - 1);
        current_pump_state[sizeof(current_pump_state) - 1] = '\0';
        pump_set_state(current_pump_state);
        ESP_LOGI(TAG, "Pump state updated to %s", current_pump_state);
        mqtt_publish_status();
        mqtt_publish_ack(request_id, "ok", "");
    } else if (strcmp(command, "buzzer") == 0) {
        const char *mode = get_json_string(root, "mode");
        if (!mode || (strcmp(mode, "beep") != 0 && strcmp(mode, "off") != 0)) {
            mqtt_publish_ack(request_id, "error", "invalid buzzer mode");
            cJSON_Delete(root);
            return;
        }

        int duration_ms = 0;
        cJSON *duration = cJSON_GetObjectItemCaseSensitive(root, "duration_ms");
        if (duration) {
            if (!cJSON_IsNumber(duration) || duration->valueint <= 0) {
                mqtt_publish_ack(request_id, "error", "invalid duration_ms");
                cJSON_Delete(root);
                return;
            }
            duration_ms = duration->valueint;
        }

        ESP_LOGI(TAG, "Buzzer command: mode=%s duration_ms=%d", mode, duration_ms);
        mqtt_publish_telemetry_buzzer_state(strcmp(mode, "off") == 0 ? "off" : "on");
        mqtt_publish_ack(request_id, "ok", "");
        if (s_buzzer_cb) {
            s_buzzer_cb(mode, duration_ms);
        }
        } else if (strcmp(command, "camera_snapshot") == 0) {
            ESP_LOGI(TAG, "Camera snapshot requested");
            mqtt_publish_ack(request_id, "ok", "");
            if (s_camera_cb) {
                s_camera_cb(request_id);
            } else {
                mqtt_publish_telemetry_camera_state("error", request_id, 0, 0, "jpeg", 0, 0);
            }
        } else if (strcmp(command, "telemetry_refresh") == 0) {
            mqtt_publish_status();
            mqtt_publish_ack(request_id, "ok", "");
    } else {
        mqtt_publish_ack(request_id, "error", "unknown command");
    }

    cJSON_Delete(root);
}

static bool topic_has_prefix(const char *topic, int topic_len, const char *prefix) {
    size_t prefix_len = strlen(prefix);
    return topic_len >= (int)prefix_len && strncmp(topic, prefix, prefix_len) == 0;
}

static void mqtt_event_handler_cb(esp_mqtt_event_handle_t event) {
    esp_mqtt_client_handle_t client_local = event->client;

    switch (event->event_id) {
        case MQTT_EVENT_CONNECTED:
            ESP_LOGI(TAG, "MQTT connected");
            
            esp_mqtt_client_subscribe(client_local, MQTT_TOPIC_CONFIG_ALL, 1);
            esp_mqtt_client_subscribe(client_local, MQTT_TOPIC_COMMAND_ALL, 1);
            ESP_LOGI(TAG, "Subscribed to %s and %s", MQTT_TOPIC_CONFIG_ALL, MQTT_TOPIC_COMMAND_ALL);
            break;

        case MQTT_EVENT_DISCONNECTED:
            ESP_LOGW(TAG, "MQTT disconnected");
            break;

        case MQTT_EVENT_DATA: {
            
            ESP_LOGI(TAG, "MQTT_EVENT_DATA");
            ESP_LOGI(TAG, "TOPIC=%.*s", event->topic_len, event->topic);
            ESP_LOGI(TAG, "DATA=%.*s", event->data_len, event->data);

            if (topic_has_prefix(event->topic, event->topic_len, MQTT_TOPIC_CONFIG_BASE)) {
                handle_config_message(event->data, event->data_len);
            } else if (topic_has_prefix(event->topic, event->topic_len, MQTT_TOPIC_COMMAND_BASE)) {
                handle_command_message(event->data, event->data_len);
            }
            break;
        }

        default:
            ESP_LOGD(TAG, "Other MQTT event id:%d", event->event_id);
            break;
    }
}

static void mqtt_event_handler(void *handler_args,
                               esp_event_base_t base,
                               int32_t event_id,
                               void *event_data) {
    mqtt_event_handler_cb(event_data);
}

static int64_t get_timestamp_s(void) {
    struct timeval now;
    if (gettimeofday(&now, NULL) != 0) {
        return 0;
    }
    return (int64_t)now.tv_sec;
}

void mqtt_app_start(void) {
    init_identifiers();
    esp_mqtt_client_config_t mqtt_cfg = {
        .broker = {
            .address.uri = MQTT_BROKER_URI,
        },
    };

    if (s_user_hash[0] != '\0') {
        mqtt_cfg.credentials.username = s_user_hash;
    }
    if (CONFIG_APP_MQTT_PASSWORD[0] != '\0') {
        mqtt_cfg.credentials.authentication.password = CONFIG_APP_MQTT_PASSWORD;
    }

    load_config_from_nvs();
    pump_gpio_init();
    client = esp_mqtt_client_init(&mqtt_cfg);
    esp_mqtt_client_register_event(client, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL);
    esp_mqtt_client_start(client);
}

void mqtt_publish_telemetry(int soil_moisture, int water_level,
                            const char *pump_state, float battery) {
    if (!client) {
        ESP_LOGW(TAG, "MQTT client not ready yet");
        return;
    }

    char payload[128];
    int len;
    int msg_id;
    int64_t ts_s;

    if (pump_state) {
        strncpy(current_pump_state, pump_state, sizeof(current_pump_state) - 1);
        current_pump_state[sizeof(current_pump_state) - 1] = '\0';
    }
    current_battery = battery;

    ts_s = get_timestamp_s();
    len = snprintf(payload, sizeof(payload),
                   "{ \"value\": %d, \"ts\": %" PRId64 " }",
                   soil_moisture, ts_s);

    if (len <= 0 || len >= (int)sizeof(payload)) {
        ESP_LOGE(TAG, "Failed to build soil_moisture JSON");
    } else {
        msg_id = esp_mqtt_client_publish(client,
                                         MQTT_TOPIC_TELEMETRY_SOIL,
                                         payload,
                                         len,
                                         1,  // QoS 1
                                         0); // retain 0
        ESP_LOGI(TAG, "Soil moisture published, msg_id=%d, payload=%s",
                 msg_id, payload);
    }

    ts_s = get_timestamp_s();
    len = snprintf(payload, sizeof(payload),
                   "{ \"value\": %d, \"ts\": %" PRId64 " }",
                   water_level, ts_s);

    if (len <= 0 || len >= (int)sizeof(payload)) {
        ESP_LOGE(TAG, "Failed to build water_level JSON");
    } else {
        msg_id = esp_mqtt_client_publish(client,
                                         MQTT_TOPIC_TELEMETRY_WATER,
                                         payload,
                                         len,
                                         1,
                                         0);
        ESP_LOGI(TAG, "Water level published, msg_id=%d, payload=%s",
                 msg_id, payload);
    }

    mqtt_publish_status();
}

void mqtt_publish_telemetry_temperature(float temperature) {
    mqtt_publish_value_float(MQTT_TOPIC_TELEMETRY_TEMPERATURE, temperature);
}

void mqtt_publish_telemetry_humidity_air(float humidity) {
    mqtt_publish_value_float(MQTT_TOPIC_TELEMETRY_HUMIDITY_AIR, humidity);
}

void mqtt_publish_telemetry_light(int light) {
    mqtt_publish_value_int(MQTT_TOPIC_TELEMETRY_LIGHT, light);
}

void mqtt_publish_telemetry_buzzer_state(const char *state) {
    mqtt_publish_kv_string(MQTT_TOPIC_TELEMETRY_BUZZER, "state", state);
}

void mqtt_publish_telemetry_button_event(const char *event) {
    mqtt_publish_kv_string(MQTT_TOPIC_TELEMETRY_BUTTON, "event", event);
}

void mqtt_publish_telemetry_camera_state(const char *state, const char *request_id,
                                         size_t size, int chunks, const char *format,
                                         int width, int height) {
    if (!client) {
        ESP_LOGW(TAG, "MQTT client not ready yet");
        return;
    }

    const char *safe_state = state ? state : "";
    const char *safe_id = request_id ? request_id : "";
    const char *safe_format = format ? format : "jpeg";
    int safe_width = width > 0 ? width : 0;
    int safe_height = height > 0 ? height : 0;
    char payload[256];
    int len;
    int msg_id;
    int64_t ts_s = get_timestamp_s();

    len = snprintf(payload, sizeof(payload),
                   "{ \"state\": \"%s\", \"id\": \"%s\", \"size\": %zu, \"chunks\": %d, \"format\": \"%s\", \"width\": %d, \"height\": %d, \"ts\": %" PRId64 " }",
                   safe_state, safe_id, size, chunks, safe_format, safe_width, safe_height, ts_s);

    if (len <= 0 || len >= (int)sizeof(payload)) {
        ESP_LOGE(TAG, "Failed to build camera telemetry JSON");
        return;
    }

    msg_id = esp_mqtt_client_publish(client, MQTT_TOPIC_TELEMETRY_CAMERA, payload, len, 1, 0);
    ESP_LOGI(TAG, "Camera telemetry published, msg_id=%d, payload=%s", msg_id, payload);
}

void mqtt_publish_camera_chunk(const char *request_id, int index, const char *data_base64) {
    if (!client) {
        ESP_LOGW(TAG, "MQTT client not ready yet");
        return;
    }

    if (!data_base64) {
        ESP_LOGW(TAG, "Empty camera chunk");
        return;
    }

    const char *safe_id = request_id ? request_id : "";
    size_t payload_len = strlen(safe_id) + strlen(data_base64) + 64;
    char *payload = malloc(payload_len);
    if (!payload) {
        ESP_LOGE(TAG, "Out of memory for camera chunk");
        return;
    }

    int len = snprintf(payload, payload_len,
                       "{ \"id\": \"%s\", \"index\": %d, \"data\": \"%s\" }",
                       safe_id, index, data_base64);
    if (len <= 0 || len >= (int)payload_len) {
        ESP_LOGE(TAG, "Failed to build camera chunk JSON");
        free(payload);
        return;
    }

    int msg_id = esp_mqtt_client_publish(client,
                                         MQTT_TOPIC_TELEMETRY_CAMERA_CHUNK,
                                         payload,
                                         len,
                                         1,
                                         0);
    ESP_LOGI(TAG, "Camera chunk published, msg_id=%d index=%d", msg_id, index);
    free(payload);
}

int mqtt_get_telemetry_interval_s(void) {
    if (app_config.telemetry_interval_s <= 0) {
        return DEFAULT_TELEMETRY_INTERVAL_S;
    }
    return app_config.telemetry_interval_s;
}

int mqtt_get_soil_threshold(void) {
    return app_config.soil_threshold;
}

int mqtt_get_water_min(void) {
    return app_config.water_min;
}

int mqtt_get_temp_offset(void) {
    return app_config.temp_offset;
}

int mqtt_get_humidity_offset(void) {
    return app_config.humidity_offset;
}

int mqtt_get_light_threshold(void) {
    return app_config.light_threshold;
}

int mqtt_get_pump_max_seconds(void) {
    return app_config.pump_max_seconds;
}

const char *mqtt_get_button_mode(void) {
    return button_mode_to_string(app_config.button_mode);
}

const char *mqtt_get_device_id(void) {
    return s_device_id;
}

const char *mqtt_get_user_hash(void) {
    return s_user_hash;
}

void mqtt_set_pump_state(const char *state) {
    if (!state) return;
    if (strcmp(state, "on") != 0 && strcmp(state, "off") != 0) return;

    strncpy(current_pump_state, state, sizeof(current_pump_state) - 1);
    current_pump_state[sizeof(current_pump_state) - 1] = '\0';

    pump_set_state(current_pump_state);
    mqtt_publish_status();
}

const char *mqtt_get_pump_state(void) {
    return current_pump_state;
}
