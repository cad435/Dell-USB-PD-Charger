// Dell-PD bridge for the Dell USB-PD Charger (variant B), CH32V003 test firmware.
//
// - USB HID (rv003usb, 1209:d003): generic I2C master + Dell ID image read/write + 1-Wire session log.
// - 1-Wire slave on the ID pin (board.h): emulates the Dell ID chip (DS2501/DS2502) with the stored image.
// - The ID image is stored in the last flash page (0x08003FC0) and survives a power cycle.
//
// Pins:  see board.h (testboard: ID PD0, DPU PD4; PCB: ID PD4, DPU PD0) | USB D+ PD3, D- PD2 | I2C SDA PC1, SCL PC2.
// PC side: dellpd_bridge.py
//
// Protocol: feature report 0xAA, 255 bytes, both directions.
//   command  (SET): [0xAA][seq][op][args...]
//   response (GET): [0xAA][seq][op][status][len][data...]      status 0 = ok
// The host sends a command, then polls GET until seq matches.

#include "ch32v003fun.h"
#include <stdio.h>
#include <string.h>
#include "rv003usb.h"
#include "board.h"

#define FW_VERSION "dellpd-bridge 0.8"

#define REPORT_LEN 255   // report ID + 254 bytes (HID_REPORT_COUNT 254 in usb_config.h)
#define DATA_MAX   (REPORT_LEN - 5)

// ---------------------------------------------------------------------------------------------- opcodes

enum {
	OP_INFO      = 0x01,   // -> text
	OP_I2C_SCAN  = 0x10,   // -> list of 7-bit addresses
	OP_I2C_READ  = 0x11,   // addr, reg, n            -> n bytes
	OP_I2C_WRITE = 0x12,   // addr, reg, n, bytes...
	OP_ID_GET    = 0x20,   // -> id record (see IdRecord)
	OP_ID_SET    = 0x21,   // id record               (stored in flash)
	OP_OW_LOG    = 0x22,   // -> total(4), count(1), entries (8 bytes each)
	OP_OW_CLEAR  = 0x23,
	OP_OW_SLOTS  = 0x24,   // -> n(1), n x (period_us(2), low_us(2)) of the first slots of the last session
	OP_OW_PARAM  = 0x25,   // hold_us, one_max_us (0 = unchanged) -> hold_us, one_max_us
	OP_BOOTLOADER = 0x30,  // reboot into the USB bootloader (rv003usb, 1209:b003) ~100 ms after the response
};

enum {
	ST_OK = 0, ST_BAD_OP = 1, ST_BAD_ARG = 2, ST_NACK = 3, ST_I2C_TIMEOUT = 4, ST_BUS_BUSY = 5, ST_FLASH = 6,
};

// ---------------------------------------------------------------------------------------------- USB report buffers

static uint8_t cmd_buf[REPORT_LEN];
static volatile uint8_t cmd_ready;
static uint8_t resp_buf[REPORT_LEN];
static uint8_t reboot_to_bootloader;

// ---------------------------------------------------------------------------------------------- timing

#define TICKS_PER_US (FUNCONF_SYSTEM_CORE_CLOCK / 1000000)
static inline uint32_t now(void) { return SysTick->CNT; }
static inline uint32_t us(uint32_t v) { return v * TICKS_PER_US; }
static inline void wait_until(uint32_t t) { while ((int32_t)(now() - t) < 0) {} }

// ---------------------------------------------------------------------------------------------- CRC

static uint8_t crc8_maxim(const uint8_t *d, uint32_t n, uint8_t crc)
{
	while (n--)
	{
		uint8_t b = *d++;
		for (int i = 0; i < 8; i++, b >>= 1)
		{
			uint8_t mix = (crc ^ b) & 1;
			crc >>= 1;
			if (mix) crc ^= 0x8C;
		}
	}
	return crc;
}

// CRC-8/Maxim lookup table (generated). Inside a session there are only ~5 us between the last address bit and
// the first read slot: the header CRC must be 3 table lookups, not a bit loop (that missed the slot).
static const uint8_t crc8_table[256] = {
	0x00, 0x5E, 0xBC, 0xE2, 0x61, 0x3F, 0xDD, 0x83, 0xC2, 0x9C, 0x7E, 0x20, 0xA3, 0xFD, 0x1F, 0x41,
	0x9D, 0xC3, 0x21, 0x7F, 0xFC, 0xA2, 0x40, 0x1E, 0x5F, 0x01, 0xE3, 0xBD, 0x3E, 0x60, 0x82, 0xDC,
	0x23, 0x7D, 0x9F, 0xC1, 0x42, 0x1C, 0xFE, 0xA0, 0xE1, 0xBF, 0x5D, 0x03, 0x80, 0xDE, 0x3C, 0x62,
	0xBE, 0xE0, 0x02, 0x5C, 0xDF, 0x81, 0x63, 0x3D, 0x7C, 0x22, 0xC0, 0x9E, 0x1D, 0x43, 0xA1, 0xFF,
	0x46, 0x18, 0xFA, 0xA4, 0x27, 0x79, 0x9B, 0xC5, 0x84, 0xDA, 0x38, 0x66, 0xE5, 0xBB, 0x59, 0x07,
	0xDB, 0x85, 0x67, 0x39, 0xBA, 0xE4, 0x06, 0x58, 0x19, 0x47, 0xA5, 0xFB, 0x78, 0x26, 0xC4, 0x9A,
	0x65, 0x3B, 0xD9, 0x87, 0x04, 0x5A, 0xB8, 0xE6, 0xA7, 0xF9, 0x1B, 0x45, 0xC6, 0x98, 0x7A, 0x24,
	0xF8, 0xA6, 0x44, 0x1A, 0x99, 0xC7, 0x25, 0x7B, 0x3A, 0x64, 0x86, 0xD8, 0x5B, 0x05, 0xE7, 0xB9,
	0x8C, 0xD2, 0x30, 0x6E, 0xED, 0xB3, 0x51, 0x0F, 0x4E, 0x10, 0xF2, 0xAC, 0x2F, 0x71, 0x93, 0xCD,
	0x11, 0x4F, 0xAD, 0xF3, 0x70, 0x2E, 0xCC, 0x92, 0xD3, 0x8D, 0x6F, 0x31, 0xB2, 0xEC, 0x0E, 0x50,
	0xAF, 0xF1, 0x13, 0x4D, 0xCE, 0x90, 0x72, 0x2C, 0x6D, 0x33, 0xD1, 0x8F, 0x0C, 0x52, 0xB0, 0xEE,
	0x32, 0x6C, 0x8E, 0xD0, 0x53, 0x0D, 0xEF, 0xB1, 0xF0, 0xAE, 0x4C, 0x12, 0x91, 0xCF, 0x2D, 0x73,
	0xCA, 0x94, 0x76, 0x28, 0xAB, 0xF5, 0x17, 0x49, 0x08, 0x56, 0xB4, 0xEA, 0x69, 0x37, 0xD5, 0x8B,
	0x57, 0x09, 0xEB, 0xB5, 0x36, 0x68, 0x8A, 0xD4, 0x95, 0xCB, 0x29, 0x77, 0xF4, 0xAA, 0x48, 0x16,
	0xE9, 0xB7, 0x55, 0x0B, 0x88, 0xD6, 0x34, 0x6A, 0x2B, 0x75, 0x97, 0xC9, 0x4A, 0x14, 0xF6, 0xA8,
	0x74, 0x2A, 0xC8, 0x96, 0x15, 0x4B, 0xA9, 0xF7, 0xB6, 0xE8, 0x0A, 0x54, 0xD7, 0x89, 0x6B, 0x35
};

static uint16_t crc16_arc(const uint8_t *d, uint32_t n)
{
	uint16_t crc = 0;
	while (n--)
	{
		crc ^= *d++;
		for (int i = 0; i < 8; i++) crc = (crc & 1) ? (crc >> 1) ^ 0xA001 : crc >> 1;
	}
	return crc;
}

// ---------------------------------------------------------------------------------------------- Dell ID image

// Record as stored in flash and exchanged over USB (64 bytes = one flash page).
#define ID_MAGIC  0xD311
#define ID_STRLEN 40
typedef struct __attribute__((packed))
{
	uint16_t magic;
	uint8_t  type;              // 0 = DS2501 (64 bytes memory), 1 = DS2502 (128 bytes memory)
	uint8_t  flags;             // bit0: CRC-16/ARC of the string at offset 40/41
	uint8_t  rom[8];            // family, serial (6), CRC-8
	uint8_t  status[8];         // status memory (Read Status 0xAA)
	char     str[ID_STRLEN];    // "DELL00AC<WWW><VVV><AAA><serial 23>"
	uint8_t  reserved[3];
	uint8_t  sum;               // two's complement checksum over the whole record
} IdRecord;
_Static_assert(sizeof(IdRecord) == 64, "IdRecord must be one flash page");

#define ID_FLASH_ADDR 0x08003FC0u

static IdRecord id_rec;
static uint8_t  id_mem[128];
static uint8_t  id_mem_len;
static uint8_t  id_mem_crc[128];   // data CRC-8 for every start address (no time to compute inside a session)
static uint8_t  id_status_crc[8];

static uint8_t record_sum(const IdRecord *r)
{
	const uint8_t *p = (const uint8_t *)r;
	uint8_t s = 0;
	for (uint32_t i = 0; i < sizeof(IdRecord) - 1; i++) s += p[i];
	return (uint8_t)(0 - s);
}

static void id_default(IdRecord *r)
{
	// 90 W genuine adapter (DS2502), see docs/dumps of the repo
	static const uint8_t rom[8] = {0x09, 0x57, 0xE7, 0x55, 0x1B, 0x00, 0x00, 0x3E};
	static const uint8_t st[8]  = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
	memset(r, 0, sizeof(*r));
	r->magic = ID_MAGIC;
	r->type = 1;
	r->flags = 1;
	memcpy(r->rom, rom, 8);
	memcpy(r->status, st, 8);
	memcpy(r->str, "DELL00AC090195046CN0Y4M8K7243847728B5A02", ID_STRLEN);
	r->sum = record_sum(r);
}

static int id_valid(const IdRecord *r)
{
	const uint8_t *p = (const uint8_t *)r;
	uint8_t s = 0;
	for (uint32_t i = 0; i < sizeof(IdRecord); i++) s += p[i];
	return r->magic == ID_MAGIC && r->type <= 1 && s == 0;
}

// Builds the memory image and the CRC tables from id_rec.
static void id_build(void)
{
	id_mem_len = id_rec.type ? 128 : 64;
	memset(id_mem, 0xFF, sizeof(id_mem));
	memcpy(id_mem, id_rec.str, ID_STRLEN);
	if (id_rec.flags & 1)
	{
		uint16_t c = crc16_arc(id_mem, ID_STRLEN);
		id_mem[40] = c & 0xFF;
		id_mem[41] = c >> 8;
	}
	for (uint32_t a = 0; a < id_mem_len; a++) id_mem_crc[a] = crc8_maxim(id_mem + a, id_mem_len - a, 0);
	for (uint32_t a = 0; a < 8; a++) id_status_crc[a] = crc8_maxim(id_rec.status + a, 8 - a, 0);
}

// ---------------------------------------------------------------------------------------------- flash (last page)

static int flash_wait(void)
{
	for (int32_t t = 1000000; t > 0; t--)
		if (!(FLASH->STATR & FLASH_STATR_BSY)) return 0;
	return -1;
}

// Erases and programs the 64-byte page at ID_FLASH_ADDR (fast page mode). Interrupts are off meanwhile.
static int flash_write_page(const void *data)
{
	const uint32_t *w = (const uint32_t *)data;
	int r = 0;
	__disable_irq();
	FLASH->KEYR = FLASH_KEY1;
	FLASH->KEYR = FLASH_KEY2;
	FLASH->MODEKEYR = FLASH_KEY1;
	FLASH->MODEKEYR = FLASH_KEY2;

	FLASH->CTLR = CR_PAGE_ER;
	FLASH->ADDR = ID_FLASH_ADDR;
	FLASH->CTLR = CR_PAGE_ER | CR_STRT_Set;
	r |= flash_wait();

	FLASH->CTLR = CR_PAGE_PG;
	FLASH->CTLR = CR_PAGE_PG | CR_BUF_RST;
	r |= flash_wait();
	for (int i = 0; i < 16; i++)
	{
		((volatile uint32_t *)ID_FLASH_ADDR)[i] = w[i];
		FLASH->CTLR = CR_PAGE_PG | CR_BUF_LOAD;
		r |= flash_wait();
	}
	FLASH->ADDR = ID_FLASH_ADDR;
	FLASH->CTLR = CR_PAGE_PG | CR_STRT_Set;
	r |= flash_wait();
	FLASH->CTLR = CR_LOCK_Set;
	__enable_irq();

	if (r) return -1;
	return memcmp((const void *)ID_FLASH_ADDR, data, 64) ? -2 : 0;
}

// ---------------------------------------------------------------------------------------------- I2C master

#define I2C_SPEED_HZ 100000
#define I2C_TIMEOUT  100000

static void i2c_init(void)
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

// Waits for a STAR1 flag. 0 = ok, ST_I2C_TIMEOUT, ST_NACK.
static int i2c_wait(uint16_t flag)
{
	for (int32_t t = I2C_TIMEOUT; t > 0; t--)
	{
		uint16_t s = I2C1->STAR1;
		if (s & I2C_STAR1_AF)
		{
			I2C1->STAR1 = ~I2C_STAR1_AF;
			I2C1->CTLR1 |= I2C_CTLR1_STOP;
			return ST_NACK;
		}
		if (s & flag) return 0;
	}
	I2C1->CTLR1 |= I2C_CTLR1_STOP;
	return ST_I2C_TIMEOUT;
}

static void i2c_clear_addr(void)
{
	volatile uint16_t s1 = I2C1->STAR1;
	volatile uint16_t s2 = I2C1->STAR2;
	(void)s1; (void)s2;
}

static int i2c_start(uint8_t addr_rw, int repeated)
{
	if (!repeated)
	{
		int32_t t = I2C_TIMEOUT;
		while ((I2C1->STAR2 & I2C_STAR2_BUSY) && --t) {}
		if (!t)
		{
			i2c_init();                          // try to recover
			return ST_BUS_BUSY;
		}
	}
	I2C1->CTLR1 |= I2C_CTLR1_ACK;
	I2C1->CTLR1 |= I2C_CTLR1_START;
	int r = i2c_wait(I2C_STAR1_SB);
	if (r) return r;
	I2C1->DATAR = addr_rw;
	return i2c_wait(I2C_STAR1_ADDR);
}

static int i2c_probe(uint8_t addr)
{
	int r = i2c_start(addr << 1, 0);
	if (r == 0)
	{
		i2c_clear_addr();
		I2C1->CTLR1 |= I2C_CTLR1_STOP;
	}
	return r;
}

// Write: START, addr+W, reg, data[0..n-1], STOP.
static int i2c_write(uint8_t addr, uint8_t reg, const uint8_t *data, int n)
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
	return 0;
}

// Read: START, addr+W, reg, repeated START, addr+R, n bytes (last one NACKed), STOP.
static int i2c_read(uint8_t addr, uint8_t reg, uint8_t *data, int n)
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
	return 0;
}

// ---------------------------------------------------------------------------------------------- 1-Wire slave (PD0)

// Released = input with the internal pull-up (like the ESP32 version: the laptop's own pull-up alone rises too
// slowly, "1" bits were read as "0"). Pulling low = switch to output with level 0.
// Only called with interrupts off (session) or from ow_init(): GPIOD->CFGLR is shared with the USB pins.
#define OW_PIN BOARD_ID_PIN                   // PD0 (testboard) or PD4 (PCB), see board.h
#define OW_CFG_MASK (0xfu << (4 * OW_PIN))
#define OW_CFG_IN   ((uint32_t)(GPIO_Speed_In | GPIO_CNF_IN_PUPD) << (4 * OW_PIN))
#define OW_CFG_OUT  ((uint32_t)(GPIO_Speed_10MHz | GPIO_CNF_OUT_OD) << (4 * OW_PIN))
static inline int  ow_high(void) { return (GPIOD->INDR >> OW_PIN) & 1; }

// Complete CFGLR values for "released" and "pulling low", taken once per session (interrupts are off then, so
// the USB code cannot change GPIOD->CFGLR meanwhile). Switching is then a plain register write.
static uint32_t ow_cfgl_in, ow_cfgl_out;
static inline void ow_fast_prepare(void)
{
	uint32_t base = GPIOD->CFGLR & ~OW_CFG_MASK;
	ow_cfgl_in = base | OW_CFG_IN;
	ow_cfgl_out = base | OW_CFG_OUT;
}
static inline void ow_pull_low(void)
{
	GPIOD->BSHR = 1u << (16 + OW_PIN);           // output level 0
	GPIOD->CFGLR = ow_cfgl_out;
}
static inline void ow_release(void)
{
	GPIOD->CFGLR = ow_cfgl_in;
	GPIOD->BSHR = 1u << OW_PIN;                  // input mode: 1 = pull-up
	EXTI->INTFR = 1u << OW_PIN;                  // our own falling edge must not count as a master slot
}

// Falling edges are latched by the EXTI edge detector (flag only, the interrupt stays disabled: the EXTI7_0 vector
// belongs to rv003usb). Polling the flag cannot miss the laptop's sub-microsecond "1" slots. Whether the flag is
// set without the interrupt enabled is checked at start-up (ow_latch_selftest); otherwise the pin is polled.
static uint8_t ow_latch_ok;

#define OW_RESET_MIN_US  400   // master reset is >= 480 us
#define OW_SLOT_TO_US    3000  // max gap between two slots within one command
#define OW_MAX_LOW_US    3000  // low for longer = line stuck / no laptop

enum { OW_ZERO = 0, OW_ONE = 1, OW_TIMEOUT = -1, OW_RESET = -2 };

// How a session ended (same codes as the ESP32 firmware)
enum { END_DONE, END_TIMEOUT, END_RESET, END_MATCH_MISS, END_SEARCH_MISS, END_ROM_ONLY, END_UNKNOWN_ROM,
       END_UNKNOWN_MEM, END_WRITE_IGNORED };

typedef struct __attribute__((packed))
{
	uint16_t reset_us;
	uint8_t  rom_cmd;
	uint8_t  mem_cmd;
	uint16_t addr;
	uint8_t  sent;
	uint8_t  end;
} OwSession;

#define OW_LOG_SIZE 16
static OwSession ow_log[OW_LOG_SIZE];
static uint8_t   ow_log_head, ow_log_count;
static uint32_t  ow_total;
static uint32_t  ow_last_low_ticks;

// Tunable over USB (OP_OW_PARAM), in ticks
static uint32_t  ow_hold_ticks    = 15 * TICKS_PER_US;   // how long we hold the line low to send a 0
static uint32_t  ow_one_max_ticks = 15 * TICKS_PER_US;   // master write slot: low shorter than this = 1

// Slot recorder (diagnostics): fall time and low time of the first slots of the last session, in ticks.
#define OW_REC_MAX 64
static uint16_t  ow_rec_fall[OW_REC_MAX];   // in units of 16 ticks (1/3 us), wraps every 21 ms
static uint16_t  ow_rec_low[OW_REC_MAX];
static uint8_t   ow_rec_n, ow_rec_on;
static uint32_t  ow_falls, ow_long_lows, ow_short_lows;   // diagnostics: edges seen by ow_poll()
static uint16_t  ow_poll_low_us;                         // length of the last low seen by ow_poll()

static void ow_init(void)
{
	RCC->APB2PCENR |= RCC_APB2Periph_GPIOD;
	__disable_irq();
	ow_fast_prepare();
	ow_release();
	__enable_irq();
}

// Tight loop on the pin only: the laptop's "1" write slots are low for less than 0.3 us. The timeout is a plain
// iteration count (one pass is a few cycles, so the real timeout is somewhat shorter than given; not critical).
__attribute__((section(".ramfunc"), noinline)) static int ow_wait_fall(uint32_t timeout_us, uint32_t *t_fall)   // runs from RAM: no flash wait states
{
	uint32_t n = timeout_us * 8;
	if (ow_latch_ok)
	{
		volatile uint32_t *intfr = &EXTI->INTFR;
		while (!(*intfr & (1u << OW_PIN)))
			if (!--n) return 0;
		*t_fall = now();
		*intfr = 1u << OW_PIN;
		return 1;
	}
	const volatile uint32_t *indr = &GPIOD->INDR;
	while (*indr & (1u << OW_PIN))
		if (!--n) return 0;
	*t_fall = now();
	return 1;
}

// Call after usb_setup(): rv003usb overwrites AFIO->EXTICR.
static void ow_latch_selftest(void)
{
	__disable_irq();
	AFIO->EXTICR |= 3u << (OW_PIN * 2);          // EXTI line OW_PIN = port D
	EXTI->FTENR |= 1u << OW_PIN;                 // falling edge, no interrupt (INTENR bit stays 0)
	ow_fast_prepare();
	ow_release();                                // also clears the flag
	ow_pull_low();
	wait_until(now() + us(2));
	// release without clearing the flag
	GPIOD->CFGLR = ow_cfgl_in;
	GPIOD->BSHR = 1u << OW_PIN;
	wait_until(now() + us(5));
	ow_latch_ok = (EXTI->INTFR >> OW_PIN) & 1;
	EXTI->INTFR = 1u << OW_PIN;
	__enable_irq();
}

// Waits for the rising edge. Only tick arithmetic here: RV32EC has no divider, a division costs microseconds.
static int ow_wait_rise(uint32_t t_fall)
{
	const uint32_t lim = us(OW_MAX_LOW_US);
	uint32_t dt;
	while (!ow_high())
		if (now() - t_fall > lim) return OW_TIMEOUT;
	dt = now() - t_fall;
	ow_last_low_ticks = dt;
	if (ow_rec_on && ow_rec_n < OW_REC_MAX)
	{
		ow_rec_fall[ow_rec_n] = (uint16_t)(t_fall >> 4);
		ow_rec_low[ow_rec_n] = dt > 0xFFFFFu ? 0xFFFF : (uint16_t)(dt >> 4);
		ow_rec_n++;
	}
	return dt >= us(OW_RESET_MIN_US) ? OW_RESET : OW_ZERO;
}

// Master write slot: the bit is given by the low time, measured up to the rising edge.
// (A fixed sample point at 30 us missed the next slot when the laptop's "1" slots are shorter than that.)
static int ow_recv_bit(void)
{
	uint32_t tf;
	if (!ow_wait_fall(OW_SLOT_TO_US, &tf)) return OW_TIMEOUT;
	int r = ow_wait_rise(tf);
	if (r != OW_ZERO) return r;
	return ow_last_low_ticks < ow_one_max_ticks ? OW_ONE : OW_ZERO;
}

static int ow_send_bit(int bit)
{
	uint32_t tf;
	if (!ow_wait_fall(OW_SLOT_TO_US, &tf)) return OW_TIMEOUT;
	if (!bit)
	{
		ow_pull_low();
		wait_until(tf + ow_hold_ticks);
		ow_release();
	}
	return ow_wait_rise(tf);
}

static int ow_recv_byte(void)
{
	int v = 0;
	for (int i = 0; i < 8; i++)
	{
		int b = ow_recv_bit();
		if (b < 0) return b;
		if (b) v |= 1 << i;
	}
	return v;
}

static int ow_send_byte(uint8_t v)
{
	for (int i = 0; i < 8; i++, v >>= 1)
	{
		int r = ow_send_bit(v & 1);
		if (r < 0) return r;
	}
	return 0;
}

static void ow_presence(void)
{
	const uint32_t t = now();                    // right after the rising edge of the reset pulse
	wait_until(t + us(20));
	ow_pull_low();
	wait_until(t + us(140));
	ow_release();
	const uint32_t t2 = now();
	while (!ow_high() && now() - t2 < us(300)) {}
}

#define OW_CHECK(expr)                       \
	do {                                     \
		int _r = (expr);                     \
		if (_r == OW_RESET) return END_RESET; \
		if (_r < 0) return END_TIMEOUT;      \
	} while (0)

static int ow_memory_command(OwSession *s, uint8_t cmd)
{
	if (cmd == 0x0F || cmd == 0x55) return END_WRITE_IGNORED;
	if (cmd != 0xF0 && cmd != 0xAA) return END_UNKNOWN_MEM;

	int a1 = ow_recv_byte();
	OW_CHECK(a1);
	int a2 = ow_recv_byte();
	OW_CHECK(a2);
	s->addr = (uint16_t)(a1 | (a2 << 8));

	const int is_mem = cmd == 0xF0;
	const uint8_t *data = is_mem ? id_mem : id_rec.status;
	const uint32_t len = is_mem ? id_mem_len : 8;
	const uint8_t hdr_crc = crc8_table[crc8_table[crc8_table[cmd] ^ (uint8_t)a1] ^ (uint8_t)a2];
	const uint8_t data_crc = s->addr < len ? (is_mem ? id_mem_crc[s->addr] : id_status_crc[s->addr]) : 0;

	OW_CHECK(ow_send_byte(hdr_crc));
	if (s->addr >= len) return END_DONE;
	for (uint32_t i = s->addr; i < len; i++)
	{
		OW_CHECK(ow_send_byte(data[i]));
		if (s->sent < 255) s->sent++;
	}
	OW_CHECK(ow_send_byte(data_crc));
	return END_DONE;
}

static int ow_session(OwSession *s)
{
	ow_presence();
	ow_rec_n = 0;
	ow_rec_on = 1;
	int cmd = ow_recv_byte();
	if (cmd == OW_RESET) return END_RESET;
	if (cmd < 0) return END_TIMEOUT;
	s->rom_cmd = (uint8_t)cmd;

	switch (cmd)
	{
	case 0x33:   // Read ROM
		for (int i = 0; i < 8; i++) OW_CHECK(ow_send_byte(id_rec.rom[i]));
		break;
	case 0xCC:   // Skip ROM
		break;
	case 0x55:   // Match ROM
	{
		int match = 1;
		for (int i = 0; i < 8; i++)
		{
			int b = ow_recv_byte();
			OW_CHECK(b);
			if (b != id_rec.rom[i]) match = 0;
		}
		if (!match) return END_MATCH_MISS;
		break;
	}
	case 0xF0:   // Search ROM
		for (int bit = 0; bit < 64; bit++)
		{
			int b = (id_rec.rom[bit >> 3] >> (bit & 7)) & 1;
			OW_CHECK(ow_send_bit(b));
			OW_CHECK(ow_send_bit(!b));
			int r = ow_recv_bit();
			OW_CHECK(r);
			if ((r == OW_ONE) != b) return END_SEARCH_MISS;
		}
		break;
	default:
		return END_UNKNOWN_ROM;
	}

	int mem = ow_recv_byte();
	if (mem == OW_RESET) return END_RESET;
	if (mem < 0) return END_ROM_ONLY;
	s->mem_cmd = (uint8_t)mem;
	return ow_memory_command(s, s->mem_cmd);
}

static void ow_push_log(const OwSession *s)
{
	ow_log[ow_log_head] = *s;
	ow_log_head = (ow_log_head + 1) % OW_LOG_SIZE;
	if (ow_log_count < OW_LOG_SIZE) ow_log_count++;
	ow_total++;
}

// Called from the main loop. A falling edge after a high line may be a reset: from there on interrupts are off
// (USB pauses) until the session is over, so the microsecond timing is not disturbed.
static uint8_t ow_prev_high;

static void ow_poll(void)
{
	int h = ow_high();
	if (h || !ow_prev_high)
	{
		ow_prev_high = h;
		return;
	}
	ow_prev_high = 0;

	const uint32_t t_fall = now();               // detected late by at most one loop pass / USB interrupt
	__disable_irq();
	ow_fast_prepare();
	ow_falls++;
	int r = ow_wait_rise(t_fall);
	if (r == OW_TIMEOUT) ow_long_lows++;
	else if (r == OW_ZERO) ow_short_lows++;
	ow_poll_low_us = (r == OW_TIMEOUT) ? 0xFFFF : (uint16_t)(ow_last_low_ticks / TICKS_PER_US);
	while (r == OW_RESET)
	{
		OwSession s = {0};
		s.reset_us = (uint16_t)(ow_last_low_ticks > 0xFFFFu * TICKS_PER_US ? 0xFFFF : ow_last_low_ticks / TICKS_PER_US);
		s.end = (uint8_t)ow_session(&s);
		ow_rec_on = 0;
		ow_push_log(&s);
		if (s.end != END_RESET) break;
		r = OW_RESET;                            // the reset was already measured -> next session right away
	}
	__enable_irq();
	ow_prev_high = ow_high();
}

// ---------------------------------------------------------------------------------------------- command handling

// The handlers write their data straight into resp_buf + 5 ("out"). Only 2 KB RAM: no 255-byte stack buffers.
// resp_buf[1] (seq) is cleared before and set last, so the host never takes a half-written response.
#define out (resp_buf + 5)

static void respond(uint8_t status, const void *data, uint32_t len)
{
	if (len > DATA_MAX) len = DATA_MAX;
	if (len && data && data != out) memmove(out, data, len);
	resp_buf[0] = 0xAA;
	resp_buf[2] = cmd_buf[2];
	resp_buf[3] = status;
	resp_buf[4] = (uint8_t)len;
	resp_buf[1] = cmd_buf[1];
}

static void handle_command(void)
{
	const uint8_t op = cmd_buf[2];
	const uint8_t *a = cmd_buf + 3;
	resp_buf[1] = 0;                             // invalidate the old response

	switch (op)
	{
	case OP_INFO:
	{
		char wva[10];                            // "WWWVVVAAA" (mini printf has no %.*s)
		memcpy(wva, id_rec.str + 8, 9);
		wva[9] = 0;
		int n = snprintf((char *)out, DATA_MAX,
		                 "%s (%s) | ID line PD%d=%d | edge latch %s | 1-Wire sessions %d | falls %d (short %d, >3ms %d, last low %d us) | ID %s (%s%s)",
		                 FW_VERSION, BOARD_NAME, OW_PIN, ow_high(), ow_latch_ok ? "EXTI" : "off (pin polling)", (int)ow_total, (int)ow_falls, (int)ow_short_lows, (int)ow_long_lows,
		                 (int)ow_poll_low_us, wva,
		                 id_rec.type ? "DS2502" : "DS2501", (id_rec.flags & 1) ? ", CRC16" : "");
		respond(ST_OK, out, n);
		break;
	}
	case OP_I2C_SCAN:
	{
		int n = 0, st = ST_OK;
		for (uint8_t addr = 0x08; addr < 0x78; addr++)
		{
			int r = i2c_probe(addr);
			if (r == 0) out[n++] = addr;
			else if (r != ST_NACK) { st = r; break; }
		}
		respond(st, out, n);
		break;
	}
	case OP_I2C_READ:
	{
		int n = a[2];
		if (n < 1 || n > DATA_MAX) { respond(ST_BAD_ARG, 0, 0); break; }
		int r = i2c_read(a[0], a[1], out, n);
		respond(r, out, r ? 0 : n);
		break;
	}
	case OP_I2C_WRITE:
	{
		int n = a[2];
		if (n > REPORT_LEN - 6) { respond(ST_BAD_ARG, 0, 0); break; }
		respond(i2c_write(a[0], a[1], a + 3, n), 0, 0);
		break;
	}
	case OP_ID_GET:
		respond(ST_OK, &id_rec, sizeof(id_rec));
		break;
	case OP_ID_SET:
	{
		IdRecord r;
		memcpy(&r, a, sizeof(r));
		r.magic = ID_MAGIC;
		r.sum = record_sum(&r);
		if (r.type > 1) { respond(ST_BAD_ARG, 0, 0); break; }
		if (flash_write_page(&r)) { respond(ST_FLASH, 0, 0); break; }
		id_rec = r;
		id_build();
		respond(ST_OK, &id_rec, sizeof(id_rec));
		break;
	}
	case OP_OW_LOG:
	{
		// total(4), count(1), entries oldest first
		uint32_t n = ow_log_count;
		memcpy(out, (const void *)&ow_total, 4);
		out[4] = (uint8_t)n;
		uint32_t first = (ow_log_head + OW_LOG_SIZE - n) % OW_LOG_SIZE;
		for (uint32_t i = 0; i < n; i++) memcpy(out + 5 + i * sizeof(OwSession), &ow_log[(first + i) % OW_LOG_SIZE], sizeof(OwSession));
		respond(ST_OK, out, 5 + n * sizeof(OwSession));
		break;
	}
	case OP_OW_SLOTS:
	{
		uint32_t n = ow_rec_n;
		if (n > (DATA_MAX - 1) / 4) n = (DATA_MAX - 1) / 4;   // 62 slots fit into one report
		out[0] = (uint8_t)n;
		for (uint32_t i = 0; i < n; i++)
		{
			uint32_t period = i ? ((uint16_t)(ow_rec_fall[i] - ow_rec_fall[i - 1]) * 16u) / TICKS_PER_US : 0;
			uint32_t low = (ow_rec_low[i] * 16u) / TICKS_PER_US;
			out[1 + 4 * i] = period & 0xFF; out[2 + 4 * i] = (period >> 8) & 0xFF;
			out[3 + 4 * i] = low & 0xFF;    out[4 + 4 * i] = (low >> 8) & 0xFF;
		}
		respond(ST_OK, out, 1 + 4 * n);
		break;
	}
	case OP_OW_PARAM:
		if (a[0]) ow_hold_ticks = a[0] * TICKS_PER_US;
		if (a[1]) ow_one_max_ticks = a[1] * TICKS_PER_US;
		out[0] = (uint8_t)(ow_hold_ticks / TICKS_PER_US);
		out[1] = (uint8_t)(ow_one_max_ticks / TICKS_PER_US);
		respond(ST_OK, out, 2);
		break;
	case OP_BOOTLOADER:
		reboot_to_bootloader = 1;
		respond(ST_OK, 0, 0);
		break;
	case OP_OW_CLEAR:
		ow_log_head = ow_log_count = 0;
		ow_total = 0;
		ow_falls = ow_long_lows = ow_short_lows = 0;
		ow_poll_low_us = 0;
		respond(ST_OK, 0, 0);
		break;
	default:
		respond(ST_BAD_OP, 0, 0);
	}
}

// ---------------------------------------------------------------------------------------------- main

int main(void)
{
	SystemInit();
	Delay_Ms(1);                                 // USB re-enumeration after bootloader or reset

	memcpy(&id_rec, (const void *)ID_FLASH_ADDR, sizeof(id_rec));
	if (!id_valid(&id_rec)) id_default(&id_rec);
	id_build();

	ow_init();
	i2c_init();
	usb_setup();
	ow_latch_selftest();

	while (1)
	{
		ow_poll();
		if (cmd_ready)
		{
			handle_command();
			cmd_ready = 0;
		}
		if (reboot_to_bootloader)
		{
			Delay_Ms(100);                       // let the host fetch the response
			// Same as the DALI firmware: BOOT_MODE bit in FLASH->STATR, then software reset -> boot area.
			__disable_irq();
			FLASH->BOOT_MODEKEYR = FLASH_KEY1;
			FLASH->BOOT_MODEKEYR = FLASH_KEY2;
			FLASH->STATR = 1u << 14;
			FLASH->CTLR = CR_LOCK_Set;
			PFIC->SCTLR = 1u << 31;
			while (1) {}
		}
	}
}

// ---------------------------------------------------------------------------------------------- USB callbacks

void usb_handle_user_in_request(struct usb_endpoint *e, uint8_t *scratchpad, int endp, uint32_t sendtok,
                                struct rv003usb_internal *ist)
{
	usb_send_empty(sendtok);                     // only control transfers (feature reports) are used
}

void usb_handle_user_data(struct usb_endpoint *e, int current_endpoint, uint8_t *data, int len,
                          struct rv003usb_internal *ist)
{
	int offset = e->count << 3;
	int torx = e->max_len - offset;
	if (torx > len) torx = len;
	if (torx > 0)
	{
		memcpy(cmd_buf + offset, data, torx);
		e->count++;
		if ((e->count << 3) >= e->max_len) cmd_ready = 1;
	}
}

void usb_handle_hid_get_report_start(struct usb_endpoint *e, int reqLen, uint32_t lValueLSBIndexMSB)
{
	if (reqLen > REPORT_LEN) reqLen = REPORT_LEN;
	e->opaque = resp_buf;
	e->max_len = reqLen;
}

void usb_handle_hid_set_report_start(struct usb_endpoint *e, int reqLen, uint32_t lValueLSBIndexMSB)
{
	if (reqLen > REPORT_LEN) reqLen = REPORT_LEN;
	e->max_len = cmd_ready ? 0 : reqLen;         // previous command still pending -> drop
}

void usb_handle_other_control_message(struct usb_endpoint *e, struct usb_urb *s, struct rv003usb_internal *ist)
{
}
