#include "onewire.h"
#include "board.h"
#include "hw.h"

// The laptop (Inspiron 15 7537) uses 78 us slots: 73 us low for a 0, under 0.3 us low for a 1 or a read slot,
// and only ~5 us between the last address bit and the first read slot. Hence:
//  - bit value from the low time up to the rising edge, no fixed sample point;
//  - the wait loop for the falling edge reads only the pin and runs from RAM (.ramfunc);
//  - tick arithmetic only (RV32EC has no divider);
//  - header CRC from a table, data CRCs precomputed per start address (dell_id_build);
//  - internal pull-up on the ID pin during a session (the laptop's pull-up alone rises too slowly).
// Outside a session the pin is a plain input, so the 1 MOhm pull-down on the PCB shows whether a laptop is there.

#define OW_PIN      BOARD_ID_PIN
#define OW_CFG_MASK (0xfu << (4 * OW_PIN))
#define OW_CFG_IN   ((uint32_t)(GPIO_Speed_In | GPIO_CNF_IN_PUPD) << (4 * OW_PIN))
#define OW_CFG_OUT  ((uint32_t)(GPIO_Speed_10MHz | GPIO_CNF_OUT_OD) << (4 * OW_PIN))
#define OW_CFG_IDLE ((uint32_t)(GPIO_Speed_In | (BOARD_ID_PULLDOWN ? GPIO_CNF_IN_FLOATING : GPIO_CNF_IN_PUPD)) << (4 * OW_PIN))

#define OW_RESET_MIN_US 400    // master reset is >= 480 us (laptop: 614 us)
#define OW_SLOT_TO_US   3000   // max gap between two slots within one command
#define OW_MAX_LOW_US   3000   // low for longer = line stuck / laptop gone
#define OW_HOLD_TICKS   (15 * TICKS_PER_US)   // low time to send a 0
#define OW_ONE_TICKS    (15 * TICKS_PER_US)   // master write slot shorter than this = 1

enum { OW_ZERO = 0, OW_ONE = 1, OW_TIMEOUT = -1, OW_RESET = -2 };
enum { END_DONE, END_TIMEOUT, END_RESET, END_OTHER };

// CRC-8/Maxim lookup table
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
	0x74, 0x2A, 0xC8, 0x96, 0x15, 0x4B, 0xA9, 0xF7, 0xB6, 0xE8, 0x0A, 0x54, 0xD7, 0x89, 0x6B, 0x35,
};

static const DellIdImage *image;
static uint32_t sessions;
static uint32_t last_low_ticks;
static uint8_t prev_high;
static uint32_t cfgl_in, cfgl_out, cfgl_idle;

static inline int line_high(void) { return (GPIOD->INDR >> OW_PIN) & 1; }

// Full CFGLR values, so that switching inside a session is a single register write.
static void prepare_cfg(void)
{
	uint32_t base = GPIOD->CFGLR & ~OW_CFG_MASK;
	cfgl_in = base | OW_CFG_IN;
	cfgl_out = base | OW_CFG_OUT;
	cfgl_idle = base | OW_CFG_IDLE;
}

static inline void pull_low(void)
{
	GPIOD->BSHR = 1u << (16 + OW_PIN);           // output level 0
	GPIOD->CFGLR = cfgl_out;
}

static inline void release(void)                 // input with pull-up
{
	GPIOD->CFGLR = cfgl_in;
	GPIOD->BSHR = 1u << OW_PIN;
}

static inline void idle(void)                    // plain input (PCB) so the pull-down shows "no laptop"
{
	GPIOD->CFGLR = cfgl_idle;
	GPIOD->BSHR = 1u << OW_PIN;                  // pull-up selected if the idle mode is input with pull
}

void ow_init(void)
{
	RCC->APB2PCENR |= RCC_APB2Periph_GPIOD;
	prepare_cfg();
	idle();
	prev_high = line_high();
}

void ow_set_image(const DellIdImage *img) { image = img; }
int ow_line_high(void) { return line_high(); }
uint32_t ow_session_count(void) { return sessions; }

// Tight loop on the pin only, from RAM. The timeout is an iteration count (not exact, not critical).
__attribute__((section(".ramfunc"), noinline)) static int wait_fall(uint32_t timeout_us, uint32_t *t_fall)
{
	uint32_t n = timeout_us * 8;
	const volatile uint32_t *indr = &GPIOD->INDR;
	while (*indr & (1u << OW_PIN))
		if (!--n) return 0;
	*t_fall = now();
	return 1;
}

static int wait_rise(uint32_t t_fall)
{
	const uint32_t lim = us(OW_MAX_LOW_US);
	while (!line_high())
		if (now() - t_fall > lim) return OW_TIMEOUT;
	last_low_ticks = now() - t_fall;
	return last_low_ticks >= us(OW_RESET_MIN_US) ? OW_RESET : OW_ZERO;
}

static int recv_bit(void)
{
	uint32_t tf;
	if (!wait_fall(OW_SLOT_TO_US, &tf)) return OW_TIMEOUT;
	int r = wait_rise(tf);
	if (r != OW_ZERO) return r;
	return last_low_ticks < OW_ONE_TICKS ? OW_ONE : OW_ZERO;
}

static int send_bit(int bit)
{
	uint32_t tf;
	if (!wait_fall(OW_SLOT_TO_US, &tf)) return OW_TIMEOUT;
	if (!bit)
	{
		pull_low();
		wait_until(tf + OW_HOLD_TICKS);
		release();
	}
	return wait_rise(tf);
}

static int recv_byte(void)
{
	int v = 0;
	for (int i = 0; i < 8; i++)
	{
		int b = recv_bit();
		if (b < 0) return b;
		if (b) v |= 1 << i;
	}
	return v;
}

static int send_byte(uint8_t v)
{
	for (int i = 0; i < 8; i++, v >>= 1)
	{
		int r = send_bit(v & 1);
		if (r < 0) return r;
	}
	return 0;
}

static void presence(void)
{
	const uint32_t t = now();                    // right after the rising edge of the reset pulse
	wait_until(t + us(20));
	pull_low();
	wait_until(t + us(140));
	release();
	const uint32_t t2 = now();
	while (!line_high() && now() - t2 < us(300)) {}
}

#define CHECK(expr)                           \
	do {                                      \
		int _r = (expr);                      \
		if (_r == OW_RESET) return END_RESET; \
		if (_r < 0) return END_TIMEOUT;       \
	} while (0)

static int memory_command(const DellIdImage *img, uint8_t cmd)
{
	if (cmd != 0xF0 && cmd != 0xAA) return END_OTHER;   // write commands and 0xC3 are not supported

	int a1 = recv_byte();
	CHECK(a1);
	int a2 = recv_byte();
	CHECK(a2);
	const uint32_t addr = (uint32_t)(a1 | (a2 << 8));

	const int is_mem = cmd == 0xF0;
	const uint8_t *data = is_mem ? img->mem : img->def->status;
	const uint32_t len = is_mem ? img->mem_len : 8;
	const uint8_t hdr_crc = crc8_table[crc8_table[crc8_table[cmd] ^ (uint8_t)a1] ^ (uint8_t)a2];
	const uint8_t data_crc = addr < len ? (is_mem ? img->mem_crc[addr] : img->status_crc[addr]) : 0;

	CHECK(send_byte(hdr_crc));
	if (addr >= len) return END_DONE;
	for (uint32_t i = addr; i < len; i++) CHECK(send_byte(data[i]));
	CHECK(send_byte(data_crc));
	return END_DONE;
}

static int session(const DellIdImage *img)
{
	presence();
	const uint8_t *rom = img->def->rom;
	int cmd = recv_byte();
	if (cmd == OW_RESET) return END_RESET;
	if (cmd < 0) return END_TIMEOUT;

	switch (cmd)
	{
	case 0x33:   // Read ROM
		for (int i = 0; i < 8; i++) CHECK(send_byte(rom[i]));
		break;
	case 0xCC:   // Skip ROM
		break;
	case 0x55:   // Match ROM
	{
		int match = 1;
		for (int i = 0; i < 8; i++)
		{
			int b = recv_byte();
			CHECK(b);
			if (b != rom[i]) match = 0;
		}
		if (!match) return END_OTHER;
		break;
	}
	case 0xF0:   // Search ROM
		for (int bit = 0; bit < 64; bit++)
		{
			int b = (rom[bit >> 3] >> (bit & 7)) & 1;
			CHECK(send_bit(b));
			CHECK(send_bit(!b));
			int r = recv_bit();
			CHECK(r);
			if ((r == OW_ONE) != b) return END_OTHER;
		}
		break;
	default:
		return END_OTHER;
	}

	int mem = recv_byte();
	if (mem == OW_RESET) return END_RESET;
	if (mem < 0) return END_DONE;                // ROM command only
	return memory_command(img, (uint8_t)mem);
}

int ow_poll(void)
{
	int h = line_high();
	if (h || !prev_high)
	{
		prev_high = h;
		return 0;
	}
	prev_high = 0;
	if (!image) return 0;

	// The line fell after being high: maybe a reset. Pull-up on and measure it with interrupts off.
	const uint32_t t_fall = now();
	__disable_irq();
	prepare_cfg();
	release();
	int served = 0;
	int r = wait_rise(t_fall);
	while (r == OW_RESET)
	{
		served = 1;
		sessions++;
		if (session(image) != END_RESET) break;
		r = OW_RESET;                            // the reset was already measured -> next session right away
	}
	idle();
	__enable_irq();
	prev_high = line_high();
	return served;
}
