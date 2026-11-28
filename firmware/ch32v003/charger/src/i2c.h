// I2C1 master on PC1 (SDA) / PC2 (SCL), 100 kHz, polling.
#pragma once
#include <stdint.h>

enum { I2C_OK = 0, I2C_NACK = 3, I2C_TIMEOUT = 4, I2C_BUS_BUSY = 5 };

void i2c_init(void);
int i2c_read(uint8_t addr, uint8_t reg, uint8_t *data, int n);
int i2c_write(uint8_t addr, uint8_t reg, const uint8_t *data, int n);
