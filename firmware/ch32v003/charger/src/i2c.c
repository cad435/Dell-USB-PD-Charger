#include "i2c.h"
#include "ch32v003fun.h"

#define I2C_SPEED_HZ   100000
#define I2C_LOOP_LIMIT 100000

void i2c_init(void)
{
	RCC->APB2PCENR |= RCC_APB2Periph_GPIOC | RCC_APB2Periph_AFIO;
	RCC->APB1PCENR |= RCC_APB1Periph_I2C1;
	RCC->APB1PRSTR |= RCC_APB1Periph_I2C1;
	RCC->APB1PRSTR &= ~RCC_APB1Periph_I2C1;

	// PC1 (SDA), PC2 (SCL): alternate function open drain
	GPIOC->CFGLR &= ~((0xf << (4 * 1)) | (0xf << (4 * 2)));
	GPIOC->CFGLR |= ((GPIO_Speed_10MHz | GPIO_CNF_OUT_OD_AF) << (4 * 1)) |
	                ((GPIO_Speed_10MHz | GPIO_CNF_OUT_OD_AF) << (4 * 2));

	// Same setup as ch32v003fun's ssd1306_i2c.h
	I2C1->CTLR2 = (I2C1->CTLR2 & ~I2C_CTLR2_FREQ) | ((FUNCONF_SYSTEM_CORE_CLOCK / 2000000) & I2C_CTLR2_FREQ);
	I2C1->CKCFGR = (FUNCONF_SYSTEM_CORE_CLOCK / (2 * I2C_SPEED_HZ)) & I2C_CKCFGR_CCR;
	I2C1->CTLR1 |= I2C_CTLR1_PE;
	I2C1->CTLR1 |= I2C_CTLR1_ACK;
}

static int i2c_wait(uint16_t flag)
{
	for (int32_t t = I2C_LOOP_LIMIT; t > 0; t--)
	{
		uint16_t s = I2C1->STAR1;
		if (s & I2C_STAR1_AF)
		{
			I2C1->STAR1 = ~I2C_STAR1_AF;
			I2C1->CTLR1 |= I2C_CTLR1_STOP;
			return I2C_NACK;
		}
		if (s & flag) return I2C_OK;
	}
	I2C1->CTLR1 |= I2C_CTLR1_STOP;
	return I2C_TIMEOUT;
}

static void i2c_clear_addr(void)
{
	volatile uint16_t s1 = I2C1->STAR1;
	volatile uint16_t s2 = I2C1->STAR2;
	(void)s1;
	(void)s2;
}

static int i2c_start(uint8_t addr_rw, int repeated)
{
	if (!repeated)
	{
		int32_t t = I2C_LOOP_LIMIT;
		while ((I2C1->STAR2 & I2C_STAR2_BUSY) && --t) {}
		if (!t)
		{
			i2c_init();                          // try to recover
			return I2C_BUS_BUSY;
		}
	}
	I2C1->CTLR1 |= I2C_CTLR1_ACK;
	I2C1->CTLR1 |= I2C_CTLR1_START;
	int r = i2c_wait(I2C_STAR1_SB);
	if (r) return r;
	I2C1->DATAR = addr_rw;
	return i2c_wait(I2C_STAR1_ADDR);
}

int i2c_write(uint8_t addr, uint8_t reg, const uint8_t *data, int n)
{
	int r = i2c_start(addr << 1, 0);
	if (r) return r;
	i2c_clear_addr();
	I2C1->DATAR = reg;
	if ((r = i2c_wait(I2C_STAR1_TXE))) return r;
	for (int i = 0; i < n; i++)
	{
		I2C1->DATAR = data[i];
		if ((r = i2c_wait(I2C_STAR1_TXE))) return r;
	}
	if ((r = i2c_wait(I2C_STAR1_BTF))) return r;
	I2C1->CTLR1 |= I2C_CTLR1_STOP;
	return I2C_OK;
}

int i2c_read(uint8_t addr, uint8_t reg, uint8_t *data, int n)
{
	int r = i2c_start(addr << 1, 0);
	if (r) return r;
	i2c_clear_addr();
	I2C1->DATAR = reg;
	if ((r = i2c_wait(I2C_STAR1_BTF))) return r;

	if ((r = i2c_start((addr << 1) | 1, 1))) return r;
	if (n == 1) I2C1->CTLR1 &= ~I2C_CTLR1_ACK;
	i2c_clear_addr();
	if (n == 1) I2C1->CTLR1 |= I2C_CTLR1_STOP;
	for (int i = 0; i < n; i++)
	{
		if ((r = i2c_wait(I2C_STAR1_RXNE))) return r;
		data[i] = I2C1->DATAR;
		if (i == n - 2)                          // next byte is the last one: NACK it, then STOP
		{
			I2C1->CTLR1 &= ~I2C_CTLR1_ACK;
			I2C1->CTLR1 |= I2C_CTLR1_STOP;
		}
	}
	return I2C_OK;
}
