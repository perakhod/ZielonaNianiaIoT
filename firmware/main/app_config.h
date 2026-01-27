#pragma once

#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define APP_CONFIG_MAX_SSID_LEN 32
#define APP_CONFIG_MAX_PASS_LEN 64

typedef struct {
    char ssid[APP_CONFIG_MAX_SSID_LEN + 1];
    char pass[APP_CONFIG_MAX_PASS_LEN + 1];
    bool valid;
} app_wifi_config_t;

esp_err_t app_config_init_nvs(void);
esp_err_t app_config_load_wifi(app_wifi_config_t *out_cfg);
esp_err_t app_config_save_wifi(const app_wifi_config_t *cfg);
esp_err_t app_config_clear_wifi(void);

#ifdef __cplusplus
}
#endif
