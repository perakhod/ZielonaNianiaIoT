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

static const char *TAG = "http_request";

#ifndef LED_GPIO
#define LED_GPIO 2
#endif

#define HTTP_HOST "example.com"
#define HTTP_PORT "80"
#define HTTP_PATH "/"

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

static void http_get_request(void)
{
	printf("\nHTTP GET start\n");
    // Request HTTP
    char request[256];
    snprintf(request, sizeof(request),
             "GET %s HTTP/1.1\r\n"
             "Host: %s\r\n"
             "User-Agent: esp32-sockets/1.0\r\n"
             "Connection: close\r\n"
             "\r\n",
             HTTP_PATH, HTTP_HOST);
            
    // DNS
    struct addrinfo hints = {0}, *res = NULL, *addr = NULL;
    hints.ai_family = AF_UNSPEC;    // IPv4 lub IPv6
    hints.ai_socktype = SOCK_STREAM;  // TCP

    int err = getaddrinfo(HTTP_HOST, HTTP_PORT, &hints, &res);
    if (err != 0 || !res) {
        ESP_LOGE(TAG, "DNS failed for %s:%s (err=%d)", HTTP_HOST, HTTP_PORT, err);
        return;
    }

    // Tworzenie socketa 
    int sock = -1;
    for (addr = res; addr != NULL; addr = addr->ai_next) {
        sock = socket(addr->ai_family, addr->ai_socktype, addr->ai_protocol);
        if (sock < 0) {
			continue;
			}
        if (connect(sock, addr->ai_addr, addr->ai_addrlen) == 0) {
			break;
			}
        close(sock);
        sock = -1;
    }
    freeaddrinfo(res);

    if (sock < 0) {
        printf("Failed to connect to server.\n");
        return;
    }

    // Timeouty
    struct timeval tv = {.tv_sec = 5, .tv_usec = 0};
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    // Wysyłanie żądania
    ssize_t sent = send(sock, request, strlen(request), 0);
    if (sent < 0) {
        ESP_LOGE(TAG, "send failed: errno=%d", errno);
        close(sock);
        return;
    }
    // Wypisywanie htmla
    char buf[1024];
    for (;;) {
        ssize_t r = recv(sock, buf, sizeof(buf)-1, 0);
        if (r == 0) {
			ESP_LOGI(TAG, "Server closed connection");
			break;
			}
        if (r < 0) {
            ESP_LOGE(TAG, "recv error: errno=%d", errno);
            break;
        }
        buf[r] = '\0';
        printf("%s", buf);
    }
    printf("\n");

    // Zamykanie socketa
    close(sock);
    printf("Connection closed\n\n");
}

static void http_get_task(void *arg)
{
    http_get_request();
    vTaskDelete(NULL);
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
		
		xTaskCreate(http_get_task, "http_get_task", 4096, NULL, 5, NULL);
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
            .ssid = "Koootspot",
            .password = "Kooot35!",
        },
    };
	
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
		vTaskDelay(pdMS_TO_TICKS(10000));
    }
}