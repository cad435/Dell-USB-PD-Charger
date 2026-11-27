// Board pin assignment. Select with -DBOARD_PCB (custom board, variant B) or -DBOARD_TESTBOARD (default):
//
//                   Dell ID    D- pull-up switch (DPU)
//   PCB             PD4        PD0
//   Testboard       PD0        PD4       (WCH CH32V003F4P6-R0-1v1 dev board, D+/D- wired to its USB-C jack)
//
// Common to both: USB D+ PD3, D- PD2 | I2C SDA PC1, SCL PC2 (external pull-ups to 3V3) | SWDIO PD1.
#pragma once

#if defined(BOARD_PCB)
#define BOARD_NAME     "pcb"
#define BOARD_ID_PIN   4
#define BOARD_DPU_PIN  0
#else
#define BOARD_NAME     "testboard"
#define BOARD_ID_PIN   0
#define BOARD_DPU_PIN  4
#endif
