#pragma once

#include <zephyr/drivers/i2c.h>

/*
 * Grove Vision AI V2 SSCMA-Micro I2C transport (7-bit address 0x62).
 * All functions return negative errno on bus failure.
 *
 * Bus selection is done in devicetree: this demo adds a `vision` alias
 * pointing at i2c22 (J5 pins D13/D14 = P3.2/P3.3 through U11).
 * I2C_DT_SPEC_GET() requires a node with a `reg` property, so the demo
 * builds its own spec from the alias instead.
 */
#define SSCMA_VISION_ADDR 0x62
#define SSCMA_MAX_PL      250

int sscma_write(const struct i2c_dt_spec *bus, const char *data, int length);
int sscma_available(const struct i2c_dt_spec *bus);
int sscma_read(const struct i2c_dt_spec *bus, char *data, int length);
