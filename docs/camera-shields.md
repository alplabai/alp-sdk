# Raspberry-Pi-style CSI-2 camera shields

Four sensors ship here: OV5647 and OV9281 are fully bench-verified; IMX296
is Stage A + Stage B bench-verified -- I2C identity, CSI-2 streaming, a
full 1456x1088 RAW10 frame (Stage A) and a 1280x960 ROI crop (Stage B,
runs 294/295), the ISP-Pico data path (Stage B, run 297), auto-exposure
(Stage B, runs 309/310), and continuous MJPEG streaming through
`examples/connectivity/camera-mjpeg-stream` (Stage B, runs 313/314: 61
fps encode, up to 28.3 fps delivered to one client). IMX296 colour
(AWB/CCM) is NOT calibrated -- every IMX296 build falls through to the
stock ARX3A0 defaults -- and fast-trigger mode is added but unbenched;
see the driver section below. Issue #2287 also changed the shared CPI
driver's buffer-starvation-pause behaviour (now an ISP-driven re-arm
instead of a CPI-only pause that used to cycle the CSI-2 endpoint/sensor,
fixed after a mid-frame-corruption bug found in runs 304-310); this
applies to OV5647 and OV9281 too, but is bench-verified on IMX296 only --
re-bench on OV5647/OV9281 is pending. IMX335 (issue #2327) is
bench-verified for raw capture ONLY -- 6/6 consecutive clean 1296x972 RAW10
frames (bench runs 316-331), 0 CSI/IPI errors on the kept frame (the discarded first frame of each start reports one `SEQ_FRAME_FATAL`, status `0x1`); frame rate, ISP/AE/colour,
and the sensor's full-resolution mode are all UNVERIFIED; see the driver
section below. IMX219 (Raspberry Pi Camera Module 2, issue #3245) is not one
of the four: it uses an upstream Zephyr shield and driver with three upstream
fixes carried as one patch, **builds only, and has not been tested on
hardware**.

## Supported camera modules

| Module | Sensor | Shield | Interface / lanes | Modes | Status |
|---|---|---|---|---|---|
| InnoMaker CAM-OV9281 | OV9281 (1 Mpx global-shutter mono) | `innomaker_cam_ov9281` | MIPI CSI-2 D-PHY, 2 lanes | 640x400 GREY8 @100 fps; 1280x720 GREY8 @50 fps; 1280x800 GREY8 @~100 fps | **Bench-verified** on an E1M-AEN803 on the E1M-EVK (J5), 2026-09-21: all three modes stream live frames, each at its configured rate (measured 60-frame bursts: 640x400 ~100 fps, 1280x720 ~50 fps, 1280x800 ~100 fps); the sensor test pattern is verified in all three modes. CPI starvation-pause behaviour changed AGAIN by issue #2287 Stage B after this bench (re-arm responsibility moved to the ISP's own bottom half, after a mid-frame-corruption bug found in runs 304-310 -- see the IMX296 row above and the driver section below) -- re-bench on this sensor pending. |
| RPi Camera Module 1 | OV5647 (5 Mpx raw Bayer) | `raspberry_pi_camera_module_1` | MIPI CSI-2 D-PHY, 2 lanes | up to 2592x1944 SBGGR8/SBGGR10P; 640x480 is a full-array subsampled+binned mode at 15 fps by default, not a crop (default format before any `set_format()` is now 640x480 SBGGR10P, not 2592x1944) | **Bench-verified (run 52, RAW10 640x480)** on an E1M-AEN803 on the E1M-EVK (J5), 2026-09-22: `PHY_FATAL` 7712 -> 0, `capture ALP_OK`, 60 frames at 15.96 fps (see the driver section below). Needed the J5 pin-11 pull-up rework -- [`docs/boards/e1m-evk.md`](boards/e1m-evk.md) -- to answer on I2C at all, and a PLL + MIPI-TX pad-drive divergence in the driver the earlier BLOCKED finding misdiagnosed as a module hardware fault. **Run 61 (2026-09-22, current)** replaced runs 56/58/60's Alif-derived 640x480/common-init mix with register values taken as hardware facts from the RPi/OmniVision reference driver (raspberrypi/linux branch rpi-6.6.y, `drivers/media/i2c/ov5647.c`): column fixed-pattern noise fell from 6-8 LSB (3.7-5.9% of signal) with the runs 56/58/60 mix to 1.0-1.5 LSB (~1.1% of signal) with the reference set, in the same dark lab at the same 0.51 s x15.5 gain exposure -- the visible vertical stripes runs 56/58/60 left in are gone; which specific register difference caused that is NOT ESTABLISHED (see the driver section). **Run 62 bench-verified the COMMITTED driver itself** (77/77 registers matched, zero CSI errors) and the maintainer confirmed a host-demosaiced render of the captured frame is the correct image (BGGR, unmirrored). **Run 62 also caught a pre-merge regression**, introduced earlier in this same unreleased PR chain by the run-61 PLL retarget and fixed before merge (never shipped): booting into the full-resolution crop had made the driver's own default 15 fps unreachable at boot, silently settling on 10 fps for every later 640x480 open too; `ov5647_init()` now boots straight into 640x480, where 15 fps is reachable. **Run 63 re-verified the committed fix** (VTS `0x0833`, `fps_x100=1501`, 77/0 register mismatches, column FPN unchanged) and its review, by mutation-testing the fix-up, found three further real behaviour bugs in this same PR (all fixed, all pre-merge, none shipped): the frame rate could still stick at a prior mode's clamped value after a LATER format change (distinct from the boot-time issue above); `ov5647_set_mode_regs()`'s whole-byte writes to `0x3820`/`0x3821` silently undid `VIDEO_CID_HFLIP`/`VIDEO_CID_VFLIP` on every format change; and the crop path's AEC band step reused the binned mode's line counts, capping banding-mode AEC at roughly 502 lines on a 1944-line crop (a calculation, not a bench measurement of actual under-exposure). **A round-4 review then found the fix for the first of those three had its own regression** (fixed, pre-merge, never shipped): the fix stored only the requested frame rate's denominator, silently turning a numerator-!=-1 request (e.g. the shape Zephyr's own `video frmival` shell command sends) into a different rate on the next format change; fixed by storing the whole requested `struct video_frmival`, written only after the rate is actually applied. The SAME round also replaced the crop path's byte-for-byte-copied mainline band-step values with values scaled to this driver's own (different) line time -- still BENCH-UNVERIFIED, not run on hardware -- and made `get_format()` report that `VIDEO_CID_HFLIP`/`VIDEO_CID_VFLIP` shift the Bayer colour order (no NEW register writes, but an API contract change: only the default (unflipped) SBGGR order is bench/maintainer-verified; the three flipped orders `get_format()` now reports are derived from the RPi/OmniVision reference's own flip-to-code mapping, not bench-checked on this module). **A round-5 review of that fix then found `set_format()` could not accept back what `get_format()` had just reported** (a `get_format()` -> `set_format()` round trip failed with `-ENOTSUP`, since `set_format()` still only matched the two base fourccs): fixed by mapping a flip-shifted request back to its base fourcc before validating, and reporting the flip-shifted fourcc back on success; also fixed the same round: `set_frmival()` could echo a request it never applied when no candidate rate was within reach, and the crop path's max-bands registers (`0x3a0d`/`0x3a0e`) were pinned to the 2592x1944 crop's own VTS for every crop size (see the driver section below for both). RAW10 only; RAW8 (SBGGR8) is unverified. CPI starvation-pause behaviour changed AGAIN by issue #2287 Stage B after this bench (re-arm responsibility moved to the ISP's own bottom half, after a mid-frame-corruption bug found in runs 304-310 -- see the IMX296 row above and the driver section below) -- re-bench on this sensor pending. |
| INNO-MAKER CAM-IMX296RAW-TRIGGER | IMX296LQR-C (1.58 Mpx global-shutter colour) | `raspberry_pi_global_shutter_camera` | MIPI CSI-2 D-PHY, **1 lane** | 1456x1088 SRGGB10P full-frame (one fixed mode, 60.3 fps datasheet rate); 1280x960 SRGGB10P ROI crop (Stage B, same 60.3 fps, `VMAX` unchanged) | **Stage A + Stage B bench-verified** (issue #2287, E1M-AEN803 2026W36-0001, E1M-EVK, `csi_i2c` = I2C1 @ 0x49011000). Stage A: I2C identity (run 229 -- CCI 0x1A, undocumented `SENSOR_INFO` `0x3148`/`0x3149` reads `0x4A00`), CSI-2 streaming, a full 1456x1088 RAW10 frame through `<alp/camera.h>` (run 292, mean 61.19, 0.98 correlation against diag control run 293) -- both dim, ~1 code above black; a follow-up exposure/lighting pass is open. Stage B: the 1280x960 ROI crop (runs 294/295, 0.91 correlation against an offset crop of the full-frame capture), the ISP-Pico data path (run 297, `SRGGB10P` -> ISP-Pico -> YUV420, 0.83 correlation against the pre-ISP raw frame -- image quality/colour NOT verified, no IMX296 AWB/CCM table exists), auto-exposure through the ISP-Pico AE library (runs 309/310, converging correctly after the CPI-rearm fix below), and continuous MJPEG streaming via `examples/connectivity/camera-mjpeg-stream` (runs 312-314: 61 fps encode, 0 fail, up to 28.3 fps / 885 KB/s delivered to one client). See `changelog.d/2287.md` for the full bench history. Fast-trigger mode (below) is added but UNBENCHED. `SHS` < 14 in ROI mode (the datasheet's own tabulated frame-rate floor vs. this driver's fixed `VMAX`) is an open discrepancy -- see the driver section below. |
| INNO-MAKER CAM-IMX335-5MP | IMX335 (5.0 Mpx colour, rolling shutter) | `innomaker_cam_imx335` | MIPI CSI-2 D-PHY, 2 lanes | 1296x972 SRGGB10P 2x2-binned (example default, requested explicitly -- driver boots at native 2592x1944) | **Bench-verified for raw capture ONLY** (issue #2327, bench runs 316-331, E1M-AEN803 2026W36-0001, E1M-EVK). 6/6 consecutive clean 1296x972 RAW10 raw captures (run 330): 0 CSI CRC errors, 0 IPI-fatal events on the kept frame (the discarded first frame of each start shows one `SEQ_FRAME_FATAL`, status `0x1`), correct stride, no overrun. Driver: upstream Zephyr v4.4.1 `drivers/video/imx335.c` (`CONFIG_VIDEO_IMX335`), reused as-is, with two repo patches (`zephyr/patches/zephyr/0004-imx335-2lane-link-freq-and-binning.patch` fixing three real driver defects, and `zephyr/patches/zephyr/0006-imx335-wait-for-sensor-after-power-up.patch` polling the first register write for up to 1 s so a cold power-up no longer NACKs `0x3000` and leaves the sensor NOT_READY) -- see the driver section below. Also builds for M55-HP (E1M-AEN803 HP bench-verified 2026-10-09; E1M-AEN401 HP compile-only). Frame rate/fps AT THE SENSOR, colour/AWB/CCM, and the sensor's full-resolution mode remain UNVERIFIED; do not claim otherwise. Stage B (issue #2327) adds ISP-Pico + AE + `camera-mjpeg-stream` support, bench-verified runs 332-334 (AE converges, 1280x960 ISP crop correct, MJPEG streaming at an app-reported 30 fps / ~773 KB/s) -- see this doc's own Stage B section for exactly what remains unverified. |
| Raspberry Pi Camera Module 2 | IMX219 (8 Mpx colour) | `raspberry_pi_camera_module_2` (upstream Zephyr) | MIPI CSI-2 D-PHY, 2 lanes | 640x480 RAW10 in the first-light example (centred crop of 3280x2464) | **Builds only; not tested on hardware.** Upstream driver plus three upstream fixes in one patch; reports SRGGB10P (RGGB) -- see the IMX219 section below. |
E1M-AEN hw_rev r2 (2626-R2)'s camera-connector revision needs a P/N-crossing
adapter regardless of which module is used: each differential pair's N and P
pins are swapped -- 2↔3 (D0), 5↔6 (D1), 8↔9 (CLK); everything else —
grounds, power, control — stays straight. This crossing is for J5's 15-pin
RPi connector only. See the OV9281 driver section below and
[`docs/boards/e1m-evk.md`](boards/e1m-evk.md)'s Camera section for the full
adapter note.

Four board-agnostic Zephyr shields under `zephyr/boards/shields/` carry
Raspberry-Pi-style 15-pin MIPI CSI-2 camera modules. None of the four
know about any specific carrier or SoM — each just wires its sensor's
`fixed-clock` + endpoint onto the upstream RPi camera shield label contract
(`chosen zephyr,camera`, `&csi_interface`, `&csi_ep_in`, `&csi_i2c`; see
upstream `boards/shields/raspberry_pi_camera_module_2`). A separate carrier
connector shield (owned outside this set, e.g. the E1M-EVK's
`e1m_evk_rpi_csi`) supplies those labels. Zephyr's own
`raspberry_pi_camera_module_2` (IMX219) follows the same contract; it is an
additional upstream shield, not one of these four (see its section below).

| Shield | Sensor | Module oscillator | CCI address | Data lanes |
|---|---|---|---|---|
| `raspberry_pi_camera_module_1` | OV5647 (5 Mpx raw Bayer) | 25 MHz | 0x36 | 2 |
| `innomaker_cam_ov9281` | OV9281 (1 Mpx global-shutter mono) | 24 MHz | 0x60 | 2 |
| `raspberry_pi_global_shutter_camera` | IMX296LQR-C (1.58 Mpx global-shutter colour) | 54 MHz | 0x1A | 1 |
| `innomaker_cam_imx335` | IMX335 (5.0 Mpx colour, rolling shutter) | 24 MHz | 0x1A | 2 |

## Build command form

```sh
west build -b <board> -- -DSHIELD="e1m_evk_rpi_csi raspberry_pi_camera_module_1"
west build -b <board> -- -DSHIELD="e1m_evk_rpi_csi innomaker_cam_ov9281"
west build -b <board> -- -DSHIELD="e1m_evk_rpi_csi raspberry_pi_global_shutter_camera"
```

(carrier connector shield first, camera shield second).

You normally do not write that by hand: declare the module in `board.yaml`
(`cameras: [{ connector: CAM0, module: innomaker_cam_ov9281 }]`) and the
build plan emits the same `-DSHIELD=` for the core that owns the camera (`cameras[].core`, or the one core whose OS the connector supports) -- carrier shield
from the board preset's `camera_connectors.CAM0.zephyr_shields`, camera shield
from the module's `zephyr_shield:` -- or `ALP_CAMERA_CAM<n>` for a Linux core.
See [board-config-schema.md](board-config-schema.md#cameras-and-camera_connectors-camera-modules)
and `tests/fixtures/cameras-select/board.yaml`.  A hand-written
`-DSHIELD` still works (and is what the twister scenarios use).

## Driver: OV5647 (`zephyr/drivers/video/ov5647.c`)

ADR 0017 Tier-1 -- an **upstream-PENDING backport** of open upstream PR
zephyrproject-rtos/zephyr#119301 @ `d81b1f630ee0f5078de6e3a47e7bc1b3613424c2`,
carried verbatim (Apache-2.0) because it is not yet in the pinned Zephyr
v4.4.1 base. Delete the driver, its Kconfig, and its binding the moment the
Zephyr pin advances past a revision containing that PR -- see the file
header for the exact retirement steps and
[ADR 0017](adr/0017-alp-sdk-over-the-vendor-sdk.md).

Modes: SBGGR8 / SBGGR10P raw Bayer, any 4-pixel-aligned resolution up to
2592x1944, MIPI CSI-2 D-PHY, 2 data lanes, 6-27 MHz XVCLK. Controls:
auto/manual gain, auto/manual exposure, H/V flip, test pattern, pixel rate.

**No `pwdn-gpios`**: the upstream binding treats it as optional (not
`required: true`), and the E1M-EVK's 15-pin RPi camera connector carries no
PWDN GPIO line to wire it to — the shield overlay omits the property rather
than faking a GPIO, and the driver compiles the PWDN code path out entirely
when no instance declares it.

**Bench-verified, run 52 (2026-09-22, an E1M-AEN803 serial 2026W36-0001 on
an E1M-EVK hw_rev 2626-r2, RAW10 640x480).** `PHY_FATAL` went 7712 -> 0,
`alp_camera_open` returned `ALP_OK`, and 60 frames captured at 15.96 fps
(3758 ms for 60 frames), `CAM_FRAME_ADDR` advancing `0x02000080` ->
`0x020960c0`, frame buffer md5 `61cdf7a021584f4bfaa2ae282c7b2256` with
every pre-fill byte overwritten (`a5=0/614400`). The InnoMaker CAM-OV5647
module still needs the pull-up rework described in
[`docs/boards/e1m-evk.md`](boards/e1m-evk.md) before it answers on I2C at
all; that part of the earlier BLOCKED write-up was correct and unchanged.

An earlier bench run (2026-09-22, before run 52) reached only
`alp_camera_open` failing at `ALP_ERR_TIMEOUT` with `E: D-PHY not locked
to Stop-state. PHY status - 0x00010000 DPHY ID: 0`. That `PHY status`
field is `CSI_PHY_RX` (`0x49033048`), the register the driver's log line
prints; `CSI_PHY_STOPSTATE` (`0x4903304c`) reached only `0x00000001`
(bit0 `STOPSTATEDATA_0`), with bit1 (`DATA_1`) and bit16 (`CLK`) never
asserting. **Neither register discriminates a broken link from a
working one on its own**: `CSI_PHY_RX` and `CSI_PHY_STOPSTATE` both read
byte-identically at every capture point in the failing run and in the
working run 52 -- do not use either as a bring-up gate by itself.

**Root cause, corrected: the driver programs NO PLL and no MIPI-TX
pad-drive registers, not a hardware fault in the module.** This
retracts the "fault in the module under test" conclusion previously
published here and in issue #2248 -- the module is healthy. With no PLL
write, the sensor free-ran on its OV5647 power-on defaults: `0x3035` =
`0x11` is PLL system divider 1, giving VCO 875 MHz / sysdiv 1 = 875
Mbps/lane and a 175 MHz pixel clock, while the receiver had been binned
`{450 MHz, 0x16}` from the driver's own declared `pixel_rate` of
83333333 (416.67 Mbps) -- a 2.1x mismatch, producing `ERRSOTSYNCHS` on
both data lanes on every burst while the clock lane still locked (a
clock lane locks far outside the range a data lane can sync SoT in).
Separately, `0x3017` (LP TX pad drive) was also left at its power-on
default, too low to bring `CLOCK` and `DATA_1` to Stop state on this
receiver -- bench-bisected on the same module: reset `0x10` -> no lane
reaches Stop state; `pgm_lptx = 01` -> `DATA_0` only; `10` -> `+DATA_1`;
`11` -> `+CLK`, reaching `CSI_PHY_STOPSTATE` = `0x00010003` (all three
lanes) with `0x3017` = `0xf0`. That bisection is what the earlier write-up
above measured as "`DATA_0` reads 50/50 while `DATA_1` and `CLK` read
0/50" and misread as a module fault: it was the pre-fix driver's `0x3017`
power-on value, not the silicon.

Fixing this in-tree is an AUTHORIZED divergence from the verbatim-backport
rule in `zephyr/drivers/video/ov5647.c`'s header (a second one, alongside
the earlier lane-park fix) -- which is why that header now carries a
retirement warning covering BOTH fixes: when the Zephyr pin advances to a
revision containing zephyrproject-rtos/zephyr#119301, confirm both are
present upstream BEFORE deleting the vendored copy, or the deletion
silently reintroduces one or both bugs.

1. **FIXED (issue #2248) -- the driver never performed mainline's LP-11
   park.** Mainline's `ov5647_power_on()` calls `ov5647_stream_stop()`
   under the comment "Stream off to coax lanes into LP-11 state"; the
   vendored driver only ever wrote `0x0100`. In software standby this
   part presents no LP-11 at all (`CSI_PHY_STOPSTATE` = `0x00000000`), so
   on a receiver that gates on Stop-state before stream start -- as this
   one does -- even a healthy OV5647 could not open. `ov5647_init()` now
   leaves the sensor parked and `set_stream()` unparks and re-parks
   around streaming, with `0x0100` = `0x01` written FIRST. `ov5647_set_fmt()`
   also drops to standby before its register writes and re-parks
   afterwards, and `ov5647_lane_park()`'s error paths make a best-effort
   drop back to standby rather than leaving the sensor streaming
   mid-sequence.
2. **FIXED (issue #2248, bench run 52) -- the PLL and MIPI-TX pad-drive
   registers were never programmed.** Eight registers (`0x3017 0x3035
   0x3036 0x3037 0x303c 0x301c 0x301d 0x3106`) are now written in
   `ov5647_init_regs[]`, in software standby immediately after the
   `0x0103` software reset and before the lane park -- the PLL dividers
   latch at that reset, not on standby exit, so the same writes issued
   after the park update the register file without moving the running
   PLL (a bench run 51 mistake). `0x3017` = `0xf0`
   (`pgm_lptx` = 3, max) is a deliberate divergence from mainline's
   `0xe0` (`pgm_lptx` = 2): mainline's value never brings the clock lane
   to Stop state, which mainline's own receiver does not gate on but ours
   does. `0xf0` is pinned at maximum drive strength with **no
   characterised margin** against overdrive -- narrowing it needs bench
   time this run did not spend. Which of the eight registers are
   individually load-bearing is **not established**; only `0x3017` is
   independently bisected above. `0x4837` (PCLK period) stays at its
   power-on `0x15` (mainline writes `0x19` for this PLL); on the safe
   side at whatever bit rate the currently-programmed PLL gives (see
   item 4 below for the CURRENT value -- this item only fixed that a
   PLL was written at all, not which one).
   **AT THE TIME (run 52), the specific values matched mainline's
   full-resolution constants**: `0x3037` = `0x03` (prediv 3), `0x3036` =
   `0x69` (multiplier 105), `0x3035` = `0x21` (sysdiv 2) -> VCO 875 MHz /
   sysdiv 2 = 437.5 Mbps/lane, matching mainline's declared `link_freq`
   218750000 (DDR half-rate) for the full-resolution mode. **SUPERSEDED
   by run 61** (item 4 below): the multiplier is now 70 (`0x3036` =
   `0x46`), matched to mainline's 640x480 10bpp table instead, since
   640x480 is the mode this driver actually ships -- do not read `0x69`
   or 437.5 Mbps as the current value; see item 4 for the current PLL.
3. **`OV5647_PIXEL_RATE` corrected, not "disproven".** A previous note
   here said the claim that `PIXEL_RATE = XVCLK * 10 / 3` = 83333333
   understated the link rate was investigated and DISPROVEN, and that a
   follow-up correction to a PLL-derived 175000000 was reverted for
   doubling the programmed frame length. That conclusion is now itself
   retracted: the 175000000 figure was actually right about the
   power-on link rate, and "it doubled the programmed VTS" was the
   correct *consequence* of a doubled pixel clock, not evidence against
   it. The real defect was that the PLL was never WRITTEN to match
   either number. `OV5647_PIXEL_RATE` derives from the same
   `OV5647_PLL_PREDIV` / `OV5647_PLL_MULT` / `OV5647_PLL_SYS_DIV`
   constants item 2 programs into the sensor -- **AT THE TIME (run 52)
   this gave 87500000 at 25 MHz XVCLK, matching mainline's full-
   resolution `pixel_rate`; SUPERSEDED by run 61's PLL correction (item
   4), which gives the CURRENT value 58333333.** `TIMING_VTS` is now
   derived per the ACTIVE mode's HTS, not one constant -- see item 4;
   `ov5647_enum_frmival()` still behaves sanely, just narrowing which of
   the fixed frame rates are reachable at a given height and HTS.
   **8-bit is still not bench-verified**: this derivation is fixed at
   10bpp (the only bench-proven bpp); `cfg->pixel_rate` is a single
   DT-derived constant, not re-derived per selected format, so selecting
   `VIDEO_PIX_FMT_SBGGR8` (8bpp) still reports the RAW10 value against
   `video_get_csi_link_freq()`'s fallback, which would need 72916666
   (291.67 Mbps * 2 / 8, the CURRENT PLL) at the same PLL to be correct
   for that format -- flagged, not fixed, pending a bench measurement of
   the 8-bit path.
4. **FIXED (issue #2248, bench runs 56/58/60/61/62 -- run 61 is
   current, source of truth) -- 640x480 was a heavy telephoto crop, not
   the sensor's real 640x480 mode, and the driver never wrote the
   common analog/BLC/AEC registers the reference driver writes for
   every mode.** The driver's 640x480 was a 648x488 1:1 centre crop --
   roughly 25% of the array width -- not the full-array
   subsampled+binned 640x480 mode. The register VALUES are taken as
   hardware facts from the RPi/OmniVision reference driver:
   raspberrypi/linux branch rpi-6.6.y, `drivers/media/i2c/ov5647.c`,
   `ov5647_common_regs[]` and `ov5647_640x480_10bpp[]` (GPL-2.0 -- this
   file copies no source text from that driver, only numeric register
   addresses/values). Run 61 ran those tables closely but NOT
   byte-identically: `0x0100`/`0x0103` are owned by this driver's own
   reset/park sequence, not the table; the table's `0x3017` = `0xe0`
   was written but this driver's re-park step then overwrote it to OUR
   `0xf0` before streaming (see items 1/2 above), so the stream always
   started with `0xf0`; `0x3503` was left to the app's own exposure
   control rather than the table's `0x03`; and `0x4800` used this
   driver's park/stream-on sequence value (`0x04`), not the table's
   `0x34`. Run 61 streamed clean: "[stg] 75 regs 0 failed", MFR start
   `ALP_OK`, zero `E:` lines / CSI fatals, frame CRC-matched against a
   real scene. The CSI-2 receiver's hsfrequency bin 20 (`{300, 0x14}`)
   is CONFIGURATION, not evidence: it is computed from our own declared
   `VIDEO_CID_PIXEL_RATE` via `video_get_csi_link_freq()`, so it follows
   from what we DECLARED regardless of what the silicon's real PLL is
   doing, and is not cited here as independent confirmation. The actual
   evidence is that runs 61/62/63 (below) streamed with ZERO CSI fatals
   while the receiver was configured for that bin -- a genuine
   PLL/bin mismatch shows up as `ERRSOTSYNCHS` or `PHY_FATAL` (the same
   failure signature item 2 above bisected), not silent success. Clean
   streaming at a configuration is the evidence, not the configuration
   itself.
   **Run 62 bench-verified the COMMITTED driver itself**, not a
   modified bench app: the test app wrote no mode registers and read
   back 77 registers against the reference, 0 mismatches; it streamed
   with zero `E:` lines; column fixed-pattern noise matched run 61
   plane by plane (1.65 / 1.19 / 1.18 / 0.97 LSB, ~1.1% of signal). The
   maintainer then viewed a host-demosaiced colour render of the run-62
   frame and **CONFIRMED it is the correct image**: orientation
   `0x3821 = 0x01` / `0x3820 = 0x41` (see below) is unmirrored and
   correct, Bayer order BGGR, green channels diagonal and equal
   (107.2 / 106.8) -- maintainer-confirmed on run 62's actual rendered
   frame, not inferred from register semantics alone.
   Alif's own OV5647 table for this exact silicon (Alif Ensemble
   CMSIS-DFP package "AlifSemiconductor.Ensemble",
   `components/Source/OV5647_camera_sensor.c:118-136`, package v2.1.0)
   is a **variant** of the same reference, not an independent source:
   it shares most analog/BLC/AEC values with the reference but diverges
   at `0x3821` (Alif's `0x07` vs the reference's `0x01` -- bits[2:1] of
   `0x3821` are this driver's horizontal-mirror mask, NOT "analog
   timing") and writes a DIFFERENT ISP-enable set (`0x5000=0x06,
   0x5001=0x01, 0x5002=0x41, 0x5003=0x08, 0x5a00=0x08` -- the reference
   and this driver write only `0x5000`/`0x5003`/`0x5a00`).
   **WHICH of runs 56/58/60's several changes vs runs 61/62 (PLL, HTS,
   `0x3821`, the ISP-enable set, and `0x3000..0x3002`) actually caused
   the visible vertical stripes runs 56/58/60 bench-proved as "clean"
   is NOT ESTABLISHED** -- run 61 changed all of them together against
   the reference, not one at a time. (Runs 56/58/60 ran Alif's
   `0x3821 = 0x07` on `OV5647_PLL_MULT = 105`, the SAME PLL run 52
   originally fixed -- not run 61's corrected 70 -- so the stripes
   cannot be attributed to a PLL/`0x3821` interaction specifically
   without more bisection than this investigation did.) What runs
   61/62 DO establish is the outcome: the reference register set,
   applied together, streams clean with the column-FPN numbers below;
   that is the basis for shipping it, not a claim about which single
   register mattered most.
   Run 61's 640x480 register set: full-array window (unchanged from
   runs 56/60), output size 640x480, subsample `0x3814`/`0x3815` =
   `0x35`, binning-enable `0x3820` = `0x41` with `0x3821` = `0x01` (NOT
   runs 56/58/60's `0x07`), binned-mode analog
   `0x3612`/`0x3618`/`0x3708`/`0x3709` = `0x59`/`0x00`/`0x64`/`0x52`
   (unchanged), the 50/60 Hz AEC band step `0x3a08`/`0x3a09`/`0x3a0a`/
   `0x3a0b`/`0x3a0d`/`0x3a0e` and `0x4004` (issue #2248 fix-up round 3:
   moved out of the common init into this per-mode block -- the band
   step is in LINES, which depends on line time/HTS, so a value correct
   for this mode's HTS is wrong for the crop path's; `0x3a08` moved for
   the same reason even though its value happens to be `0x01` either
   way), and a **per-mode line length**, `0x380c`/`0x380d` = `0x073c`
   (1852, the reference value) -- the crop path keeps the driver's own
   bench-proven `2700` (run 52) instead of mainline's full-resolution
   `2844`, which is unverified here.
   `ov5647_set_mode_regs()` picks this full-FOV binned set for exactly
   640x480 and keeps the existing centred crop for every other size --
   but the crop path now also explicitly re-asserts the 1:1
   subsample/binning/analog/HTS values (`0x3814`/`0x3815` = `0x11`,
   `0x3820`/`0x3821` = `0x40`/`0x00`, `2700`, mainline's
   full-resolution analog values `0x3612`/`0x3618`/`0x3708`/`0x3709` =
   `0x5b`/`0x04`/`0x64`/`0x12`, cited from mainline and
   BENCH-UNVERIFIED on this module) **and the crop path's OWN AEC band
   step**, LINE-TIME-SCALED from mainline's full-resolution table (issue
   #2248 fix-up round 4: round 3 first reused the VGA band-step numbers
   as a placeholder on the crop path, a claimed-but-not-measured
   calculation put that around 502 lines on a 1944-line crop; a LATER
   pass within round 3 replaced them with mainline's full-resolution
   values byte-for-byte, which was STILL wrong -- mainline's
   `ov5647_2592x1944_10bpp[]` line counts
   (`0x3a08`/`0x3a09`/`0x3a0a`/`0x3a0b`/`0x3a0d`/`0x3a0e`/`0x4004`
   = `0x01`/`0x28`/`0x00`/`0xf6`/`0x08`/`0x06`/`0x04`) assume mainline's
   own 32.51us line (HTS 2844 / pixel_rate 87500000), not this driver's
   46.29us crop-path line (`OV5647_HTS_CROP` 2700 / `OV5647_PIXEL_RATE`
   58333333) -- a line count copied across a different line time
   represents the WRONG real-time AC period. Scaled by the line-time
   ratio instead: `0x3a08`/`0x3a09` = `0x00`/`0xd0` (208 lines),
   `0x3a0a`/`0x3a0b` = `0x00`/`0xad` (173 lines), `0x3a0d`/`0x3a0e` =
   `0x0b`/`0x09` (recomputed via the reference's own floor(VTS/band)
   rule, shown here for the 2592x1944 crop), `0x4004` unchanged at
   `0x04`; see `ov5647_set_mode_regs()`'s block comment in `ov5647.c`
   for the full arithmetic. This scaling is still BENCH-UNVERIFIED on
   this module (mainline validates its own line counts at HTS 2844 on
   its own PLL; this driver runs a different HTS and PLL).
   **Round 5** fixed `0x3a0d`/`0x3a0e` themselves being pinned to the
   2592x1944 crop's own minimum-blanking VTS for every crop size --
   a smaller crop (e.g. 1280x960, minimum-blanking VTS ~984) got the
   same 11/9-band figures as the 1944-line crop even though
   `11 * 173 = 1903` and `9 * 208 = 1872` both exceed its
   minimum-blanking VTS. Now computed per mode from the requested height's
   own minimum-blanking VTS (`floor(VTS/band)`, floored at 1 band).
   **Orientation (maintainer-confirmed, run 62):** `0x3821` bits[2:1]
   are this driver's existing horizontal-mirror mask; `0x01`
   (reference) vs `0x07` (Alif's variant) produced a LEFT-RIGHT-MIRRORED
   scene on the bench at `0x07` -- `0x01` is correct and unmirrored, as
   confirmed by the maintainer's review of a host-demosaiced run-62
   frame (BGGR, greens diagonal and equal). Per the RPi driver,
   `0x3821 = 0x01` with `0x3820 = 0x41` is its hflip=1/vflip=0
   configuration -- RPi's own `hflip` ctrl sense is INVERTED relative to
   what "unmirrored" suggests here: their driver reports `hflip=1` for
   the register state that is, on this silicon, the CORRECT unmirrored
   orientation, not literally flipped. `0x3821 = 0x01` is paired with
   `MEDIA_BUS_FMT_SBGGR10_1X10` -- matching this driver's advertised
   SBGGR formats.
   **Ordering trap (bench run 54, unchanged):** binning is only
   coherent with the full-array window -- run 54 applied the binning
   registers and then let `ov5647_set_window()` rewrite the window to
   the crop, and the sensor emitted short lines against a 640-pixel
   frame declaration; the CSI host raised "Fatal Interrupt due to
   mismatch of Frame Start and Frame End" on VC0 44 times in 2 s and
   delivered nothing. The window, output size, subsample, binning,
   line-length AND AEC-band-step registers are always written as one
   coherent set per mode.
   **Common init (run 61, verified as shipped by run 62):** register
   VALUES match runs 56/58/60's Alif-derived block for most addresses,
   but the SOURCE is now the reference's `ov5647_common_regs[]`, minus
   `0x0100`/`0x0103` (park/reset), minus `0x3017` (kept at OUR `0xf0`,
   see items 1/2 above), minus `0x3503` (left to this driver's own
   exposure-control logic), and minus the mode-specific AEC band-step
   registers (moved to the per-mode block above). UNLIKE runs 56/58/60,
   it **includes** the reference's ISP block enables `0x5000 = 0x06`,
   `0x5003 = 0x08`, `0x5a00 = 0x08` -- run 61 streamed clean with them.
   Run 58's CSI "incorrect frame sequence" fatals, previously blamed on
   ISP enables as a category, actually came from Alif's DIFFERENT ISP
   set specifically, which additionally writes `0x5001`/`0x5002` and
   (in runs 56/58/60's now-superseded BLC section) `0x4050`/`0x4051` --
   none of those four are in the reference table and none are written
   here; do not add them back.
   `OV5647_EXPOSURE_DEFAULT` (unchanged by run 61) still moves from
   `0x20` (2 lines -- effectively a closed shutter for a
   manual-exposure user) to `0x0FFF` (~256 lines), matching the order
   of magnitude of Alif's own shipped default (~`0x000FFF`) for this
   silicon; the AEC gain/limit registers themselves are left unchanged.
   **Low light**: at the default 15 fps VTS in a dark lab the AEC
   railed at both its limits (502 lines, gain at ceiling) and a real
   image needed ~16000 lines (0.49 s) -- a scene limitation, not a
   driver bug.
5. **PRE-MERGE REGRESSION, caught before merge (issue #2248, bench run
   62) -- never shipped.** The run-61 PLL retarget (item 4,
   `OV5647_PLL_MULT` 105 -> 70) lowered `cfg->pixel_rate` from 87500000
   to 58333333 within this same unreleased PR chain, which silently
   broke booting into the full-resolution crop
   (`OV5647_FULL_WIDTH`/`HEIGHT`, this driver's boot format at the
   time): the driver's own default 15 fps became unreachable at that
   height -- HTS 2700 now needs VTS 1440, below `1944 + 24 = 1968`,
   where the pre-run-61 `pixel_rate` had made it reachable. Zephyr's
   `video_closest_frmival()` stops enumerating at the first unreachable
   (sorted-ascending) rate, so it never even looked past 10 fps. This
   was never released: bench run 62 caught it before merge, in the same
   fix-up pass that also moved the boot format to 640x480 (a genuine,
   independent improvement -- 640x480 is this driver's real,
   bench-proven default mode, item 4), where 15 fps IS reachable (VTS
   2099/`0x0833` >= `480 + 24`). A caller that explicitly switches to a
   full-resolution crop still gets a valid, if lower, rate -- HTS 2700
   genuinely cannot sustain 15 fps at 1944 lines; that is a real
   PLL/line-time limit, not a bug.
6. **MAJOR BUG, fixed by bench run 63's review, before merge -- the
   frame rate could still stick after a LATER format change**, distinct
   from item 5's boot-time issue. `ov5647_set_fmt()` fed
   `data->frmrate` (the last EFFECTIVE, possibly clamped, rate) back in
   as the new request on every format change: `set_format(2592x1944)`
   clamps to 10 fps (HTS 2700 can't sustain 15 fps at that height), and
   a LATER `set_format(640x480)` inherited that clamped 10 rather than
   re-requesting 15, even though 640x480 can reach it fine. Fixed with
   a new `data->requested_frmival` field (originally `requested_frmrate`,
   a bare denominator -- widened to the whole `struct video_frmival` in
   the round-4 fix below, see that paragraph), set only by
   `ov5647_set_frmival()` (default `{1, 15}`) to the request the caller
   actually asked for, which `ov5647_set_fmt()` now re-requests on every
   format change instead of the clamped `data->frmrate`.
7. **MAJOR BUG, fixed by bench run 63's review, before merge -- format
   changes silently undid the flip controls.** `ov5647_set_mode_regs()`
   writes `0x3820`/`0x3821` as whole bytes (item 4), which wiped
   `OV5647_TC_REG20_VFLIP`/`OV5647_TC_REG21_MIRROR` bits a caller had
   set via `VIDEO_CID_VFLIP`/`VIDEO_CID_HFLIP`, while the ctrl itself
   kept reporting the value the caller set -- ctrl and hardware silently
   diverged. Fixed by re-applying both ctrls right after
   `ov5647_set_mode_regs()` inside `ov5647_set_fmt()`. With both ctrls
   at their defaults (unset), the mode bytes are unaffected -- they
   already equal exactly the maintainer-confirmed orientation
   (`0x3820`/`0x3821` = `0x41`/`0x01`, item 4), so the fix merges in
   zero extra bits in the common case.

Run 63 re-verified the committed fix from item 5 (VTS `0x0833`,
`fps_x100=1501`, 77/0 register mismatches, column FPN unchanged from
run 62) and its review mutation-tested the driver, finding THREE further
real behaviour bugs in this same PR (all fixed, all pre-merge, none ever
shipped): items 6 and 7 above, plus the crop path's AEC band step
reusing the binned mode's line counts (see item 4's crop-path paragraph
above) -- capping banding-mode AEC at a CALCULATED (not bench-measured)
~502 lines on a 1944-line crop.

**A round-4 review of that fix-up found two more issues, both fixed
before merge, neither ever shipped.** First, the item-6 fix itself had a
regression: it stored only the requested frame rate's DENOMINATOR, so a
request whose numerator is not 1 (the shape Zephyr's own `video frmival`
shell command sends) silently turned into a different rate on the next
format change; fixed by storing the caller's whole `struct
video_frmival`. Second, the crop-path band-step values item 4's
paragraph now describes were themselves still wrong when first
"fixed": copying mainline's full-resolution line counts byte-for-byte
ignores that this driver's crop path runs a DIFFERENT line time than
mainline's reference; fixed by scaling those line counts to this
driver's own line time (see item 4's paragraph for the arithmetic;
still BENCH-UNVERIFIED). The round-4 review also newly documented (not
a register-write change) that the flip ctrls shift the Bayer colour
order and made `get_format()` report it -- see item 7's mechanism and
the module table above.

**A round-5 review of the round-4 flip-order fix found three more
issues, all fixed before merge, none ever shipped.** First, `get_format()`
now reporting a flip-shifted fourcc meant `set_format()` had to accept it
back too -- a `get_format()` -> `set_format()` round trip (or any caller,
e.g. `video_alif.c`'s `alif_cam_get_fmt()`, re-submitting exactly what
`get_format()` returned) failed with `-ENOTSUP`, since `set_format()`
still only matched the two base fourccs; fixed by mapping a flip-shifted
request back to its base fourcc before validating, and reporting the
flip-shifted fourcc back on success, matching `get_format()`. Second, a
pre-existing gap in `set_frmival()`: when no candidate rate was within
reach of the request, it could echo the raw request back instead of the
rate it actually programmed; fixed to always report the applied rate.
Third, item 4's crop-path max-bands registers (`0x3a0d`/`0x3a0e`) were
pinned to the 2592x1944 crop's own minimum-blanking VTS for every crop
size, overstating what a smaller crop (e.g. 1280x960) can actually hold;
fixed to compute per mode from the requested height, same as the
line-time-scaled band step above.

**A round-6 review found `set_format()` only restored the caller's requested pixelformat on
the `video_format_caps_index()` failure path, a nit found before merge, never shipped.** Every
LATER failure inside `set_format()` -- the mode-select/PLL-bit-mode I2C writes,
`ov5647_set_mode_regs()`, the hflip/vflip re-apply, `set_frmival()`, the lane re-park -- ran
after the round-5 flip-shifted-to-base remap and returned with `fmt->pixelformat` still holding
that internal BASE fourcc, not the caller's original (possibly flip-shifted) request. Fixed: every
failure path now restores through one shared error-exit point instead of only the one `-ENOTSUP`
return. Also added: a RAW8 (`SGBRG8`) `get_format()` -> `set_format()` round trip alongside the
existing RAW10 one, and restore coverage for an unsupported fourcc, an unsupported size, and (the
case that actually distinguishes "restored" from "never touched", since the remap is a no-op at
the default unflipped state) an unsupported size on a flip-shifted request.

**A flip ctrl set after `set_format()` does not, by itself, update what
downstream consumers think the Bayer order is:** the CPI/ISP stages
cache the format they were last told about (`video_alif.c`'s
`current_format`, `isp_pico.c`'s `port_fmt`), not the sensor's live flip
state, and the sensor's own `set_fmt()` returns `-EBUSY` while streaming
-- so a caller must set `VIDEO_CID_HFLIP`/`VIDEO_CID_VFLIP` BEFORE
`set_format()`, or re-run `set_format()` on the ISP input afterwards, to
propagate a flip-shifted colour order downstream.

**Raw-frame stripes are not a bug.** What looks like banding/noise in a
raw capture viewed as greyscale is (a) the Bayer colour-filter mosaic
itself (the OV5647 is a colour Bayer sensor; the driver delivers RAW10
BGGR, and demosaic/colour reconstruction is a downstream ISP job -- see
run 62's maintainer-confirmed colour render above), and (b) column
fixed-pattern noise that scales with analog gain. With the run-61/62/63
reference register set this measures roughly 1.0-1.5 LSB standard
deviation (~1.1% of signal, plane mean ~107) at x15.5 gain in a dark
lab at 0.51 s exposure -- down from 6-8 LSB (3.7-5.9% of signal) with
runs 56/58/60's Alif-derived mix under the same conditions; run 63
re-measured the committed driver and found the column FPN unchanged
from run 62. WHICH specific register
difference (of several changed together in run 61) caused that
reduction is NOT ESTABLISHED -- see item 4 above. Both figures are
normal sensor behaviour in kind -- column fixed-pattern noise that
scales with gain -- and only become visually dominant at high gain in
low light; neither indicates a driver defect, but the magnitude is
register-set-dependent, which is why run 61 replaced runs 56/58/60's
mix outright rather than patching it further.

## Driver: OV9281 (`zephyr/drivers/video/ov9281.c`)

ADR 0017 Tier-1.5 (third-party permissive port) -- a **port** of the
Apache-2.0 Espressif `esp-video-components` `esp_cam_sensor/sensors/ov9281`
driver onto the upstream Zephyr v4.4 video API, keeping Espressif's register
addresses/values/init tables verbatim, plus one Alp-derived 1280x800 table
(see the driver's file header). **BENCH-VERIFIED 2026-09-21** on an
E1M-AEN803 on the E1M-EVK: live GREY8 frames captured and CRC-verified via
an SWD dump in all three modes over the `innomaker_cam_ov9281` shield on J5
-- a 60-frame wall-clock burst per mode measured 640x400 ~100 fps, 1280x720
~50 fps and 1280x800 ~100 fps, each at its configured rate, and the sensor
test pattern was verified in all three modes. See the file header for the
source commit and retirement note, and the "Amendment (2026-09-18)" section
of [ADR 0017](adr/0017-alp-sdk-over-the-vendor-sdk.md) for why this is
Tier-1.5 and not Tier-2 (Tier-2 names the opt-in Alif vendor-SDK fork
specifically, which this driver never touches).

**Requires a P/N-crossing adapter on this SoM/EVK combination.** E1M-AEN
hw_rev r2 (2626-R2)'s camera connector wiring currently swaps the P and N
wires of all three MIPI CSI-2 differential pairs (clock lane and both data
lanes) relative to the EVK, so a camera plugged straight into J5 never
synchronizes: the D-PHY leaves Stop-state and the sensor still answers its
I2C probe, but no frame ever arrives. J4, the mux's other 34-pin MIPI B2B
input, shares the same SoM pads and is expected to be affected too, but has
not been bench-tested. A short adapter that crosses J5's camera-connector
pins 2↔3, 5↔6 and 8↔9 (every other pin, including the four grounds and the
power/control pins, stays straight) fixes it -- match lane lengths given
the 800 Mbit/s/lane rate. This is what the OV9281 bench pass above used;
expect the same fix to be needed for any other MIPI camera on this SoM
revision.

Modes: three, all `GREY` (RAW8 mono), MIPI CSI-2 D-PHY, 2 data lanes,
24 MHz XVCLK. Two are Espressif's: 1280x720 @ 50 fps and 640x400 @ 100 fps.
The third, 1280x800 @ ~100 fps (the sensor's full array), is Alp-authored --
derived from the 1280x720 table; see the file header and the derivation
comment on `ov9281_mode_1280x800_100fps_regs` for exactly what changed and
why. All three are bench-verified above, each running at its configured
rate. No RAW10 mode is invented. Controls: exposure, analogue gain
(112-step discrete LUT), test pattern, pixel rate, link frequency.

This is the *streaming* OV9281 driver. A separate portable chip-ID stub,
`chips/ov9281/ov9281.c` (`metadata/chips/ov9281.yaml`, `driver_status: stub`,
advertises up to 1280x800), exists only for the SDK's chip-manifest/backend
scaffolding and does not stream frames -- see that manifest's `notes:` field.

## Driver: IMX296 (`zephyr/drivers/video/imx296.c`)

ADR-0017-ADJACENT -- **authored from the Sony IMX296 datasheet**, not ported
from any existing driver: no permissive-licence IMX296 driver exists
anywhere to consume (not in upstream Zephyr v4.4.1, hal_alif, or Espressif
esp_cam_sensor; Linux's and libcamera's are GPL/LGPL, not consumable under
this project's licence). Linux's imx296.c was used strictly as a
REGISTER-NAME reference for a handful of names this datasheet leaves
unnamed (e.g. `SENSOR_INFO`, `0x3148`) -- no code, text or table from it
was copied into this driver. Every register address, value and per-INCK
table in the driver is independently cited to a datasheet section/table in
the comment above it. See the file header for the retirement note and
[ADR 0017](adr/0017-alp-sdk-over-the-vendor-sdk.md).

**STAGE A BENCH-VERIFIED (issue #2287, E1M-AEN803 2026W36-0001, E1M-EVK,
`csi_i2c` = I2C1 @ `0x49011000`).** I2C identity (bench run 229, an
INNO-MAKER CAM-IMX296RAW-TRIGGER module, the colour IMX296LQR-C variant):
- The module answers its I2C probe at CCI address `0x1A`.
- At reset, `STANDBY` (`0x3000`) = `0x01` and `XMSTA` (`0x300A`) = `0x01`
  -- both match the datasheet's documented POR defaults exactly.
- After cancelling standby, `SENSOR_INFO` (`0x3148`/`0x3149`, a 16-bit
  little-endian value) reads `0x4A00`. This register is **undocumented in
  the public preliminary datasheet**: its I2C bank (`0x31xx`, listed in the
  datasheet as "Chip ID = 03h") has every register in that bank replaced
  with "Please refer to the other register map file for the register that
  has not been described" -- no name, bit map or description is given
  anywhere in the datasheet for `0x3148`/`0x3149`. The driver treats the
  whole 16-bit value as an opaque identity signature rather than a
  documented, bit-decoded chip-ID register, and gates `imx296_init()` on it
  reading back exactly `0x4A00` (`IMX296_SENSOR_INFO_LQR_COLOUR`) -- see
  the register's comment in `imx296.c` for why the individual "model"/
  "mono" bit positions are NOT claimed: 0x4A00 is the only silicon sample
  this driver has ever seen, and a second bench pass against a mono
  IMX296LLR module would be needed to isolate which bit(s) actually vary
  between the two variants.
- The module's on-board EEPROM (address `0x50`) ACKs but reads back blank
  (`0xFF`). A second responder at `0x37` also ACKs and is unidentified --
  neither is used by this driver.

CSI-2 streaming and capture (later bench passes, same silicon): the sensor
streams once `XMSTA` starts master-mode free-run, and the DW CSI-2 host
captures full 1456x1088 frames -- see below for the D-PHY, data-lane and
IPI-timing work that took the pipeline from "no IPI line at all" to a
captured frame, and the buffer-starvation/init-period/SHS-init-write fixes
that took a captured-but-corrupted/flat-black frame to a real one. **Bench
run 292** (single capture, evening light, gain 0) is the current
bench-of-record: mean pixel value 61.19, max 108, a clean close with no IPI
errors in the console and no mod-4-column RAW10 byte-phase-slip pattern;
its 8x8-block correlation against diag control run 293 (`SHS`=14 written
directly, same light) is 0.98. Both runs are still dim -- about 1 code
above black (60) under this bench's evening light -- confirming the
register writes and capture pipeline now agree and produce a real (if
faint) image, not yet a well-exposed one.

This is why the D-PHY opt-out below exists in the first place: unlike
OV5647 (issue #2248, `ov5647_lane_park()`), this datasheet documents no
register that forces the CSI-2 CLOCK lane to Stop-state (LP-11) short of
exiting `STANDBY` into full master-mode streaming, and `imx296_init()`
leaves the sensor in `STANDBY` (no MIPI output at all) -- so the CSI-2
host's D-PHY Stop-state wait would otherwise time out fatally before
streaming could ever start. This is an **inference** from the datasheet and
this driver's own `init()` ordering, not a bench measurement of the D-PHY's
Stop-state register during `STANDBY`. The fix: a new DT bool property on
the sensor's own CSI-2 endpoint, `no-lp11-clock-lane-park`
(`zephyr/dts/bindings/video/sony,imx296.yaml`, set only in
`raspberry_pi_global_shutter_camera.overlay`), tells
`dphy_dw_slave_setup()` (`zephyr/drivers/mipi_dphy/dphy_dw.c`) to skip
*only* the clock-lane Stop-state bit for this sensor; the data-lane
Stop-state check and the wait's timeout stay fatal for this sensor and
every other, including OV5647 -- that fatality is what caught OV5647's own
silicon defect (#2248) and must not be weakened globally to accommodate
one sensor.

The advertised Bayer order (`SRGGB10P`, derived from the datasheet's "Drive
Timing Chart for Serial Output in All-pixel Scan Mode", page 50 -- see the
driver's format-table comment) has **not** been independently confirmed
against a calibrated rendered colour image the way OV5647's was (run 62
above) -- the ISP-Pico colour path (which would demosaic and render it) is
a later-stage item. A host-side RGGB debayer (grey-world white balance) of
diag run 285's clean frame gave equal Gr/Gb channel means (80.8/80.9) and a
plausibly coloured image (a warm-toned wall, a roughly neutral ceiling) --
consistent with RGGB, but this is a sanity check on an uncalibrated
software debayer, not a calibrated confirmation of the sensor's actual
colour-filter-array orientation.

Mode: one, fixed -- `1456x1088` `SRGGB10P` (RAW10), MIPI CSI-2 D-PHY,
**1 data lane** (the sibling OV5647/OV9281 shields are both 2-lane parts),
37.125/54/74.25 MHz INCK (the `raspberry_pi_global_shutter_camera` shield's
`fixed-clock` ships 54 MHz), 60.3 fps. 1456x1088 is the sensor's whole
transmitted frame -- the 1440x1080 "recommended recording pixels" figure
plus the 8-column/4-row colour-processing margin the sensor sends rather
than crops; see the driver's `IMX296_WIDTH`/`IMX296_HEIGHT` comment.
Controls: exposure (`VIDEO_CID_EXPOSURE`, in lines of integration via `SHS`
at `0x308D`, range cited to the datasheet's "Register List of Shutter
setting", page 60), analogue+digital gain (`VIDEO_CID_ANALOGUE_GAIN`, `GAIN`
at `0x3204`, 0.1 dB step, 0-48.0 dB, range cited to "Gain Adjustment
Function"/"Register List of Gain setting", page 56), H/V flip, pixel rate
(118.8 Mpix/s), link frequency (594 MHz), and a driver-private control,
`IMX296_CID_TRIGGER_MODE` (`VIDEO_CID_PRIVATE_BASE + 0x01`, default free-run,
unchanged behaviour) that switches the sensor into the datasheet's Global
Shutter **Fast Trigger Mode** (`TRIGEN` at `0x300B` + `LOWLAGTRG` at `0x30AE`,
"Global Shutter (Fast Trigger Mode) Operation", page 64) -- the only one of
the datasheet's two trigger sub-modes this hardware can reach, since
Sequential Trigger Mode is "slave mode only" (page 62) and this sensor, like
every part on the RPi-style 15-pin CSI connector, has no XVS/XHS lines wired.
The mode switch only takes effect on the next `video_stream_start()`, per
"Mode Transitions of Global Shutter Operation" (page 66): "In case of Fast
Trigger mode, the mode transition must be done via sensor standby." Setting
the control while already streaming is rejected `-EBUSY` rather than
silently deferred. UNTESTED ON SILICON -- issue #2287 benches it later with
a GPIO pulse on the sensor module's own opto-isolated J3 Trig+ header (on
the INNO-MAKER camera module itself, separate from both the E1M-EVK carrier
and the 15-pin CSI FFC that connects them), routed to Arduino D4 /
`EVK_PIN_CK_DIO4` (E1M pad M2, Alif P5_1); see
`examples/aen/aen-camera-firstlight`'s `AEN_CAMERA_TRIGGER` CMake option and
`trigger_gpio.overlay` for the (also unbenched) bench-app wiring.

**HARDWARE CAUTION, do not wire J3 yet:** the electrical polarity of this
trigger path is unverified -- the INNO-MAKER module's J3 input circuit
(opto-isolation? logic level? which voltage rail? current limiting on the
E1M side?) has not been checked against that module's own documentation,
only the Sony datasheet's SENSOR-side XTRIG behaviour is cited anywhere in
this change. `trigger_gpio.overlay`'s `GPIO_ACTIVE_HIGH` flag on
`imx296-trigger-gpios` is a placeholder pending that check, and is the
single point to flip if the real polarity turns out to be inverted.

No portable `chips/imx296/` chip-ID stub exists (unlike OV9281's
`chips/ov9281/ov9281.c`) -- streaming lives entirely in this Zephyr driver,
matching OV5647's approach (neither has a `chips/` stub). OV5647 and IMX296
both carry a catalogue-only `metadata/chips/*.yaml` manifest
(`driver_status: none`) so each part is discoverable in the chip metadata
system; both are allowlisted in
`scripts/check_chip_manifest_parity.py`'s `KNOWN_MANIFEST_NO_DRIVER` for
the same reason.

## Driver: IMX335 (upstream `drivers/video/imx335.c`)

Issue #2327: raw capture only (no ISP/AE/streaming). Unlike OV5647/OV9281/
IMX296 above, this sensor is NOT vendored into alp-sdk -- it reuses
upstream Zephyr v4.4.1's own `drivers/video/imx335.c` (`CONFIG_VIDEO_IMX335`,
`compatible = "sony,imx335"`) directly, ADR 0017 Tier 1 (upstream-native),
plus two repo patches on top (0004 and 0006). No `chips/imx335/` stub, no OS-glue split --
`metadata/chips/imx335.yaml` is catalogue-only (`driver_status: none`),
allowlisted in `scripts/check_chip_manifest_parity.py`'s
`KNOWN_MANIFEST_NO_DRIVER`, the same shape as IMX296 above.

**`zephyr/patches/zephyr/0004-imx335-2lane-link-freq-and-binning.patch`**
(registered in `zephyr/patches.yml`, applied per-module by
`scripts/bootstrap.sh` via `west patch apply`, and checked by
`scripts/verify_west_patches.py`) fixes three real bugs in the upstream
driver at this driver's 2-lane/10-bit/1188 Mbps-per-lane configuration, all
bench-confirmed on E1M-AEN803 2026W36-0001 (bench runs 316-331):

1. **No `VIDEO_CID_LINK_FREQ`.** The driver registers `VIDEO_CID_PIXEL_RATE`
   only. `video_get_csi_link_freq()` (`video_common.c`) falls back to
   approximating the D-PHY link frequency from `PIXEL_RATE` whenever a
   sensor reports no `VIDEO_CID_LINK_FREQ` control; for this sensor's 396
   MHz `PIXEL_RATE` (a v4l2 pixel-array-clock convention value, unrelated to
   the per-lane D-PHY bit rate) that approximation lands the DW CSI-2 host
   on 990 MHz (1980 Mbps/lane) instead of the sensor's real 594 MHz link
   clock (link_freq = per-lane bit rate / 2) -- the same
   `ERRSOTSYNCHS`/`PHY_FATAL` storm signature OV5647 hit before its own fix
   (issue #2248). The patch registers `VIDEO_CID_LINK_FREQ` directly as a
   READ_ONLY int-menu `{594000000}`, the same shape as `imx296.c`'s own
   `link_freq` control. `PIXEL_RATE` itself is left UNTOUCHED -- 396 MHz is
   the correct v4l2 pixel-array-clock value per `<video-controls.h>`'s own
   convention; only `VIDEO_CID_LINK_FREQ` is what `video_get_csi_link_freq()`
   reads once it's registered, so `PIXEL_RATE` needs no change.

2. **No SYSMODE / MIPI output-timing registers.** The driver never writes
   `SYSMODE` (`0x319e`) or the `0x3a18`-`0x3a28` MIPI output-timing block for
   any lane/rate combination, leaving both at their power-on-reset value. At
   1188 Mbps/lane this produced a payload-checksum/CRC error storm on the
   CSI-2 receiver (bench run 318). Writing the values the mainline Linux
   imx335 driver (`raspberrypi/linux`, branch `rpi-6.12.y`) programs for this
   exact lane count and bit rate (`SYSMODE=1` plus nine `REG16` values --
   register values carried as hardware facts, no GPL code copied) eliminated
   it -- 0 CSI CRC errors bench-confirmed (runs 319-330), including 6/6
   consecutive clean 1296x972 captures through the E1M SoM R2 pinout adapter
   (run 330): **this VERIFIES 2-lane CSI-2 D-PHY lock at 1188 Mbps/lane on
   E1M-AEN803 2026W36-0001 + this E1M-EVK.** An 891 Mbps/lane alternative
   timing set also gave 0 CSI CRC errors on the link (run 320, a different
   `IMX335_INCKSEL`/INCK selection) -- that run still had bug 3's buffer
   overrun below, so no clean frame resulted at 891 Mbps, only a clean link
   -- and is not carried in the product: this driver is hardcoded to its own
   2-lane/10-bit mode, which this shield feeds at 24 MHz INCK -> the 1188
   Mbps/lane path only.

3. **2x2-binned mode overruns its own buffer.** `imx335_bin_2x2` leaves
   `HNUM` at the full-resolution `0x0a20` (2592) and sets `Y_OUT_SIZE` to
   `0x03d8` (984) -- the sensor then transmitted a 1308x984 frame into this
   driver's own 1296x972 buffer, a 12-pixel/12-line overrun that corrupted
   memory past the buffer. Bench-derived model (run 322, `HNUM` swept until
   the transmitted width matched exactly): binned width = HNUM/2 + 12, so
   `HNUM` must be `0x0a08` (2568) for a 1296-pixel row. `Y_OUT_SIZE`
   corrected to the exact 972 lines (`0x03cc`, bench run 321). `OPB_SIZE_V`
   (`0x304c`) cleared to 0, the mainline Linux imx335 driver's own
   binned-mode value. `imx335_bin_none` gets a matching `HNUM` restore
   (`0x0a20`).

4. **Full-resolution mode's own `Y_OUT_SIZE`/format-height mismatch (issue
   #2334).** `imx335_bin_none`'s `Y_OUT_SIZE` was upstream's `0x07ac`
   (1964) -- mismatched against the 2592x1944 format's advertised 1944-line
   height, the same class of defect as bug 3, but for the all-pixel path.
   Both upstream Zephyr's own `imx335_init_params` (`Y_OUT_SIZE` `0x0798` =
   1944) and the mainline Linux imx335 driver's full-resolution mode table
   (`raspberrypi/linux`, branch `rpi-6.12.y` -- register value carried as a
   hardware fact, no GPL code copied) agree on 1944; corrected to `0x0798`.
   No matching `HNUM`/`WINMODE` change was needed: unlike bug 3's
   `imx335_bin_2x2` (an explicit, bench-derived `HNUM` this driver had no
   formula for), `imx335_bin_none`'s restored `HNUM` (`0x0a20` = 2592)
   already matches both `imx335_init_params` and the Linux full-resolution
   table's `HNUM`, and its `AREA2_WIDTH_1`/`AREA3_WIDTH_1` pair (40 / 3928)
   already matches the Linux full-resolution table too. **Bench run 335**
   (E1M-AEN803 2026W36-0001) read the sensor's own registers back in
   all-pixel mode and confirmed the patch's writes landed exactly as
   intended: `WINMODE 0x00`, `HTRIMMING_START 0x003c`, `HNUM 0x0a20`,
   `Y_OUT_SIZE 0x0798`. **Bench run 337** (full-resolution 2592x1944,
   capture bounded in hardware by `CAM_VIDEO_FCFG`'s `ROW` field -- see
   below -- to 3 and then 8 lines) measured 2592 samples/line (5184 bytes
   -- 2 bytes/sample, this CPI's 16-bit-unpacked storage format, not
   RAW10-packed) with a stride autocorrelation peak at exactly 5184 (=
   2x2592, i.e. no row-to-row shear), 4/4 identical across repeated runs,
   canary bytes past the bounded region intact both times: **width is
   confirmed exactly 2592 at full resolution**, matching `HNUM`. Caveat:
   the DW CSI-2 host's Camera-mode `hact` is itself set to 2592 for this
   capture, so a sensor line longer than 2592 samples truncated to `hact`
   is not excluded by this measurement alone. The disputed LINE COUNT
   (1944 vs. 1964) was **not measured** -- see "Full-resolution mode: bench
   results (issue #2334)" below for why and for the argument that still
   justifies this fix without that direct measurement.

5. **First boot after a power cycle fails the D-PHY check (issue #2353).**
   After a power-up the sensor's data lanes are not in LP-11 until it has
   streamed once, so the DW CSI-2 host reported `D-PHY not locked to
   Stop-state. PHY status - 0x00010000` on the first boot after every power
   cycle, and on every later boot until one stream start had happened.
   `imx335_init()` now ends with a 20 ms `STANDBY` 0 -> 1 pulse, which parks
   the lanes in LP-11 before any host configures its D-PHY. Bench, E1M-AEN803
   2026W36-0001, `aen-camera-firstlight` Flow C RAM-run straight after a
   power cycle: 2/2 fail without the pulse, 3/3 clean 1296x972 captures with
   it.

If bootstrapping against a Zephyr checkout that already has alp-sdk's
0001-0003 patches applied, re-running the whole patch list fails
re-applying 0001 (`west patch` is not idempotent against an already-patched
tree) -- apply 0004 by hand (`git apply` from the Zephyr repo root) or
start from a clean checkout.

### Full-resolution mode: bench results (issue #2334)

A 2592x1944 frame at this CPI's 16-bit-unpacked storage format is
2592 x 1944 x 2 = 10,077,696 bytes (~9.6 MiB / ~10.1 MB) -- it does not fit
the 4 MiB SRAM0 budget `aen-camera-firstlight` and every other
IMX335-using example capture into, so a full, unbounded capture was never
attempted. Three diagnostic runs (335-337, E1M-AEN803 2026W36-0001) were
made instead, scratch-only (not product code, not built by any CI job
here):

- **Run 335**: the CPI's `CAM_INTR_VSYNC`/`CAM_INTR_HSYNC` ("VSYNC/HSYNC
  Detected") interrupts do **not** fire while `CAM_CTRL_START` (the
  write-DMA arm bit) is left clear -- sync detection requires the
  write-DMA armed on this hardware, so counting HSYNC/VSYNC edges without
  ever engaging the DMA is not possible here. The same run read the
  sensor's registers back in all-pixel mode and confirmed the patch's
  writes (see item 4 above): `WINMODE 0x00`, `HTRIMMING_START 0x003c`,
  `HNUM 0x0a20`, `Y_OUT_SIZE 0x0798`.
- **Run 336** (2x2-binned mode) found a real, hardware-enforced write
  bound: the CPI's `CAM_VIDEO_FCFG` register's `ROW` field bounds the
  capture to exactly `ROW + 1` lines in hardware -- `zephyr/drivers/video/
  video_alif.c` itself writes `ROW = height - 1` when setting a format, and
  the control capture in this run wrote `FCFG = 0x03cb0510` (`ROW` field
  `0x3cb` = 971, i.e. 972 lines) and captured exactly 972 lines. A
  diagnostic build that separately calls `CAM_CTRL_START` (the write-DMA
  arm) with `CAM_INTR_HSYNC` enabled, planning to cut the capture in an ISR
  after a couple of HSYNC edges via `hw_cam_cpi_only_stop()` (`CAM_CTRL =
  0` plus a soft reset), found that software stop does **not** actually
  stop the DMA -- filed as issue #2342. `CAM_VIDEO_FCFG`'s `ROW` field, not
  an interrupt-timed software stop, is the bounding mechanism a bounded
  capture on this CPI must use.
- **Run 337** used `CAM_VIDEO_FCFG`'s `ROW` bound to capture a small, safe
  slice of the full-resolution (2592x1944) stream: `ROW` field `2` (3
  lines) and then `7` (8 lines), i.e. the same `ROW = lines - 1` encoding
  as run 336's control. Both captured exactly the requested line count
  (extent 15552 bytes = 3 x 5184 bytes for the 3-line request; last
  non-zero byte at offset 41471 for the 8-line request, i.e. 8 x 5184 =
  41472 bytes with a zero final byte) at 2592 samples/line
  (5184 bytes/line -- 2 bytes/sample, this CPI's 16-bit-unpacked storage,
  not RAW10-packed), with a stride autocorrelation peak at exactly 5184
  (= 2x2592, i.e. no row-to-row shear), the canary region past the bounded
  capture intact both times, and identical results 4/4. This confirms the
  WIDTH is exactly 2592 at full resolution, matching `HNUM`. Caveat: the
  DW CSI-2 host's Camera-mode `hact` was itself set to 2592 for this
  capture, so a sensor line longer than 2592 samples truncated to `hact`
  is a possibility this measurement alone does not exclude.
- **Lines/frame (1944 vs. 1964) was NOT measured.** HSYNC/VSYNC counting
  needs the DMA armed (run 335), and a full ~10.1 MB frame can't be
  written to prove the exact line count directly. This fix is still
  justified without that direct measurement: `CAM_VIDEO_FCFG`'s `ROW`
  field bounds the CPI's write to a fixed row count in hardware regardless
  of what the sensor's own `Y_OUT_SIZE` register says (run 336's finding),
  so upstream's buggy 1964 value could never have overrun a properly
  `FCFG`-bounded capture buffer either way -- the memory-safety concern
  that motivated this diagnostic is independently addressed by `FCFG`
  bounding. The `Y_OUT_SIZE` register fix itself remains justified by the
  driver's own init table (`imx335_init_params`) and the mainline Linux
  imx335 driver's full-resolution mode table, not by a bench measurement
  of the disputed quantity.

**Why this shield uses Camera mode, not Controller mode.** Controller mode
requires stating this sensor's own line/frame length as fixed IPI-pixclk-cycle
counts (`csi-hline`/`csi-vtotal`), derived from the sensor's line pacing -- a
fact this driver's own registers never expose directly. Bench measurement
(runs 329/330, VSYNC/HSYNC counters read back over the CSI-2 host) found
the sensor's ACTUAL binned-mode line period is 29.63 us (~4H at HMAX 550)
with 972 HSYNC pulses per frame, a measured fact this driver never surfaces
as a register read or control, so a Controller-mode `csi-hline`/`csi-vtotal`
pair could not be derived from it without hand-verifying against a bench
capture on every future change. This shield uses Camera mode instead,
which lets the DW CSI-2 host derive its own H/V timing from the D-PHY bit
rate + an explicit pixel clock -- no fixed line/frame-length DT constants
to re-derive.

**Why `csi-pixclk-hz` (issue #2327, `snps,designware-csi.yaml`) is still
needed under Camera mode:** the DW CSI-2 host's default Camera-mode pixel
clock request (bandwidth-margined bare pixel rate) is 285.12 MHz for this
2-lane sensor, and even the bare rate without the margin (237.6 MHz)
already exceeds `alif_pixclk_set_rate()`'s ~200 MHz practical ceiling --
unlike IMX296's single-lane case, where the margined rate still fits.
`csi-pixclk-hz` (now effective in EITHER `ipi-mode`, originally
Controller-only) lets this shield state 200 MHz -- the highest rate this
clock actually reaches -- explicitly, bypassing both derived requests.
Camera mode with an explicit `csi-pixclk-hz` also switches the driver's HSD
derivation (`csi2_dw_validate_data()`'s CAM branch, `video_csi_dw.c`) to a
lanes-aware formula (divides by `(pll_fin<<1)*num_lanes` instead of the
legacy `(pll_fin<<1)` alone) -- the legacy, lanes-omitting formula is
UNCHANGED for OV5647/OV9281 (both run Camera mode with no explicit pixclk
and are bench-proven against it); changing it for them would need its own
re-bench.

**Buffer sizing (`examples/aen/aen-camera-firstlight/Kconfig`):** the
2x2-binned frame this shield's example requests is 1296 x 972 x 2 =
2,519,424 bytes unpacked -- larger than the default 2 MiB video-buffer
pool, so the Kconfig overlay drops `ALP_SDK_CAMERA_ZEPHYR_VIDEO_VBUF_COUNT`/
`VIDEO_BUFFER_POOL_NUM_MAX` to 1 and grows `VIDEO_BUFFER_POOL_HEAP_SIZE` to
2.75 MiB for `VIDEO_IMX335`, the same one-buffer-plus-margin shape IMX296
uses for its own larger-than-default frame above.

**Bench-verified on E1M-AEN803 2026W36-0001 (bench runs 316-331):** with
the patch above applied and this shield's Camera-mode + explicit
`csi-pixclk-hz` configuration, 0 CSI CRC errors, 0 IPI-fatal events,
correct 1296x972 stride, no overrun, and 6/6 consecutive clean raw captures
(run 330). **This VERIFIES 2-lane CSI-2 D-PHY lock at 1188 Mbps/lane on
E1M-AEN803 2026W36-0001 + this E1M-EVK through the SoM R2 pinout adapter**
(runs 319-330). D-PHY Stop-state check passed normally (`STOPSTATE
0x00010003` before stream start) once the patch's MIPI-timing registers
were written -- no `no-lp11-clock-lane-park`-style skip property was
needed. The module answered at CCI `0x1A` (the only device on the J5
camera bus) with `CAM_EN` (J5 pin 11) untouched -- that bench unit's
E1M-EVK carries the J5 pin-11 pull-up rework
([`docs/boards/e1m-evk.md`](boards/e1m-evk.md), originally fitted for
OV5647), so **whether this module self-enables on a stock carrier (no
rework) is NOT established** by this result; IMX335 is not added to that
doc's self-enables list on the strength of it. The first post-start frame
was bad in 3 of the 4 first frames checked (run 329 -- darkened lower
rows -- and both of run 331's loads -- near-black rows 466-583; all-zero
rows 759-778; run 330's own first frame was clean); the kept second frame
was clean every time. `aen-camera-firstlight` discards the first frame for
this sensor rather than rely on a clean run happening again.

**Run 331 -- PRODUCT-CODE confirmation:** the `fbf9c8de3` tree with ONLY
patch 0004 applied on a pristine Zephyr v4.4.1 checkout, no diag-only code.
Run 331 applied patch 0004 at sha256
`2459cd9511dac95fa682197302b1d33b201dbacd3d4df02c2097e53dbd5278c0` (the
`fbf9c8de3` file); the committed patch file was regenerated afterward
(sha256 `47d7d5ac6dd2293b3ffb46562f031a543867a618b0da7dbe596c83ca609a400d`)
and differs from what run 331 tested ONLY in comments -- no register
writes, ordering, or logic changed. The kept (second)
frame was clean: 0 IPI/CRC error lines, only one `FRAME_SEQ` event at
start, correct stride, 0 near-black rows, nothing written past the buffer,
a clean close, and `CSI_PIXCLK_CTRL` read back `0x00020001` (divisor 2 =
200 MHz, matching this shield's `csi-pixclk-hz`). `csi-halt-en` was left at
its default -- no IPI-halt/"nohalt" DT override was needed.

**NOT bench-verified -- do not claim beyond the above:** frame rate/fps
(not measured); the module self-enabling on a stock, non-reworked carrier
(the J5 pin-11 rework is a module-enable concern, unrelated to D-PHY lock
-- see the self-enable note above); D-PHY lock on any unit/carrier other
than E1M-AEN803 2026W36-0001 on this specific E1M-EVK; ISP/AE/colour (see
Stage B below, itself unbenched); and the sensor's full-resolution
(non-binned) mode.

### IMX335 Stage B: ISP-Pico, AE, and MJPEG streaming (issue #2327) -- bench-verified, runs 332-334

Follows IMX296's own Stage B shape (issue #2287, `hal_alif` patch 0013) as
closely as the two sensors' real differences allow -- see that section's
own driver files for the mechanism this reuses.

**hal_alif patch 0014** (`drivers/isp/isp_wrapper/inc/imx335_ae_envelope.h`,
`CONFIG_VIDEO_ISP_VSI_CALIB_IMX335`) gives IMX335 its own AE envelope,
mirroring patch 0013's IMX296 one: `fullLines` 4500 (`IMX335_VMAX_DEFAULT`),
`maxIntLine` 4483 (`VMAX - IMX335_SHR0_MIN_BINNING`, the upstream driver's
own binned-mode control-range ceiling), gain capped at 30.0 dB -- the
public Sony IMX335 flyer's analog-gain figure (above that, this sensor's
single GAIN register, `0x30e8`, is documented as digital) -- and `fps` 30,
the upstream driver's default. AWB/CCM stay on the stock ARX3A0 defaults --
no IMX335 colour calibration exists.

**Gain-unit conversion** (`zephyr/drivers/video/isp_sns_gain_conv.h`):
IMX296's `VIDEO_CID_ANALOGUE_GAIN` control IS its raw 0.1 dB/count GAIN
register value directly; IMX335's upstream driver instead pre-scales its
own 0.3 dB/count register to MILLI-dB before exposing it as the control
(0..72000 mdB, `IMX335_GAIN_UNIT_MDB` = 300). Rather than a second
481-entry lookup table, `isp_sns_gain_db_tenths_ctrl_to_lib()`/
`isp_sns_gain_lib_to_db_tenths_ctrl()` divide/multiply by
`VIDEO_ISP_VSI_SNS_GAIN_CTRL_PER_DB_TENTH` (1 for IMX296 -- the identity
case, unchanged behaviour; 100 for IMX335, since 100 mdB = 0.1 dB), and
reuse the SAME table. A SEPARATE Kconfig, `VIDEO_ISP_VSI_SNS_GAIN_CTRL_STEP`
(1 for IMX296, a no-op; 300 for IMX335, matching `IMX335_GAIN_UNIT_MDB`),
then rounds the pushed control value to the nearest EXACT multiple of the
sensor's own hardware-register write granularity -- these are two distinct
facts (a unit-conversion scale vs. the register's real write step); without
the rounding step, a tenths-of-dB value that is not itself a multiple of 3
would reach `imx335_set_ctrl()`'s own truncating `ctrl.val / 300` divide and
silently under-drive gain by up to just under one register count on every
write. `tests/zephyr/isp_ae_conv` covers the identity case, IMX335's 30.0 dB
cap, and that the rounded control value is an
exact multiple of 300 for EVERY one of the table's 481 entries, not just
the ones that already happened to be.

**ISP crop for `camera-mjpeg-stream`**: IMX335's native 2x2-binned output
is a fixed 1296x972, with no in-sensor crop this driver uses (unlike
IMX296's ROI, which already outputs 1280x960 from the sensor itself). The
ISP's own crop (`crop-x0`/`crop-y0` on `&isp`, `zephyr/dts/bindings/video/
vsi,isp-pico.yaml`) reduces it to 1280x960 instead: `crop-x0 = 8`,
`crop-y0 = 6` (`isp_pico.c`'s `out_form_rect` derivation crops
symmetrically: `width = port_fmt.width - (left << 1)`, so 1296 - 16 = 1280;
`height = port_fmt.height - (top << 1)`, so 972 - 12 = 960) -- landing on
the SAME 1280x960 frame size `examples/connectivity/camera-mjpeg-stream`'s
existing buffer pool already budgets SRAM0 for. This crop lives in the
`innomaker_cam_imx335` shield's own overlay
(`zephyr/boards/shields/innomaker_cam_imx335/innomaker_cam_imx335.overlay`),
not a per-example board overlay: the crop is a property of THIS SENSOR
MODULE (its fixed native/output size mismatch), not of any one example.
`src/backends/camera/
alif_isp_pico.c` (the portable `<alp/camera.h>` ISP backend) pins its ISP
INPUT request to this fixed 1296x972 native size for an IMX335 board
(`DT_HAS_COMPAT_STATUS_OKAY(sony_imx335)`) rather than the caller's
requested OUTPUT size -- the assumption every other sensor's INPUT==OUTPUT
shape let it skip until now -- and reads the SHIELD's own `crop-x0`/
`crop-y0` DT values back via `DT_PROP(DT_NODELABEL(isp), ...)`, then
`BUILD_ASSERT`s they still crop 1296x972 down to exactly 1280x960; a future
shield edit that changes the crop without updating every IMX335 example's
assumed output size now fails the BUILD instead of silently mismatching at
`isp_stream_start()` -- which itself gained its own `-EINVAL` guard
comparing the computed crop against the caller's OUTPUT format, for any
board that ever sets `crop-x0`/`crop-y0` without a matching
`video_set_format()`. `isp_open()` also rejects (`ALP_ERR_OUT_OF_RANGE`) an
IMX335 caller requesting any size other than the shield's own cropped
1280x960, rather than silently ignoring the mismatch.

**Frame rate**: `src/backends/camera/alif_isp_pico.c`'s `cfg->fps` request
(the portable `<alp/camera.h>` `fps` field) now reaches whichever real sensor
is wired behind the ISP -- OV5647, IMX296, or IMX335 -- generically, with one
`video_set_frmival(dev, ...)` call on the ISP device itself, instead of a
hardcoded `DEVICE_DT_GET(DT_NODELABEL(ov5647))` (issue #2338, fixed).
`isp_pico.c` gained `.get_frmival`/`.set_frmival` forwarding to
`config->controller`, `video_alif.c`'s `alif_cam_set_frmival()` forwards to
its endpoint (matching its existing `alif_cam_get_frmival()`), and
`video_csi_dw.c`'s `csi2_dw_set_frmival()` forwards to the same
`config->sensor[data->current_sensor]` its own `.get_frmival` already reads
-- so calling `video_set_frmival()` on the ISP walks the whole
isp -> cam -> csi -> sensor chain through those forwarders and lands on
whichever real sensor is wired, and a 2-sensor CSI node's AE (which reads the
rate back through `.get_frmival`) sees the rate this sets. A sensor whose own
`set_frmival()` can't actually change the rate (IMX296's all-pixel-scan mode
has exactly one fixed 60.3 frame/s -- see `imx296_set_frmival()`, which
always reports that fixed rate back rather than erroring) or that returns
`-ENOSYS`/`-ENOTSUP` outright (e.g. TPG mode, no controller wired) just keeps
running at its existing rate; that is logged, not treated as a failure.

This closed a real gap for IMX335 specifically: `examples/connectivity/
camera-mjpeg-stream`'s shared 1280x960 path requests 15 fps, and IMX335's
`imx335_framerates[]` (`{25, 30, 50, 60}`, upstream `imx335.c`) has no 15 fps
entry -- the driver would now round that request up to 25 fps, a rate
hal_alif patch 0014's AE envelope (calibrated at exactly 30 fps) was never
derived against. Fixed by splitting the requested fps out of the
resolution-select Kconfig into its own `CONFIG_CAMERA_MJPEG_STREAM_FPS`
symbol (`examples/connectivity/camera-mjpeg-stream/Kconfig`), which the
`aen_imx335` scenario in that example's `testcase.yaml` overrides to 30 via
`extra_configs` -- IMX335 keeps landing on its calibrated rate, and
OV5647/IMX296 keep the unaffected 15 fps default (OV5647 reaches it exactly;
IMX296 stays at its fixed 60.3 frame/s regardless of the request, as before).
`isp_pico.c`'s `isp_apply_ae()` separately carries
`CONFIG_VIDEO_ISP_VSI_AE_EXP_TIME_MAX_US_CAP` (33207 for IMX335, matching
`IMX335_AE_EXP_TIME_MAX_US`), clamping the pushed exposure-time ceiling to
the calibration's own assumption the same way the existing gain-ceiling
clamp already does -- this backstop now also covers this app-level path (an
app requesting a rate other than 30 on IMX335), not just a direct
`video_set_frmival()` caller bypassing the backend entirely. Bench-verified
on real silicon -- see bench run 338 below.

`examples/aen/aen-isp-capture` gains an `-DAEN_ISP_IMX335=ON` variant
(`overlay-imx335.conf`), same AE-on/off shape as the IMX296 variant,
reusing IMX296's buffer-pool sizing (1280x960 YUV420, unchanged) since the
two variants' ISP OUTPUT is identical. `examples/connectivity/
camera-mjpeg-stream` gains an `aen_imx335` scenario (`innomaker_cam_imx335`
shield + the existing `overlay-1280x960.conf`; no per-example crop overlay
needed now that the crop lives in the shield).

**Bench run 332** (`aen-isp-capture`, AE-on scenario, E1M-AEN803
2026W36-0001): 60 frames, AE converged (`ae_stable=1` at frame 50, Y mean
152), ISP output YUV420 1280x960 via the crop above, scene
complete/straight/centred -- the first silicon confirmation of
`out_form_rect`'s `left`/`top` crop offsets working correctly. Green cast
with AWB off (expected -- no IMX335 colour calibration exists).

**Bench run 333** (`camera-mjpeg-stream`, `aen_imx335` scenario, same
board): 1280x960, app stats `fps=30 fail=0 retry=0`, one HTTP client
measured 29.99 fps / 772.7 KB/s delivered over 30 s, ~26.3 KB JPEGs, a mild
lavender/cyan colour cast (stock AWB, expected). Only error-class log line
across both bench runs: one `FRAME_SEQ` event at stream start (the same
single benign event every other sensor's Stage B run also logs once).

**Bench run 334** (same scenario, after the crop-ownership/gain-rounding/
exposure-cap changes above): crop 8/6 confirmed coming from the shield's
own DT (no example overlay), driver `frame_rate` 30, `HMAX 0x0226`/`VMAX
0x001194` read back over I2C, `fps=30 fail=0 retry=0`, one client 29.98
fps / 773.5 KB/s over 30 s, ~26.4 KB JPEGs, only error one `FRAME_SEQ` at
start -- ran without regression. The gain-rounding, exposure-time cap,
`isp_open()` rejection, and `isp_stream_start()` crop guard were all
present in that image, but their specific effects are NOT separately
bench-proven by this run (a passing capture does not distinguish "rounded
correctly" from "the rounding never mattered this session"); the gain
rounding's own proof is `tests/zephyr/isp_ae_conv` on `native_sim`.

**Bench run 338** (`camera-mjpeg-stream`, `aen_imx335` scenario, same board,
after issue #2338's fix -- see that changelog entry): proves the fps request
now actually reaches IMX335 instead of being silently dropped. With
`CONFIG_CAMERA_MJPEG_STREAM_FPS=30` (this scenario's override): driver
`frame_rate` 30, `HMAX 0x0226`/`VMAX 0x001194` read back over I2C,
`fps=30 fail=0 retry=0`, one client 29.98 fps / 779.4 KB/s delivered over
30 s. With the symbol forced back to 15 (this fix's default, run for
comparison against the pre-fix behaviour): the backend logged `camera0:
requested 15 fps, settled on 25/1`, driver `frame_rate` 25, `HMAX 0x0280` --
IMX335 rounds the request to its nearest supported rate (`imx335_framerates[]`
`{25, 30, 50, 60}`), exactly as designed. OV5647 was not bench-verified this
run (not fitted on this board); IMX296 was not bench-verified.

**AEN803 build verification** (`-Werror`,
`CONFIG_COMPILER_WARNINGS_AS_ERRORS=y`, beyond the bench runs above):
`aen-isp-capture`'s IMX335 AE-off variant (not itself bench-run) builds
clean; `camera-mjpeg-stream`'s `aen_imx335` scenario rebuilds clean at
SRAM0 98.50% usage. The existing IMX296 scenario also rebuilds clean,
BEHAVIOURALLY UNCHANGED rather than merely "the same usage number" --
`isp_pico.c`'s new `isp_stream_start()` crop-vs-output-format guard IS
compiled for every sensor, IMX296 included, but is a no-op for it
(`crop-x0`/`crop-y0` default to 0, so the check always passes); the
IMX296 build separately never touches the `sony_imx335` DT compat, so
every `DT_HAS_COMPAT_STATUS_OKAY(sony_imx335)` branch this Stage B work
added compiles out of it entirely, and its own gain-conversion Kconfig
values stay at `VIDEO_ISP_VSI_SNS_GAIN_CTRL_PER_DB_TENTH` = 1 /
`VIDEO_ISP_VSI_SNS_GAIN_CTRL_STEP` = 1 (both no-ops) -- confirmed by
rebuilding it, not inferred from unchanged SRAM0 arithmetic alone.
`tests/zephyr/isp_ae_conv`'s cases pass on `native_sim`.

**NOT bench-verified -- do not claim any of the following happened on
silicon:** IMX335 colour/AWB/CCM accuracy (no calibration exists); the
frame rate AT THE SENSOR itself (only the app-level `fps=30`/29.99 fps
stats are bench-confirmed, not a sensor-side register or scope
measurement); AE behaviour in lighting other than runs 332-334's own scene;
the `aen-isp-capture` AE-off scenario (`-DEXTRA_CONF_FILE=overlay-no-ae.conf`,
never bench-run); and the sensor's full-resolution (non-binned) mode
through the ISP (Stage A's own non-binned-mode caveat is unchanged by
Stage B).

## Expected log line: one `SEQ_FRAME_FATAL` per stream start

Each stream start prints one `E: Fatal Interrupt due to incorrect frame
sequence for a specific VC. status - 0x1` (`SEQ_FRAME_FATAL`) on the
discarded first frame -- bench-seen on 3/3 IMX335 runs on 2026-10-07, and also
at ISP stream start. It is expected: the first frame is dropped and the kept
frame has 0 CSI/IPI errors. Any other CSI/IPI error, or one on the kept frame,
is a real fault.

## Troubleshooting: `ALP_ERR_NOSUPPORT` on `alp_camera_open`

Log signature (CSI path, e.g. IMX335 on E1M-AEN803):

```
E: Failed to set CSI pixel clock rate! ret - -134
E: Zephyr clock_control_alif lacks CSI pixel-clock set_rate -- alp-sdk zephyr/patches.yml patch 0001 not applied; run scripts/bootstrap.sh ...
alp_camera_open FAILED: ALP_ERR_NOSUPPORT
```

Cause: the Zephyr workspace does not carry alp-sdk's `zephyr/patches.yml`
patches. `west update` / `west build` never apply them and an unpatched build
still links, so upstream's `clock_control_alif_set_rate()` returns
`-ENOTSUP` (-134) for the CSI pixel clock. Since #2766 the configure step
refuses such a build with a `CMake Error` naming the missing patch; if you only
see the runtime signature, you built with `-DALP_SKIP_PATCH_CHECK=ON` or from
an older SDK.

Fix, from the workspace root, then rebuild with `-p always`:

```sh
bash scripts/bootstrap.sh            # applies + verifies every patch
# or just the Zephyr ones:
west patch --dst-module zephyr apply
python3 scripts/verify_west_patches.py   # must exit 0
```

## IMX219: Raspberry Pi Camera Module 2 (upstream shield and driver)

**Builds only. Not tested on hardware.**

The shield `raspberry_pi_camera_module_2` and the driver
`drivers/video/imx219.c` (`CONFIG_VIDEO_IMX219`) both come from the pinned
Zephyr v4.5.0; this SDK adds no driver or shield, only three upstream driver
fixes in one patch (below). The shield
sets CCI address 0x10, a 24 MHz module oscillator and 2 data lanes, and the
driver reports a 456 MHz link frequency.

```sh
west build -b alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he \
  examples/aen/aen-camera-firstlight -- \
  -DSHIELD="e1m_evk_rpi_csi raspberry_pi_camera_module_2"
```

For now this `-DSHIELD` must be written by hand on E1M-AEN: `board.yaml`
`cameras:` selection does not support IMX219 on a Zephyr core.

**Driver patch (issue #3245).** The v4.5.0 driver has three faults. It reports
456 MHz but sends 400 Mbit/s per lane. At 15 fps its readout, 60 Mpixel/s, is
slower than that 80 Mpixel/s link, and with only the link fixed it is slower in
both frame rate settings. It reports BGGR, but never writes
`IMX219_CCI_ORIENTATION` (0x0172), so the sensor sends RGGB. Three upstream Zephyr
commits fix this, and the SDK carries them in
`zephyr/patches/zephyr/0009-imx219-link-rate-and-bayer-order.patch` until the
Zephyr pin contains them:

- `f4cf2bb39c11`: `PLL_OP_MPY` 50 -> 114.
- `211938ceaa93`: `VTPXCK_DIV` 4 -> 5 and `PLL_VT_MPY` 30 (15 at 15 fps) ->
  57, with the frame rate set by the frame length.
- `ba898d8c4dd2`: the reported formats are SRGGB8 / SRGGB10P (RGGB).

`scripts/bootstrap.sh`, or `west patch --dst-module zephyr apply`, applies
it. An IMX219 build without it stops at configure time and says what to run.
The ISP-Pico camera backend asks this sensor for SRGGB10P.

With the patch, from the 24 MHz oscillator and 2 lanes:

| Quantity | Calculation | Value |
|---|---|---|
| Lane rate | 24 MHz / 3 * 114 / 1 | 912 Mbit/s per lane |
| Link frequency (DDR) | 912 / 2 | 456 MHz, as reported |
| Pixel rate, readout | 24 MHz / 3 * 57 / (5 * 1) * 2 pixels | 182.4 Mpixel/s |
| Pixel rate, RAW10 on the link | 912 * 2 lanes / 10 | 182.4 Mpixel/s |
| Line time | 3448 / 182.4 Mpixel/s | 18.90 us |
| Frame length, 640x480 at 30 fps (default) | 182400000 / (3448 * 30) | 1763 lines |
| Frame length, 640x480 at 15 fps | 182400000 / (3448 * 15) | 3526 lines |

A frame is never shorter than its height + 32 lines, so tall formats run
slower than asked. `get_frmival` and `set_frmival` now return the achieved
rate, for example 21 at 3280x2464 (2496 lines).

**Exposure and frame rate change with the patch.** The default exposure stays
100 lines, but its time falls to 1.89 ms, from 5.75 ms with the old default
(15 fps setting) or 2.87 ms with the old 30 fps setting. A fixed exposure value
therefore gives a darker picture. The old real rates at 640x480 were not the
ones asked for: about 34.8 fps for "15" and 69.6 fps for "30" (calculated).

The driver has no `VIDEO_CID_PIXEL_RATE` control, and it leaves `OPPXCK_DIV` at
10 for RAW8 too (the Linux driver writes the bit depth there), so treat RAW8 as
unproven. All of this, the Bayer order included, comes from the sources and the
upstream commit messages, not from a picture. **The patched driver was built
only, never run with a camera.**

**Pixel clock**, for the reported 456 MHz:

- RAW10: 456 MHz * 2 * 2 lanes / 10 = 182.4 Mpixel/s, below the 200 MHz
  CSI-2 pixel-clock maximum.
- RAW8: 228 Mpixel/s, above the maximum; refused with `-ERANGE`.

For RAW10 the CSI-2 driver first asks for 1.2 x the pixel rate (218.88 MHz).
That does not fit, so it falls back to the bare rate and runs at the maximum
with less than 20% margin. This is the expected `LOG_WRN` path in
`zephyr/drivers/video/video_csi_dw.c`; the first-light example sets
`CONFIG_LOG=n`, so it prints nothing there. The margin is not proven on
hardware.

The example captures 640x480, a centred crop of the 3280x2464 array, not a
binned view. A frame is 614400 bytes, so the default two buffers fit the 2 MiB
pool.

**Before a first run on the E1M-EVK:** an E1M-AEN hw_rev r2 SoM needs the
P/N-crossing adapter described above. Whether the module enables itself on J5
without the pin-11 pull-up rework
([`docs/boards/e1m-evk.md`](boards/e1m-evk.md)) is unknown.

## Build coverage

`tests/zephyr/video_sensors` runs a real ztest for OV9281 (`ov9281_test.c`)
and OV5647 (`ov5647_test.c`), each against its own I2C emulator, on
`native_sim` and `native_sim/native/64`: OV9281 checks
`get_caps`/`set_format`/register programming/exposure range check; OV5647
checks the chip-ID probe, the lane-park sequence and its write ORDER (not
just final register values), the PLL/MIPI-TX pad-drive registers from
issue #2248's run-52 fix landing before the park (not after), the
full-FOV binned 640x480 mode (window, output size, subsample, per-mode
HTS/AEC band step, and reference orientation, runs 61/62) landing after
the `0x3034` bit-mode write and before the park, an EXHAUSTIVE
table-driven check of every `ov5647_init_regs[]` common-init entry (not
a sample -- an earlier version of this table missed `0x303c`/`0x3106`/
`0x301c`, and a round-4 review found it ALSO missed `0x3503`/`0x350c`/
`0x350d`; a mutation test deleting any of the six from the driver left
every test in the suite passing before each was added), a guard that
`0x5001`/`0x5002`/`0x4050`/`0x4051` are never written, that switching
640x480 -> another size -> back never leaves binning/HTS/AEC-band-step
armed on a crop window (the run-54 ordering trap, checked via the WRITE
LOG on the crop side too since round 4, not just a final-value readback
that a stale prior-mode value could coincidentally satisfy), that the
frame rate does not stick at a prior mode's clamped value after a later
format change and preserves a numerator != 1 request across one (issue
#2248 fix-up rounds 3-4), `ov5647_enum_frmival()` accepting 60 fps and
rejecting 90 fps at 640x480, that `VIDEO_CID_HFLIP`/`VIDEO_CID_VFLIP`
survive a format change instead of being silently wiped by it, and (round
4) that `get_format()` reports each of the four Bayer orders those ctrls
produce. A `ZTEST_SUITE` before-hook resets both flip ctrls, the frame
interval and the format ahead of every test (round 4), replacing
per-test in-test cleanup that a failed assertion could skip.

`tests/zephyr/video_sensors` also runs a real ztest for IMX296
(`imx296_test.c`) against its own I2C emulator (`imx296_emul.c`), cloning
the OV5647/OV9281 emulator+ztest shape: the `SENSOR_INFO` identity probe
(both the bench-confirmed `0x4A00` accept path and an -ENODEV reject on any
other value), the `STANDBY`/`XMSTA` idempotent-quiesce write sequence
(order, not just final values -- exit-standby-read-SENSOR_INFO-re-park must
happen before the `VMAX`/`HMAX`/`INCKSEL`/CSI-timing "S" registers), the one
`1456x1088 SRGGB10P` format via `get_caps`/`set_format`, and the exposure
(`SHS`, lines-of-integration-to-register-value inversion) and gain
(`GAIN`, 0-480 range) control paths, and (issue #2287's trigger-mode
addition) `IMX296_CID_TRIGGER_MODE`: the free-run default's `TRIGEN`/
`LOWLAGTRG`/`SYNCSEL` writes land unchanged on `video_stream_start()`, setting
the ctrl writes nothing to the emulator until the NEXT stream start (proving
the deferred-write contract "Mode Transitions ... must be done via sensor
standby" requires), setting the ctrl while already streaming is rejected
`-EBUSY`, fast-trigger mode's `TRIGEN`/`LOWLAGTRG` values land on that next
start, and switching back to free-run and restarting restores both registers
to 0. Free-run CSI-2 streaming and capture ARE bench-verified (see the driver
section above); fast-trigger mode itself is not -- this test suite is the
only executable proof its register-level logic behaves as written; it does
not substitute for a real trigger-mode capture.

**No emulator+ztest was added for IMX335 (issue #2327).** OV5647/OV9281/
IMX296 above each get one because alp-sdk carries their WHOLE driver
(Tier 1 / Tier 1.5 / ADR-0017-ADJACENT) with no upstream test coverage to
lean on. IMX335's driver itself is ALSO ADR 0017 Tier 1 (upstream-native --
upstream Zephyr's own driver, patched rather than authored), and the
patch's register writes are all bench-verified directly against real
silicon (bench runs 316-331: 0 CSI CRC errors, 0 IPI-fatal events, 6/6
clean captures) -- a stronger form of proof for THIS specific silicon than
an emulator ztest would add, since an emulator cannot reproduce the
CRC/timing failure modes the bench found in the first place. Writing a
from-scratch emulator to re-prove upstream's own identity/init/
register-write logic (the part this patch does NOT touch) would still
duplicate Zephyr's own test coverage of a driver alp-sdk does not own; none
of the other pure-upstream-driver patches in `zephyr/patches.yml` (the
mcuboot/`zephyr` clock-control, IPM or Kconfig patches) carry an alp-sdk
ztest of their own either, for the same reason. **A `csi-pixclk-hz` /
Camera-mode-HSD unit test was considered and NOT added for the same reason
as `csi-hline`/`csi-vtotal` (issue #2287 Stage B) before it:
`video_csi_dw.c` has zero test coverage in this tree today** (it drives
Alif-specific hardware registers with no `native_sim` emulation target)
**-- there is no existing harness to extend, and this logic's real proof is
the bench result above, not a unit test of the arithmetic in isolation.**
The build-time proof this change gets on every CI run: the AEN803
`aen-camera-firstlight` IMX335 scenario (`testcase.yaml`) compiles with the
patch applied and the shield's Camera-mode `csi-pixclk-hz` DT property
present in the generated devicetree.

**Stage B's own gain-conversion math (issue #2327) IS covered by a unit
test** -- unlike the raw-capture patch above, `tests/zephyr/isp_ae_conv`
(`zephyr/drivers/video/isp_sns_gain_conv.h`, no Zephyr/hal_alif dependency,
pure logic) gained cases for the `ctrl_per_db_tenth`-scaled conversion this
sensor's milli-dB `VIDEO_CID_ANALOGUE_GAIN` control needed: the identity
case (`ctrl_per_db_tenth = 1`, proving IMX296's existing behaviour is
unchanged), IMX335's own 30.0 dB cap, and an exhaustive per-table-entry
check that the pushed control value is an EXACT multiple of the sensor's
300 mdB register step, AND that the rounding is to the nearest such
multiple (bounding its distance from the un-rounded scale-up at half a
register step) rather than merely floored to one. That last case exists
BECAUSE bench run 332 alone would NOT have caught the bug it guards
against -- a systematic under-drive of at most one register count
(~0.3 dB) is well within the AE loop's own convergence noise and would not
show up as a visibly wrong image the way the raw driver patch's CRC/timing
storms did; the unit test is the stronger proof for this specific failure
mode, not merely an equally-good alternative to a bench run.

## First-light example

`examples/aen/aen-camera-firstlight` opens each shield through the portable
`<alp/camera.h>` API and captures one frame with a timeout, on the
E1M-EVK's `e1m_evk_rpi_csi` carrier connector shield. See that example's
README for what each printed line means and the expected result per module
-- the OV9281, OV5647, IMX296 (free-run) and IMX335 paths are all
bench-verified for raw capture (see their driver sections above); the
IMX296 `#elif` (`raspberry_pi_global_shutter_camera` shield) and the IMX335
`#elif` (`innomaker_cam_imx335` shield, first frame discarded -- see that
driver section above) both capture a real frame off real silicon in this
build mode -- see each driver section above for the bench numbers and what
remains unverified (IMX296: ISP-Pico, AE, fast-trigger; IMX335: frame
rate/fps, ISP/AE/colour, full-resolution mode).

The IMX219 `#elif` (`raspberry_pi_camera_module_2` shield) builds only and has
not been tested on hardware; see the IMX219 section above.

The example also has an opt-in `-DAEN_CAMERA_TRIGGER=ON` CMake build mode
(issue #2287): arms `IMX296_CID_TRIGGER_MODE`, then pulses a GPIO
(`trigger_gpio.overlay`, Alif P5_1 / EVK_PIN_CK_DIO4) to capture and
timestamp a few frames off the sensor module's J3 Trig+ header, instead of one
free-run capture. Compiles clean with 0 warnings against both variants; this
build mode has not been benched -- see the IMX296 driver section above.

## ISP-Pico example (`examples/aen/aen-isp-capture`)

Real sensor frame through the ISP-Pico pipeline (`sensor -> csi -> cam ->
isp -> memory`), with AE + AWB driven through `isp_pico.c`'s standard video
ctrl registry rather than a fixed manual exposure -- OV5647 is the default
build, `-DAEN_ISP_IMX296=ON` selects IMX296's 1280x960 ROI crop instead
(issue #2287 Stage B). See that example's own README.md for the build
commands, diagnostic knobs (`AEN_ISP_N_FRAMES`, manual exposure/gain
overrides, raw `SHS`/`GAIN` register dumps), and the OV5647-vs-IMX296
capability table. IMX296's data path (run 297) and AE convergence (runs
309/310) are bench-verified; colour is not -- no IMX296 AWB/CCM
calibration table exists yet, see the IMX296 driver section above.

## Continuous-stream example (`examples/connectivity/camera-mjpeg-stream`)

Portable `<alp/camera.h>` + `<alp/jpeg.h>` MJPEG-over-HTTP server; its
`CONFIG_CAMERA_MJPEG_STREAM_1280X960` variant reuses OV5647's 1280x960
binned mode's SRAM0/buffer-pool budget for IMX296's 1280x960 ROI crop
unchanged (same NV12 frame size either way, only the `SHIELD` differs) --
issue #2287 Stage B unit 5. AE on, AWB at the ISP's stock default (no
IMX296 calibration). Bench-verified end to end, runs 312-314: DHCP lease +
`/stream`/`/snapshot.jpg` served, 61 fps encode, 0 encode failures, up to
28.3 fps / 885 KB/s delivered to one client. See that example's own
README.md for the build command and full bench history.
