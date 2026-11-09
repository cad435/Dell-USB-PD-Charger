# Dell adapter ID – what the laptop actually reads

Dell laptops with the barrel connector (7.4 × 5.0 mm and 4.5 × 3.0 mm) identify the power adapter through a
third contact, the centre pin. Behind it sits a Maxim/Dallas 1-Wire EPROM (DS2501 or DS2502) that holds an
ASCII string with wattage, voltage and current. Without a valid answer the laptop treats the adapter as
"unknown". Depending on the model it then warns at boot, throttles the CPU or charges slowly or not at all.

Everything below was measured on a **Dell Inspiron 15 7537** with two genuine Dell adapters (65 W and 90 W).
Other models may behave differently. The ESP32 firmware logs every query, so you can check yours.

## Connector

| Contact | Function |
|---|---|
| outer sleeve | GND |
| inner sleeve | +19.5 V |
| centre pin | ID (1-Wire, open drain) |

- **The laptop pulls the ID line up to 3.24 V** (Inspiron 15 7537). A 3.3 V MCU can be connected directly.
- The laptop only queries the ID when voltage appears on the input, and again after re-plugging.

## ID chip

| Adapter | Chip | Family code | Memory | CRC-16 after the string |
|---|---|---|---|---|
| 65 W | DS2501 | 0x11 | 64 bytes | **none** (FF FF) |
| 90 W | DS2502 | 0x09 | 128 bytes | yes |

Raw dumps: [`dumps/`](dumps).

A genuine adapter only answers while it is **plugged into mains**: it pulls the ID line up and powers the chip
itself. Unpowered, a master with only a weak (ESP32-internal, ~45 kΩ) pull-up gets no presence pulse.

## Memory layout

```
offset  0..3   "DELL"
        4..7   "00AC"                 adapter type
        8..10  "065" / "090" / "045"  watts
       11..13  "195"                  voltage x 0.1 V
       14..16  "033" / "046" / "023"  current x 0.1 A
       17..39  serial number (23 characters, e.g. "CN0Y4M8K7243847728B5A02")
       40..41  CRC-16/ARC over bytes 0..39, LSB first (optional)
       rest    0xFF
```

## What the Inspiron 15 7537 reads

Logged by the ESP32 emulator:

```
reset 606..613 us | Skip ROM (0xCC) | Read Memory (0xF0) @ 0x0008 | 3 data bytes | stop
```

- The laptop starts reading at **address 0x0008**, takes **3 bytes**, i.e. only the wattage (`"065"`), and stops.
- It does **not** read the "DELL" header, voltage, current, serial number or CRC-16. Only the 1-Wire header CRC
  (CRC-8 over command and address) has to be right.
- If the answer is wrong it retries every 0.5 s, gives up after 10 attempts and runs in "unknown adapter" mode.
- The BIOS (Battery Information page) then shows the adapter as 45 W / 65 W / 90 W.

## Timing pitfall for emulators

After the last address bit the laptop starts the read slots for the header CRC **immediately**. An emulator
that calculates the data CRC (over up to 120 bytes) at this moment loses 20 to 30 µs and misses the first
slots. The laptop then sees a wrong header CRC and retries.

The fix used in the ESP32 firmware:
- CRC-8 by lookup table: 3 lookups for the header.
- The data CRC is pre-computed for every possible start address when the image is loaded.
- All bit-level code runs from IRAM with interrupts disabled, polling the line against the CPU cycle counter.

Slave timing used (standard speed):

| | |
|---|---|
| reset detection | low ≥ 400 µs |
| presence | 20 µs after the rising edge, low for 120 µs |
| master write slot | sampled 30 µs after the falling edge |
| sending a 0 | line held low 30 µs from the master's falling edge |
