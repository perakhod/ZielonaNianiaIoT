#include <stdint.h>
#include "esp_err.h"
#include "driver/i2c_master.h"

typedef enum {
    BH1750_CONTINUOUSLY_H_RESOLUTION_MODE = 0x10,
    BH1750_CONTINUOUSLY_H_RESOLUTION_MODE2 = 0x11,
    BH1750_CONTINUOUSLY_L_RESOLUTION_MODE = 0x13,

    BH1750_ONE_TIME_H_RESOLUTION_MODE = 0x20,
    BH1750_ONE_TIME_H_RESOLUTION_MODE2 = 0x21,
    BH1750_ONE_TIME_L_RESOLUTION_MODE = 0x23,
} bh1750_mode_t;

typedef struct {
    i2c_master_bus_handle_t bus;
    i2c_master_dev_handle_t dev;
    uint8_t addr;
    uint8_t mtreg;
    bh1750_mode_t mode;
    uint32_t scl_speed_hz;
    uint32_t timeout_ms;
} bh1750_t;

esp_err_t bh1750_init(bh1750_t *h, i2c_master_bus_handle_t bus, uint8_t addr);
esp_err_t bh1750_deinit(bh1750_t *h);

esp_err_t bh1750_power_on(bh1750_t *h);
esp_err_t bh1750_power_down(bh1750_t *h);
esp_err_t bh1750_reset(bh1750_t *h);

esp_err_t bh1750_set_mode(bh1750_t *h, bh1750_mode_t mode);
esp_err_t bh1750_set_mtreg(bh1750_t *h, uint8_t mtreg);

esp_err_t bh1750_read_lux(bh1750_t *h, float *lux);
