#include <stdio.h>
#include <stdbool.h>
#include <string.h>
#include <time.h>
#include <stdlib.h>
#include <ctype.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"

#include "esp_log.h"
#include "esp_err.h"
#include "esp_event.h"
#include "esp_timer.h"
#include "esp_netif_types.h"
#include "lwip/ip4_addr.h"
#include "esp_http_client.h"
#include "cJSON.h"
#include "esp_sntp.h"

#include "nvs_flash.h"
#include "esp_wifi.h"
#include "esp_netif.h"

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/i2c_master.h"
#include "esp_adc/adc_oneshot.h"

#include "app_mqtt.h"
#include "app_camera.h"
#include "app_sht3x.h"
#include "bh1750.h"
#include "app_offline_queue.h"

#include "app_config.h"
#include "app_ble_config.h"

// ====================== KONFIG ======================

static const char *TAG = "MQTT";
static const char *SUMMARY_TAG = "APP";

#if !APP_CAMERA_ONLY
// LED status WiFi
#define LED_GPIO           2

// Urządzenie
#define PUMP_LED_GPIO       19
#define BUTTON_GPIO          20
#define WATER_LEVEL_GPIO     14
#define SOIL_ADC_GPIO        3
#define BUZZER_GPIO         21
#endif

#ifndef BOOT_BUTTON_GPIO
#define BOOT_BUTTON_GPIO 0
#endif

// ====================== WIFI ======================

static EventGroupHandle_t s_wifi_event_group;
#define WIFI_CONNECTED_BIT BIT0
static volatile bool wifi_connected = false;
static bool sntp_started = false;
static esp_netif_t *s_wifi_netif = NULL;

// BLE Wi-Fi provisioning
static volatile bool s_wifi_has_creds = false;
static volatile bool s_stop_ble_on_got_ip = false;

typedef enum {
    LED_MODE_WIFI = 0,
    LED_MODE_BLE_CONFIG
} led_mode_t;

static volatile led_mode_t s_led_mode = LED_MODE_WIFI;

// Called from BLE module
void app_led_set_ble_mode(bool ble_on)
{
    s_led_mode = ble_on ? LED_MODE_BLE_CONFIG : LED_MODE_WIFI;
}

void app_on_new_wifi_credentials(const char *ssid, const char *pass);

// ====================== STANY ======================

#if !APP_CAMERA_ONLY
static volatile bool button_pressed = false;
static volatile uint32_t s_button_isr_count = 0;
static bool pump_on = false;
static bool sht3x_ready = false;
static bool bh1750_ready = false;
static bool auto_watering = false;
static bool low_water_buzzer_active = false;
static bh1750_t bh1750;
#endif

// ====================== ADC ======================

#if !APP_CAMERA_ONLY
static adc_oneshot_unit_handle_t adc_handle;
static adc_channel_t soil_adc_channel;
static adc_unit_t soil_adc_unit;
static adc_oneshot_unit_handle_t adc_handle_water;
static adc_channel_t water_adc_channel;
static adc_unit_t water_adc_unit;
#endif

// ====================== BUZZER ======================

#if !APP_CAMERA_ONLY
#define BUZZER_TIMER   LEDC_TIMER_0
#define BUZZER_MODE    LEDC_LOW_SPEED_MODE
#define BUZZER_CH      LEDC_CHANNEL_0
#define BUZZER_DUTY    512
#endif

// ====================== UTILS ======================

#if !APP_CAMERA_ONLY
static void pump_set(bool on)
{
    pump_on = on;
    gpio_set_level(PUMP_LED_GPIO, on ? 1 : 0);
}

static void buzzer_init(void)
{
    ledc_timer_config_t timer = {
        .speed_mode       = BUZZER_MODE,
        .timer_num        = BUZZER_TIMER,
        .duty_resolution  = LEDC_TIMER_10_BIT,
        .freq_hz          = 2000,
        .clk_cfg          = LEDC_AUTO_CLK,
    };
    ESP_ERROR_CHECK(ledc_timer_config(&timer));

    ledc_channel_config_t ch = {
        .gpio_num   = BUZZER_GPIO,
        .speed_mode = BUZZER_MODE,
        .channel    = BUZZER_CH,
        .timer_sel  = BUZZER_TIMER,
        .duty       = 0,
        .hpoint     = 0,
    };
    ESP_ERROR_CHECK(ledc_channel_config(&ch));
}

static void beep(uint32_t freq, uint32_t ms)
{
    ledc_set_freq(BUZZER_MODE, BUZZER_TIMER, freq);
    ledc_set_duty(BUZZER_MODE, BUZZER_CH, BUZZER_DUTY);
    ledc_update_duty(BUZZER_MODE, BUZZER_CH);

    vTaskDelay(pdMS_TO_TICKS(ms));

    if (low_water_buzzer_active) {
        ledc_set_freq(BUZZER_MODE, BUZZER_TIMER, 2000);
        ledc_set_duty(BUZZER_MODE, BUZZER_CH, BUZZER_DUTY);
    } else {
        ledc_set_duty(BUZZER_MODE, BUZZER_CH, 0);
    }
    ledc_update_duty(BUZZER_MODE, BUZZER_CH);
}

static void start_button_ble_pairing(void)
{
    ESP_LOGI("APP", "Button -> start BLE config");
    s_stop_ble_on_got_ip = false;
    ble_config_start();
}

static void mqtt_buzzer_cb(const char *mode, int duration_ms)
{
    if (!mode) {
        return;
    }
    if (strcmp(mode, "beep") == 0) {
        uint32_t ms = duration_ms > 0 ? (uint32_t)duration_ms : 100;
        beep(2000, ms);
    } else if (strcmp(mode, "off") == 0) {
        ledc_set_duty(BUZZER_MODE, BUZZER_CH, 0);
        ledc_update_duty(BUZZER_MODE, BUZZER_CH);
    }
}
#endif

// ====================== GPIO ======================

#if !APP_CAMERA_ONLY
static void IRAM_ATTR button_isr(void *arg)
{
    (void)arg;
    s_button_isr_count++;
    button_pressed = true;
}

static void gpio_init_all(void)
{
    gpio_reset_pin(PUMP_LED_GPIO);
    gpio_set_direction(PUMP_LED_GPIO, GPIO_MODE_OUTPUT);

    gpio_config_t btn = {
        .pin_bit_mask = 1ULL << BUTTON_GPIO,
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
        .intr_type    = GPIO_INTR_POSEDGE,
    };
    ESP_ERROR_CHECK(gpio_config(&btn));
    ESP_ERROR_CHECK(gpio_install_isr_service(0));
    ESP_ERROR_CHECK(gpio_isr_handler_add(BUTTON_GPIO, button_isr, NULL));
    ESP_LOGI(SUMMARY_TAG, "BUTTON init: gpio=%d pulldown=1 intr=posedge level=%d",
             BUTTON_GPIO, gpio_get_level(BUTTON_GPIO));
}
#endif

// ====================== ADC ======================

#if !APP_CAMERA_ONLY
static void adc_init_sensors(void)
{
    ESP_ERROR_CHECK(adc_oneshot_io_to_channel(
        SOIL_ADC_GPIO, &soil_adc_unit, &soil_adc_channel));
    ESP_ERROR_CHECK(adc_oneshot_io_to_channel(
        WATER_LEVEL_GPIO, &water_adc_unit, &water_adc_channel));

    adc_oneshot_unit_init_cfg_t unit_cfg = {
        .unit_id = soil_adc_unit,
    };
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&unit_cfg, &adc_handle));

    if (water_adc_unit == soil_adc_unit) {
        adc_handle_water = adc_handle;
    } else {
        adc_oneshot_unit_init_cfg_t water_cfg = {
            .unit_id = water_adc_unit,
        };
        ESP_ERROR_CHECK(adc_oneshot_new_unit(&water_cfg, &adc_handle_water));
    }

    adc_oneshot_chan_cfg_t chan_cfg = {
        .bitwidth = ADC_BITWIDTH_12,
        .atten    = ADC_ATTEN_DB_12,
    };
    ESP_ERROR_CHECK(adc_oneshot_config_channel(adc_handle, soil_adc_channel, &chan_cfg));
    ESP_ERROR_CHECK(adc_oneshot_config_channel(adc_handle_water, water_adc_channel, &chan_cfg));

    ESP_LOGI(TAG, "ADC soil on GPIO%d ready", SOIL_ADC_GPIO);
    ESP_LOGI(TAG, "ADC water level on GPIO%d ready", WATER_LEVEL_GPIO);
}

static int soil_read_raw(void)
{
    int raw = 0;
    ESP_ERROR_CHECK(adc_oneshot_read(adc_handle, soil_adc_channel, &raw));
    return raw;
}

static int soil_level_percent(int raw)
{
    const int dry = mqtt_get_soil_dry_raw();
    const int wet = mqtt_get_soil_wet_raw();

    if (raw >= dry) {
        return 0;
    }
    if (raw <= wet) {
        return 100;
    }
    return (dry - raw) * 100 / (dry - wet);
}

static int water_read_raw(void)
{
    int raw = 0;
    ESP_ERROR_CHECK(adc_oneshot_read(adc_handle_water, water_adc_channel, &raw));
    return raw;
}

static int water_level_percent(int raw)
{
    const int min = mqtt_get_water_min_raw();
    const int max = mqtt_get_water_max_raw();

    if (raw <= min) {
        return 0;
    }
    if (raw >= max) {
        return 100;
    }
    return (raw - min) * 100 / (max - min);
}

static void log_sensor_summary(int soil_level, int soil_raw,
                               int water_level, int water_raw,
                               bool temp_ok, float temperature_c,
                               bool hum_ok, float humidity,
                               bool light_ok, int light_lux,
                               bool pump_state)
{
    char temp_buf[16];
    char hum_buf[16];
    char light_buf[16];

    if (temp_ok) {
        snprintf(temp_buf, sizeof(temp_buf), "%.2f", temperature_c);
    } else {
        snprintf(temp_buf, sizeof(temp_buf), "n/a");
    }
    if (hum_ok) {
        snprintf(hum_buf, sizeof(hum_buf), "%.2f", humidity);
    } else {
        snprintf(hum_buf, sizeof(hum_buf), "n/a");
    }
    if (light_ok) {
        snprintf(light_buf, sizeof(light_buf), "%d", light_lux);
    } else {
        snprintf(light_buf, sizeof(light_buf), "n/a");
    }

    ESP_LOGI(SUMMARY_TAG,
             "soil=%d%% raw=%d water=%d%% raw=%d temp=%sC hum=%s%% light=%s lx pump=%s",
             soil_level, soil_raw, water_level, water_raw,
             temp_buf, hum_buf, light_buf, pump_state ? "on" : "off");
}

static esp_err_t bh1750_init_shared_bus(void)
{
    i2c_master_bus_handle_t bus = NULL;
    esp_err_t err = i2c_master_get_bus_handle(
        (i2c_port_t)app_sht3x_get_i2c_port(), &bus);
    if (err != ESP_OK || !bus) {
        ESP_LOGE(TAG, "BH1750 I2C bus unavailable: %s", esp_err_to_name(err));
        return err;
    }

    err = bh1750_init(&bh1750, bus, 0x23);
    if (err != ESP_OK) {
        bh1750_deinit(&bh1750);
        err = bh1750_init(&bh1750, bus, 0x5C);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "BH1750 init failed: %s", esp_err_to_name(err));
        return err;
    }

    bh1750_ready = true;
    ESP_LOGI(TAG, "BH1750 ready at 0x%02X", bh1750.addr);
    return ESP_OK;
}
#endif

// ====================== WIFI ======================

#if !APP_CAMERA_ONLY
static void led_task(void *arg)
{
    (void)arg;
    gpio_reset_pin(LED_GPIO);
    gpio_set_direction(LED_GPIO, GPIO_MODE_OUTPUT);

    while (1) {
        if (s_led_mode == LED_MODE_BLE_CONFIG) {
            // BLE config mode: LED on steady
            gpio_set_level(LED_GPIO, 1);
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }

        // Wi-Fi mode: blink until IP; off after connected
        if (!wifi_connected) {
            gpio_set_level(LED_GPIO, 1);
            vTaskDelay(pdMS_TO_TICKS(250));
            gpio_set_level(LED_GPIO, 0);
            vTaskDelay(pdMS_TO_TICKS(250));
        } else {
            gpio_set_level(LED_GPIO, 0);
            vTaskDelay(pdMS_TO_TICKS(500));
        }
    }
}
#endif

static void wifi_event_handler(void *arg, esp_event_base_t base,
                               int32_t id, void *data)
{
    (void)arg;
    (void)data;

    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        if (s_wifi_has_creds) {
            esp_wifi_connect();
        }
    }
    else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_connected = false;
        if (s_wifi_has_creds) {
            esp_wifi_connect();
        }
    }
    else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        wifi_connected = true;
        xEventGroupSetBits(s_wifi_event_group, WIFI_CONNECTED_BIT);

        // If BLE provisioning asked to stop after successful reconnect
        if (s_stop_ble_on_got_ip && ble_config_is_running()) {
            ble_config_stop();
            s_stop_ble_on_got_ip = false;
        }
        if (s_wifi_netif) {
            esp_netif_dns_info_t dns = {0};
            if (esp_netif_get_dns_info(s_wifi_netif, ESP_NETIF_DNS_MAIN, &dns) == ESP_OK) {
                ESP_LOGI(TAG, "DNS: %d.%d.%d.%d",
                         ip4_addr1_16(&dns.ip.u_addr.ip4),
                         ip4_addr2_16(&dns.ip.u_addr.ip4),
                         ip4_addr3_16(&dns.ip.u_addr.ip4),
                         ip4_addr4_16(&dns.ip.u_addr.ip4));
            } else {
                ESP_LOGW(TAG, "DNS: failed to read");
            }
        }
    }
}

static bool is_time_synced(void)
{
    time_t now = 0;
    struct tm timeinfo = {0};
    time(&now);
    localtime_r(&now, &timeinfo);
    return timeinfo.tm_year >= (2016 - 1900);
}

static void trim_whitespace(char *s)
{
    if (!s) {
        return;
    }

    char *start = s;
    while (*start && isspace((unsigned char)*start)) {
        start++;
    }
    if (start != s) {
        memmove(s, start, strlen(start) + 1);
    }

    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) {
        s[len - 1] = '\0';
        len--;
    }
}

static bool parse_timezone_json(const char *json, char *out, size_t out_len)
{
    if (!json || !out || out_len == 0) {
        return false;
    }

    cJSON *root = cJSON_Parse(json);
    if (!root) {
        return false;
    }

    const char *keys[] = {"tz", "timezone", "time_zone"};
    const char *value = NULL;
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        cJSON *item = cJSON_GetObjectItemCaseSensitive(root, keys[i]);
        if (cJSON_IsString(item) && item->valuestring) {
            value = item->valuestring;
            break;
        }
    }

    if (value) {
        snprintf(out, out_len, "%s", value);
    }

    cJSON_Delete(root);
    return value != NULL;
}

static bool fetch_timezone_from_server(char *out, size_t out_len)
{
    if (!out || out_len == 0) {
        return false;
    }
    out[0] = '\0';

    if (CONFIG_APP_TZ_SERVER_URL[0] == '\0') {
        ESP_LOGI(TAG, "Timezone server URL not set; skipping");
        return false;
    }

    esp_http_client_config_t config = {
        .url = CONFIG_APP_TZ_SERVER_URL,
        .timeout_ms = 5000,
    };

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) {
        ESP_LOGW(TAG, "Timezone HTTP client init failed");
        return false;
    }

    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Timezone HTTP open failed: %s", esp_err_to_name(err));
        esp_http_client_cleanup(client);
        return false;
    }

    int content_length = esp_http_client_fetch_headers(client);
    if (content_length < 0) {
        ESP_LOGW(TAG, "Timezone HTTP fetch headers failed");
    }

    int total = 0;
    while (total < (int)out_len - 1) {
        int read = esp_http_client_read(client, out + total, (int)out_len - 1 - total);
        if (read <= 0) {
            break;
        }
        total += read;
    }
    out[total] = '\0';

    int status = esp_http_client_get_status_code(client);
    esp_http_client_close(client);
    esp_http_client_cleanup(client);

    if (status < 200 || status >= 300) {
        ESP_LOGW(TAG, "Timezone HTTP status %d", status);
        return false;
    }

    trim_whitespace(out);
    if (out[0] == '\0') {
        ESP_LOGW(TAG, "Timezone HTTP response empty");
        return false;
    }

    if (out[0] == '{') {
        char tz_buf[96] = {0};
        if (!parse_timezone_json(out, tz_buf, sizeof(tz_buf))) {
            ESP_LOGW(TAG, "Timezone JSON missing tz field");
            return false;
        }
        snprintf(out, out_len, "%s", tz_buf);
        trim_whitespace(out);
    }

    return out[0] != '\0';
}

static void timezone_apply(const char *tz)
{
    if (!tz || tz[0] == '\0') {
        return;
    }

    setenv("TZ", tz, 1);
    tzset();
    ESP_LOGI(TAG, "Timezone set to: %s", tz);
    if (strchr(tz, '/')) {
        ESP_LOGW(TAG, "Timezone looks like IANA name; ensure POSIX TZ string if time is wrong");
    }
}

static void timezone_sync_from_server(void)
{
    char tz[128] = {0};
    if (fetch_timezone_from_server(tz, sizeof(tz))) {
        timezone_apply(tz);
    } else {
        ESP_LOGW(TAG, "Timezone fetch failed; using default TZ");
    }
}

static void time_sync_start(void)
{
    if (sntp_started) {
        return;
    }

    sntp_setoperatingmode(SNTP_OPMODE_POLL);
    sntp_setservername(0, "pool.ntp.org");
    sntp_init();
    sntp_started = true;
    ESP_LOGI(TAG, "SNTP initialized");
}

static void time_sync_wait(void)
{
    const int retry_count = 15;
    int retry = 0;

    while (!is_time_synced() && retry < retry_count) {
        ESP_LOGI(TAG, "Waiting for time sync (%d/%d) status=%d",
                 retry + 1, retry_count, sntp_get_sync_status());
        vTaskDelay(pdMS_TO_TICKS(2000));
        retry++;
    }

    if (is_time_synced()) {
        time_t now = 0;
        struct tm timeinfo = {0};
        time(&now);
        localtime_r(&now, &timeinfo);
        ESP_LOGI(TAG, "Time synchronized: %04d-%02d-%02d %02d:%02d:%02d",
                 timeinfo.tm_year + 1900, timeinfo.tm_mon + 1, timeinfo.tm_mday,
                 timeinfo.tm_hour, timeinfo.tm_min, timeinfo.tm_sec);
    } else {
        ESP_LOGW(TAG, "Time sync timeout; continuing without guaranteed time");
    }
}

static void wifi_apply_config_and_connect(const char *ssid, const char *pass)
{
    if (!ssid || ssid[0] == '\0') {
        ESP_LOGW(TAG, "WIFI: empty SSID, not connecting");
        s_wifi_has_creds = false;
        return;
    }

    wifi_config_t wifi_config = {0};
    strlcpy((char *)wifi_config.sta.ssid, ssid, sizeof(wifi_config.sta.ssid));
    if (pass) {
        strlcpy((char *)wifi_config.sta.password, pass, sizeof(wifi_config.sta.password));
    }

    ESP_LOGI(TAG, "WIFI: Applying SSID=%s", ssid);

    s_wifi_has_creds = true;
    wifi_connected = false;
    xEventGroupClearBits(s_wifi_event_group, WIFI_CONNECTED_BIT);

    esp_wifi_disconnect();
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));

    esp_err_t err = esp_wifi_connect();
    if (err == ESP_ERR_WIFI_CONN) {
        ESP_LOGW(TAG, "esp_wifi_connect: already connecting, ignore");
    } else {
        ESP_ERROR_CHECK(err);
    }
}

// Called from BLE module after APPLY
void app_on_new_wifi_credentials(const char *ssid, const char *pass)
{
    app_wifi_config_t cfg = {0};
    strlcpy(cfg.ssid, ssid ? ssid : "", sizeof(cfg.ssid));
    strlcpy(cfg.pass, pass ? pass : "", sizeof(cfg.pass));
    cfg.valid = (cfg.ssid[0] != '\0');

    if (!cfg.valid) {
        ESP_LOGW(TAG, "BLE APPLY ignored: empty SSID");
        return;
    }

    esp_err_t err = app_config_save_wifi(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Save WiFi from BLE failed: %s", esp_err_to_name(err));
        return;
    }

    // Stop BLE immediately after we successfully reconnect (GOT_IP)
    s_stop_ble_on_got_ip = true;

    wifi_apply_config_and_connect(cfg.ssid, cfg.pass);
}

// BLE starts only after holding BOOT for 2 seconds
static void button_monitor_task(void *arg)
{
    (void)arg;

    gpio_reset_pin(BOOT_BUTTON_GPIO);
    gpio_set_direction(BOOT_BUTTON_GPIO, GPIO_MODE_INPUT);
    gpio_pullup_en(BOOT_BUTTON_GPIO);

    const TickType_t check_delay = pdMS_TO_TICKS(50);
    const TickType_t hold_ticks  = pdMS_TO_TICKS(2000);

    bool was_pressed = false;
    TickType_t press_start = 0;

    while (1) {
        bool pressed = (gpio_get_level(BOOT_BUTTON_GPIO) == 0);

        if (pressed && !was_pressed) {
            was_pressed = true;
            press_start = xTaskGetTickCount();
        } else if (!pressed && was_pressed) {
            TickType_t dt = xTaskGetTickCount() - press_start;

            if (dt >= hold_ticks) {
                ESP_LOGI(TAG, "BOOT hold -> start BLE config");
                s_stop_ble_on_got_ip = false;
                ble_config_start();
            }

            was_pressed = false;
        }

        vTaskDelay(check_delay);
    }
}

static void wifi_init(void)
{
    s_wifi_event_group = xEventGroupCreate();

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    s_wifi_netif = esp_netif_create_default_wifi_sta();

    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event_handler, NULL));

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());

    // Prefer stored Wi-Fi creds (set via BLE). Fallback to menuconfig.
    app_wifi_config_t wifi_cfg;
    esp_err_t err = app_config_load_wifi(&wifi_cfg);
    bool creds_ok = (err == ESP_OK && wifi_cfg.valid);

    if (creds_ok) {
        ESP_LOGI(TAG, "Stored WiFi creds found -> connect");
        wifi_apply_config_and_connect(wifi_cfg.ssid, wifi_cfg.pass);
    } else {
        ESP_LOGW(TAG, "No WiFi creds in NVS -> waiting for BLE provisioning");
        s_stop_ble_on_got_ip = false;
        ble_config_start();
    }
}

// ====================== MAIN ======================

void app_main(void)
{
    ESP_ERROR_CHECK(app_config_init_nvs());
    ESP_ERROR_CHECK(offline_queue_init());

#if !APP_CAMERA_ONLY
    xTaskCreate(led_task, "led_task", 2048, NULL, 5, NULL);

    // BLE provisioning: long-hold BOOT button
    xTaskCreate(button_monitor_task, "button_monitor_task", 2048, NULL, 5, NULL);

    gpio_init_all();
    buzzer_init();
    adc_init_sensors();

    esp_err_t sht3x_err = app_sht3x_init();
    if (sht3x_err == ESP_OK) {
        sht3x_ready = true;
        app_camera_set_sccb_i2c_port(app_sht3x_get_i2c_port());
    } else {
        ESP_LOGW(TAG, "SHT3X init failed: %s", esp_err_to_name(sht3x_err));
    }

    esp_err_t bh1750_err = bh1750_init_shared_bus();
    if (bh1750_err != ESP_OK) {
        ESP_LOGW(TAG, "BH1750 init skipped: %s", esp_err_to_name(bh1750_err));
    }
#endif

#if APP_CAMERA_ONLY
    // Even in camera-only build, allow BLE provisioning
    xTaskCreate(button_monitor_task, "button_monitor_task", 2048, NULL, 5, NULL);
#endif
    esp_err_t cam_err = app_camera_init();
    if (cam_err != ESP_OK) {
        ESP_LOGE(TAG, "Camera init failed: %s", esp_err_to_name(cam_err));
    }
    mqtt_register_camera_cb(app_camera_snapshot);
#if !APP_CAMERA_ONLY
    mqtt_register_buzzer_cb(mqtt_buzzer_cb);
#endif
    wifi_init();

    EventBits_t bits = xEventGroupWaitBits(s_wifi_event_group, WIFI_CONNECTED_BIT,
                                          pdFALSE, pdFALSE, pdMS_TO_TICKS(10000));
    if ((bits & WIFI_CONNECTED_BIT) == 0) {
        ESP_LOGW(TAG, "WiFi not connected yet - running offline buffer mode");
    } else {
        timezone_sync_from_server();
        time_sync_start();
        time_sync_wait();
    }

    mqtt_app_start();

#if !APP_CAMERA_ONLY
    beep(2000, 100);
#endif

    while (1) {
#if !APP_CAMERA_ONLY
        int soil_raw = soil_read_raw();
        int soil_level = soil_level_percent(soil_raw);
        int water_raw = water_read_raw();
        int water_level = water_level_percent(water_raw);
        int soil_min = mqtt_get_soil_min_threshold();
        int soil_max = mqtt_get_soil_max_threshold();
        int water_min = mqtt_get_water_min_threshold();
        int water_max = mqtt_get_water_max_threshold();
        bool water_ok = water_level >= water_min;
        bool temp_ok = false;
        bool hum_ok = false;
        bool light_ok = false;
        float temperature_c = 0.0f;
        float humidity = 0.0f;
        int light_lux = 0;
        if (sht3x_ready) {
            if (app_sht3x_read(&temperature_c, &humidity) == ESP_OK) {
                temperature_c += (float)mqtt_get_temp_offset();
                humidity += (float)mqtt_get_humidity_offset();
                temp_ok = true;
                hum_ok = true;
                mqtt_publish_telemetry_temperature(temperature_c);
                mqtt_publish_telemetry_humidity_air(humidity);
                ESP_LOGD(TAG, "temp=%.2fC humidity=%.2f%%",
                         temperature_c, humidity);
            }
        }

        if (bh1750_ready) {
            float lux = 0.0f;
            if (bh1750_read_lux(&bh1750, &lux) == ESP_OK) {
                light_lux = (int)(lux + 0.5f);
                light_ok = true;
                mqtt_publish_telemetry_light(light_lux);
                ESP_LOGD(TAG, "light=%d lux", light_lux);
            } else {
                ESP_LOGW(TAG, "BH1750 read failed");
            }
        }

        if (!low_water_buzzer_active && water_level < water_min) {
            low_water_buzzer_active = true;
            ledc_set_freq(BUZZER_MODE, BUZZER_TIMER, 2000);
            ledc_set_duty(BUZZER_MODE, BUZZER_CH, BUZZER_DUTY);
            ledc_update_duty(BUZZER_MODE, BUZZER_CH);
        } else if (low_water_buzzer_active && water_level > water_max) {
            low_water_buzzer_active = false;
            ledc_set_duty(BUZZER_MODE, BUZZER_CH, 0);
            ledc_update_duty(BUZZER_MODE, BUZZER_CH);
        }

        if (auto_watering) {
            if (!water_ok || soil_level >= soil_max) {
                pump_set(false);
                auto_watering = false;
            }
        } else if (soil_level < soil_min && water_ok) {
            pump_set(true);
            auto_watering = true;
        }

        if (button_pressed) {
            button_pressed = false;
            uint32_t isr_count = s_button_isr_count;
            ESP_LOGI(SUMMARY_TAG, "BUTTON press detected: isr_cnt=%u level=%d",
                     (unsigned)isr_count, gpio_get_level(BUTTON_GPIO));
            start_button_ble_pairing();
            if (!auto_watering && water_ok) {
                pump_set(true);
                beep(2500, 80);
                vTaskDelay(pdMS_TO_TICKS(1500));
                pump_set(false);
            } else {
                beep(1200, 300);
            }
        }

        mqtt_publish_telemetry(soil_level, water_level,
                               pump_on ? "on" : "off");

        log_sensor_summary(soil_level, soil_raw,
                           water_level, water_raw,
                           temp_ok, temperature_c,
                           hum_ok, humidity,
                           light_ok, light_lux,
                           pump_on);

        vTaskDelay(pdMS_TO_TICKS(
            mqtt_get_telemetry_interval_s() * 1000));
#else
        vTaskDelay(pdMS_TO_TICKS(1000));
#endif
    }
}
