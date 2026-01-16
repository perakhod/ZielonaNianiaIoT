#include <stdio.h>
#include <stdbool.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"

#include "esp_log.h"
#include "esp_err.h"
#include "esp_event.h"

#include "nvs_flash.h"
#include "esp_wifi.h"
#include "esp_netif.h"

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_adc/adc_oneshot.h"

#include "app_mqtt.h"
#include "app_camera.h"
#include "app_sht3x.h"

// ====================== KONFIG ======================

static const char *TAG = "APP";

#if !APP_CAMERA_ONLY
// LED status WiFi
#define LED_GPIO           2

// Urządzenie
#define PUMP_LED_GPIO       19
#define BUTTON_GPIO          20
#define WATER_LEVEL_GPIO     3
#define SOIL_ADC_GPIO       14
#define BUZZER_GPIO         21
#endif

// ====================== WIFI ======================

static EventGroupHandle_t s_wifi_event_group;
#define WIFI_CONNECTED_BIT BIT0
static volatile bool wifi_connected = false;

// ====================== STANY ======================

#if !APP_CAMERA_ONLY
static volatile bool button_pressed = false;
static bool pump_on = false;
static bool sht3x_ready = false;
#endif

// ====================== ADC ======================

#if !APP_CAMERA_ONLY
static adc_oneshot_unit_handle_t adc_handle;
static adc_channel_t soil_adc_channel;
static adc_unit_t soil_adc_unit;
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

    ledc_set_duty(BUZZER_MODE, BUZZER_CH, 0);
    ledc_update_duty(BUZZER_MODE, BUZZER_CH);
}
#endif

// ====================== GPIO ======================

#if !APP_CAMERA_ONLY
static void IRAM_ATTR button_isr(void *arg)
{
    (void)arg;
    button_pressed = true;
}

static void gpio_init_all(void)
{
    gpio_reset_pin(PUMP_LED_GPIO);
    gpio_set_direction(PUMP_LED_GPIO, GPIO_MODE_OUTPUT);

    gpio_reset_pin(WATER_LEVEL_GPIO);
    gpio_set_direction(WATER_LEVEL_GPIO, GPIO_MODE_INPUT);

    gpio_config_t btn = {
        .pin_bit_mask = 1ULL << BUTTON_GPIO,
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_ENABLE,
        .intr_type    = GPIO_INTR_NEGEDGE,
    };
    ESP_ERROR_CHECK(gpio_config(&btn));
    ESP_ERROR_CHECK(gpio_install_isr_service(0));
    ESP_ERROR_CHECK(gpio_isr_handler_add(BUTTON_GPIO, button_isr, NULL));
}

static bool water_level_ok(void)
{
    return gpio_get_level(WATER_LEVEL_GPIO) == 1;
}
#endif

// ====================== ADC ======================

#if !APP_CAMERA_ONLY
static void adc_init_soil(void)
{
    ESP_ERROR_CHECK(adc_oneshot_io_to_channel(
        SOIL_ADC_GPIO, &soil_adc_unit, &soil_adc_channel));

    adc_oneshot_unit_init_cfg_t unit_cfg = {
        .unit_id = soil_adc_unit,
    };
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&unit_cfg, &adc_handle));

    adc_oneshot_chan_cfg_t chan_cfg = {
        .bitwidth = ADC_BITWIDTH_12,
        .atten    = ADC_ATTEN_DB_11,
    };
    ESP_ERROR_CHECK(adc_oneshot_config_channel(adc_handle, soil_adc_channel, &chan_cfg));

    ESP_LOGI(TAG, "ADC soil on GPIO%d ready", SOIL_ADC_GPIO);
}

static int soil_read_raw(void)
{
    int raw = 0;
    ESP_ERROR_CHECK(adc_oneshot_read(adc_handle, soil_adc_channel, &raw));
    return raw;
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
        gpio_set_level(LED_GPIO, !wifi_connected);
        vTaskDelay(pdMS_TO_TICKS(300));
    }
}
#endif

static void wifi_event_handler(void *arg, esp_event_base_t base,
                               int32_t id, void *data)
{
    (void)arg;
    (void)data;

    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    }
    else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_connected = false;
        esp_wifi_connect();
    }
    else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        wifi_connected = true;
        xEventGroupSetBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
        mqtt_app_start();
    }
}

static void wifi_init(void)
{
    s_wifi_event_group = xEventGroupCreate();

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event_handler, NULL));

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    wifi_config_t wifi_config = {
        .sta = {
            .ssid = CONFIG_APP_WIFI_SSID,
            .password = CONFIG_APP_WIFI_PASSWORD,
        },
    };

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());
}

// ====================== MAIN ======================

void app_main(void)
{
    ESP_ERROR_CHECK(nvs_flash_init());

#if !APP_CAMERA_ONLY
    xTaskCreate(led_task, "led_task", 2048, NULL, 5, NULL);

    gpio_init_all();
    buzzer_init();
    adc_init_soil();

    esp_err_t sht3x_err = app_sht3x_init();
    if (sht3x_err == ESP_OK) {
        sht3x_ready = true;
        app_camera_set_sccb_i2c_port(app_sht3x_get_i2c_port());
    } else {
        ESP_LOGW(TAG, "SHT3X init failed: %s", esp_err_to_name(sht3x_err));
    }
#endif
    esp_err_t cam_err = app_camera_init();
    if (cam_err != ESP_OK) {
        ESP_LOGE(TAG, "Camera init failed: %s", esp_err_to_name(cam_err));
    }
    mqtt_register_camera_cb(app_camera_snapshot);
    wifi_init();

    xEventGroupWaitBits(s_wifi_event_group, WIFI_CONNECTED_BIT,
                        pdFALSE, pdFALSE, portMAX_DELAY);

#if !APP_CAMERA_ONLY
    beep(2000, 100);
#endif

    while (1) {
#if !APP_CAMERA_ONLY
        int soil = soil_read_raw();
        bool water_ok = water_level_ok();
        if (sht3x_ready) {
            float temperature_c = 0.0f;
            float humidity = 0.0f;

            if (app_sht3x_read(&temperature_c, &humidity) == ESP_OK) {
                temperature_c += (float)mqtt_get_temp_offset();
                humidity += (float)mqtt_get_humidity_offset();
                mqtt_publish_telemetry_temperature(temperature_c);
                mqtt_publish_telemetry_humidity_air(humidity);
                ESP_LOGI(TAG, "temp=%.2fC humidity=%.2f%%",
                         temperature_c, humidity);
            }
        }

        if (button_pressed) {
            button_pressed = false;
            if (water_ok) {
                pump_set(true);
                beep(2500, 80);
                vTaskDelay(pdMS_TO_TICKS(1500));
                pump_set(false);
            } else {
                beep(1200, 300);
            }
        }

        mqtt_publish_telemetry(soil, water_ok ? 100 : 0,
                               pump_on ? "on" : "off", 3.9f);

        ESP_LOGI(TAG, "soil=%d water=%d pump=%d",
                 soil, water_ok, pump_on);

        vTaskDelay(pdMS_TO_TICKS(
            mqtt_get_telemetry_interval_s() * 1000));
#else
        vTaskDelay(pdMS_TO_TICKS(1000));
#endif
    }
}
