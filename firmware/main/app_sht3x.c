#include "app_sht3x.h"

#include <stdbool.h>
#include <stddef.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2c_master.h"
#include "driver/i2c_types.h"
#include "sdkconfig.h"

#if CONFIG_SCCB_HARDWARE_I2C_PORT1
#define SHT3X_I2C_PORT         I2C_NUM_1
#else
#define SHT3X_I2C_PORT         I2C_NUM_0
#endif
#define SHT3X_SDA_GPIO         4
#define SHT3X_SCL_GPIO         5
#define SHT3X_I2C_FREQ_HZ      100000
#define SHT3X_I2C_TIMEOUT_MS   1000

#define SHT3X_ADDR_LOW         0x44
#define SHT3X_ADDR_HIGH        0x45
#define SHT3X_CMD_SOFT_RESET   0x30A2
#define SHT3X_CMD_MEAS_HIGHREP 0x2400
#define SHT3X_MEAS_DELAY_MS    20
#define SHT3X_READ_RETRIES     3
#define SHT3X_READ_RETRY_MS    5

static const char *TAG = "APP_SHT3X";

static i2c_master_bus_handle_t s_i2c_bus;
static i2c_master_dev_handle_t s_sht3x_dev;
static bool s_sht3x_ready;
static uint8_t s_sht3x_addr;

static uint8_t sht3x_crc8(const uint8_t *data, size_t len)
{
    uint8_t crc = 0xFF;

    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) {
            if (crc & 0x80) {
                crc = (crc << 1) ^ 0x31;
            } else {
                crc <<= 1;
            }
        }
    }

    return crc;
}

static esp_err_t sht3x_detect_addr(uint8_t *addr)
{
    if (!addr) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t ret = i2c_master_probe(s_i2c_bus, SHT3X_ADDR_LOW,
                                     SHT3X_I2C_TIMEOUT_MS);
    if (ret == ESP_OK) {
        *addr = SHT3X_ADDR_LOW;
        return ESP_OK;
    }

    ret = i2c_master_probe(s_i2c_bus, SHT3X_ADDR_HIGH,
                           SHT3X_I2C_TIMEOUT_MS);
    if (ret == ESP_OK) {
        *addr = SHT3X_ADDR_HIGH;
        return ESP_OK;
    }

    return ESP_ERR_NOT_FOUND;
}

int app_sht3x_get_i2c_port(void)
{
    return SHT3X_I2C_PORT;
}

esp_err_t app_sht3x_init(void)
{
    if (s_sht3x_ready) {
        return ESP_OK;
    }

    i2c_master_bus_config_t bus_cfg = {
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .i2c_port = SHT3X_I2C_PORT,
        .scl_io_num = SHT3X_SCL_GPIO,
        .sda_io_num = SHT3X_SDA_GPIO,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = 1,
    };

    esp_err_t ret = i2c_new_master_bus(&bus_cfg, &s_i2c_bus);
    if (ret == ESP_ERR_INVALID_STATE) {
        ret = i2c_master_get_bus_handle(SHT3X_I2C_PORT, &s_i2c_bus);
    }
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "I2C bus init failed: %s", esp_err_to_name(ret));
        return ret;
    }

    ret = sht3x_detect_addr(&s_sht3x_addr);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "SHT3X not found on 0x%02X/0x%02X",
                 SHT3X_ADDR_LOW, SHT3X_ADDR_HIGH);
        return ret;
    }
    ESP_LOGI(TAG, "SHT3X detected at 0x%02X", s_sht3x_addr);

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = s_sht3x_addr,
        .scl_speed_hz = SHT3X_I2C_FREQ_HZ,
    };

    ret = i2c_master_bus_add_device(s_i2c_bus, &dev_cfg, &s_sht3x_dev);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "SHT3X add device failed: %s", esp_err_to_name(ret));
        return ret;
    }

    uint8_t reset_cmd[2] = {
        (uint8_t)(SHT3X_CMD_SOFT_RESET >> 8),
        (uint8_t)(SHT3X_CMD_SOFT_RESET & 0xFF),
    };
    ret = i2c_master_transmit(s_sht3x_dev, reset_cmd, sizeof(reset_cmd),
                              SHT3X_I2C_TIMEOUT_MS);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "SHT3X reset failed: %s", esp_err_to_name(ret));
        return ret;
    }
    vTaskDelay(pdMS_TO_TICKS(10));

    s_sht3x_ready = true;
    return ESP_OK;
}

esp_err_t app_sht3x_read(float *temperature_c, float *humidity_rh)
{
    if (!temperature_c || !humidity_rh) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_sht3x_ready) {
        return ESP_ERR_INVALID_STATE;
    }

    uint8_t cmd[2] = {
        (uint8_t)(SHT3X_CMD_MEAS_HIGHREP >> 8),
        (uint8_t)(SHT3X_CMD_MEAS_HIGHREP & 0xFF),
    };

    esp_err_t ret = i2c_master_transmit(s_sht3x_dev, cmd, sizeof(cmd),
                                        SHT3X_I2C_TIMEOUT_MS);
    if (ret != ESP_OK) {
        return ret;
    }

    vTaskDelay(pdMS_TO_TICKS(SHT3X_MEAS_DELAY_MS));

    uint8_t data[6] = {0};
    for (int attempt = 0; attempt < SHT3X_READ_RETRIES; ++attempt) {
        ret = i2c_master_receive(s_sht3x_dev, data, sizeof(data),
                                 SHT3X_I2C_TIMEOUT_MS);
        if (ret == ESP_OK) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(SHT3X_READ_RETRY_MS));
    }
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "SHT3X read failed: %s", esp_err_to_name(ret));
        return ret;
    }

    if (sht3x_crc8(data, 2) != data[2] ||
        sht3x_crc8(&data[3], 2) != data[5]) {
        ESP_LOGW(TAG, "SHT3X CRC check failed");
        return ESP_FAIL;
    }

    uint16_t raw_temp = (uint16_t)((data[0] << 8) | data[1]);
    uint16_t raw_hum = (uint16_t)((data[3] << 8) | data[4]);

    *temperature_c = -45.0f + 175.0f * ((float)raw_temp / 65535.0f);
    *humidity_rh = 100.0f * ((float)raw_hum / 65535.0f);

    return ESP_OK;
}
