# CH32V003 firmware (planned)

Firmware for the tiny custom board (hardware variant B):
- **CH32V003:** 1-Wire slave for the Dell ID, plus I²C master for the CH224Q.
- **Wattage:** selected from the PD contract, using the same images and rules as the ESP32 version.
- **Timing:** the same as the ESP32 version, see [`docs/dell-id-protocol.md`](../../docs/dell-id-protocol.md).
  At 48 MHz, polling with interrupts disabled is plenty.

Not started yet.
