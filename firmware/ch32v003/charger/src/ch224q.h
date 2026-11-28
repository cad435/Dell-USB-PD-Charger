// CH224Q USB-PD sink (I2C address 0x22). Register map: datasheet "CH224A/Q", chapter 5.
#pragma once
#include <stdint.h>

#define CH224Q_STATUS_PD  0x08
#define CH224Q_STATUS_EPR 0x10

int ch224q_request_20v(void);                        // 0 = written
int ch224q_status(uint8_t *status);                  // register 0x09, 0 = ok
uint16_t ch224q_current_limit_ma(void);              // register 0x50 (current contract), 0 = unknown
uint16_t ch224q_fixed_pdo_ma(uint16_t millivolts);   // max. current of the fixed source PDO with this voltage, 0 = none
