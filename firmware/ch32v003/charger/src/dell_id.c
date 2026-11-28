#include "dell_id.h"
#include <string.h>

// Taken from two genuine Dell adapters (docs/dumps) and a 45 W example string.
static const DellIdDef ids[] = {
	{90, 1, 1, {0x09, 0x57, 0xE7, 0x55, 0x1B, 0x00, 0x00, 0x3E}, {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00},
	 "DELL00AC090195046CN0Y4M8K7243847728B5A02"},
	{65, 0, 0, {0x11, 0xB1, 0xF2, 0x7F, 0x09, 0x00, 0x00, 0x6F}, {0x4D, 0x7F, 0x7F, 0xE8, 0x03, 0x24, 0xFF, 0xDF},
	 "DELL00AC065195033CN01XRN14866126E5OOGA01"},
	{45, 1, 1, {0x09, 0x52, 0x8D, 0xED, 0x65, 0x00, 0x00, 0xEF}, {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00},
	 "DELL00AC045195023CN0CDF577243865Q27F2A05"},
};

const DellIdDef *dell_id_for_watt(uint8_t watt)
{
	for (unsigned i = 0; i < sizeof(ids) / sizeof(ids[0]); i++)
		if (ids[i].watt == watt) return &ids[i];
	return 0;
}

uint8_t crc8_maxim(const uint8_t *d, uint32_t n)
{
	uint8_t crc = 0;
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

void dell_id_build(DellIdImage *img, const DellIdDef *def)
{
	img->def = def;
	img->mem_len = def->big ? 128 : 64;
	memset(img->mem, 0xFF, sizeof(img->mem));
	memcpy(img->mem, def->str, 40);
	if (def->crc16)
	{
		uint16_t c = crc16_arc(img->mem, 40);
		img->mem[40] = c & 0xFF;
		img->mem[41] = c >> 8;
	}
	for (uint32_t a = 0; a < img->mem_len; a++) img->mem_crc[a] = crc8_maxim(img->mem + a, img->mem_len - a);
	for (uint32_t a = 0; a < 8; a++) img->status_crc[a] = crc8_maxim(def->status + a, 8 - a);
}
