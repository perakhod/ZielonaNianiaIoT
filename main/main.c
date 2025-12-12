#include <stdio.h>
#include <stdbool.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>

#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "esp_event.h"

#include "esp_err.h"
#include "esp_wifi.h"
#include "nvs_flash.h"
#include "esp_netif.h"
#include "driver/gpio.h"

#include "esp_log.h"

#include <netdb.h>
#include <sys/time.h>
#include <errno.h>

#include "sdkconfig.h"
#include "app_mqtt.h"
#include "app_config.h"
#include "app_ble_config.h"

static const char *TAG = "APP";

#ifndef LED_GPIO
#define LED_GPIO 2
#endif

// На devkit обычно BOOT — GPIO0
#ifndef BOOT_BUTTON_GPIO
#define BOOT_BUTTON_GPIO 0
#endif

static volatile bool wifi_connected = false;
static EventGroupHandle_t s_wifi_event_group = NULL;

#define WIFI_CONNECTED_BIT BIT0

typedef enum {
    LED_MODE_WIFI = 0,      // обычный режим: мигает при поиске Wi-Fi, выключен при подключении
    LED_MODE_BLE_CONFIG     // режим BLE-конфигурации: диод просто горит
} led_mode_t;

static volatile led_mode_t s_led_mode = LED_MODE_WIFI;

// Эта функция вызывается из BLE-модуля для смены режима индикации
void app_led_set_ble_mode(bool ble_on)
{
    s_led_mode = ble_on ? LED_MODE_BLE_CONFIG : LED_MODE_WIFI;
}

static void led_blink_task(void *arg)
{
    gpio_reset_pin(LED_GPIO);
    gpio_set_direction(LED_GPIO, GPIO_MODE_OUTPUT);

    while (1) {
        if (s_led_mode == LED_MODE_BLE_CONFIG) {
            // В режиме BLE-конфигурации диод просто горит постоянно
            gpio_set_level(LED_GPIO, 1);
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }

        // Обычный режим: мигаем при отсутствии Wi-Fi, выключаем при подключении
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

// Длинное нажатие BOOT включает BLE-конфиг (NVS не трогаем)
static void button_monitor_task(void *arg)
{
    gpio_reset_pin(BOOT_BUTTON_GPIO);
    gpio_set_direction(BOOT_BUTTON_GPIO, GPIO_MODE_INPUT);
    gpio_pullup_en(BOOT_BUTTON_GPIO);

    const TickType_t check_delay = pdMS_TO_TICKS(50);
    const TickType_t long_press_ticks = pdMS_TO_TICKS(2000); // 2 секунды удержания

    while (1) {
        if (gpio_get_level(BOOT_BUTTON_GPIO) == 0) {
            TickType_t press_start = xTaskGetTickCount();

            while (gpio_get_level(BOOT_BUTTON_GPIO) == 0) {
                if (xTaskGetTickCount() - press_start >= long_press_ticks) {
                    ESP_LOGI(TAG, "BOOT long press -> start BLE config");
                    ble_config_start();   // включаем BLE по требованию
                    break;                // один запуск на одно удержание
                }
                vTaskDelay(check_delay);
            }
        }

        vTaskDelay(check_delay);
    }
}

static void wifi_event_handler(void *event_handler_arg,
                               esp_event_base_t event_base,
                               int32_t event_id,
                               void *event_data)
{
    if (event_base == WIFI_EVENT) {
        if (event_id == WIFI_EVENT_STA_START) {
            printf("WIFI CONNECTING.\n");
            esp_wifi_connect();
        } else if (event_id == WIFI_EVENT_STA_CONNECTED) {
            printf("WiFi CONNECTED\n");
            wifi_connected = true;
        } else if (event_id == WIFI_EVENT_STA_DISCONNECTED) {
            printf("WiFi NOT CONNECTED\n");
            wifi_connected = false;
            esp_wifi_connect();
        }
    } else if (event_base == IP_EVENT &&
               event_id == IP_EVENT_STA_GOT_IP) {
        printf("Wifi got IP.\n\n");
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        printf("My IP:" IPSTR "\n", IP2STR(&event->ip_info.ip));
        wifi_connected = true;
        xEventGroupSetBits(s_wifi_event_group, WIFI_CONNECTED_BIT);

        mqtt_app_start();
    }
}

static void wifi_stack_init(void)
{
    printf("WiFi stack init\n");
    s_wifi_event_group = xEventGroupCreate();

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                               &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                               &wifi_event_handler, NULL));

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
}

void wifi_apply_config_and_connect(const char *ssid, const char *pass)
{
    wifi_config_t wifi_config = { 0 };

    strlcpy((char *)wifi_config.sta.ssid, ssid, sizeof(wifi_config.sta.ssid));
    strlcpy((char *)wifi_config.sta.password, pass, sizeof(wifi_config.sta.password));

    ESP_LOGI(TAG, "WIFI: Applying SSID=%s", ssid);

    // сначала отцепляемся от возможного старого подключения
    esp_wifi_disconnect();
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));

    esp_err_t err = esp_wifi_connect();
    if (err == ESP_ERR_WIFI_CONN) {
        ESP_LOGW(TAG, "esp_wifi_connect: already connecting, ignore");
    } else {
        ESP_ERROR_CHECK(err);
    }
}

void app_main(void)
{
    // Инициализация NVS через app_config
    ESP_ERROR_CHECK(app_config_init_nvs());

    // Индикация и мониторинг кнопки
    xTaskCreate(led_blink_task, "led_blink_task", 2048, NULL, 5, NULL);
    xTaskCreate(button_monitor_task, "button_monitor_task", 2048, NULL, 5, NULL);

    // Инициализация стека Wi-Fi (без SSID/пароля)
    wifi_stack_init();

    // Пытаемся загрузить SSID/пароль из NVS
    app_wifi_config_t wifi_cfg;
    esp_err_t cfg_err = app_config_load_wifi(&wifi_cfg);
    bool creds_ok = (cfg_err == ESP_OK && wifi_cfg.valid);

    if (creds_ok) {
        ESP_LOGI(TAG, "Using stored WiFi credentials, BLE will NOT autostart");
        wifi_apply_config_and_connect(wifi_cfg.ssid, wifi_cfg.pass);
    } else {
        ESP_LOGI(TAG, "No WiFi config in NVS, starting BLE config mode");
        ble_config_start();
    }

    EventBits_t bits = xEventGroupWaitBits(s_wifi_event_group,
                                           WIFI_CONNECTED_BIT,
                                           pdFALSE,
                                           pdFALSE,
                                           portMAX_DELAY);

    if (bits & WIFI_CONNECTED_BIT) {
        ESP_LOGI(TAG, "WiFi connection ready to use");
    } else {
        ESP_LOGE(TAG, "UNEXPECTED EVENT");
        return;
    }

    ESP_LOGI(TAG, "Try to connect server\n");

    while (true) {
        if (wifi_connected) {
            int soil_moisture = 42;
            int water_level = 80;
            const char *pump_state = "off";
            float battery = 3.95f;

            mqtt_publish_telemetry(soil_moisture, water_level,
                                   pump_state, battery);
        }
        vTaskDelay(pdMS_TO_TICKS(10000));
    }
}
