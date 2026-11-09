# ESP32 ID reader

Dumps the ID chip (DS2501/DS2502) of a genuine Dell power adapter over the serial console.
Any ESP32 board works.

## Wiring

| ESP32 | Dell plug |
|---|---|
| GPIO32 | centre pin (ID) |
| GND | outer sleeve |
| – | inner sleeve (+19.5 V) **never connect** |

- **The adapter must be plugged into mains.** It pulls the ID line up and powers the chip itself. Unpowered,
  the ESP32's internal pull-up is too weak and you get no presence pulse.
- A 4.7 kΩ pull-up to 3.3 V does no harm.
- Measure the ID line voltage of the powered adapter before connecting the GPIO (max. 3.6 V).

## Use

Serial console at 115200 baud. Watch mode is on after reset: plug in the adapter and it is read automatically.

| Command | Function |
|---|---|
| `r` | read everything: ROM ID, memory (64 or 128 bytes by family code), status |
| `w` | watch on/off |
| `l` | line level |
| `pin N` | change the GPIO |
| `t [us]` | diagnostics: reset pulse + edge trace (shows whether a presence pulse comes at all) |

`tools/sercmd.py COM6 "r" 3` sends a command without resetting the board (needs pyserial).

Only read commands are sent (0x33, 0xCC, 0xF0, 0xAA). The OTP memory is never written.

Example dumps: [`docs/dumps`](../../docs/dumps).
