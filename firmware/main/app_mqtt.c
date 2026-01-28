#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include <ctype.h>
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
#include "app_offline_queue.h"

static const char *TAG = "MQTT";
static esp_mqtt_client_handle_t client = NULL;
static char current_pump_state[8] = "off";

static mqtt_buzzer_cb_t s_buzzer_cb = NULL;
static mqtt_camera_cb_t s_camera_cb = NULL;
static bool s_mqtt_connected = false;

void mqtt_register_buzzer_cb(mqtt_buzzer_cb_t cb) { s_buzzer_cb = cb; }
void mqtt_register_camera_cb(mqtt_camera_cb_t cb) { s_camera_cb = cb; }

static char s_device_id[18] = {0};
static char s_user_hash[65] = {0};

// zmienić wartość 4 na odpowiedni pin dla pompy
#ifndef PUMP_GPIO
#define PUMP_GPIO 19
#endif
// zależy od podłączenia pompy: 1 jeśli aktywna wysoka, 0 jeśli aktywna niska
#ifndef PUMP_ACTIVE_HIGH
#define PUMP_ACTIVE_HIGH 1
#endif

#define NVS_NAMESPACE "mqtt_cfg"
// NVS key names must be <= 15 chars.
#define NVS_KEY_TELEMETRY_INTERVAL "telemetry_s"
#define NVS_KEY_TELEMETRY_INTERVAL_OLD "telemetry_interval_s"
#define NVS_KEY_SOIL_THRESHOLD "soil_threshold"
#define NVS_KEY_WATER_MIN "water_min"
#define NVS_KEY_SOIL_MIN_THRESHOLD "soil_min_thr"
#define NVS_KEY_SOIL_MAX_THRESHOLD "soil_max_thr"
#define NVS_KEY_WATER_MIN_THRESHOLD "water_min_thr"
#define NVS_KEY_WATER_MAX_THRESHOLD "water_max_thr"
#define NVS_KEY_TEMP_OFFSET "temp_offset"
#define NVS_KEY_HUMIDITY_OFFSET "humidity_offset"
#define NVS_KEY_LIGHT_THRESHOLD "light_threshold"
#define NVS_KEY_PUMP_MAX_SECONDS "pump_max_s"
#define NVS_KEY_PUMP_MAX_SECONDS_OLD "pump_max_seconds"
#define NVS_KEY_BUTTON_MODE "button_mode"
#define NVS_KEY_SOIL_DRY_RAW "soil_dry_raw"
#define NVS_KEY_SOIL_WET_RAW "soil_wet_raw"
#define NVS_KEY_WATER_MIN_RAW "water_min_raw"
#define NVS_KEY_WATER_MAX_RAW "water_max_raw"
#define NVS_KEY_PHOTO_HOUR "photo_hour"
#define NVS_KEY_LAST_PHOTO_DAY "photo_day"
#define NVS_KEY_TIMEZONE "timezone"

#define DEFAULT_TELEMETRY_INTERVAL_S 10
#define DEFAULT_SOIL_THRESHOLD 50
#define DEFAULT_WATER_MIN 20
#define DEFAULT_SOIL_MIN_THRESHOLD 50
#define DEFAULT_SOIL_MAX_THRESHOLD 60
#define DEFAULT_WATER_MIN_THRESHOLD 20
#define DEFAULT_WATER_MAX_THRESHOLD 30
#define DEFAULT_TEMP_OFFSET 0
#define DEFAULT_HUMIDITY_OFFSET 0
#define DEFAULT_LIGHT_THRESHOLD 0
#define DEFAULT_PUMP_MAX_SECONDS 60
#define DEFAULT_SOIL_DRY_RAW 3200
#define DEFAULT_SOIL_WET_RAW 1500
#define DEFAULT_WATER_MIN_RAW 650
#define DEFAULT_WATER_MAX_RAW 2000
#define DEFAULT_PHOTO_HOUR 12
#define DEFAULT_TIMEZONE "Europe/Warsaw"
#define MAX_TIMEZONE_LEN 64

#define MIN_TEMP_OFFSET -50
#define MAX_TEMP_OFFSET 50
#define MIN_HUMIDITY_OFFSET -50
#define MAX_HUMIDITY_OFFSET 50
#define MAX_LIGHT_THRESHOLD 200000
#define MAX_PUMP_MAX_SECONDS 86400
#define ADC_RAW_MIN 0
#define ADC_RAW_MAX 4095

#define BUTTON_MODE_MANUAL 0
#define BUTTON_MODE_TOGGLE_PUMP 1

typedef struct {
    int telemetry_interval_s;
    int soil_threshold;
    int water_min;
    int soil_min_threshold;
    int soil_max_threshold;
    int water_min_threshold;
    int water_max_threshold;
    int temp_offset;
    int humidity_offset;
    int light_threshold;
    int pump_max_seconds;
    int button_mode;
    int soil_dry_raw;
    int soil_wet_raw;
    int water_min_raw;
    int water_max_raw;
    int photo_hour;
    char timezone[MAX_TIMEZONE_LEN];
} app_config_t;

static app_config_t app_config = {
    .telemetry_interval_s = DEFAULT_TELEMETRY_INTERVAL_S,
    .soil_threshold = DEFAULT_SOIL_THRESHOLD,
    .water_min = DEFAULT_WATER_MIN,
    .soil_min_threshold = DEFAULT_SOIL_MIN_THRESHOLD,
    .soil_max_threshold = DEFAULT_SOIL_MAX_THRESHOLD,
    .water_min_threshold = DEFAULT_WATER_MIN_THRESHOLD,
    .water_max_threshold = DEFAULT_WATER_MAX_THRESHOLD,
    .temp_offset = DEFAULT_TEMP_OFFSET,
    .humidity_offset = DEFAULT_HUMIDITY_OFFSET,
    .light_threshold = DEFAULT_LIGHT_THRESHOLD,
    .pump_max_seconds = DEFAULT_PUMP_MAX_SECONDS,
    .button_mode = BUTTON_MODE_MANUAL,
    .soil_dry_raw = DEFAULT_SOIL_DRY_RAW,
    .soil_wet_raw = DEFAULT_SOIL_WET_RAW,
    .water_min_raw = DEFAULT_WATER_MIN_RAW,
    .water_max_raw = DEFAULT_WATER_MAX_RAW,
    .photo_hour = DEFAULT_PHOTO_HOUR,
    .timezone = DEFAULT_TIMEZONE,
};

static const char *get_timestamp_iso(char *buf, size_t len);
static int s_last_photo_ymd = 0;

static void trim_timezone(char *value) {
    if (!value) {
        return;
    }
    char *start = value;
    while (*start && isspace((unsigned char)*start)) {
        start++;
    }
    if (start != value) {
        memmove(value, start, strlen(start) + 1);
    }
    size_t len = strlen(value);
    while (len > 0 && isspace((unsigned char)value[len - 1])) {
        value[len - 1] = '\0';
        len--;
    }
}

static bool str_eq_ci(const char *a, const char *b) {
    if (!a || !b) {
        return false;
    }
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
            return false;
        }
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static void normalize_timezone(const char *input, char *out, size_t out_len) {
    if (!out || out_len == 0) {
        return;
    }
    out[0] = '\0';
    if (!input || input[0] == '\0') {
        return;
    }

    char tmp[MAX_TIMEZONE_LEN] = {0};
    snprintf(tmp, sizeof(tmp), "%s", input);
    trim_timezone(tmp);

    if (str_eq_ci(tmp, "warsaw/europe") || str_eq_ci(tmp, "europe/warsaw")) {
        snprintf(out, out_len, "Europe/Warsaw");
        return;
    }

    snprintf(out, out_len, "%s", tmp);
}

static void apply_timezone(const char *tz) {
    if (!tz || tz[0] == '\0') {
        return;
    }
    setenv("TZ", tz, 1);
    tzset();
    ESP_LOGI(TAG, "Timezone set to: %s", tz);
}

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
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        err = nvs_get_i32(handle, NVS_KEY_TELEMETRY_INTERVAL_OLD, &value);
    }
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

    bool soil_min_set = false;
    bool soil_max_set = false;
    bool water_min_set = false;
    bool water_max_set = false;

    err = nvs_get_i32(handle, NVS_KEY_SOIL_MIN_THRESHOLD, &value);
    if (err == ESP_OK && value >= 0 && value <= 100) {
        app_config.soil_min_threshold = value;
        soil_min_set = true;
    }

    err = nvs_get_i32(handle, NVS_KEY_SOIL_MAX_THRESHOLD, &value);
    if (err == ESP_OK && value >= 0 && value <= 100) {
        app_config.soil_max_threshold = value;
        soil_max_set = true;
    }

    err = nvs_get_i32(handle, NVS_KEY_WATER_MIN_THRESHOLD, &value);
    if (err == ESP_OK && value >= 0 && value <= 100) {
        app_config.water_min_threshold = value;
        water_min_set = true;
    }

    err = nvs_get_i32(handle, NVS_KEY_WATER_MAX_THRESHOLD, &value);
    if (err == ESP_OK && value >= 0 && value <= 100) {
        app_config.water_max_threshold = value;
        water_max_set = true;
    }

    if (!soil_min_set && app_config.soil_threshold >= 0 && app_config.soil_threshold <= 100) {
        app_config.soil_min_threshold = app_config.soil_threshold;
    }
    if (!water_min_set && app_config.water_min >= 0 && app_config.water_min <= 100) {
        app_config.water_min_threshold = app_config.water_min;
    }
    if (!soil_max_set) {
        int candidate = app_config.soil_min_threshold +
                        (DEFAULT_SOIL_MAX_THRESHOLD - DEFAULT_SOIL_MIN_THRESHOLD);
        app_config.soil_max_threshold = candidate > 100 ? 100 : candidate;
    }
    if (!water_max_set) {
        int candidate = app_config.water_min_threshold +
                        (DEFAULT_WATER_MAX_THRESHOLD - DEFAULT_WATER_MIN_THRESHOLD);
        app_config.water_max_threshold = candidate > 100 ? 100 : candidate;
    }

    if (app_config.soil_max_threshold <= app_config.soil_min_threshold) {
        ESP_LOGW(TAG, "Invalid soil thresholds in NVS; using defaults");
        app_config.soil_min_threshold = DEFAULT_SOIL_MIN_THRESHOLD;
        app_config.soil_max_threshold = DEFAULT_SOIL_MAX_THRESHOLD;
    }

    if (app_config.water_max_threshold <= app_config.water_min_threshold) {
        ESP_LOGW(TAG, "Invalid water thresholds in NVS; using defaults");
        app_config.water_min_threshold = DEFAULT_WATER_MIN_THRESHOLD;
        app_config.water_max_threshold = DEFAULT_WATER_MAX_THRESHOLD;
    }

    app_config.soil_threshold = app_config.soil_min_threshold;
    app_config.water_min = app_config.water_min_threshold;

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
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        err = nvs_get_i32(handle, NVS_KEY_PUMP_MAX_SECONDS_OLD, &value);
    }
    if (err == ESP_OK && value > 0) {
        app_config.pump_max_seconds = value;
    }

    err = nvs_get_i32(handle, NVS_KEY_BUTTON_MODE, &value);
    if (err == ESP_OK && (value == BUTTON_MODE_MANUAL || value == BUTTON_MODE_TOGGLE_PUMP)) {
        app_config.button_mode = value;
    }

    err = nvs_get_i32(handle, NVS_KEY_SOIL_DRY_RAW, &value);
    if (err == ESP_OK && value >= ADC_RAW_MIN && value <= ADC_RAW_MAX) {
        app_config.soil_dry_raw = value;
    }

    err = nvs_get_i32(handle, NVS_KEY_SOIL_WET_RAW, &value);
    if (err == ESP_OK && value >= ADC_RAW_MIN && value <= ADC_RAW_MAX) {
        app_config.soil_wet_raw = value;
    }

    err = nvs_get_i32(handle, NVS_KEY_WATER_MIN_RAW, &value);
    if (err == ESP_OK && value >= ADC_RAW_MIN && value <= ADC_RAW_MAX) {
        app_config.water_min_raw = value;
    }

    err = nvs_get_i32(handle, NVS_KEY_WATER_MAX_RAW, &value);
    if (err == ESP_OK && value >= ADC_RAW_MIN && value <= ADC_RAW_MAX) {
        app_config.water_max_raw = value;
    }

    size_t tz_len = sizeof(app_config.timezone);
    err = nvs_get_str(handle, NVS_KEY_TIMEZONE, app_config.timezone, &tz_len);
    if (err == ESP_OK && app_config.timezone[0] != '\0') {
        char normalized[MAX_TIMEZONE_LEN] = {0};
        normalize_timezone(app_config.timezone, normalized, sizeof(normalized));
        if (normalized[0] != '\0') {
            strlcpy(app_config.timezone, normalized, sizeof(app_config.timezone));
        }
    } else {
        strlcpy(app_config.timezone, DEFAULT_TIMEZONE, sizeof(app_config.timezone));
    }
    apply_timezone(app_config.timezone);

    err = nvs_get_i32(handle, NVS_KEY_PHOTO_HOUR, &value);
    if (err == ESP_OK && value >= 0 && value <= 23) {
        app_config.photo_hour = value;
    }

    err = nvs_get_i32(handle, NVS_KEY_LAST_PHOTO_DAY, &value);
    if (err == ESP_OK && value > 0) {
        s_last_photo_ymd = value;
    }

    if (app_config.soil_wet_raw >= app_config.soil_dry_raw) {
        ESP_LOGW(TAG, "Invalid soil calibration in NVS; using defaults");
        app_config.soil_dry_raw = DEFAULT_SOIL_DRY_RAW;
        app_config.soil_wet_raw = DEFAULT_SOIL_WET_RAW;
    }

    if (app_config.water_min_raw >= app_config.water_max_raw) {
        ESP_LOGW(TAG, "Invalid water calibration in NVS; using defaults");
        app_config.water_min_raw = DEFAULT_WATER_MIN_RAW;
        app_config.water_max_raw = DEFAULT_WATER_MAX_RAW;
    }

    nvs_close(handle);
    ESP_LOGI(TAG, "Config loaded: telemetry=%ds soil=%d water=%d",
             app_config.telemetry_interval_s,
             app_config.soil_threshold,
             app_config.water_min);
    ESP_LOGI(TAG, "Config loaded: soil_min=%d soil_max=%d water_min=%d water_max=%d",
             app_config.soil_min_threshold, app_config.soil_max_threshold,
             app_config.water_min_threshold, app_config.water_max_threshold);
    ESP_LOGI(TAG, "Config loaded: temp_offset=%d humidity_offset=%d light_threshold=%d",
             app_config.temp_offset,
             app_config.humidity_offset,
             app_config.light_threshold);
    ESP_LOGI(TAG, "Config loaded: pump_max_seconds=%d button_mode=%s",
             app_config.pump_max_seconds,
             button_mode_to_string(app_config.button_mode));
    ESP_LOGI(TAG, "Config loaded: soil_dry_raw=%d soil_wet_raw=%d water_min_raw=%d water_max_raw=%d",
             app_config.soil_dry_raw, app_config.soil_wet_raw,
             app_config.water_min_raw, app_config.water_max_raw);
    ESP_LOGI(TAG, "Config loaded: photo_hour=%d last_photo_day=%d timezone=%s",
             app_config.photo_hour, s_last_photo_ymd, app_config.timezone);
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

    err = nvs_set_i32(handle, NVS_KEY_SOIL_MIN_THRESHOLD, cfg->soil_min_threshold);
    if (err != ESP_OK) {
        snprintf(err_msg, err_len, "nvs set soil min failed");
        nvs_close(handle);
        return false;
    }

    err = nvs_set_i32(handle, NVS_KEY_SOIL_MAX_THRESHOLD, cfg->soil_max_threshold);
    if (err != ESP_OK) {
        snprintf(err_msg, err_len, "nvs set soil max failed");
        nvs_close(handle);
        return false;
    }

    err = nvs_set_i32(handle, NVS_KEY_WATER_MIN_THRESHOLD, cfg->water_min_threshold);
    if (err != ESP_OK) {
        snprintf(err_msg, err_len, "nvs set water min failed");
        nvs_close(handle);
        return false;
    }

    err = nvs_set_i32(handle, NVS_KEY_WATER_MAX_THRESHOLD, cfg->water_max_threshold);
    if (err != ESP_OK) {
        snprintf(err_msg, err_len, "nvs set water max failed");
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

    err = nvs_set_i32(handle, NVS_KEY_SOIL_DRY_RAW, cfg->soil_dry_raw);
    if (err != ESP_OK) {
        snprintf(err_msg, err_len, "nvs set soil_dry_raw failed");
        nvs_close(handle);
        return false;
    }

    err = nvs_set_i32(handle, NVS_KEY_SOIL_WET_RAW, cfg->soil_wet_raw);
    if (err != ESP_OK) {
        snprintf(err_msg, err_len, "nvs set soil_wet_raw failed");
        nvs_close(handle);
        return false;
    }

    err = nvs_set_i32(handle, NVS_KEY_WATER_MIN_RAW, cfg->water_min_raw);
    if (err != ESP_OK) {
        snprintf(err_msg, err_len, "nvs set water_min_raw failed");
        nvs_close(handle);
        return false;
    }

    err = nvs_set_i32(handle, NVS_KEY_WATER_MAX_RAW, cfg->water_max_raw);
    if (err != ESP_OK) {
        snprintf(err_msg, err_len, "nvs set water_max_raw failed");
        nvs_close(handle);
        return false;
    }

    err = nvs_set_str(handle, NVS_KEY_TIMEZONE, cfg->timezone);
    if (err != ESP_OK) {
        snprintf(err_msg, err_len, "nvs set timezone failed");
        nvs_close(handle);
        return false;
    }

    err = nvs_set_i32(handle, NVS_KEY_PHOTO_HOUR, cfg->photo_hour);
    if (err != ESP_OK) {
        snprintf(err_msg, err_len, "nvs set photo_hour failed");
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
    char ts_iso[32];
    get_timestamp_iso(ts_iso, sizeof(ts_iso));

    len = snprintf(payload, sizeof(payload),
                   "{ \"pump_state\": \"%s\", \"ts\": \"%s\" }",
                   current_pump_state, ts_iso);

    if (len <= 0 || len >= (int)sizeof(payload)) {
        ESP_LOGE(TAG, "Failed to build status JSON");
        return;
    }

    if (!s_mqtt_connected ||
        esp_mqtt_client_publish(client, MQTT_TOPIC_TELEMETRY_STATUS, payload, len, 1, 0) == -1) {
        offline_queue_enqueue(MQTT_TOPIC_TELEMETRY_STATUS, payload);
        ESP_LOGI(TAG, "Status queued offline");
        return;
    }
    ESP_LOGI(TAG, "Status published, payload=%s", payload);
}

static void mqtt_publish_value_float(const char *topic, float value) {
    if (!client) {
        ESP_LOGW(TAG, "MQTT client not ready yet");
        return;
    }

    char payload[128];
    int len;
    int msg_id;
    char ts_iso[32];
    get_timestamp_iso(ts_iso, sizeof(ts_iso));

    len = snprintf(payload, sizeof(payload),
                   "{ \"value\": %.2f, \"ts\": \"%s\" }",
                   value, ts_iso);

    if (len <= 0 || len >= (int)sizeof(payload)) {
        ESP_LOGE(TAG, "Failed to build telemetry JSON");
        return;
    }

    msg_id = esp_mqtt_client_publish(client, topic, payload, len, 1, 0);
    if (!s_mqtt_connected || msg_id == -1) {
        offline_queue_enqueue(topic, payload);
        ESP_LOGI(TAG, "Telemetry queued offline, topic=%s", topic);
        return;
    }
    ESP_LOGI(TAG, "Telemetry published, topic=%s", topic);
}

static void mqtt_publish_value_int(const char *topic, int value) {
    if (!client) {
        ESP_LOGW(TAG, "MQTT client not ready yet");
        return;
    }

    char payload[128];
    int len;
    int msg_id;
    char ts_iso[32];
    get_timestamp_iso(ts_iso, sizeof(ts_iso));

    len = snprintf(payload, sizeof(payload),
                   "{ \"value\": %d, \"ts\": \"%s\" }",
                   value, ts_iso);

    if (len <= 0 || len >= (int)sizeof(payload)) {
        ESP_LOGE(TAG, "Failed to build telemetry JSON");
        return;
    }

    msg_id = esp_mqtt_client_publish(client, topic, payload, len, 1, 0);
    if (!s_mqtt_connected || msg_id == -1) {
        offline_queue_enqueue(topic, payload);
        ESP_LOGI(TAG, "Telemetry queued offline, topic=%s", topic);
        return;
    }
    ESP_LOGI(TAG, "Telemetry published, topic=%s", topic);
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
    char ts_iso[32];
    get_timestamp_iso(ts_iso, sizeof(ts_iso));

    len = snprintf(payload, sizeof(payload),
                   "{ \"%s\": \"%s\", \"ts\": \"%s\" }",
                   key, safe_value, ts_iso);

    if (len <= 0 || len >= (int)sizeof(payload)) {
        ESP_LOGE(TAG, "Failed to build telemetry JSON");
        return;
    }

    msg_id = esp_mqtt_client_publish(client, topic, payload, len, 1, 0);
    if (!s_mqtt_connected || msg_id == -1) {
        offline_queue_enqueue(topic, payload);
        ESP_LOGI(TAG, "Telemetry queued offline, topic=%s", topic);
        return;
    }
    ESP_LOGI(TAG, "Telemetry published, topic=%s", topic);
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

    bool soil_min_set = false;
    bool soil_max_set = false;
    bool water_min_set = false;
    bool water_max_set = false;

    cJSON *soil_min = cJSON_GetObjectItemCaseSensitive(root, "soil_min_threshold");
    if (soil_min) {
        if (!cJSON_IsNumber(soil_min) || soil_min->valueint < 0 || soil_min->valueint > 100) {
            mqtt_publish_ack(request_id, "error", "invalid soil_min_threshold");
            cJSON_Delete(root);
            return;
        }
        next.soil_min_threshold = soil_min->valueint;
        soil_min_set = true;
        changed = true;
    }

    cJSON *soil_max = cJSON_GetObjectItemCaseSensitive(root, "soil_max_threshold");
    if (soil_max) {
        if (!cJSON_IsNumber(soil_max) || soil_max->valueint < 0 || soil_max->valueint > 100) {
            mqtt_publish_ack(request_id, "error", "invalid soil_max_threshold");
            cJSON_Delete(root);
            return;
        }
        next.soil_max_threshold = soil_max->valueint;
        soil_max_set = true;
        changed = true;
    }

    cJSON *water_min_thr = cJSON_GetObjectItemCaseSensitive(root, "water_min_threshold");
    if (water_min_thr) {
        if (!cJSON_IsNumber(water_min_thr) || water_min_thr->valueint < 0 || water_min_thr->valueint > 100) {
            mqtt_publish_ack(request_id, "error", "invalid water_min_threshold");
            cJSON_Delete(root);
            return;
        }
        next.water_min_threshold = water_min_thr->valueint;
        water_min_set = true;
        changed = true;
    }

    cJSON *water_max_thr = cJSON_GetObjectItemCaseSensitive(root, "water_max_threshold");
    if (water_max_thr) {
        if (!cJSON_IsNumber(water_max_thr) || water_max_thr->valueint < 0 || water_max_thr->valueint > 100) {
            mqtt_publish_ack(request_id, "error", "invalid water_max_threshold");
            cJSON_Delete(root);
            return;
        }
        next.water_max_threshold = water_max_thr->valueint;
        water_max_set = true;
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

    const char *tz_value = get_json_string(root, "timezone");
    if (!tz_value) {
        tz_value = get_json_string(root, "tz");
    }
    if (tz_value) {
        char normalized[MAX_TIMEZONE_LEN] = {0};
        normalize_timezone(tz_value, normalized, sizeof(normalized));
        if (normalized[0] == '\0') {
            mqtt_publish_ack(request_id, "error", "invalid timezone");
            cJSON_Delete(root);
            return;
        }
        strlcpy(next.timezone, normalized, sizeof(next.timezone));
        changed = true;
    }

    cJSON *photo_hour = cJSON_GetObjectItemCaseSensitive(root, "photo_hour");
    if (photo_hour) {
        if (!cJSON_IsNumber(photo_hour) ||
            photo_hour->valueint < 0 ||
            photo_hour->valueint > 23) {
            mqtt_publish_ack(request_id, "error", "invalid photo_hour");
            cJSON_Delete(root);
            return;
        }
        next.photo_hour = photo_hour->valueint;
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

    cJSON *soil_dry_raw = cJSON_GetObjectItemCaseSensitive(root, "soil_dry_raw");
    if (soil_dry_raw) {
        if (!cJSON_IsNumber(soil_dry_raw) ||
            soil_dry_raw->valueint < ADC_RAW_MIN ||
            soil_dry_raw->valueint > ADC_RAW_MAX) {
            mqtt_publish_ack(request_id, "error", "invalid soil_dry_raw");
            cJSON_Delete(root);
            return;
        }
        next.soil_dry_raw = soil_dry_raw->valueint;
        changed = true;
    }

    cJSON *soil_wet_raw = cJSON_GetObjectItemCaseSensitive(root, "soil_wet_raw");
    if (soil_wet_raw) {
        if (!cJSON_IsNumber(soil_wet_raw) ||
            soil_wet_raw->valueint < ADC_RAW_MIN ||
            soil_wet_raw->valueint > ADC_RAW_MAX) {
            mqtt_publish_ack(request_id, "error", "invalid soil_wet_raw");
            cJSON_Delete(root);
            return;
        }
        next.soil_wet_raw = soil_wet_raw->valueint;
        changed = true;
    }

    cJSON *water_min_raw = cJSON_GetObjectItemCaseSensitive(root, "water_min_raw");
    if (water_min_raw) {
        if (!cJSON_IsNumber(water_min_raw) ||
            water_min_raw->valueint < ADC_RAW_MIN ||
            water_min_raw->valueint > ADC_RAW_MAX) {
            mqtt_publish_ack(request_id, "error", "invalid water_min_raw");
            cJSON_Delete(root);
            return;
        }
        next.water_min_raw = water_min_raw->valueint;
        changed = true;
    }

    cJSON *water_max_raw = cJSON_GetObjectItemCaseSensitive(root, "water_max_raw");
    if (water_max_raw) {
        if (!cJSON_IsNumber(water_max_raw) ||
            water_max_raw->valueint < ADC_RAW_MIN ||
            water_max_raw->valueint > ADC_RAW_MAX) {
            mqtt_publish_ack(request_id, "error", "invalid water_max_raw");
            cJSON_Delete(root);
            return;
        }
        next.water_max_raw = water_max_raw->valueint;
        changed = true;
    }

    if (!changed) {
        mqtt_publish_ack(request_id, "error", "no config fields");
        cJSON_Delete(root);
        return;
    }

    if (soil && !soil_min_set) {
        next.soil_min_threshold = next.soil_threshold;
        soil_min_set = true;
    }
    if (water && !water_min_set) {
        next.water_min_threshold = next.water_min;
        water_min_set = true;
    }

    if (soil_min_set && !soil_max_set && next.soil_max_threshold <= next.soil_min_threshold) {
        int candidate = next.soil_min_threshold +
                        (DEFAULT_SOIL_MAX_THRESHOLD - DEFAULT_SOIL_MIN_THRESHOLD);
        next.soil_max_threshold = candidate > 100 ? 100 : candidate;
    }
    if (water_min_set && !water_max_set && next.water_max_threshold <= next.water_min_threshold) {
        int candidate = next.water_min_threshold +
                        (DEFAULT_WATER_MAX_THRESHOLD - DEFAULT_WATER_MIN_THRESHOLD);
        next.water_max_threshold = candidate > 100 ? 100 : candidate;
    }

    if (next.soil_max_threshold <= next.soil_min_threshold) {
        mqtt_publish_ack(request_id, "error", "soil_max_threshold must be > soil_min_threshold");
        cJSON_Delete(root);
        return;
    }

    if (next.water_max_threshold <= next.water_min_threshold) {
        mqtt_publish_ack(request_id, "error", "water_max_threshold must be > water_min_threshold");
        cJSON_Delete(root);
        return;
    }

    next.soil_threshold = next.soil_min_threshold;
    next.water_min = next.water_min_threshold;

    if (next.soil_wet_raw >= next.soil_dry_raw) {
        mqtt_publish_ack(request_id, "error", "soil_wet_raw must be < soil_dry_raw");
        cJSON_Delete(root);
        return;
    }

    if (next.water_min_raw >= next.water_max_raw) {
        mqtt_publish_ack(request_id, "error", "water_min_raw must be < water_max_raw");
        cJSON_Delete(root);
        return;
    }

    if (!save_config_to_nvs(&next, err, sizeof(err))) {
        mqtt_publish_ack(request_id, "error", err);
        cJSON_Delete(root);
        return;
    }

    app_config = next;
    apply_timezone(app_config.timezone);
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
    ESP_LOGI(TAG, "CONFIG updated: soil_min=%d soil_max=%d water_min=%d water_max=%d",
             app_config.soil_min_threshold, app_config.soil_max_threshold,
             app_config.water_min_threshold, app_config.water_max_threshold);
    ESP_LOGI(TAG, "CONFIG updated: soil_dry_raw=%d soil_wet_raw=%d water_min_raw=%d water_max_raw=%d",
             app_config.soil_dry_raw, app_config.soil_wet_raw,
             app_config.water_min_raw, app_config.water_max_raw);
    ESP_LOGI(TAG, "CONFIG updated: photo_hour=%d timezone=%s",
             app_config.photo_hour, app_config.timezone);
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
            s_mqtt_connected = true;
            
            esp_mqtt_client_subscribe(client_local, MQTT_TOPIC_CONFIG_ALL, 1);
            esp_mqtt_client_subscribe(client_local, MQTT_TOPIC_COMMAND_ALL, 1);
            ESP_LOGI(TAG, "Subscribed to %s and %s", MQTT_TOPIC_CONFIG_ALL, MQTT_TOPIC_COMMAND_ALL);
            offline_queue_flush(client_local);
            break;

        case MQTT_EVENT_DISCONNECTED:
            ESP_LOGW(TAG, "MQTT disconnected");
            s_mqtt_connected = false;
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

static const char *get_timestamp_iso(char *buf, size_t len) {
    time_t now = 0;
    struct tm timeinfo = {0};
    time(&now);
    if (localtime_r(&now, &timeinfo) == NULL) {
        if (len > 0) {
            buf[0] = '\0';
        }
        return buf;
    }
    if (strftime(buf, len, "%Y-%m-%dT%H:%M:%S%z", &timeinfo) == 0) {
        if (len > 0) {
            buf[0] = '\0';
        }
    }
    return buf;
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
                            const char *pump_state) {
    if (!client) {
        ESP_LOGW(TAG, "MQTT client not ready yet");
        return;
    }

    char payload[128];
    int len;
    int msg_id;
    char ts_iso[32];

    if (pump_state) {
        strncpy(current_pump_state, pump_state, sizeof(current_pump_state) - 1);
        current_pump_state[sizeof(current_pump_state) - 1] = '\0';
    }
    get_timestamp_iso(ts_iso, sizeof(ts_iso));
    len = snprintf(payload, sizeof(payload),
                   "{ \"value\": %d, \"ts\": \"%s\" }",
                   soil_moisture, ts_iso);

    if (len <= 0 || len >= (int)sizeof(payload)) {
        ESP_LOGE(TAG, "Failed to build soil_moisture JSON");
    } else {
        msg_id = esp_mqtt_client_publish(client, MQTT_TOPIC_TELEMETRY_SOIL, payload, len, 1, 0);
        if (!s_mqtt_connected || msg_id == -1) {
            offline_queue_enqueue(MQTT_TOPIC_TELEMETRY_SOIL, payload);
            ESP_LOGI(TAG, "Soil moisture queued offline");
        } else {
            ESP_LOGI(TAG, "Soil moisture published, payload=%s", payload);
        }
    }

    get_timestamp_iso(ts_iso, sizeof(ts_iso));
    len = snprintf(payload, sizeof(payload),
                   "{ \"value\": %d, \"ts\": \"%s\" }",
                   water_level, ts_iso);

    if (len <= 0 || len >= (int)sizeof(payload)) {
        ESP_LOGE(TAG, "Failed to build water_level JSON");
    } else {
        msg_id = esp_mqtt_client_publish(client, MQTT_TOPIC_TELEMETRY_WATER, payload, len, 1, 0);
        if (!s_mqtt_connected || msg_id == -1) {
            offline_queue_enqueue(MQTT_TOPIC_TELEMETRY_WATER, payload);
            ESP_LOGI(TAG, "Water level queued offline");
        } else {
            ESP_LOGI(TAG, "Water level published, payload=%s", payload);
        }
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
    char ts_iso[32];
    get_timestamp_iso(ts_iso, sizeof(ts_iso));

    len = snprintf(payload, sizeof(payload),
                   "{ \"state\": \"%s\", \"id\": \"%s\", \"size\": %zu, \"chunks\": %d, \"format\": \"%s\", \"width\": %d, \"height\": %d, \"ts\": \"%s\" }",
                   safe_state, safe_id, size, chunks, safe_format, safe_width, safe_height, ts_iso);

    if (len <= 0 || len >= (int)sizeof(payload)) {
        ESP_LOGE(TAG, "Failed to build camera telemetry JSON");
        return;
    }

    msg_id = esp_mqtt_client_publish(client, MQTT_TOPIC_TELEMETRY_CAMERA, payload, len, 1, 0);
    if (!s_mqtt_connected || msg_id == -1) {
        offline_queue_enqueue(MQTT_TOPIC_TELEMETRY_CAMERA, payload);
        ESP_LOGI(TAG, "Camera telemetry queued offline");
    } else {
        ESP_LOGI(TAG, "Camera telemetry published, payload=%s", payload);
    }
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
    if (!s_mqtt_connected || msg_id == -1) {
        offline_queue_enqueue(MQTT_TOPIC_TELEMETRY_CAMERA_CHUNK, payload);
        ESP_LOGI(TAG, "Camera chunk queued offline index=%d", index);
    } else {
        ESP_LOGI(TAG, "Camera chunk published, msg_id=%d index=%d", msg_id, index);
    }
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

int mqtt_get_photo_hour(void) {
    if (app_config.photo_hour < 0 || app_config.photo_hour > 23) {
        return DEFAULT_PHOTO_HOUR;
    }
    return app_config.photo_hour;
}

const char *mqtt_get_button_mode(void) {
    return button_mode_to_string(app_config.button_mode);
}

int mqtt_get_soil_min_threshold(void) {
    return app_config.soil_min_threshold;
}

int mqtt_get_soil_max_threshold(void) {
    return app_config.soil_max_threshold;
}

int mqtt_get_water_min_threshold(void) {
    return app_config.water_min_threshold;
}

int mqtt_get_water_max_threshold(void) {
    return app_config.water_max_threshold;
}

int mqtt_get_soil_dry_raw(void) {
    return app_config.soil_dry_raw;
}

int mqtt_get_soil_wet_raw(void) {
    return app_config.soil_wet_raw;
}

int mqtt_get_water_min_raw(void) {
    return app_config.water_min_raw;
}

int mqtt_get_water_max_raw(void) {
    return app_config.water_max_raw;
}

const char *mqtt_get_device_id(void) {
    return s_device_id;
}

const char *mqtt_get_user_hash(void) {
    return s_user_hash;
}

int mqtt_get_last_photo_ymd(void) {
    return s_last_photo_ymd;
}

void mqtt_set_last_photo_ymd(int ymd) {
    if (ymd <= 0 || ymd == s_last_photo_ymd) {
        return;
    }
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to open NVS for photo_day: %s", esp_err_to_name(err));
        return;
    }
    err = nvs_set_i32(handle, NVS_KEY_LAST_PHOTO_DAY, ymd);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to save photo_day: %s", esp_err_to_name(err));
        nvs_close(handle);
        return;
    }
    err = nvs_commit(handle);
    nvs_close(handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to commit photo_day: %s", esp_err_to_name(err));
        return;
    }
    s_last_photo_ymd = ymd;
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
