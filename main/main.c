#include <stdio.h>
#include <stdbool.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>

//#include "freertos/FreeRTOS.h"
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

static const char *TAG = "APP";

#ifndef LED_GPIO
#define LED_GPIO 2
#endif

static volatile bool wifi_connected = false;

static EventGroupHandle_t s_wifi_event_group;

#define WIFI_CONNECTED_BIT BIT0

static void led_blink_task(void *arg)
{
    gpio_reset_pin(LED_GPIO);
    gpio_set_direction(LED_GPIO, GPIO_MODE_OUTPUT);

    while (1) {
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

static void wifi_event_handler(void *event_handler_arg, esp_event_base_t event_base, int32_t event_id,void *event_data) {
	
	if(event_id == WIFI_EVENT_STA_START) {
  		printf("WIFI CONNECTING....\n");
  		esp_wifi_connect();
	} 
	else if (event_id == WIFI_EVENT_STA_CONNECTED) {
  		printf("WiFi CONNECTED\n");
        wifi_connected = true;
	} 
	else if (event_id == WIFI_EVENT_STA_DISCONNECTED) {
  		printf("WiFi NOT CONNECTED\n");
  		wifi_connected = false; 
		esp_wifi_connect();
		
	} else if (event_id == IP_EVENT_STA_GOT_IP) {
  		printf("Wifi got IP...\n\n");
 		ip_event_got_ip_t* event = (ip_event_got_ip_t*) event_data;
        printf("My IP:" IPSTR "\n", IP2STR(&event->ip_info.ip));
		wifi_connected = true;
		xEventGroupSetBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
		
        mqtt_app_start();
    }
}

void setup(void) {
	printf("WiFi setup start\n");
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
    ESP_LOGI("WIFI", "SSID=%s", (char *)wifi_config.sta.ssid);
	
	ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());
}

void app_main(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
      nvs_flash_erase();
      nvs_flash_init();
    }
	ESP_ERROR_CHECK(ret);
	
	xTaskCreate(led_blink_task, "led_blink_task", 2048, NULL, 5, NULL);

	setup();
	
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
            int water_level   = 80;
            const char *pump_state = "off";
            float battery     = 3.95f;

            mqtt_publish_telemetry(soil_moisture, water_level, pump_state, battery);
        }
        int interval_s = mqtt_get_telemetry_interval_s();
		vTaskDelay(pdMS_TO_TICKS(interval_s * 1000));
    }
}
