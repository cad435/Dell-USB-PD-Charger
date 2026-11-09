# Hardware

## Variant A – MiniESP32 V2.2 PD (diagnostic version)

The [MiniESP32](https://github.com/cad435/MiniESP32) V2.2 PD already has everything needed:
- **CH224Q** USB-PD sink, controlled via I²C
- **switched V+ output:** P-MOSFET, enabled by GPIO18
- free GPIOs for the ID line

Firmware: [`firmware/esp32-miniesp32`](../firmware/esp32-miniesp32).

### Wiring

| MiniESP32 | Dell plug |
|---|---|
| V+ (switched PD output) | inner sleeve (+19.5 V) |
| GND | outer sleeve |
| GPIO17 | centre pin (ID) |

- **Do not use GPIO0** for the ID line. On the MiniESP32 it carries the boot button with C8 = 100 nF and a 10 kΩ pull-up.
  That RC (1 ms) swallows the 1-Wire slots, and GPIO0 is a strapping pin. GPIO16 or GPIO17 are free.
- The laptop pulls the ID line up to 3.24 V (Inspiron 15 7537), so the GPIO can be connected directly.
  A 100 Ω series resistor is optional protection.
- **Solder the V+ wire to the header.** At 90 W the laptop may draw up to ~4.5 A. A Dupont/jumper socket gets warm at that current.

### Current path at 4.5 A (90 W ID)

Q1 = WSD30L68DN33 (P-MOSFET, 30 V):
- D4 (15 V zener) clamps the gate to V_GS ≈ −15 V.
- Datasheet: R_DS(on) ≤ 7.8 mΩ at −10 V.

```
P  = I² × R_DS(on)  = 4.5² × 7.8 mΩ  = 0.16 W   (hot, ×1.5: 0.24 W)
ΔT = P × R_θJA      = 0.24 W × 60…120 K/W ≈ 14…29 K
```

The copper is not a limit either:
- USB-C → plane: 2 × 12 mil necks of only 0.25 mm length.
- FET → output pin: a 50 mil × 2.5 mm stub.

Together this is ≈ 1.2 mΩ, a few mW of loss, and less than 1 K temperature rise.

### Cable

You need a Dell DC cable with a 7.4 × 5.0 mm plug **including the centre pin** (3 wires). Example:
[AliExpress 4000233407275](https://www.aliexpress.com/item/4000233407275.html)

![Dell DC plug cable with 3 wires](../docs/images/dell-dc-cable.png)

- **Check the wire colours with a continuity tester**, they differ between batches.
- Connect the ID wire only after V+ and GND are identified.

## Variant B – custom board (planned)

A tiny board that fits into heat-shrink tubing between the USB-C cable and the Dell plug:
- **CH224Q:** USB-PD sink that requests 20 V and reads the source capabilities.
- **CH32V003:** emulates the ID chip and picks the wattage from the PD contract.
- **P-MOSFET** output switch: enabled only after a valid 20 V contract.

## License

The hardware in this folder is licensed under the [CERN-OHL-P v2](LICENSE).
