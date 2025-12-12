#include <string.h>
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_log.h"
#include "app_config.h"

static const char *TAG = "APP_CONFIG";
static const char *NAMESPACE = "app_cfg";

esp_err_t app_config_init_nvs(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES ||
        err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS init error %s, erasing...", esp_err_to_name(err));
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NVS init failed: %s", esp_err_to_name(err));
    }
    return err;
}

esp_err_t app_config_load_wifi(app_wifi_config_t *out_cfg)
{
    if (!out_cfg) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(out_cfg, 0, sizeof(*out_cfg));
    out_cfg->valid = false;

    nvs_handle_t h;
    esp_err_t err = nvs_open(NAMESPACE, NVS_READONLY, &h);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "nvs_open READONLY failed: %s", esp_err_to_name(err));
        return err;
    }

    size_t len;

    len = sizeof(out_cfg->ssid);
    err = nvs_get_str(h, "wifi_ssid", out_cfg->ssid, &len);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "wifi_ssid not found (%s)", esp_err_to_name(err));
        nvs_close(h);
        return err;
    }

    len = sizeof(out_cfg->pass);
    err = nvs_get_str(h, "wifi_pass", out_cfg->pass, &len);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "wifi_pass not found (%s)", esp_err_to_name(err));
        nvs_close(h);
        return err;
    }

    nvs_close(h);

    if (out_cfg->ssid[0] != '\0') {
        out_cfg->valid = true;
    }

    ESP_LOGI(TAG, "Loaded WiFi config: ssid=\"%s\" (pass len=%d)",
             out_cfg->ssid, (int)strlen(out_cfg->pass));
    return ESP_OK;
}

esp_err_t app_config_save_wifi(const app_wifi_config_t *cfg)
{
    if (!cfg || cfg->ssid[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }

    nvs_handle_t h;
    esp_err_t err = nvs_open(NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open READWRITE failed: %s", esp_err_to_name(err));
        return err;
    }

    err = nvs_set_str(h, "wifi_ssid", cfg->ssid);
    if (err == ESP_OK) {
        err = nvs_set_str(h, "wifi_pass", cfg->pass);
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }

    nvs_close(h);

    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Saved WiFi config: ssid=\"%s\"", cfg->ssid);
    } else {
        ESP_LOGE(TAG, "Saving WiFi config failed: %s", esp_err_to_name(err));
    }

    return err;
}

esp_err_t app_config_clear_wifi(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open READWRITE failed: %s", esp_err_to_name(err));
        return err;
    }

    esp_err_t err_ssid = nvs_erase_key(h, "wifi_ssid");
    if (err_ssid != ESP_OK && err_ssid != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW(TAG, "nvs_erase_key(wifi_ssid) failed: %s", esp_err_to_name(err_ssid));
    }
    esp_err_t err_pass = nvs_erase_key(h, "wifi_pass");
    if (err_pass != ESP_OK && err_pass != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW(TAG, "nvs_erase_key(wifi_pass) failed: %s", esp_err_to_name(err_pass));
    }

    err = nvs_commit(h);
    nvs_close(h);

    ESP_LOGI(TAG, "WiFi config cleared (err=%s)", esp_err_to_name(err));
    return err;
}
