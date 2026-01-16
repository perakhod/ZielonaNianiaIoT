#include "bh1750.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define BH1750_MTREG_DEFAULT 69u
#define BH1750_LUX_PER_COUNT (1.0f / 1.2f)
#define BH1750_DEFAULT_SCL_HZ 100000

static uint32_t calc_conv_ms(const bh1750_t *h)
{
    uint32_t base;

    if (h->mode == BH1750_CONTINUOUSLY_L_RESOLUTION_MODE ||
        h->mode == BH1750_ONE_TIME_L_RESOLUTION_MODE) {
        base = 24u;
    } else {
        base = 180u;
    }

    uint32_t scaled = (base * (uint32_t)h->mtreg) / BH1750_MTREG_DEFAULT;
    return scaled + 10u;
}

static uint32_t calc_timeout_ms(const bh1750_t *h)
{
    return calc_conv_ms(h) + 20u;
}

static esp_err_t write_cmd(bh1750_t *h, uint8_t cmd)
{
    return i2c_master_transmit(h->dev, &cmd, 1, h->timeout_ms);
}

static esp_err_t read_raw(bh1750_t *h, uint16_t *raw)
{
    uint8_t data[2] = {0};

    esp_err_t err = i2c_master_receive(h->dev, data, 2, h->timeout_ms);
    if (err != ESP_OK) return err;

    *raw = ((uint16_t)data[0] << 8) | data[1];
    return ESP_OK;
}

static void raw_to_lux(const bh1750_t *h, uint16_t raw, float *lux)
{
    float scale = (float)BH1750_MTREG_DEFAULT / (float)h->mtreg;
    float val = (float)raw * BH1750_LUX_PER_COUNT * scale;

    if (h->mode == BH1750_CONTINUOUSLY_H_RESOLUTION_MODE2 || h->mode == BH1750_ONE_TIME_H_RESOLUTION_MODE2) {
        val *= 0.5f;
    }

    *lux = val;
}

esp_err_t bh1750_init(bh1750_t *h, i2c_master_bus_handle_t bus, uint8_t addr)
{
    if (!h || !bus) return ESP_ERR_INVALID_ARG;
    if (addr != 0x23 && addr != 0x5C) return ESP_ERR_INVALID_ARG;

    h->bus = bus;
    h->dev = NULL;
    h->addr = addr;
    h->mtreg = BH1750_MTREG_DEFAULT;
    h->mode = BH1750_CONTINUOUSLY_H_RESOLUTION_MODE;
    h->scl_speed_hz = BH1750_DEFAULT_SCL_HZ;
    h->timeout_ms = calc_timeout_ms(h);

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address  = addr,
        .scl_speed_hz    = h->scl_speed_hz,
    };

    esp_err_t err = i2c_master_bus_add_device(bus, &dev_cfg, &h->dev);
    if (err != ESP_OK) return err;

    err = bh1750_reset(h);
    if (err != ESP_OK) return err;

    return bh1750_set_mode(h, h->mode);
}

esp_err_t bh1750_deinit(bh1750_t *h)
{
    if (!h) return ESP_ERR_INVALID_ARG;

    if (h->dev) {
        esp_err_t err = i2c_master_bus_rm_device(h->dev);
        h->dev = NULL;
        return err;
    }

    return ESP_OK;
}

esp_err_t bh1750_power_on(bh1750_t *h)
{
    if (!h || !h->dev) return ESP_ERR_INVALID_STATE;
    return write_cmd(h, 0x01);
}

esp_err_t bh1750_power_down(bh1750_t *h)
{
    if (!h || !h->dev) return ESP_ERR_INVALID_STATE;
    return write_cmd(h, 0x00);
}

esp_err_t bh1750_reset(bh1750_t *h)
{
    if (!h || !h->dev) return ESP_ERR_INVALID_STATE;

    esp_err_t err = write_cmd(h, 0x01);
    if (err != ESP_OK) return err;

    return write_cmd(h, 0x07);
}

esp_err_t bh1750_set_mode(bh1750_t *h, bh1750_mode_t mode)
{
    if (!h || !h->dev) return ESP_ERR_INVALID_STATE;

    h->mode = mode;
    h->timeout_ms = calc_timeout_ms(h);
    return write_cmd(h, (uint8_t)mode);
}

esp_err_t bh1750_set_mtreg(bh1750_t *h, uint8_t mtreg)
{
    if (!h || !h->dev) return ESP_ERR_INVALID_STATE;
    if (mtreg < 31u || mtreg > 254u) return ESP_ERR_INVALID_ARG;

    uint8_t high = 0x40u | (mtreg >> 5);
    uint8_t low  = 0x60u | (mtreg & 0x1Fu);

    esp_err_t err = write_cmd(h, high);
    if (err != ESP_OK) return err;

    err = write_cmd(h, low);
    if (err != ESP_OK) return err;

    h->mtreg = mtreg;
    h->timeout_ms = calc_timeout_ms(h);
    return ESP_OK;
}

esp_err_t bh1750_read_lux(bh1750_t *h, float *lux)
{
    if (!h || !h->dev) return ESP_ERR_INVALID_STATE;
    if (!lux) return ESP_ERR_INVALID_ARG;

    if (h->mode == BH1750_ONE_TIME_H_RESOLUTION_MODE || h->mode == BH1750_ONE_TIME_H_RESOLUTION_MODE2 || h->mode == BH1750_ONE_TIME_L_RESOLUTION_MODE) {
        esp_err_t err = write_cmd(h, (uint8_t)h->mode);
        if (err != ESP_OK) return err;
    }

    vTaskDelay(pdMS_TO_TICKS(calc_conv_ms(h)));

    uint16_t raw = 0;
    esp_err_t err = read_raw(h, &raw);
    if (err != ESP_OK) return err;

    raw_to_lux(h, raw, lux);
    return ESP_OK;
}
