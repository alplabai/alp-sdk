# V2N / V2N-M1 MIPI CSI-2 camera path (Linux, opt-in)

Issue #1149. The RZ/V2N has two MIPI CSI-2 receivers feeding the CRU
(R01UH1071, "Camera Data Receiver Unit (CRU)" chapter). Until now no
carrier DT node wired one to a sensor. This adds an **opt-in** Linux
path on the A55; the default dtb is unchanged.

**Status** (E1M-V2M103 `2026W38-0008` on the E1M-X EVK):

- IMX296LQ (generated fragment): bench-proven 2026-10-08 on V2M103.
- OV9281: the hand-written DT was bench-proven 2026-10-02; the generated
  OV9281 fragment is pending re-bench.
- Raspberry Pi Camera Module 1 (OV5647): bench-verified for streaming
  2026-12-18 on V2M103 CAM0/J5, 1296x972 `SBGGR10_1X10`, 30 fps (CRU
  interrupts 30/s), with `lane-polarities` left at no swap.
- Every other module: **BENCH-UNVERIFIED**.

bitbake has not been run on the fragments.

The `<alp/camera.h>` backend on top of it is bench-verified for RAW10 on
E1M-V2M103 with an IMX296LQ (see "Using `<alp/camera.h>` on Linux").

## What is wired

The camera devicetree and kernel config are **generated** from metadata by
`scripts/gen_camera_dt.py` (#2633); adding a camera is a metadata-only change
(`metadata/camera_modules/<module_id>.yaml` plus its chip's `drivers.linux`
block) followed by `python3 scripts/gen_camera_dt.py`. The exception is a
driver marked `opt_in` in `metadata/os/linux-kernel-drivers.yaml`: the
`linux-renesas` bbappend also names its module ids.
`scripts/check_camera_parity.py` fails CI when a committed generated file
drifts from the metadata.

| Piece | File (`meta-alp-sdk/recipes-kernel/linux/linux-renesas/`) | Source |
|---|---|---|
| Sensor + CSI-2 + CRU0 fragment, one per connector x module | `e1m-x-evk-cam0-<module_id>.dtsi` (generated) | `metadata/camera_modules/`, `metadata/chips/<chip>.yaml` `drivers.linux`, `metadata/boards/e1m-x-evk.yaml` `camera_connectors`, SoM `pad_routes`, SoC `linux_dt` |
| Kernel config: CSI-2 receiver, CRU and every module's sensor driver except the opt-in one, built in on every V2N/V2M machine | `camera-sensors.cfg` (generated) | SoC `linux_dt.CSI0.kconfig`, each chip's `drivers.linux.kconfig` |
| Kernel config of the opt-in `vc_mipi` driver, merged only when a Vision Components module is selected | `camera-vc_mipi.cfg` (generated) | the same, plus `opt_in` in `metadata/os/linux-kernel-drivers.yaml` |
| Board dtb = base board + fragment | `#include` appended to the staged `e1m-v2{n,m}101-x-evk.dts` by the `linux-renesas` bbappend | `ALP_CAMERA_CAM0` |
| Selection | `ALP_CAMERA_CAM0` in `linux-renesas_%.bbappend` | |

What the generator derives for a module on `CAM0`: the sensor compatible,
clock, supplies, reset property, `link-frequencies` and `clock-noncontinuous`
from the chip's `drivers.linux`; the I2C address and oscillator from the
module; the receiver / capture labels, the RIIC2 pin muxing and the GD32
bridge line of the mux-select hog from the SoM `pad_routes` and SoC
`linux_dt`; the sensor `*-supply` binding to a fixed always-on regulator and
`lane-polarities` from the module's `lane_polarity` (default: no swap);
the connector contributes `supply`. A pad the
SoM route records as `TBD` or `unrouted` (CAM0 enable and reset) is listed in
the fragment's header as not modelled, with the SKUs. A module that routes
more lanes than the connector carries gets no fragment.

Each fragment also sets `aliases { alp-camera<N> = &cam<N>_sensor; }` for
connector `CAM<N>` (CAM0 -> `alp-camera0 = &cam0_sensor;`): the `<alp/camera.h>`
Linux backend resolves `camera_id` N through that alias to the sensor node and
walks the media graph from there to `/dev/video*`.

Bench status: see **Status** at the top. The IMX296LQ path
(`raspberry_pi_global_shutter_camera`: 1 lane, 54 MHz inck, RIIC2 at
400 kHz, `SBGGR10_1X10` 1456x1088 at 60.04-60.38 fps, zero CSI/CRU errors
over 300 frames; colour / AWB not tuned) was proven in two steps on
2026-10-08:

- Patch 0028 with plain `compatible = "sony,imx296"` (auto-identify) passed
  6/6 boots (`found IMX296LQ`, 60.38 fps). Without the 2-5 ms settle delay
  the `SENSOR_INFO` read right after standby returns `0x0000` and probe
  fails with `invalid device model 0x0000`.
- The generated cam0 DTB (built with the kernel make rule) booted: dtc is
  clean at the default warning level (`W=1`: 37 pre-existing SoC warnings
  only), the `alp-camera0` alias resolves to the sensor subdev's `of_node`,
  probe succeeds, it captures at 60.38 fps and `<alp/camera.h>` returns
  `ALP_OK`. Its camera nodes are identical to the hand-made bench DT apart
  from the pinctrl group name.

The IMX296 fragment names `sony,imx296lq` (`linux_compatible` in the module
yaml, which must be one of the chip's `drivers.linux.variants`) because the
module carries the colour part and the explicit variant skips the
auto-identify entirely. Every fragment of a module whose `linux_bench` is
not `verified` carries a `BENCH-UNVERIFIED` header line.

## Enable

```
# conf/local.conf: one module_id from metadata/camera_modules/
ALP_CAMERA_CAM0 = "innomaker_cam_ov9281"
```

An unknown id aborts the bake and lists the available ones. Bake as usual
(`docs/build-yocto-v2n.md`). The fragment is folded into the stock
`renesas/e1m-v2{n,m}101-x-evk.dtb`, the only name U-Boot's `alp_fdtfile`
selects, so no `fdtfile` change is needed. Unset (the default) leaves
the shipped dtb unchanged.

The fragment uses RIIC2 (P34/P35, E1M I2C2) for the sensor. That bus belongs
to the A55 by default (`e1m_i2c2` in
`metadata/e1m_modules/v2n/core-ownership.yaml`), so
`scripts/check_amp_pad_claims.py` reports a CM33 board that enables it.

A module only gets a fragment (and its sensor driver a line in
`camera-sensors.cfg`, or its own `camera-<driver>.cfg` when opt-in) when the BSP kernel can serve it, per
`metadata/os/linux-kernel-drivers.yaml`: the driver is native, or the alp
patch that adds it (or its lane count) exists in `linux-renesas/`. A module
whose chip has no `drivers.linux` block is skipped silently; one skipped for
a missing patch is reported by `gen_camera_dt.py`. All seven modules qualify
today:

| `ALP_CAMERA_CAM0` | Sensor | Lanes | Bench |
|---|---|---|---|
| `raspberry_pi_global_shutter_camera` | IMX296LQ (patch `0028`) | 1 | bench-proven 2026-10-08 |
| `innomaker_cam_ov9281` | OV9281 (`ovti,ov9282`, patch `0030`) | 2 | hand-written DT bench-proven 2026-10-02; generated fragment pending re-bench |
| `raspberry_pi_camera_module_2` | IMX219 | 2 | BENCH-UNVERIFIED |
| `raspberry_pi_camera_module_1` | OV5647 | 2 | bench-verified 2026-12-18 (30 fps, 1296x972 SBGGR10, no lane swap) |
| `innomaker_cam_imx335` | IMX335 2-lane (patch `0029`) | 2 | BENCH-UNVERIFIED |
| `vc_mipi_imx568` / `vc_mipi_imx568c` | Vision Components IMX568 mono / colour (`vc,vc_mipi`, opt-in patch `0038`) | 2 | BENCH-UNVERIFIED |

`clock-noncontinuous` (the OV9281 endpoint): the native 6.1 `ov9282.c`
ignores it and always writes the gated MIPI clock (`0x4800 = 0x20`); the
v6.6 backport of patch `0030` writes it only when the endpoint sets the
property. The chip's `endpoint_flags` carries it so the bench-proven gated
clock survives the driver swap.

## Not modelled (open, see the CSI TODO in `e1m-x-evk.dtsi`)

- CAM0 enable / reset (E1M IO18 / IO20): see
  "CAM0 enable and reset" in this guide.
- The GD32-owned camera LDOs: Linux does not sequence sensor power. The mux
  select (IO16) is a GD32 bridge line and is hogged by the fragment.
- CAM1: its control bus (E1M-X I2C3) terminates on the GD32 bridge; Linux
  reaches it as adapter `i2c3` through the bridge's I2C proxy (protocol >= 0.17).
- Connector-to-receiver and lane mapping (CAM0 -> receiver 0, 2 lanes
  is an assumption).
- The Zephyr/CM33 side (`src/backends/camera/v2n_n44_isp.c`) is a
  separate gap: no upstream Zephyr RZ/V CSI-2 driver. Untouched.

## CAM0 enable and reset (#3249)

Linux cannot control `CAM0_EN` or `CAM0_RST` on any V2N or V2M module today:

| Signal | E1M pad | V2M (`E1M-V2M101`..`106`) | V2N (`E1M-V2N101`..`106`) |
|---|---|---|---|
| `CAM0_EN` | IO18 (AR26) | DX-M1 boot strap `BOOT_CFG3` | not confirmed (`TBD`) |
| `CAM0_RST` | IO20 (AR27) | DX-M1 boot strap `BOOT_CFG1` | not confirmed (`TBD`) |

**On V2M** the two pads go to the DEEPX DX-M1, not to an RZ/V2N or GD32 pin
(from Alp Lab's module records; not measured on each SKU). The generated
fragment therefore has no `reset-gpios` / `pwdn-gpios` and no enable hog, and
its header says so. The carrier has to set the level of both lines. A camera
that needs a reset pulse or a switched enable from Linux does not work on CAM0.

**The carrier can change how the DX-M1 boots.** The DX-M1 reads its straps
at reset. IO20 is one of the three boot mode straps, with IO17 and IO19. A
carrier or a camera that drives or pulls IO20 can put the DX-M1 in a
different boot mode, and one that drives or pulls IO18 changes `BOOT_CFG3`.
The X-EVK pulls IO17, IO19 and IO20 up; boot mode 0 needs all three low
([`provisioning-v2n.md`](provisioning-v2n.md)). `CAM0_RST` is active-low, so
with IO20 held low a camera that uses this line stays in reset.

**On V2N**, which has no DX-M1, it is still open where the two pads go. Do
not design a carrier that expects Linux to drive them.

## First-boot runbook

0. Safety: the RIIC2 lines have no internal pull-up in the fragment.
   Confirm the CAM0 camera LDO is on (bridge GPIO, GD32-owned) before
   booting the camera-enabled dtb, and check whether the carrier fits external
   pull-ups; if it does not, add `bias-pull-up` back only after that.
1. Before baking, diff the `csi20` / `cru0` labels and OF-graph in the
   fragment against the OV5645 nodes in the BSP's
   `r9a09g056n48-rzv2n-evk.dts`; correct the fragment if they differ.
2. Boot the camera-enabled dtb (the image needs `i2c-tools` and `v4l-utils`; they
   are not BusyBox applets), then:
   ```
   dmesg | grep -iE "imx219|csi|cru"
   i2cdetect -y 2                     # expect 0x10 (UU once bound)
   media-ctl -p                       # find the CRU video node + entities
   ```
3. Set the pipeline (entity names come from `media-ctl -p`; format for
   IMX219 2-lane RAW10):
   ```
   media-ctl -d /dev/media0 -V "'imx219 2-0010':0 [fmt:SRGGB10_1X10/1920x1080]"
   media-ctl -d /dev/media0 -V "'<csi2 entity>':0 [fmt:SRGGB10_1X10/1920x1080]"
   ```
4. Capture:
   ```
   v4l2-ctl -d /dev/video0 --set-fmt-video=width=1920,height=1080,pixelformat=RG10 \
            --stream-mmap --stream-count=30 --stream-to=/tmp/f.raw
   ```
   Pass: 30 frames, no `dmesg` CSI errors. Fail modes to record: no
   `0x10` on I2C (power/enable sequencing, not modelled), probe fails
   (wrong sensor / lanes), no frames (lane count or graph mismatch).

Report the outcome on #1149 before treating any of this as verified.

## Sensor drivers available (#2618)

`camera-sensors.cfg` builds these drivers, plus the RZ/G2L-family CSI-2
receiver and CRU, into the kernel (`=y`) on every V2N/V2M machine -- built
in rather than as modules because the `alp-image-*` images install no
`kernel-modules` package -- so a camera works once its devicetree node is in the dtb,
without any per-sensor kernel switch. The one exception is `vc_mipi`: its
patch and config join the kernel only when `ALP_CAMERA_CAM0` selects one of
its modules. Every module with a generated CAM0
fragment (above) selects its node with `ALP_CAMERA_CAM0`; any other sensor
needs your own node on the CAM0 I2C bus and a `csi20` endpoint.

| Sensor | Kernel driver | Lanes | Modes / formats | Notes |
|---|---|---|---|---|
| OV9281 (mono) | `ov9282` (v6.6, patch 0030) | 2 | 1280x720, 1280x800, 640x400; `Y10_1X10` and `Y8_1X8` | Hand-written DT bench-proven at 1280x720 (2026-10-02); generated fragment pending re-bench |
| OV5647 | `ov5647` (in 6.1) | 2 | `SBGGR10_1X10` modes of the 6.1 driver | Bench-verified for streaming 2026-12-18 on E1M-V2M103 CAM0/J5: 1296x972 `SBGGR10_1X10`, 30 fps, lane polarity `<0 0 0>` |
| IMX219 | `imx219` (in 6.1) | 2 | Bayer modes of the 6.1 driver | BENCH-UNVERIFIED (#1149) |
| IMX296 (mono / colour) | `imx296` (v6.6 backport, patch 0028) | 1 | 1456x1088; `Y10_1X10` mono, `SBGGR10_1X10` colour | IMX296LQ (colour) bench-proven 2026-10-08 on E1M-V2M103 CAM0/J5 (generated fragment; 60.38 fps, zero CSI/CRU errors); colour / AWB is not tuned. No external trigger (XTRIG) in the driver: free-running only. No `sony,imx296.yaml` binding in 6.1, so `dtbs_check` does not validate the node |
| IMX335 | `imx335` (6.1 + patch 0029) | 2 or 4 | 2 lanes: 1296x972 `SRGGB10_1X10`; 4 lanes: 2592x1940 `SRGGB12_1X12` and 1296x972 `SRGGB10_1X10` | BENCH-UNVERIFIED. With 2 lanes the 12-bit full frame does not fit the link at the default HMAX, so it is hidden |
| IMX568 (Vision Components module, mono / colour) | `vc_mipi` (vendor GPL-2.0, opt-in patch 0038) | 2 (X-EVK CAM0); the module also runs 4 | RAW8, RAW10, RAW12 at 2464x2064, with and without 2x2 binning, as `Y8`/`Y10` (mono) or Bayer (colour); mono `Y12` has no receiver entry | BENCH-UNVERIFIED. Mono/colour, lane rate and modes are read from the module at probe. Sensor `0x1a` is the DT node; the module controller `0x10` is found by the driver. External trigger and strobe go through the driver's V4L2 controls ("Trigger Mode", "IO Mode", "Single Trigger") and need the module's trigger input wired. 2-lane RAW8 may exceed the receiver's 2128 Mbps cap (computed from the vendor mode table, not measured) |

Devicetree each driver needs (all on the sensor's I2C node and its `port`
endpoint; lane polarity goes on the `csi20` endpoint, see patch 0017):

- **IMX568 (Vision Components)**: `compatible = "vc,vc_mipi"`, `reg = <0x1a>`,
  endpoint `data-lanes = <1 2>`. The driver reads no clock, supply, enable or
  reset from the devicetree (see "Vision Components IMX568" in this guide). It
  exposes `V4L2_CID_PIXEL_RATE` (lane rate x lanes / bits per pixel) because
  `rzg2l_csi2_calc_mbps()` derives the D-PHY rate from it alone; the lane rate
  comes from the module descriptor.
- **IMX296**: `compatible = "sony,imx296"` (or `sony,imx296ll` / `sony,imx296lq`
  to force mono / colour; plain `sony,imx296` auto-detects, which needs the settle delay patch 0028
  adds after leaving standby), `reg = <0x1a>`.
  `clocks` of 37.125, 54 or 74.25 MHz (`clock-names = "inck"`),
  `avdd-supply`, `dvdd-supply`, `ovdd-supply`, endpoint `data-lanes = <1>`.
  The driver does not parse the endpoint, so the lane count is only what
  the receiver endpoint says.
- **IMX335**: `compatible = "sony,imx335"`, `reg = <0x1a>`. A 24 MHz
  `clocks` entry (any other rate is rejected), `avdd-supply`, `ovdd-supply`,
  `dvdd-supply`, optional `reset-gpios`. Endpoint
  `data-lanes = <1 2>` (2 lanes) or `<1 2 3 4>` and
  `link-frequencies = /bits/ 64 <594000000>;` for both. The CRU captures
  the 10-bit binned mode as `CR10` with bytesperline `1296 * 8`. The
  2-lane 12-bit full frame is intentionally not offered.
- **OV9281 / OV9282**: endpoint `link-frequencies = /bits/ 64 <400000000>;`,
  `data-lanes = <1 2>`, and `clock-noncontinuous;` for the gated MIPI clock
  (without it the driver uses a continuous clock and different timing).

## Vision Components IMX568 on CAM0 (J5), opt-in (#3118)

**BENCH-UNVERIFIED.** No IMX568 module was available: the driver compiles
against the BSP kernel, but it has never found a module or captured a frame on
V2N or V2M. Issue #3118 stays open until one has run.

Select `ALP_CAMERA_CAM0 = "vc_mipi_imx568"` (mono) or `"vc_mipi_imx568c"`
(colour). Only then does the bbappend add patch `0038` and
`camera-vc_mipi.cfg`; any other build has the same kernel as before.

**CAM0 enable and reset are not used.** The driver asks for no GPIO. It resets
the sensor through a register of the module controller (I2C `0x10`). This is
what the fragment relies on, because Linux cannot drive `CAM0_EN` (IO18) or
`CAM0_RST` (IO20) on V2M, and their route on V2N is not confirmed. For this
module it means:

- The carrier alone sets the level of both lines, and J5 supplies 3V3 all the
  time. Check in the module's documentation that these levels let it start;
  this was not checked.
- Linux cannot switch the module off or pulse a hardware reset. If the module
  controller stops answering on I2C, only removing power restarts it.
- On V2M both pads are boot straps of the DEEPX DX-M1. Do not wire them so
  that the camera module or the carrier drives them to suit the camera.

**Lane polarity is a guess.** The module YAML names no `lane_polarity`, so the
fragment assumes no swap. This was never checked, and a wrong value can do more
than give no picture: the OV5647 on the same connector with the wrong polarity
gave no frames, the stream hung and the board reset. Be ready for that at the
first test. If no frames arrive, first add `lane_polarity: [1, 1, 1]` to
`metadata/camera_modules/vc_mipi_imx568.yaml` (or `vc_mipi_imx568c.yaml`), run
`python3 scripts/gen_camera_dt.py` and build again.

**Without a module the boot takes longer.** The driver is built into the kernel
and searches for the module controller at I2C `0x10` for about 2 seconds, then
the probe fails with one message. If the I2C bus hangs, it stops after the
first timeout (about 1 second). Another camera at `0x10`, for example an IMX219,
also gives a failed probe with one message.

**Also open:** the 2-lane data rates, and whether the module's current draw fits
the J5 supply.

## OV9281 on CAM0 (J5), opt-in (#2612)

A monochrome OmniVision OV9281 (RPi-style 15-pin module) on the E1M-X-EVK
CAM0 connector. Same receiver path (`csi20` -> `cru0`), selected with
`ALP_CAMERA_CAM0 = "innomaker_cam_ov9281"`. Bench-proven on E1M-V2M103 (30/30
frames, 16.9 fps); needs patches 0016 and 0017.

Carrier facts the fragment encodes:

- CSI: J5 (2 lanes + clock) goes through a 2:1 CSI mux onto E1M-X CSI0.
  Mux select = E1M IO16 (`CAM0_MUX.SEL`), a GD32 bridge GPIO on V2N/V2M
  (line 7 of `gd32_gpio`, read from its `gpio-line-names`). It is hogged LOW
  (`cam0-mux-sel`) to pick J5.
- I2C: J5 -> level shifter -> E1M-X I2C2 (pads E63/E64) = RIIC2 (P34/P35)
  = `&i2c2`. Sensor at `0x60` (typical RPi OV9281); some modules use
  `0x70` -- change `i2c_addr_7bit` in the module YAML and regenerate if
  `i2cdetect` shows that.
- Camera enable (J5 pin 11, E1M IO18): not modelled, because Linux cannot
  drive IO18 (see "CAM0 enable and reset" in this guide); the
  carrier pull-down leaves the FET off.
- Power: J5 3V3 is always on. Clock: the module's own 24 MHz oscillator,
  represented by a `fixed-clock`.

`ov9282.c` facts (the v6.6 driver, backported by patch
`0030-media-i2c-ov9282-add-1280x800-and-640x400-modes.patch`): compatible
`ovti,ov9282` or `ovti,ov9281` (the driver accepts both; the generated
fragment uses `ovti,ov9282`, the chip's `drivers.linux.compatible`; the
OV9281 shares chip ID `0x9281`); 2 lanes; link frequency `400000000` Hz
only; three modes, **1280x720** (default), **1280x800** (full array) and
**640x400** (2x2 binned), each as `Y10_1X10` or `Y8_1X8`. The v6.6 driver
only writes the gated MIPI clock (`0x4800 = 0x20`) when the endpoint has
`clock-noncontinuous`; the bench-proven 0016/0017 run used the gated clock,
so the fragment sets it on `cam0_sensor_out`. It also requests
`avdd`/`dovdd`/`dvdd` supplies; the fragment binds all three to the
always-on 3.3 V `cam0_supply` regulator.
Streaming needs kernel patch
`0016-media-rzg2l-cru-add-Y10-Y8-greyscale-formats.patch` (applied
unconditionally by `linux-renesas_%.bbappend`): without it the RZ/G2L CSI-2
receiver has no Y10 entry, `media-ctl -V` of `Y10_1X10` on the `csi20` pad
reads back as `UYVY8_1X16`, and `VIDIOC_STREAMON` fails with `-EPIPE`.
With the patch the CRU captures it as `CR10` (RAW10, 64-bit packed: six
10-bit pixels per 8 bytes, MSBs padded).

**Lane polarity (patch 0017, #3178).** Whether the CSI-2 P/N pairs arrive
swapped at the RZ/V2N receiver is a property of the camera module and its
FFC, not of the J5 connector: on the same E1M-V2M103 + X-EVK J5 the
InnoMaker OV9281 needs every lane inverted and the Raspberry Pi Camera
Module 1 (OV5647) needs none. Each module therefore carries its own
`lane_polarity` in `metadata/camera_modules/<module>.yaml` (clock lane
first, `lanes + 1` entries, 1 = inverted; omitted = no swap) and the
connector has no polarity term. Bench results, all E1M-V2M103 + J5:

| Module | `lane-polarities` | Result |
|---|---|---|
| `innomaker_cam_ov9281` | `<1 1 1>` | SWAPCTL=0x30 delivered frames (2026-10-02, 30/30 frames) |
| `raspberry_pi_global_shutter_camera` (IMX296) | `<1 1>` | 60.38 fps (2026-10-08) |
| `raspberry_pi_camera_module_1` (OV5647) | `<0 0 0>` | 30 fps, CRU interrupts 30/s (2026-12-18) |
| `raspberry_pi_camera_module_1` (OV5647) | `<1 1 1>` | no frames, v4l2 stream hangs and the board reset (2026-12-18) |

The IMX335 and IMX219 modules have no bench evidence and so default to no
swap; set `lane_polarity` on them once measured. With the OV9281 swap missing the receiver
sees `CSI2nRXST = 0`, `DLST0`/`DLST1 = 0x4` (ECT ErrControl on the data
lanes), `PMST = 0x000F40CF` (clock-lane ULPS flags) and never a packet.
the OV9281 fragment sets `lane-polarities = <1 1 1>;` (clock + 2
data lanes inverted) on the `csi20` endpoint, and
`0017-media-rzg2l-csi2-honour-lane-polarities-via-SWAPCTL.patch` (applied
unconditionally) programs `CRUm_SWAPCTL` from it: bit 5 `S_DPDN_SWAP_DAT`
(all data lanes), bit 4 `S_DPDN_SWAP_CLK` (clock lane), bits 1/0 left 0
(RZ/V2H manual R01UH1032EJ0130 section 9.2). The hardware swaps all data
lanes or none, so a mixed data-lane setting fails probe with `-EINVAL`.
Nothing needs to be written by hand. 

Bench verification (needs `i2c-tools`, `v4l-utils`; find the RIIC2 bus
number with `ls -l /sys/bus/i2c/devices/` -- the adapter whose device
path contains `14400c00.i2c`):

```
dmesg | grep -iE "ov9282|csi|cru"
i2cdetect -y <riic2 bus>           # expect 0x60 (UU once bound)
media-ctl -p                       # CRU video node + entity names
v4l2-ctl -d /dev/video0 --list-formats-ext
```

Set the pipeline (entity names from `media-ctl -p`):

```
media-ctl -d /dev/media0 -V "'ov9282 <bus>-0060':0 [fmt:Y10_1X10/1280x720]"
media-ctl -d /dev/media0 -V "'<csi2 entity>':0 [fmt:Y10_1X10/1280x720]"
media-ctl -d /dev/media0 -V "'cru-ip-16000000.video':0 [fmt:Y10_1X10/1280x720]"
v4l2-ctl -d /dev/video0 --set-fmt-video=width=1280,height=720,pixelformat=CR10
v4l2-ctl -d /dev/video0 --get-fmt-video   # 10240 bytesperline, 7372800 sizeimage
v4l2-ctl -d /dev/video0 --stream-mmap --stream-count=10 --stream-to=/tmp/f.raw
```

`CR10` bytesperline is `1280 * 8 = 10240` and sizeimage
`10240 * 720 = 7372800` (the driver reserves 8 bytes per pixel; the CRU
writes the 64-bit packed data into each line). Observed line layout: 1280 px
= 214 packed 64-bit words (1712 B) plus 2 trailing words, well inside the
10240 B bytesperline. An 8-bit greyscale sensor
(`Y8_1X8`) uses `pixelformat=GREY` instead.

The other modes use the same recipe with the size changed, for example
the full array:

```
media-ctl -d /dev/media0 -V "'ov9282 <bus>-0060':0 [fmt:Y10_1X10/1280x800]"
media-ctl -d /dev/media0 -V "'<csi2 entity>':0 [fmt:Y10_1X10/1280x800]"
media-ctl -d /dev/media0 -V "'cru-ip-16000000.video':0 [fmt:Y10_1X10/1280x800]"
v4l2-ctl -d /dev/video0 --set-fmt-video=width=1280,height=800,pixelformat=CR10
```

(`640x400` likewise; `CR10` bytesperline is always `width * 8`.) The
non-720p modes and `Y8_1X8` are unverified on the bench.

The default image is dark (the `ov9282` driver defaults to exposure 642,
analogue gain 16). Raise them on the **sensor** subdev (find it with
`media-ctl -p`):

```
v4l2-ctl -d /dev/v4l-subdevN -c exposure=1000,analogue_gain=100
```

Pass: 10 frames, no CSI errors in `dmesg`. If `i2cdetect` sees nothing,
check the mux select (`gpioinfo | grep cam0-mux-sel` must read output,
low) and the module's I2C address.

## GStreamer source: `alpcamerasrc`

`v4l2src` and `videoconvert` cannot read the CRU's `CR10` capture format, so a
mono sensor cannot feed `omxh264enc` through them. `alpcamerasrc`
(`tools/gst-alpcamerasrc/`, recipe `gst-plugin-alp-camera`, pulled in by
`packagegroup-alp-camera` on V2N/V2M machines) is a live source on
`<alp/camera.h>`: the SDK unpacks `CR10` (NEON on AArch64) and the element
emits `GRAY8`, `GRAY16_LE` (10-bit sample scaled to the full 16-bit range) or
`NV12` (mono: Y = pixel, UV = 128) at the negotiated size and rate. The size
must be one the sensor produces natively; with no caps filter it defaults to
1456x1088 at 30 fps (the IMX296 mode). The framerate is rounded to an integer and must be one the
sensor mode supports (30000/1001 becomes 30); anything else fails
`alp_camera_open` during caps negotiation. Property `camera-id` (default `0`, `ALP_E1M_CAM0`).

Colour Bayer sensors (the colour IMX296 offers only `SBGGR10`; the colour
IMX568C needs the same) have no GREY8 path, so for `NV12` the element tries
mono first and then opens `ALP_PIXFMT_RAW10` at twice the requested size. The
CPU debayer is a 2x2 superpixel: each RGGB/BGGR/GRBG/GBRG quad becomes one
pixel (R, (G1+G2)/2, B) converted to BT.601 limited-range YUV with integer
coefficients, so the output is half the sensor size: ask for `NV12` at
728x544 on a 1456x1088 sensor. There is no ISP, no AWB and no AE. The camera
API does not report the Bayer order, so set `bayer-order` (`rggb`, `bggr`,
`grbg`, `gbrg`; default `bggr`, which is the IMX296 `SBGGR10`). `r-gain` and
`b-gain` (floats, default `1.0`, 0 to 16) are a fixed white balance applied
before the conversion.

Size negotiation: leave `width` / `height` out of the caps and the element
picks the size itself. The camera API cannot list a sensor's sizes, so
`fixate` opens the camera at each known native size (1456x1088, 1296x972,
2592x1944, 1920x1080, 1280x720, 640x480; mono first, then Bayer for `NV12`)
and takes the first that opens: the full size for mono, half for Bayer (OV5647
`SBGGR10` 1296x972 gives `NV12` 648x486). Explicit `width` / `height` are used
as given, and a sensor outside that list needs them spelled out.

```
gst-launch-1.0 alpcamerasrc ! video/x-raw,format=NV12 ! fakesink
```

```
gst-launch-1.0 alpcamerasrc bayer-order=bggr r-gain=1.0 b-gain=1.0 \
    ! video/x-raw,format=NV12,width=728,height=544,framerate=30/1 \
    ! omxh264enc ! h264parse ! rtph264pay ! udpsink host=<peer> port=5000
```

```
gst-launch-1.0 alpcamerasrc ! video/x-raw,format=NV12,width=1456,height=1088,framerate=30/1 \
    ! omxh264enc ! h264parse ! rtph264pay ! udpsink host=<peer> port=5000
```

Status: the conversions are host-tested
(`tests/yocto/gst_alpcamerasrc_convert.c`) and the recipe builds under Yocto.
Not run on silicon yet. Open: whether the gst-omx fork on V2N accepts `NV12`
from this source at the sensor's size (the VCD is specified for 1080p60), and
the delivered fps on the target.

## Using `<alp/camera.h>` on Linux

The portable `alp_camera_open()` works on the A55 through the V4L2 /
media-controller backend (`src/backends/camera/yocto_drv.c`). It is
sensor-agnostic: nothing in it names a sensor, so any camera with a mainline
V4L2 subdev driver and a media-graph path to a capture node works.
**Bench-verified on E1M-V2M103** (`2026W38-0008`, IMX296LQ colour sensor on
CAM0/J5): RAW10 frames match a `v4l2-ctl` capture, 30.00 fps is delivered at a
30 fps request, and the sensor's VBLANK is restored on close. Still
bench-unverified: `ALP_PIXFMT_RAW8` (the Bayer8 fourccs) and the direct 8-bit
path (Y8, including the stride repack for a node that pads its rows).

`camera_id` N is resolved through a device-tree alias. The generated CAM0
fragments set `alp-camera0 = &cam0_sensor;` themselves; a hand-written
carrier or sensor fragment **must** name the sensor node:

```
aliases {
	alp-camera0 = &ov9281;   /* the sensor's i2c node label */
};
```

Without that alias `alp_camera_open()` returns `ALP_ERR_NOT_READY` (as it
does for an alias with no probed sensor). The backend then scans every
`/dev/media*`, finds the `MEDIA_ENT_F_CAM_SENSOR` entity bound to that node,
follows the enabled links to the capture node, and never changes a link.

| Request | Result |
|---|---|
| `ALP_PIXFMT_GREY8` | Y8 sensor passes through; Y10 (`CR10`) is unpacked and `>>2` |
| `ALP_PIXFMT_RAW8` | Bayer8 / Y8 passes through |
| `ALP_PIXFMT_RAW10` | Bayer10 / Y10 (`CR10`) unpacked to one `uint16` per pixel |
| colour (RGB/YUV) | `ALP_ERR_NOSUPPORT` (no ISP in the path) |
| width x height | must be a size the sensor produces natively, else `ALP_ERR_INVAL` |
| `fps` | a request: VBLANK is clamped to the sensor's range; read the settled rate with `alp_camera_get_fps()` |

**Bayer colour sensors (IMX296LQ colour).** Without the ISP a colour Bayer
sensor is served as `ALP_PIXFMT_RAW10` (one `uint16` per pixel, still the
mosaic); `RGB565` and `GREY8` stay `ALP_ERR_NOSUPPORT` and `RAW8` needs an
8-bit Bayer code the sensor does not offer. The backend does not demosaic.
Bench facts this path is written against (E1M-V2M103, IMX296LQ colour on
CAM0/J5, 2026-10-08, observed with the V4L2 tools; the backend's own RAW10
capture was bench-verified on the same board, see the top of this section):
the chain is `imx296 9-001a`:0 ->
`csi-16000400.csi20`:0/1 -> `cru-ip-16000000.vide0`:0/1 -> `CRU output`
(`/dev/video0`) with every link immutable and enabled; the sensor emits
`SBGGR10_1X10/1456x1088`; the capture fourcc is `CR10`, 11648 bytes per line,
12673024 bytes per frame; `CR10` packs 6 pixels per little-endian 64-bit word,
LSB first, with 4 padding bits; the stream runs at 60.04-60.10 fps.

A frame the kernel marks corrupt (`V4L2_BUF_FLAG_ERROR`) or short is dropped
and `alp_camera_capture()` returns `ALP_ERR_IO`. `configure_isp` is
`ALP_ERR_NOSUPPORT`. RAW8 Bayer fourccs are unverified against the CRU format
table. A capture node whose `bytesperline` exceeds the width on an 8-bit format
is repacked row by row, so `alp_camera_capture()` always returns `width*height`
bytes.

**Known limits.** (1) A 60 fps request on the IMX296LQ settles near 40 fps
(24.9 ms per frame); the sensor and CRU can do 60 fps, the backend's frame
path cannot yet (#2792); see "Cached capture buffers" below. (2) A plain non-CMake static link of `libalp_sdk.a`
must add `-Wl,--undefined=_alp_backend_force_camera_yocto_drv`, otherwise only
the stub is linked; CMake consumers of `alp::sdk` get that option, and the
matching one for every other Linux backend, automatically (#2790). A
non-CMake link takes them from the installed `alp-sdk.pc`:
`pkg-config --cflags --libs alp-sdk` (#2829).
(3) One thread per handle: do not run `capture()` and
`release()` on the same handle concurrently.

**Cached capture buffers (not used on today's kernel, not run with a camera).**
The CPU reads the CRU buffers uncached. On an E1M-V2M103, copying one 1456x1088
RAW10 frame out of an uncached display buffer takes 16.59 ms, and 18.89 ms with
the unpack; a frame at 60 fps lasts 16.7 ms. A camera buffer was not measured.
The backend asks V4L2 for cached buffers (`V4L2_MEMORY_FLAG_NON_COHERENT`). The
CRU driver of today's kernel does not offer them, so the backend uses the
uncached buffers, as before and without an error.

What a kernel needs before the cached buffers can be used:

- **Permission:** the CRU driver must set `allow_cache_hints`. Patch `0039` in
  `meta-alp-sdk` does this, but no recipe lists it, because of the next point.
- **Cache work outside the interrupt:** the kernel cleans the cache when a buffer
  is queued, and invalidates it when the driver completes the frame. The CRU
  driver does that in its interrupt, with interrupts off. The invalidate must
  first move to the driver's `buf_finish`, which runs when the application takes
  the frame.
- **A smaller line pitch (recommended):** the kernel works on the whole buffer.
  This kernel counts 8 bytes per pixel for `CR10`, although 8 bytes hold 6
  pixels: 11648 bytes per line and 12673024 per frame at 1456x1088. The hardware
  needs a multiple of 128, so 2048 bytes per line and 2228224 per frame are
  enough. The backend reads the pitch from the driver and needs no change.

With a camera, measure first: the time with interrupts off for each frame and at
stream stop, lost frames at 60 fps, and that every picture is complete and new.
`tests/yocto/camera_cache_bench.c` needs no camera, but it only estimates the
kernel's cache work from user space.

The backend writes one debug line to syslog,
`alp_camera: cached capture buffers` or `alp_camera: uncached capture buffers`.

