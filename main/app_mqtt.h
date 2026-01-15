#pragma once

#include "sdkconfig.h"
#include "mqtt_client.h"

#define USER_ID        CONFIG_APP_MQTT_USER_ID
#define DEVICE_ID      CONFIG_APP_MQTT_DEVICE_ID
#define MQTT_BROKER_URI CONFIG_APP_MQTT_BROKER_URI

#define MQTT_TOPIC_BASE "users/" USER_ID "/devices/" DEVICE_ID

#define MQTT_TOPIC_TELEMETRY_SOIL         MQTT_TOPIC_BASE "/telemetry/soil_moisture"
#define MQTT_TOPIC_TELEMETRY_WATER        MQTT_TOPIC_BASE "/telemetry/water_level"
#define MQTT_TOPIC_TELEMETRY_STATUS       MQTT_TOPIC_BASE "/telemetry/status"
#define MQTT_TOPIC_TELEMETRY_TEMPERATURE  MQTT_TOPIC_BASE "/telemetry/temperature"
#define MQTT_TOPIC_TELEMETRY_HUMIDITY_AIR MQTT_TOPIC_BASE "/telemetry/humidity_air"
#define MQTT_TOPIC_TELEMETRY_LIGHT        MQTT_TOPIC_BASE "/telemetry/light"
#define MQTT_TOPIC_TELEMETRY_BUZZER       MQTT_TOPIC_BASE "/telemetry/buzzer"
#define MQTT_TOPIC_TELEMETRY_BUTTON       MQTT_TOPIC_BASE "/telemetry/button"
#define MQTT_TOPIC_TELEMETRY_CAMERA       MQTT_TOPIC_BASE "/telemetry/camera"

#define MQTT_TOPIC_CONFIG_BASE   MQTT_TOPIC_BASE "/config"
#define MQTT_TOPIC_COMMAND_BASE  MQTT_TOPIC_BASE "/command"

#define MQTT_TOPIC_CONFIG_ALL    MQTT_TOPIC_CONFIG_BASE "/#"
#define MQTT_TOPIC_COMMAND_ALL   MQTT_TOPIC_COMMAND_BASE "/#"
#define MQTT_TOPIC_ACK           MQTT_TOPIC_BASE "/ack"

typedef void (*mqtt_buzzer_cb_t)(const char *mode, int duration_ms);
typedef void (*mqtt_camera_cb_t)(void);

void mqtt_register_buzzer_cb(mqtt_buzzer_cb_t cb);
void mqtt_register_camera_cb(mqtt_camera_cb_t cb);

void mqtt_app_start(void);

void mqtt_publish_telemetry(int soil_moisture, int water_level, const char *pump_state, float battery);
void mqtt_publish_telemetry_temperature(float temperature);
void mqtt_publish_telemetry_humidity_air(float humidity);
void mqtt_publish_telemetry_light(int light);
void mqtt_publish_telemetry_buzzer_state(const char *state);
void mqtt_publish_telemetry_button_event(const char *event);
void mqtt_publish_telemetry_camera_state(const char *state);

int mqtt_get_telemetry_interval_s(void);
int mqtt_get_soil_threshold(void);
int mqtt_get_water_min(void);
int mqtt_get_temp_offset(void);
int mqtt_get_humidity_offset(void);
int mqtt_get_light_threshold(void);
int mqtt_get_pump_max_seconds(void);
const char *mqtt_get_button_mode(void);

void mqtt_set_pump_state(const char *state);
const char *mqtt_get_pump_state(void);
