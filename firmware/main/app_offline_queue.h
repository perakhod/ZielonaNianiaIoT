#pragma once

#include "esp_err.h"
#include "mqtt_client.h"

esp_err_t offline_queue_init(void);
esp_err_t offline_queue_enqueue(const char *topic, const char *payload);
int offline_queue_flush(esp_mqtt_client_handle_t client);
