# ESP32 firmware (MiniESP32 V2.2 PD) – diagnostic version

Turns a [MiniESP32](https://github.com/cad435/MiniESP32) V2.2 PD into a Dell power adapter fed from any USB-PD charger.
- The CH224Q requests 20 V.
- The ESP32 emulates the Dell ID chip on GPIO17.
- Everything is controlled and logged over WiFi, because the USB-C port is taken by the charger.

Wiring: see [`hardware/`](../../hardware).

## Build / flash

PlatformIO (pioarduino 54.03.21, Arduino core 3.2.1):

```
pio run -e usb -t upload      # first time, MiniESP32 connected to a PC
pio run -e ota -t upload      # afterwards over WiFi (dell-pd.local or the IP from /status)
```

On first boot WiFiManager opens the access point **`MiniESP32-DellPD`**. Enter your WiFi there.

## Behaviour

1. The 1-Wire ID emulation starts immediately, independent of WiFi and PD.
2. The CH224Q negotiates PD and requests **20 V**.
3. The ID image is chosen from the current the charger offers at 20 V:

| Current at 20 V | Reported ID |
|---|---|
| ≥ 4.5 A | 90 W (genuine DS2502 dump) |
| ≥ 3.25 A | 65 W (genuine DS2501 dump) |
| ≥ 2.25 A | 45 W |
| less | output locked |

4. **The output (V+) stays off** until it is switched on via `/out?on=1`.
   - Refused if not at 20 V, without an active PD contract, or if the ID would report more than the charger can
     deliver. `force=1` overrides the last check.
   - Switched off again on: voltage change, ID change, OTA update, loss of the PD contract.
5. The LED is on while the output is on and flashes on every 1-Wire query.

## HTTP interface (plain text)

| URL | Function |
|---|---|
| `/status` | PD state, source PDOs, ID image, output, last 1-Wire queries |
| `/log[?clear=1]` | event log + all 1-Wire queries |
| `/pd?v=5\|9\|12\|15\|20` | request a voltage (output goes off first) |
| `/out?on=1\|0[&force=1]` | output on/off |
| `/id?w=auto\|45\|65\|90` | select the ID image |
| `/read` | read a real ID chip on GPIO17 as 1-Wire master (genuine adapter must be in mains) |
| `/reboot` | restart |

Example log after plugging in an Inspiron 15 7537:

```
Recent 1-Wire queries (time s | reset us | ROM | memory @addr | read | result):
      10.4 |  609 | CC | F0 @0008 |   3 "090"          | ok, laptop done after 3 bytes
```

## Tested

Inspiron 15 7537 with a 45 W and a 140 W USB-PD charger. The BIOS shows 45 W / 65 W / 90 W, and the battery charges.

## Robustness

- **Noise on the ID line:** with the laptop unplugged, only the weak internal pull-up holds the ID line, and an
  open cable can pick up noise. If more than 500 stray edges arrive within 100 ms, the pin interrupt is muted for
  20 ms. The count shows up in `/status` as "noise mutes". An external 10 kΩ pull-up from GPIO17 to 3.3 V
  keeps the line quiet in the first place.
- **Loop watchdog:** if the loop task stops for 10 s, the ESP32 restarts. The reset reason is logged at boot.
- **Library version:** needs `CH224Q_Arduino` ≥ 0.0.8. In 0.0.7, `getMaxCurrent_mA()` returned garbage from the
  second call on.
