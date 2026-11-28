# Enclosure (V0.1, untested)

> Modelled in [SolidCraft](https://solidcraft.io) ([source](https://github.com/tangency-labs/solidcraft)), a parametric
> CAD app. The `.sc` file is the SolidCraft design: open it there to change the parameters.

Two-part snap-fit case for the V0.1 board, modelled in SolidCraft (`Dell-USB-PD-Adapter_V0.1_Case.sc`: part `PCB`
from the Altium STEP, part `Case` with the bodies `Tray` and `Lid`, fully parametric).

| File | Content |
|---|---|
| `Case_V0.1_Tray.stl`, `Case_V0.1_Lid.stl` | for printing: tray floor down, lid top down |
| `Case_V0.1.step` | both shells |

- **Outside:** 30.3 × 21.1 × 8.3 mm, top and bottom outer edges chamfered 0.6 mm × 45° (`cham`).
- **USB-C:** flush with the front wall, slot-shaped opening (connector + 0.15 mm all round, `usb_c`).
- **Cable:** the rear wall sits directly behind the board. The cable leaves through a Ø4.4 mm U-slot (`cable_d`),
  split between tray and lid.
- **Snap fit:** in the 2 mm joint zone the wall is split lengthwise. The tray's inner lip carries a bead on both long
  sides, which clicks into a groove in the lid's outer skirt.
- **Board mounting:** the board rests on two ledges in the tray. Ribs in the lid press its long edges.
- **Lid holes:**
  - Ø1.5 mm above BOOT and RST, for a pin.
  - Ø1.75 mm above the two LEDs: push a piece of clear filament through as a light pipe. The LEDs are only 1.5 mm
    apart, so the holes are staggered (x 12.0 / 13.5). If the filament does not fit, set `led_d` to 1.8–1.85.
  - Each light-pipe hole continues as a printed sleeve (0.8 mm wall, `pipe_w`) down to 0.3 mm above the 0805 LEDs
    (`led_top` 0.8 mm, `pipe_gap`), so the filament is guided onto the LED. The LEDs in the board STEP are drawn
    1.3 mm tall and show up as a collision.
- **Main parameters:**
  - `c` – board clearance, 0.2 mm
  - `t` – wall, 1.6 mm
  - `gap` – lip/skirt clearance, 0.15 mm
  - `h_top` – space above the board, 3.5 mm (USB-C is the tallest part at 3.16 mm)
  - `h_under` – space below the board, 1.2 mm
  - `bead_r` / `groove_r` – snap bead and groove, 0.4 / 0.45 mm
  - `cable_d` – cable diameter, 4.4 mm
  - `led_d` – light-pipe holes, 1.75 mm
