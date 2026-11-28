// Board pin assignment. Select with -DBOARD_PCB (custom board, variant B) or -DBOARD_TESTBOARD (default):
//
//                   Dell ID    D- pull-up switch (DPU)
//   PCB             PD4        PD0
//   Testboard       PD0        PD4       (WCH CH32V003F4P6-R0-1v1 dev board, D+/D- wired to its USB-C jack)
//
// Common to both: USB D+ PD3, D- PD2 | I2C SDA PC1, SCL PC2 (external pull-ups to 3V3) | SWDIO PD1
//                 | VOUT_EN PC0 (high = 20 V to the plug) | BOOT button PC3 (low = pressed).
// The ID pin is on port D, VOUT_EN and BOOT on port C.
#pragma once

#if defined(BOARD_PCB)
#define BOARD_NAME     "pcb"
#define BOARD_ID_PIN   4
#define BOARD_DPU_PIN  0
// The PCB has 1 MOhm from the ID line to GND: without a laptop the line reads low.
#define BOARD_ID_PULLDOWN 1
#else
#define BOARD_NAME     "testboard"
#define BOARD_ID_PIN   0
#define BOARD_DPU_PIN  4
#define BOARD_ID_PULLDOWN 0
#endif

#define BOARD_VOUT_EN_PIN 0   // PC0
#define BOARD_BOOT_PIN    3   // PC3

// Status LED (port C, high = on). PCB: D1 via R2 1.5k on PC4. D2 on the PCB is driven by the CH224Q's PG pin.
#if defined(BOARD_PCB)
#define BOARD_LED_PIN  4      // PC4
#endif
