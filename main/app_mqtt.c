#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <inttypes.h>
#include "esp_log.h"
#include "mqtt_client.h"
#include "app_mqtt.h"

static const char *TAG = "MQTT";
static esp_mqtt_client_handle_t client = NULL;

static void handle_config_message(const char *data, int len) {
    ESP_LOGI(TAG, "CONFIG received: %.*s", len, data);
}

static void handle_command_message(const char *data, int len) {
    ESP_LOGI(TAG, "COMMAND received: %.*s", len, data);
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
    esp_mqtt_client_config_t mqtt_cfg = {
        .broker = {
            .address.uri = MQTT_BROKER_URI,
        },
    };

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

    ts_s = get_timestamp_s();
    len = snprintf(payload, sizeof(payload),
                   "{ \"pump_state\": \"%s\", \"battery\": %.2f, \"ts\": %" PRId64 " }",
                   pump_state, battery, ts_s);

    if (len <= 0 || len >= (int)sizeof(payload)) {
        ESP_LOGE(TAG, "Failed to build status JSON");
    } else {
        msg_id = esp_mqtt_client_publish(client,
                                         MQTT_TOPIC_TELEMETRY_STATUS,
                                         payload,
                                         len,
                                         1,
                                         0);
        ESP_LOGI(TAG, "Status published, msg_id=%d, payload=%s",
                 msg_id, payload);
    }
}
