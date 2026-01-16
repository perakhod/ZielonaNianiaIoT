#pragma once

#include "esp_err.h"

esp_err_t app_camera_init(void);
void app_camera_snapshot(const char *request_id);
void app_camera_set_sccb_i2c_port(int port);
