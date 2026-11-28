#include "ch224q.h"
#include "i2c.h"

#define CH224Q_ADDR       0x22
#define REG_STATUS        0x09
#define REG_VOLTAGE       0x0A   // 0 = 5 V, 1 = 9 V, 2 = 12 V, 3 = 15 V, 4 = 20 V, 5 = 28 V
#define REG_CURRENT       0x50   // 50 mA / LSB, valid during a PD contract
#define REG_SRCCAP_HEADER 0x60   // Source_Capabilities: PD header (2 bytes), then the PDOs (4 bytes each)
#define REG_SRCCAP_PDO    0x62

static int read_reg(uint8_t reg, uint8_t *v) { return i2c_read(CH224Q_ADDR, reg, v, 1); }

int ch224q_request_20v(void)
{
	const uint8_t code = 4;
	return i2c_write(CH224Q_ADDR, REG_VOLTAGE, &code, 1);
}

int ch224q_status(uint8_t *status) { return read_reg(REG_STATUS, status); }

uint16_t ch224q_current_limit_ma(void)
{
	uint8_t v;
	return read_reg(REG_CURRENT, &v) ? 0 : (uint16_t)(v * 50);
}

uint16_t ch224q_fixed_pdo_ma(uint16_t millivolts)
{
	uint8_t lo, hi;
	if (read_reg(REG_SRCCAP_HEADER, &lo) || read_reg(REG_SRCCAP_HEADER + 1, &hi)) return 0;
	const uint16_t header = lo | (hi << 8);
	if (header & 0x8000) return 0;               // extended (EPR) message: not decoded, the SPR part is not at 0x62
	const int n = (header >> 12) & 7;
	for (int i = 0; i < n; i++)
	{
		uint32_t pdo = 0;
		for (int b = 0; b < 4; b++)
		{
			uint8_t v;
			if (read_reg(REG_SRCCAP_PDO + 4 * i + b, &v)) return 0;
			pdo |= (uint32_t)v << (8 * b);
		}
		if ((pdo >> 30) == 0 && ((pdo >> 10) & 0x3ff) * 50 == millivolts)   // fixed supply PDO
			return (uint16_t)((pdo & 0x3ff) * 10);
	}
	return 0;
}
