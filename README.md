# Dell USB-PD Charger

Power and charge a Dell laptop with the barrel connector (7.4 × 5.0 mm, centre pin) from **any USB-PD charger**,
recognised as a genuine Dell adapter.

Dell laptops read a 1-Wire ID chip in the adapter (centre pin). Third-party adapters without it end up as
"unknown adapter": BIOS warning, throttled CPU, slow or no charging. This project:
- asks the USB-PD charger for **20 V**, and
- emulates the ID chip with the wattage the charger can actually deliver: **45 / 65 / 90 W**.

Tested on a **Dell Inspiron 15 7537**:
- **BIOS:** 45 W, 65 W and 90 W are recognised.
- **Battery:** charges.
- **Chargers:** 45 W and 140 W USB-PD.

## Variants

| | Hardware | Firmware | Status |
|---|---|---|---|
| **A – diagnostic** | [MiniESP32](https://github.com/cad435/MiniESP32) V2.2 PD (ESP32 + CH224Q) | [`firmware/esp32-miniesp32`](firmware/esp32-miniesp32) | working |
| **B – tiny** | custom board with CH32V003 + CH224Q in heat-shrink | [`firmware/ch32v003`](firmware/ch32v003) | bootloader and ID emulation working, product firmware built (untested on the board) |

The diagnostic version runs on WiFi: the HTTP interface shows the PD offer of the charger, switches the output
and logs every ID query of the laptop. It is meant for finding out how a particular laptop behaves.

## The Dell plug

<img src="docs/images/dell-plug.svg" alt="Dell 7.4 x 5.0 mm plug: outer sleeve GND, inner sleeve V+, centre pin ID" width="600">

<img src="docs/images/dell-plug-section.svg" alt="Dell plug, isometric view with the barrel cut open" width="700">

| Contact | Signal |
|---|---|
| outer sleeve | GND |
| inner sleeve | V+ (20 V) |
| centre pin | ID (1-Wire) |

> **Measure before the first use.** Check with a multimeter which wire goes to which contact of your plug, and
> measure the polarity at the plug with the charger connected, before you plug it into the laptop for the first time.
> Cable colours are not standardised.

## How the Dell ID works

The short version (details in [`docs/dell-id-protocol.md`](docs/dell-id-protocol.md)):

- Inside the adapter sits a DS2501/DS2502 1-Wire EPROM. It holds `DELL00AC` + watts + voltage + current + serial number.
- The Inspiron 15 7537 pulls the ID line up to 3.24 V.
- When power appears it sends Skip ROM + Read Memory at **address 8** and reads **only 3 bytes**: the wattage.
- CRC-16, serial number, voltage and current are not checked. Only the 1-Wire header CRC must be correct, and it
  must arrive in time.

Dumps of a genuine 65 W (DS2501) and 90 W (DS2502) adapter: [`docs/dumps`](docs/dumps).

## Repository layout

```
docs/                      protocol notes, adapter dumps, images
firmware/esp32-miniesp32/  variant A: emulator + PD control + WiFi diagnostics (PlatformIO)
firmware/ch32v003/         variant B: USB bootloader, product firmware (charger/)
hardware/                  wiring, cable, current calculation, planned custom board
tools/esp32-id-reader/     reads the ID chip of a genuine Dell adapter (PlatformIO)
```

## Safety

- **20 V on the barrel plug:** the output is only switched on with a valid 20 V PD contract.
- **Never report more watts than the charger delivers.** The laptop sizes its input current from the ID.
  The firmware enforces this.
- **Check the wire colours** of your DC cable with a continuity tester before connecting anything.
- **Use at your own risk.** This is a hobby project, not a certified power supply.

## Credits

- [KivApple/dell-charger-emulator](https://github.com/KivApple/dell-charger-emulator): the original ATtiny85
  emulator of the Dell adapter ID that started this project.
  - The code here is an independent implementation, no code was copied.
- [cad435/MiniESP32](https://github.com/cad435/MiniESP32): the board used for variant A.
- [cad435/CH224Q_Arduino](https://github.com/cad435/CH224Q_Arduino): the CH224Q library.

## License

- Firmware, tools and documentation: [MIT](LICENSE)
- Hardware: [CERN-OHL-P v2](hardware/LICENSE)
