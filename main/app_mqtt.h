#pragma once

#include "sdkconfig.h"
#include "mqtt_client.h"

// Parametry konfigurowalne z Kconfig
#define USER_ID        CONFIG_APP_MQTT_USER_ID
#define DEVICE_ID      CONFIG_APP_MQTT_DEVICE_ID

#define MQTT_BROKER_URI CONFIG_APP_MQTT_BROKER_URI

#define MQTT_TOPIC_BASE "users/" USER_ID "/devices/" DEVICE_ID

#define MQTT_TOPIC_TELEMETRY_SOIL     MQTT_TOPIC_BASE "/telemetry/soil_moisture"
#define MQTT_TOPIC_TELEMETRY_WATER    MQTT_TOPIC_BASE "/telemetry/water_level"
#define MQTT_TOPIC_TELEMETRY_STATUS   MQTT_TOPIC_BASE "/telemetry/status"

#define MQTT_TOPIC_CONFIG_BASE       MQTT_TOPIC_BASE "/config"
#define MQTT_TOPIC_COMMAND_BASE      MQTT_TOPIC_BASE "/command"

#define MQTT_TOPIC_ALERTS_BASE       MQTT_TOPIC_BASE "/alerts"

#define MQTT_TOPIC_CONFIG_ALL        MQTT_TOPIC_CONFIG_BASE "/#"
#define MQTT_TOPIC_COMMAND_ALL       MQTT_TOPIC_COMMAND_BASE "/#"
#define MQTT_TOPIC_ALERTS_ALL        MQTT_TOPIC_ALERTS_BASE "/#"

void mqtt_app_start(void);

void mqtt_publish_telemetry(int soil_moisture, int water_level, const char *pump_state, float battery);
