#include "app_config.h"

#include <string.h>

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "APP_CONFIG";
static const char *NAMESPACE = "app_cfg";

esp_err_t app_config_init_nvs(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "nvs_flash_init=%s -> erase", esp_err_to_name(ret));
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    return ret;
}

esp_err_t app_config_load_wifi(app_wifi_config_t *out_cfg)
{
    if (!out_cfg) return ESP_ERR_INVALID_ARG;

    memset(out_cfg, 0, sizeof(*out_cfg));
    out_cfg->valid = false;

    nvs_handle_t h;
    esp_err_t err = nvs_open(NAMESPACE, NVS_READONLY, &h);
    if (err != ESP_OK) return err;

    size_t len = sizeof(out_cfg->ssid);
    err = nvs_get_str(h, "wifi_ssid", out_cfg->ssid, &len);
    if (err != ESP_OK) { nvs_close(h); return err; }

    len = sizeof(out_cfg->pass);
    err = nvs_get_str(h, "wifi_pass", out_cfg->pass, &len);
    nvs_close(h);
    if (err != ESP_OK) return err;

    out_cfg->valid = (out_cfg->ssid[0] != '\0');
    return ESP_OK;
}

esp_err_t app_config_save_wifi(const app_wifi_config_t *cfg)
{
    if (!cfg || cfg->ssid[0] == '\0') return ESP_ERR_INVALID_ARG;

    nvs_handle_t h;
    esp_err_t err = nvs_open(NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;

    err = nvs_set_str(h, "wifi_ssid", cfg->ssid);
    if (err == ESP_OK) err = nvs_set_str(h, "wifi_pass", cfg->pass);
    if (err == ESP_OK) err = nvs_commit(h);

    nvs_close(h);
    return err;
}

esp_err_t app_config_clear_wifi(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;

    nvs_erase_key(h, "wifi_ssid");
    nvs_erase_key(h, "wifi_pass");
    err = nvs_commit(h);

    nvs_close(h);
    return err;
}
