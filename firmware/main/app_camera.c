#include "app_camera.h"
#include "app_mqtt.h"

#include <stdlib.h>
#include <string.h>

#include "esp_camera.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#if CONFIG_SPIRAM
#include "esp_psram.h"
#endif
#include "mbedtls/base64.h"
#include "sdkconfig.h"

static const char *TAG = "APP_CAMERA";
static const char *CAMERA_FORMAT = "rgb565";

static bool s_camera_ready = false;
static bool s_camera_busy = false;
static int s_sccb_i2c_port = -1;

void app_camera_set_sccb_i2c_port(int port) {
    s_sccb_i2c_port = port;
}

static camera_fb_t *camera_capture_frame(void)
{
#if CONFIG_APP_CAM_FB_COUNT <= 1
    camera_fb_t *warm = esp_camera_fb_get();
    if (warm) {
        esp_camera_fb_return(warm);
        vTaskDelay(pdMS_TO_TICKS(10));
    }
#endif
    return esp_camera_fb_get();
}

static framesize_t camera_parse_frame_size(const char *name) {
    if (!name || name[0] == '\0') {
        return FRAMESIZE_VGA;
    }
    if (strcmp(name, "QQVGA") == 0) return FRAMESIZE_QQVGA;
    if (strcmp(name, "QCIF") == 0) return FRAMESIZE_QCIF;
    if (strcmp(name, "HQVGA") == 0) return FRAMESIZE_HQVGA;
    if (strcmp(name, "QVGA") == 0) return FRAMESIZE_QVGA;
    if (strcmp(name, "CIF") == 0) return FRAMESIZE_CIF;
    if (strcmp(name, "HVGA") == 0) return FRAMESIZE_HVGA;
    if (strcmp(name, "VGA") == 0) return FRAMESIZE_VGA;
    if (strcmp(name, "SVGA") == 0) return FRAMESIZE_SVGA;
    if (strcmp(name, "XGA") == 0) return FRAMESIZE_XGA;
    if (strcmp(name, "SXGA") == 0) return FRAMESIZE_SXGA;
    if (strcmp(name, "UXGA") == 0) return FRAMESIZE_UXGA;

    ESP_LOGW(TAG, "Unknown frame size '%s', using VGA", name);
    return FRAMESIZE_VGA;
}

static bool camera_pins_valid(void) {
    struct {
        const char *name;
        int pin;
    } required[] = {
        {"XCLK", CONFIG_APP_CAM_XCLK_GPIO},
        {"SIOD", CONFIG_APP_CAM_SIOD_GPIO},
        {"SIOC", CONFIG_APP_CAM_SIOC_GPIO},
        {"D0", CONFIG_APP_CAM_D0_GPIO},
        {"D1", CONFIG_APP_CAM_D1_GPIO},
        {"D2", CONFIG_APP_CAM_D2_GPIO},
        {"D3", CONFIG_APP_CAM_D3_GPIO},
        {"D4", CONFIG_APP_CAM_D4_GPIO},
        {"D5", CONFIG_APP_CAM_D5_GPIO},
        {"D6", CONFIG_APP_CAM_D6_GPIO},
        {"D7", CONFIG_APP_CAM_D7_GPIO},
        {"VSYNC", CONFIG_APP_CAM_VSYNC_GPIO},
        {"HREF", CONFIG_APP_CAM_HREF_GPIO},
        {"PCLK", CONFIG_APP_CAM_PCLK_GPIO},
    };

    for (size_t i = 0; i < sizeof(required) / sizeof(required[0]); ++i) {
        if (required[i].pin < 0) {
            ESP_LOGE(TAG, "Camera pin %s not configured (set in menuconfig)",
                     required[i].name);
            return false;
        }
    }
    return true;
}

esp_err_t app_camera_init(void) {
    if (!camera_pins_valid()) {
        ESP_LOGE(TAG, "Camera pinout incomplete");
        s_camera_ready = false;
        return ESP_ERR_INVALID_ARG;
    }

    camera_config_t config = {
        .ledc_channel = LEDC_CHANNEL_1,
        .ledc_timer = LEDC_TIMER_1,
        .pin_d0 = CONFIG_APP_CAM_D0_GPIO,
        .pin_d1 = CONFIG_APP_CAM_D1_GPIO,
        .pin_d2 = CONFIG_APP_CAM_D2_GPIO,
        .pin_d3 = CONFIG_APP_CAM_D3_GPIO,
        .pin_d4 = CONFIG_APP_CAM_D4_GPIO,
        .pin_d5 = CONFIG_APP_CAM_D5_GPIO,
        .pin_d6 = CONFIG_APP_CAM_D6_GPIO,
        .pin_d7 = CONFIG_APP_CAM_D7_GPIO,
        .pin_xclk = CONFIG_APP_CAM_XCLK_GPIO,
        .pin_pclk = CONFIG_APP_CAM_PCLK_GPIO,
        .pin_vsync = CONFIG_APP_CAM_VSYNC_GPIO,
        .pin_href = CONFIG_APP_CAM_HREF_GPIO,
        .pin_sscb_sda = CONFIG_APP_CAM_SIOD_GPIO,
        .pin_sscb_scl = CONFIG_APP_CAM_SIOC_GPIO,
        .pin_pwdn = CONFIG_APP_CAM_PWDN_GPIO,
        .pin_reset = CONFIG_APP_CAM_RESET_GPIO,
        .xclk_freq_hz = CONFIG_APP_CAM_XCLK_HZ,
        .pixel_format = PIXFORMAT_RGB565,
        .frame_size = camera_parse_frame_size(CONFIG_APP_CAM_FRAME_SIZE),
        .jpeg_quality = CONFIG_APP_CAM_JPEG_QUALITY,
        .fb_count = CONFIG_APP_CAM_FB_COUNT,
        .grab_mode = CAMERA_GRAB_LATEST,
    };

    if (s_sccb_i2c_port >= 0) {
        ESP_LOGI(TAG, "Using external I2C port %d for SCCB", s_sccb_i2c_port);
        config.pin_sccb_sda = -1;
        config.pin_sccb_scl = -1;
        config.sccb_i2c_port = s_sccb_i2c_port;
    }

#if CONFIG_SPIRAM
    if (esp_psram_is_initialized()) {
        ESP_LOGI(TAG, "PSRAM detected, using it for camera buffers");
        config.fb_location = CAMERA_FB_IN_PSRAM;
    } else {
        ESP_LOGW(TAG, "PSRAM not detected; camera buffers will use internal RAM");
        config.fb_location = CAMERA_FB_IN_DRAM;
    }
#else
    ESP_LOGW(TAG, "PSRAM support disabled; camera buffers will use internal RAM");
    config.fb_location = CAMERA_FB_IN_DRAM;
#endif

    ESP_LOGI(TAG, "Initializing camera (frame=%s, quality=%d)",
             CONFIG_APP_CAM_FRAME_SIZE, CONFIG_APP_CAM_JPEG_QUALITY);
    esp_err_t err = esp_camera_init(&config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Camera init failed: %s", esp_err_to_name(err));
        s_camera_ready = false;
        return err;
    }

    s_camera_ready = true;
    ESP_LOGI(TAG, "Camera ready");
    return ESP_OK;
}

void app_camera_snapshot(const char *request_id) {
    if (s_camera_busy) {
        ESP_LOGW(TAG, "Camera busy, snapshot skipped");
        mqtt_publish_telemetry_camera_state("error", request_id, 0, 0, CAMERA_FORMAT, 0, 0);
        return;
    }
    if (!s_camera_ready) {
        ESP_LOGE(TAG, "Camera not initialized");
        mqtt_publish_telemetry_camera_state("error", request_id, 0, 0, CAMERA_FORMAT, 0, 0);
        return;
    }

    s_camera_busy = true;
    mqtt_publish_telemetry_camera_state("capturing", request_id, 0, 0, CAMERA_FORMAT, 0, 0);

    camera_fb_t *fb = camera_capture_frame();
    if (!fb || !fb->buf || fb->len == 0) {
        ESP_LOGE(TAG, "Camera capture failed");
        mqtt_publish_telemetry_camera_state("error", request_id, 0, 0, CAMERA_FORMAT, 0, 0);
        if (fb) {
            esp_camera_fb_return(fb);
        }
        s_camera_busy = false;
        return;
    }

    size_t chunk_size = CONFIG_APP_CAM_CHUNK_SIZE;
    if (chunk_size == 0) {
        chunk_size = 4096;
    }

    int chunks = (int)((fb->len + chunk_size - 1) / chunk_size);
    mqtt_publish_telemetry_camera_state("sending", request_id, fb->len, chunks,
                                        CAMERA_FORMAT, fb->width, fb->height);

    bool ok = true;
    for (int i = 0; i < chunks; ++i) {
        size_t offset = (size_t)i * chunk_size;
        size_t len = fb->len - offset;
        if (len > chunk_size) {
            len = chunk_size;
        }

        size_t b64_len = ((len + 2) / 3) * 4 + 1;
        unsigned char *b64 = malloc(b64_len);
        if (!b64) {
            ESP_LOGE(TAG, "Out of memory for base64 chunk");
            ok = false;
            break;
        }

        size_t out_len = 0;
        int rc = mbedtls_base64_encode(b64, b64_len, &out_len, fb->buf + offset, len);
        if (rc != 0) {
            ESP_LOGE(TAG, "Base64 encode failed (rc=%d)", rc);
            free(b64);
            ok = false;
            break;
        }

        b64[out_len] = '\0';
        mqtt_publish_camera_chunk(request_id, i, (const char *)b64);
        free(b64);
    }

    if (ok) {
        mqtt_publish_telemetry_camera_state("done", request_id, fb->len, chunks,
                                            CAMERA_FORMAT, fb->width, fb->height);
    } else {
        mqtt_publish_telemetry_camera_state("error", request_id, 0, 0, CAMERA_FORMAT, 0, 0);
    }

    esp_camera_fb_return(fb);
    s_camera_busy = false;
}
