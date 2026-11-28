// Dell USB-PD Charger, product firmware for the CH32V003 board (variant B). No USB: the bootloader handles flashing.
//
// Flow, as in the ESP32 firmware (plug & play, 0 V standby):
//  1. Ask the CH224Q for 20 V. Pick the Dell ID image from the current the charger can deliver at 20 V:
//     >= 4.5 A -> 90 W, >= 3.25 A -> 65 W, >= 2.25 A -> 45 W. Less, or no 20 V: the plug stays off.
//  2. Plug at 0 V until a laptop is detected: its pull-up lifts the ID line against the 1 MOhm pull-down.
//  3. Laptop present for 100 ms -> VOUT_EN on (20 V to the plug). The laptop then reads the ID over 1-Wire.
//  4. ID line low for 300 ms -> laptop unplugged -> plug off.
//  The PD contract is checked every second; if it is lost, the plug goes off and the CH224Q is asked again.
//
// LED (D1, PC4 on the PCB): on = 20 V on the plug, blinking = waiting for a laptop, off = no usable PD charger.
// Holding BOOT (PC3) at power-on jumps into the USB bootloader. A watchdog (~2 s) restarts on a hang.

#include "ch32v003fun.h"
#include "board.h"
#include "ch224q.h"
#include "dell_id.h"
#include "hw.h"
#include "i2c.h"
#include "onewire.h"

#define MIN_MA_90W 4500
#define MIN_MA_65W 3250
#define MIN_MA_45W 2250

#define SAMPLE_MS      20      // laptop detection: sample period of the ID line
#define PRESENT_SAMPLES 5      // high for 5 samples (100 ms) = laptop present
#define ABSENT_SAMPLES  15     // low for 15 samples (300 ms) = laptop gone
#define PD_CHECK_MS    1000
#define PD_SETTLE_MS   300     // after a voltage request
#define QUIET_MS       50      // no I2C traffic within 50 ms after a 1-Wire session

enum { ST_NO_PD, ST_WAITING, ST_ON };

static DellIdImage image;
static uint8_t state = ST_NO_PD;

// ---------------------------------------------------------------------------------------------- time

uint32_t millis(void)
{
	static uint32_t ms, last;
	uint32_t t = now();
	while (t - last >= TICKS_PER_MS)
	{
		last += TICKS_PER_MS;
		ms++;
	}
	return ms;
}

static void delay_ms_fed(uint32_t ms)            // busy wait that keeps the watchdog fed
{
	uint32_t t0 = millis();
	while (millis() - t0 < ms) IWDG->CTLR = CTLR_KEY_Reload;
}

// ---------------------------------------------------------------------------------------------- hardware

static void vout(int on)
{
	GPIOC->BSHR = on ? (1u << BOARD_VOUT_EN_PIN) : (1u << (16 + BOARD_VOUT_EN_PIN));
}

static void led(int on)
{
#ifdef BOARD_LED_PIN
	GPIOC->BSHR = on ? (1u << BOARD_LED_PIN) : (1u << (16 + BOARD_LED_PIN));
#else
	(void)on;
#endif
}

static void gpio_init(void)
{
	RCC->APB2PCENR |= RCC_APB2Periph_GPIOC | RCC_APB2Periph_GPIOD;
	vout(0);
	GPIOC->CFGLR = (GPIOC->CFGLR & ~(0xfu << (4 * BOARD_VOUT_EN_PIN))) |
	               ((uint32_t)(GPIO_Speed_10MHz | GPIO_CNF_OUT_PP) << (4 * BOARD_VOUT_EN_PIN));
	// BOOT button: input with pull-up
	GPIOC->CFGLR = (GPIOC->CFGLR & ~(0xfu << (4 * BOARD_BOOT_PIN))) |
	               ((uint32_t)(GPIO_Speed_In | GPIO_CNF_IN_PUPD) << (4 * BOARD_BOOT_PIN));
	GPIOC->BSHR = 1u << BOARD_BOOT_PIN;
#ifdef BOARD_LED_PIN
	led(0);
	GPIOC->CFGLR = (GPIOC->CFGLR & ~(0xfu << (4 * BOARD_LED_PIN))) |
	               ((uint32_t)(GPIO_Speed_10MHz | GPIO_CNF_OUT_PP) << (4 * BOARD_LED_PIN));
#endif
}

static void jump_to_bootloader(void)
{
	FLASH->BOOT_MODEKEYR = FLASH_KEY1;
	FLASH->BOOT_MODEKEYR = FLASH_KEY2;
	FLASH->STATR = 1u << 14;                     // BOOT_MODE: start from the boot area after the reset
	FLASH->CTLR = CR_LOCK_Set;
	PFIC->SCTLR = 1u << 31;                      // software reset
	while (1) {}
}

static void watchdog_init(void)
{
	RCC->RSTSCKR |= RCC_LSION;
	while (!(RCC->RSTSCKR & RCC_LSIRDY)) {}
	IWDG->CTLR = IWDG_WriteAccess_Enable;
	IWDG->PSCR = IWDG_Prescaler_128;             // LSI 128 kHz / 128 = 1 kHz
	IWDG->RLDR = 2000;                           // ~2 s
	IWDG->CTLR = CTLR_KEY_Reload;
	IWDG->CTLR = CTLR_KEY_Enable;
}

// ---------------------------------------------------------------------------------------------- PD

// Watt level the charger can deliver at 20 V, 0 = not usable.
static uint8_t capability_watt(void)
{
	uint8_t st;
	if (ch224q_status(&st) || !(st & (CH224Q_STATUS_PD | CH224Q_STATUS_EPR))) return 0;
	uint16_t pdo_ma = ch224q_fixed_pdo_ma(20000);
	if (!pdo_ma) return 0;                       // the charger offers no 20 V
	uint16_t ma = ch224q_current_limit_ma();     // current contract (20 V after the request)
	if (!ma || ma > pdo_ma) ma = pdo_ma;
	if (ma >= MIN_MA_90W) return 90;
	if (ma >= MIN_MA_65W) return 65;
	if (ma >= MIN_MA_45W) return 45;
	return 0;
}

// Request 20 V and prepare the ID image. Returns 1 if the plug may be switched on.
static int negotiate(void)
{
	vout(0);
	if (ch224q_request_20v()) return 0;
	delay_ms_fed(PD_SETTLE_MS);
	const DellIdDef *def = dell_id_for_watt(capability_watt());
	if (!def) return 0;
	if (image.def != def) dell_id_build(&image, def);
	ow_set_image(&image);
	return 1;
}

static int pd_ok(void)
{
	uint8_t st;
	return !ch224q_status(&st) && (st & (CH224Q_STATUS_PD | CH224Q_STATUS_EPR));
}

// ---------------------------------------------------------------------------------------------- main

int main(void)
{
	SystemInit();
	gpio_init();
	Delay_Ms(5);
	if (!(GPIOC->INDR & (1u << BOARD_BOOT_PIN))) jump_to_bootloader();

	watchdog_init();
	i2c_init();
	ow_init();

	uint32_t t_sample = 0, t_pd = 0, t_session = 0;
	uint8_t present = 0, absent = 0;

	while (1)
	{
		IWDG->CTLR = CTLR_KEY_Reload;
		const uint32_t ms = millis();

		if (ow_poll()) t_session = millis();

		// Laptop detection from the idle level of the ID line
		if (ms - t_sample >= SAMPLE_MS)
		{
			t_sample = ms;
			if (ow_line_high())
			{
				if (present < 255) present++;
				absent = 0;
			}
			else
			{
				if (absent < 255) absent++;
				present = 0;
			}
		}

		// PD contract: (re)negotiate while there is none, check it otherwise. Not right after a 1-Wire session.
		if (ms - t_pd >= PD_CHECK_MS && ms - t_session >= QUIET_MS)
		{
			t_pd = ms;
			if (state == ST_NO_PD)
			{
				if (negotiate()) state = ST_WAITING;
			}
			else if (!pd_ok())
			{
				vout(0);
				ow_set_image(0);
				state = ST_NO_PD;
			}
		}

		led(state == ST_ON || (state == ST_WAITING && (ms & 512)));

		switch (state)
		{
		case ST_WAITING:
			if (present >= PRESENT_SAMPLES)
			{
				vout(1);                         // the laptop sees power appear and reads the ID
				state = ST_ON;
			}
			break;
		case ST_ON:
			if (absent >= ABSENT_SAMPLES)
			{
				vout(0);
				state = ST_WAITING;
			}
			break;
		default:
			break;
		}
	}
}
