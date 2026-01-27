#include <stdio.h>
#include <stdbool.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"

#include "esp_event.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_wifi.h"

#include "driver/gpio.h"

#include "app_config.h"
#include "app_ble_config.h"

static const char *TAG = "APP";

#ifndef LED_GPIO
#define LED_GPIO 2
#endif

#ifndef BOOT_BUTTON_GPIO
#define BOOT_BUTTON_GPIO 0
#endif

#define WIFI_CONNECTED_BIT BIT0

static EventGroupHandle_t s_wifi_event_group = NULL;

static volatile bool s_wifi_connected = false;        
static volatile bool s_wifi_has_creds = false;
static volatile bool s_stop_ble_on_got_ip = false;

typedef enum {
    LED_MODE_WIFI = 0,
    LED_MODE_BLE_CONFIG
} led_mode_t;

static volatile led_mode_t s_led_mode = LED_MODE_WIFI;

// wywoływane z BLE
void app_led_set_ble_mode(bool ble_on)
{
    s_led_mode = ble_on ? LED_MODE_BLE_CONFIG : LED_MODE_WIFI;
}

static void led_task(void *arg)
{
    (void)arg;
    gpio_reset_pin(LED_GPIO);
    gpio_set_direction(LED_GPIO, GPIO_MODE_OUTPUT);

    while (1) {
        if (s_led_mode == LED_MODE_BLE_CONFIG) {
            // Tryb BLE: dioda świeci stale
            gpio_set_level(LED_GPIO, 1);
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }

        // Tryb Wi-Fi: miga dopóki nie ma IP; gaśnie po uzyskaniu IP
        if (!s_wifi_connected) {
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

static void wifi_apply_config_and_connect(const char *ssid, const char *pass)
{
    wifi_config_t wifi_config = {0};

    strlcpy((char *)wifi_config.sta.ssid, ssid, sizeof(wifi_config.sta.ssid));
    strlcpy((char *)wifi_config.sta.password, pass, sizeof(wifi_config.sta.password));

    ESP_LOGI(TAG, "WIFI: Applying SSID=%s", ssid);

    s_wifi_has_creds = true;
    s_wifi_connected = false;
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

void app_on_new_wifi_credentials(const char *ssid, const char *pass)
{
    app_wifi_config_t cfg = {0};
    strlcpy(cfg.ssid, ssid, sizeof(cfg.ssid));
    strlcpy(cfg.pass, pass, sizeof(cfg.pass));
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

    s_stop_ble_on_got_ip = true;

    wifi_apply_config_and_connect(cfg.ssid, cfg.pass);
}

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;

    if (base == WIFI_EVENT) {
        if (id == WIFI_EVENT_STA_START) {
            printf("WIFI CONNECTING.\n");

            if (s_wifi_has_creds) {
                esp_wifi_connect();
            }
        } else if (id == WIFI_EVENT_STA_CONNECTED) {
            printf("WiFi CONNECTED\n");

        } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
            printf("WiFi NOT CONNECTED\n");
            s_wifi_connected = false;
            xEventGroupClearBits(s_wifi_event_group, WIFI_CONNECTED_BIT);

            if (s_wifi_has_creds) {
                esp_wifi_connect();
            }
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        printf("Wifi got IP.\n\n");
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)data;
        printf("My IP:" IPSTR "\n", IP2STR(&event->ip_info.ip));

        s_wifi_connected = true;
        xEventGroupSetBits(s_wifi_event_group, WIFI_CONNECTED_BIT);

        // Wyłącza BLE od razu po udanym połączeniu (po APPLY)
        if (s_stop_ble_on_got_ip && ble_config_is_running()) {
            ble_config_stop();
            s_stop_ble_on_got_ip = false;
        }
    }
}

static void wifi_stack_init(void)
{
    printf("WiFi stack init\n");
    s_wifi_event_group = xEventGroupCreate();

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL));

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
}

// BLE uruchamia się tylko po przytrzymaniu BOOT (2 s)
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

void app_main(void)
{
    ESP_ERROR_CHECK(app_config_init_nvs());

    xTaskCreate(led_task, "led_task", 2048, NULL, 5, NULL);
    xTaskCreate(button_monitor_task, "button_monitor_task", 2048, NULL, 5, NULL);

    wifi_stack_init();

    // Jeśli są dane - łączymy się, BLE wyłączone
    app_wifi_config_t wifi_cfg;
    esp_err_t err = app_config_load_wifi(&wifi_cfg);
    bool creds_ok = (err == ESP_OK && wifi_cfg.valid);

    if (creds_ok) {
        ESP_LOGI(TAG, "Stored WiFi creds found -> connect, BLE OFF");
        wifi_apply_config_and_connect(wifi_cfg.ssid, wifi_cfg.pass);
    } else {
        ESP_LOGW(TAG, "No WiFi creds in NVS -> BLE tylko po BOOT");
        s_wifi_has_creds = false;
        s_wifi_connected = false;
    }

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
