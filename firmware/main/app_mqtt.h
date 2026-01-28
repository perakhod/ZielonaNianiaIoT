#pragma once

#include <stddef.h>

#include "sdkconfig.h"
#include "mqtt_client.h"

#define APP_CAMERA_ONLY 0

#define MQTT_BROKER_URI CONFIG_APP_MQTT_BROKER_URI
#ifdef CONFIG_APP_DEVICE_TOKEN
#define MQTT_DEVICE_TOKEN CONFIG_APP_DEVICE_TOKEN
#else
#define MQTT_DEVICE_TOKEN "80B54EC6A5FC"
#endif

#define MQTT_TOPIC_BASE "devices/" MQTT_DEVICE_TOKEN

#define MQTT_TOPIC_TELEMETRY_SOIL         MQTT_TOPIC_BASE "/telemetry/soil_moisture"
#define MQTT_TOPIC_TELEMETRY_WATER        MQTT_TOPIC_BASE "/telemetry/water_level"
#define MQTT_TOPIC_TELEMETRY_STATUS       MQTT_TOPIC_BASE "/telemetry/status"
#define MQTT_TOPIC_TELEMETRY_TEMPERATURE  MQTT_TOPIC_BASE "/telemetry/temperature"
#define MQTT_TOPIC_TELEMETRY_HUMIDITY_AIR MQTT_TOPIC_BASE "/telemetry/humidity_air"
#define MQTT_TOPIC_TELEMETRY_LIGHT        MQTT_TOPIC_BASE "/telemetry/light"
#define MQTT_TOPIC_TELEMETRY_BUZZER       MQTT_TOPIC_BASE "/telemetry/buzzer"
#define MQTT_TOPIC_TELEMETRY_BUTTON       MQTT_TOPIC_BASE "/telemetry/button"
#define MQTT_TOPIC_TELEMETRY_CAMERA       MQTT_TOPIC_BASE "/telemetry/camera"
#define MQTT_TOPIC_TELEMETRY_CAMERA_CHUNK MQTT_TOPIC_BASE "/telemetry/camera/chunk"

#define MQTT_TOPIC_CONFIG_BASE   MQTT_TOPIC_BASE "/config"
#define MQTT_TOPIC_COMMAND_BASE  MQTT_TOPIC_BASE "/command"

#define MQTT_TOPIC_CONFIG_ALL    MQTT_TOPIC_CONFIG_BASE "/#"
#define MQTT_TOPIC_COMMAND_ALL   MQTT_TOPIC_COMMAND_BASE "/#"
#define MQTT_TOPIC_ACK           MQTT_TOPIC_BASE "/ack"

typedef void (*mqtt_buzzer_cb_t)(const char *mode, int duration_ms);
typedef void (*mqtt_camera_cb_t)(const char *request_id);

void mqtt_register_buzzer_cb(mqtt_buzzer_cb_t cb);
void mqtt_register_camera_cb(mqtt_camera_cb_t cb);

void mqtt_app_start(void);

void mqtt_publish_telemetry(int soil_moisture, int water_level, const char *pump_state);
void mqtt_publish_telemetry_temperature(float temperature);
void mqtt_publish_telemetry_humidity_air(float humidity);
void mqtt_publish_telemetry_light(int light);
void mqtt_publish_telemetry_buzzer_state(const char *state);
void mqtt_publish_telemetry_button_event(const char *event);
void mqtt_publish_telemetry_camera_state(const char *state, const char *request_id,
                                         size_t size, int chunks, const char *format,
                                         int width, int height);
void mqtt_publish_camera_chunk(const char *request_id, int index, const char *data_base64);

int mqtt_get_telemetry_interval_s(void);
int mqtt_get_soil_threshold(void);
int mqtt_get_water_min(void);
int mqtt_get_temp_offset(void);
int mqtt_get_humidity_offset(void);
int mqtt_get_light_threshold(void);
int mqtt_get_pump_max_seconds(void);
int mqtt_get_photo_hour(void);
const char *mqtt_get_button_mode(void);
int mqtt_get_soil_min_threshold(void);
int mqtt_get_soil_max_threshold(void);
int mqtt_get_water_min_threshold(void);
int mqtt_get_water_max_threshold(void);
int mqtt_get_soil_dry_raw(void);
int mqtt_get_soil_wet_raw(void);
int mqtt_get_water_min_raw(void);
int mqtt_get_water_max_raw(void);
const char *mqtt_get_device_id(void);
const char *mqtt_get_user_hash(void);
int mqtt_get_last_photo_ymd(void);
void mqtt_set_last_photo_ymd(int ymd);

void mqtt_set_pump_state(const char *state);
const char *mqtt_get_pump_state(void);
