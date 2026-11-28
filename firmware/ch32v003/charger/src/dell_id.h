// Dell adapter ID chip images (DS2501 / DS2502), as in the ESP32 firmware (images::w45/w65/w90).
#pragma once
#include <stdint.h>

typedef struct
{
	uint8_t watt;
	uint8_t big;                 // 0 = DS2501 (64 bytes memory), 1 = DS2502 (128 bytes)
	uint8_t crc16;               // CRC-16/ARC of the string stored at offset 40/41
	uint8_t rom[8];
	uint8_t status[8];
	char str[41];                // "DELL00AC<WWW><VVV><AAA><serial 23>"
} DellIdDef;

// Memory image ready for a 1-Wire session: data CRCs precomputed for every start address.
typedef struct
{
	const DellIdDef *def;
	uint8_t mem[128];
	uint8_t mem_len;
	uint8_t mem_crc[128];
	uint8_t status_crc[8];
} DellIdImage;

const DellIdDef *dell_id_for_watt(uint8_t watt);     // 45, 65 or 90, otherwise NULL
void dell_id_build(DellIdImage *img, const DellIdDef *def);
uint8_t crc8_maxim(const uint8_t *d, uint32_t n);
