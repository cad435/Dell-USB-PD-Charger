// 1-Wire slave on the Dell ID pin (board.h): emulates a DS2501/DS2502 with a DellIdImage.
// Timing verified on an Inspiron 15 7537 with a dev-board test firmware (see firmware/ch32v003/README.md).
#pragma once
#include <stdint.h>
#include "dell_id.h"

void ow_init(void);
void ow_set_image(const DellIdImage *img);   // NULL = do not answer (no presence pulse)
int ow_line_high(void);                       // current level of the ID line (idle: 1 MOhm pull-down on the PCB)

// Call as often as possible from the main loop. Serves a session completely (interrupts off) when the line
// falls after being high. Returns 1 if a session took place.
int ow_poll(void);
uint32_t ow_session_count(void);
