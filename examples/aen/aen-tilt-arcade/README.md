# aen-tilt-arcade -- Riftrunner

A small tilt-steered arcade game on the RK055HDMIPI4MA0 720x1280 portrait
panel, for an E1M-AEN SoM (M55-HE) on the E1M-EVK. It is the SDK's small
example of the portable display API together with a motion sensor.

> **Not yet run on a board.** It builds for the E1M-AEN803 and E1M-AEN801
> M55-HE, and its hardware-free rules are tested on `native_sim`. Nothing below
> about what you see or how it steers has been confirmed by running it; see
> [What to check on the board](#what-to-check-on-the-board).

## The game

A triangular craft (the "skiff") sits near the bottom of the screen. Roll the
board left or right to steer it. Orange diamonds ("shards") fall from the top,
faster as the score grows; touching one ends the run. Yellow dots ("motes")
add 10 points each, shown as a green bar across the top. A run that ends pauses
for 1.5 s and restarts. The panel's touch controller is not used (#2199).

## What it shows

- **Portable display API.** Every pixel goes through `<alp/display.h>`
  (`alp_display_open`, `alp_display_get_caps`, `alp_display_blit`,
  `alp_display_clear`).
- **Dirty rectangles.** A full RGB565 frame is 1,843,200 bytes, too much to
  write every tick, so each sprite (at most 28x28) is erased where it was and
  drawn where it is now.
- **Tilt from the carrier BMI323** (U13 on the E1M-EVK, not on the SoM) through
  `<alp/chips/bmi323.h>` over `<alp/peripheral.h>` I2C, with a dead zone and a
  low-pass filter, in Q8 fixed point.
- **Works without the sensor.** If the BMI323 does not answer, the skiff steers
  itself ("attract mode").

The rules that need no hardware are in [`src/riftrunner_logic.h`](src/riftrunner_logic.h),
tested by `tests/zephyr/chips/src/test_riftrunner_logic.c`.

## Hardware needed

- E1M-AEN803 (or E1M-AEN801) SoM on the E1M-EVK. The display chain has not
  been run on an E1M-AEN801 since its scan-out fix
  ([display support matrix](../../../docs/display-support-matrix.md)).
- RK055HDMIPI4MA0 panel on connector J6. `CMakeLists.txt` adds the
  `e1m_evk_rk055hdmipi4ma0` shield.
- The E1M-EVK's BMI323 at I2C address `0x68`. Carriers from before the 2026W36
  batch have it at `0x69` (`metadata/boards/e1m-evk.yaml`); the game then runs
  in attract mode.

## Build and run

```sh
tan build --project examples/aen/aen-tilt-arcade \
  --board alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he
```

See [Build without a `board.yaml`](../README.md#build-without-a-boardyaml) for
the workspace setup and the build directory. For the E1M-AEN801 use
`alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he`.

The overlay links the image for ITCM (no MRAM partition), so it is loaded as a
J-Link RAM-run, like [`aen-dsi-display`](../aen-dsi-display/). The console is
the RAM console: read `ram_console_buf` over SWD. Read it soon after the start:
the 8192-byte buffer wraps, and after some minutes the boot lines are lost.

## What to check on the board

1. **The panel starts.** The console shows `display: 720x1280 RGB565` and the
   screen shows the game. `alp_display_open()` also succeeds when the panel
   itself did not start. `panel: init attempt <n>/6 -> <error>` lines (#2199)
   show a failed start, but having none does not prove the panel started: an
   absent panel still reports init success
   ([display support matrix](../../../docs/display-support-matrix.md), row 1).
   If the screen stays dark, check the panel on J6 and run
   [`aen-dsi-display`](../aen-dsi-display/), which does a DCS read from the
   panel.
2. **The sensor is used.** No `falling back to attract mode` line, and the
   periodic line ends in `steer=tilt`.
3. **Direction.** Hold the board with the panel upright in front of you. Roll
   it left: the skiff must go left. Roll it right: it must go right. The sign
   comes from a measurement recorded for `aen-trace-runner` (on an E1M-AEN803
   on the E1M-EVK, BMI323 x is positive for a tilt to the left), not from a run
   of this game. If it is reversed, set
   `RR_TILT_STEER_SIGN` to `1` in `src/riftrunner_logic.h` and report it. If the
   skiff answers to tipping the board forward or back instead of rolling it, x
   is the wrong axis for this orientation.
4. **Level means still.** With the board held level the skiff stops, also after
   a long tilt to either side.
5. **No redraw leftovers.** After a minute there are no trails or holes on the
   screen, around the skiff, or along the score bar.
6. **Flicker and speed.** The app writes into the framebuffer being scanned
   out, so note any flicker. Note the printed `fps=` value (the loop is paced
   to about 30) and whether full-width travel feels too slow.
