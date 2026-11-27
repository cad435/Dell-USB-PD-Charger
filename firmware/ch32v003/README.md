# CH32V003 firmware (variant B)

CH32V003 on the custom board: 1-Wire slave for the Dell ID, I²C master for the CH224Q, flashed over USB-C.

| Part | Status |
|---|---|
| `bootloader/`: USB bootloader ([rv003usb](https://github.com/cnlohr/rv003usb)) | working |
| `bridge/`: USB HID ↔ I²C + Dell ID emulation, for testing | working, 7537 shows 90 W |
| Product firmware | not started |

Pins: Dell ID PD4, USB D+ PD3 / D- PD2 / pull-up switch PD0, I²C SDA PC1 / SCL PC2 (10 kΩ pull-ups), SWDIO PD1.

## Build and flash

Two PlatformIO projects (`platform = ch32v`, no framework), each with the environments `pcb` (default) and
`testboard`:

```
cd bootloader && pio run -t upload    # once, WCH-LinkE (SWDIO PD1, GND, 3V3) via wlink
cd bridge && pio run -t upload        # over USB-C through the bootloader
```

- The bootloader runs after power-on and stays active while a PC is connected (USB `1209:b003`). On a charger it
  starts the application after ~225 ms. Uploading the bridge first asks a running bridge to jump there.
- It needs the option byte START_MODE = 1. If it is wrong, flash `bootloader/configurebootloader/configurebootloader.bin`.
- `wlink` may erase the option bytes and disable NRST when it reports "Flash protected"; the same tool fixes that.
- `../pio_sources.py` and `../pio_flags.py` add `board.h`/`third_party` and set the exact compiler flags and link
  order. The bootloader uses all of its 1920 bytes, so the flags matter.
- PC tool for the bridge: `python bridge/dellpd_bridge.py` (`info`, `ch224q`, `id-set --preset 65`, `ow-log`,
  `bootloader`, ...).

## 1-Wire timing

The Inspiron 15 7537 uses 78 µs slots: 73 µs low for a 0, **under 0.3 µs** for a 1 or a read slot, and only ~5 µs
before the first read slot. On a 48 MHz RV32EC that needs:
- the bit value taken from the low time;
- a pin-only wait loop running from RAM;
- no division;
- a CRC lookup table;
- the internal pull-up on the ID pin.

See the comments in `bridge/dellpd_bridge.c`.
