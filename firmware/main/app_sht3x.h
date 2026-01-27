#pragma once

#include "esp_err.h"

esp_err_t app_sht3x_init(void);
esp_err_t app_sht3x_read(float *temperature_c, float *humidity_rh);
int app_sht3x_get_i2c_port(void);
