# E1M-X V2N-M1 family

> V2N + on-module **DEEPX DX-M1** NPU.  AI-accelerator variant.

## SKUs

| SKU            | Memory                                | Status     |
|----------------|---------------------------------------|------------|
| `E1M-V2M101`   | 32 Gbit LPDDR4X + 32 Gbit eMMC + DX-M1| production |
| `E1M-V2M102`   | 64 Gbit LPDDR4X + 128 Gbit eMMC + DX-M1| production |
| `E1M-V2M103`   | 32 Gbit LPDDR4X + 128 Gbit eMMC + DX-M1| production |
| `E1M-V2M104`   | 32 Gbit LPDDR4X + 32 Gbit eMMC + DX-M1, N48 | preliminary |
| `E1M-V2M105`   | 64 Gbit LPDDR4X + 128 Gbit eMMC + DX-M1, N48 | preliminary |
| `E1M-V2M106`   | 32 Gbit LPDDR4X + 128 Gbit eMMC + DX-M1, N48 | preliminary |

V2M104-106 are the V2M101-103 memory tiers on the `R9A09G056N48GBG` (security
option: A55 Arm crypto extensions; `preliminary`, no N48 unit benched).  See [`v2n.md`](v2n.md#skus) for the N44/N48
split and the Renesas RZ MPU Security Package (NDA) follow-up.

## What's different from V2N base

V2N-M1 inherits the full V2N base module (see [`v2n.md`](v2n.md))
and adds:

| Component                | Where + how                                                |
|--------------------------|------------------------------------------------------------|
| **DEEPX DX-M1 NPU**      | On-module, PCIe                                            |
| `M1_RESET`               | Renesas-side GPIO controlling DX-M1 reset (active-low)     |
| 2 × PI3DBS12212A muxes   | Switch PCIe routing between DEEPX and the E1M edge         |
| 0.75 V DEEPX rail        | DA9292 CH2 (disabled on V2N base; brought up by U-Boot on M1, over RIIC8/BRD_I2C -- Cortex-A55/Linux-exclusive) |
| 3 × TPS628640 bucks      | DDR5/LPDDR rails for DEEPX (`0x44` / `0x4F` / `0x48`, all bench-confirmed, see below) |

## DEEPX bring-up

Four-step sequence, run **after** the Renesas side boots and
**before** the Linux kernel attempts to open the PCIe device.  Steps
1, 3, and 4 run in **U-Boot's `board_late_init()`**
(`meta-alp-sdk/recipes-bsp/u-boot/u-boot/
0004-rzv2n-dev-ALP-E1M-DEEPX-rail-bringup.patch` for step 1;
`0001-rzv2n-dev-EEPROM-gated-DEEPX-DX-M1-PCIe-bring-up.patch` for
steps 3-4) -- no application firmware (CM33 or Linux) writes or
re-runs them.  Step 2 (below) is not implemented by either patch; it
remains a bench-diagnostic check, not an automated bring-up step:

1. **Enable the 0.75 V DEEPX rail** via the secondary PMIC's CH2, over
   RIIC8/BRD_I2C.  This bus is Cortex-A55/Linux-exclusive
   (`metadata/e1m_modules/v2n/core-ownership.yaml`); U-Boot runs on
   the A55 before Linux starts, so it -- not the CM33 -- is the sole
   writer.
2. **ACK-probe** the DEEPX TPS628640 instances at `0x44` / `0x4F` /
   `0x48` to confirm population (self-regulating).  `deepx_lpddr_0v85`
   (`0x48`) only ACKs after step 1 drives `P64` high -- see the strap
   note below.
3. **Route the PCIe muxes** to the DEEPX path with the PI3DBS12212A
   driver (PD pin on Renesas `P80`, SEL pin on `P95`).
4. **Release `M1_RESET`** (Renesas `PA6`; active-low) -- ONLY once
   step 1 confirms the rail is power-good.  U-Boot drives `PA6` low on
   entry to the rail step, before `P64` goes high, so `PORES_N` is held
   low through the whole ramp of the `P64` rails, and releases it no
   sooner than 16 ms after `P64` (15 ms hold + 1 ms mux settle).  That
   covers the 11 ms reset-supervisor delay of the DEEPX DX-M1 reference
   design (BD5215G on `VDD18IO`).  On a V2M image whose EEPROM manifest
   is not (yet) `v2n-m1`, U-Boot still releases `M1_RESET` after a good
   rail step but leaves the PCIe mux alone.

### `deepx_lpddr_0v85` strap is resolved: `0x48` (#1163, #1845)

The third DEEPX buck (`tps628640`, role `deepx_lpddr_0v85`) is
`address_7bit: "0x48"` on the V2M pair --
`metadata/e1m_modules/E1M-V2M101.yaml` / `E1M-V2M102.yaml` /
`E1M-V2M103.yaml`.  **Bench-measured 2026-09-24 on E1M-V2M103:**
`0x48` ACKs on `BRD_I2C` only once `P64` (`DEEPX_CORE_0P75_EN`) is
driven high (step 1 above), and its VOUT reads `0x5A` (= 0.85 V:
0.4 V + 90 x 5 mV) -- matching the role.  This is the same address the chip's
own default strap gives, but that was NOT sufficient on its own to
resolve the strap (see the now-superseded collision history below);
the bench measurement is what confirms it.

Superseded history: this address was `TBD` because of an apparent
collision with `tmp112` (also nominally strappable to `0x48`..`0x4B`)
-- that premise no longer held once `tmp112` was maintainer-confirmed
at `0x40` (all six V2N-family SKUs, one shared PCB, one ADD0 net; see
`metadata/chips/tmp112.yaml`), and the bench measurement above then
confirmed `0x48` directly rather than inferring it from the
non-collision. See
[#1163](https://github.com/alplabai/alp-sdk/issues/1163) and
[#1845](https://github.com/alplabai/alp-sdk/issues/1845) for the full
history.

The `chips/deepx_dxm1/` driver wraps steps 3-4 into a single
[`deepx_dxm1_bring_up(&ctx, DEEPX_DXM1_DEFAULT_BOOT_US)`](../../include/alp/chips/deepx_dxm1.h)
call, for platforms where a portable caller owns `M1_RESET`.  On
V2N-M1, U-Boot implements steps 3-4 itself with raw register pokes
(not this driver) so it can gate them on step 1's rail check; nothing
calls `deepx_dxm1_bring_up()` here.  Step 1 similarly has its own
driver API (`chips/da9292/`), which U-Boot does not call either (same
reason: U-Boot builds standalone against upstream sources, not
alp-sdk) -- see `docs/bring-up-v2n-m1.md` §2.

Walk-through with code: [`docs/bring-up-v2n-m1.md`](../bring-up-v2n-m1.md).

## DEEPX runtime

The DEEPX silicon's userland API (`libdxrt.so`) is upstream at
[`github.com/DEEPX-AI/dx_rt`](https://github.com/DEEPX-AI/dx_rt).
The Yocto layer that brings it into your image is wired in
`meta-alp-sdk/conf/machine/e1m-v2m101-a55.conf` and references
`github.com/DEEPX-AI/meta-deepx-m1`.

Integration cross-link: [`vendors/deepx-dxm1/README.md`](../../vendors/deepx-dxm1/README.md).

## DEEPX DX-M1 bring-up (Yocto image, bench-verified)

**Bench-verified 2026-12-17 on E1M-V2M103** with stock DEEPX DX-M1
firmware 2.8.1 and `dx-driver` 2.7.1 + `dx-rt` 3.5.1 from
`meta-deepx-m1` (the pins in `conf/machine/include/e1m-v2m-deepx.inc`).
The first bring-up, 2026-09-26, ran the Alp-specific firmware 2.4.0 with
`dx-driver` 1.8.0 + `dx-rt` 3.2.0; the driver, the runtime and the
firmware move together (see "DX-M1 firmware" below).

### What the image provides

* The DX-M1 flash-boots firmware 2.8.1 and enumerates as PCIe
  `1ff4:0000` Gen3 x2.
* `dx_dma` + `dxrt_driver` autoload at boot
  (`dx_dma_pcie ... Probe Done!!`, `dxrt_driver_cdev_init: 1 devices`).
* `/dev/dxrt0` is `0660 root:video`, via the `99-dx-dma.rules` udev
  rule this layer's `dx-driver_%.bbappend` tightens (see "What's
  different from V2N base" above).
* `/usr/bin/{dxrt-cli,dxrtd,dxtop,run_model,parse_model,dxbenchmark}`
  come from the `dx-rt-cli` sub-package, which the image installs. In
  dx-rt 3.5.1 `dxrt-cli`, `run_model` and `parse_model` are symlinks to
  `dxcli`, `dxrun` and `dxparse`, which ship in the same package.

### Verifying the bring-up

```
dxrt-cli -s
```

should return rc `0` and report: `DXRT v3.5.1`, `RT driver v2.7.1`,
`PCIe driver v2.7.1`, `FW v2.8.1`, LPDDR5x `6000` Mbps / `3.92` GiB,
Board `M.2, Rev 0.0`, `Chip Offset 1`, NPU0-2 at `750` mV and `1000`
MHz. Any mismatch here (wrong
firmware version, a device stuck in reset, an unprogrammed NAND)
surfaces before an inference is ever attempted.

### Inference smoke test

DEEPX's public model zoo publishes `.dxnn` models compiled per firmware
release (`https://sdk.deepx.ai/modelzoo/dxnn/2_4_0/<model>.dxnn` for FW
2.4.0). They are licensed for evaluation and development only. Models
compiled for 2.4.0 still load and run on firmware 2.8.1 with DX-RT 3.5.1.
Run them with `run_model`:

```
run_model -m mobilenetv2_224x224.dxnn -s -l 50 -v   # single request, per-inference timing
run_model -m mobilenetv2_224x224.dxnn -b -l 300     # throughput, all three NPUs
```

Measured on E1M-V2M103 (FW 2.4.0, DX-RT 3.2.0, PCIe Gen3 x2):

| Model | NPU time | End-to-end latency (`-s`) | Throughput (`-b`, 3 NPUs) |
|---|---|---|---|
| `mobilenetv2_224x224` | 0.68 ms | 1.16 ms | 2781 FPS |
| `resnet18_224x224` | 0.86 ms | 1.34 ms | -- |
| `yolov5-s_640x640` | 4.09 ms | 62.1 ms | 33.8 FPS |

YOLOv5s end-to-end latency is dominated by host-side output handling, not by
the NPU. Use a loop count (`-l`): the time-bounded mode (`-t <s>`) stalled
after its warm-up runs on this setup.

Throughput (`run_model -l 300`, 3 NPUs) of two models compiled for FW 2.4.0,
measured 2026-12-17 on the same module:

| Model | FW 2.8.1 + DX-RT 3.2.0 | FW 2.8.1 + DX-RT 3.5.1 |
|---|---|---|
| `face_landmark` | 1353.78 FPS | 1326.67 FPS |
| `yolo11n-pose` | 291.27 FPS | 485.91 FPS |

With firmware 2.4.0 `dxrt-cli -s` printed a meaningless NPU voltage
(`2779096 mV`), because that firmware read a PMIC the module does not
have. Firmware 2.8.1 reports the fixed core rail, `750` mV.

### DX-RT service mode (`dxrtd`) -- enabled (#2398)

DX-RT 3.x has an optional, CMake-time "service mode"
(`USE_SERVICE`) where `dxrtd` runs as a background daemon so more
than one process can share the DX-M1 concurrently. Without it two
processes using the DX-M1 at once hang, and a client killed
mid-request wedges the NPU until reboot.

The `dx-rt_3.5.1` recipe this layer pins
(`PREFERRED_VERSION_dx-rt = "3.5.1"`) already builds with
`-DUSE_SERVICE=ON` and ships upstream's `dxrt.service`, but installs
the systemd unit only when `DXRT_USE_SYSTEMD = "1"` (upstream sets that
for `smarc-rzg3e` alone; other machines get a SysV script).
`conf/machine/include/e1m-v2m-deepx.inc` sets
`DXRT_USE_SYSTEMD:pn-dx-rt = "1"`, so the unit ships enabled. It is
set in the machine configuration, not in `dx-rt_%.bbappend`, because
the recipe reads it in an `inherit` line, which is expanded before any
bbappend applies. `run_model` and `dxrt-cli` still open the device directly
and work unchanged against the running `dxrtd`. The real limit is
**at most 3 distinct NPU core sets live on one DX-M1 at a time**: the
kernel driver keeps one hardware queue per distinct core set
(`DX_NORMAL_QUEUE_MAX = 3`), engines on the same set share a queue,
and "all cores" counts as a set. A fourth set is refused by the
driver (`-EBUSY`) and dx-rt aborts the process (or kills `dxrtd`)
instead of failing cleanly; the limit is unchanged in driver
v2.6.0. Bench evidence (#2398): three processes on `CORE_0`,
`CORE_0`, `CORE_0` work; three on `CORE_0`/`CORE_1`/`CORE_2` hit
`Failed to set NPU bound 3 ... ret: -16` and killed `dxrtd`
(hypothesis, not confirmed: the engine the SDK used to build on all
cores before rebinding took a queue -- `alp_inference_open()` now builds
the engine on the cores named by `accel_unit_mask` directly). Inside one
process the SDK refuses a fourth distinct set with `ALP_ERR_BUSY`;
across processes nothing guards it. See `<alp/ext/deepx/inference.h>`
and #2398.

To run two models on the DX-M1 side by side, open them with
`alp_inference_config_t::accel_unit_mask` set to disjoint core masks
(bit `n` = NPU core `n`; e.g. `0x3` for cores 0+1 and `0x4` for core 2). To run one model on the DX-M1 and one on
the on-die DRP-AI3 at the same time, see
`examples/v2n/v2n-two-models/` (not bench-verified).

### Running DX-M1 next to other code on a V2M

- **`libdxrt` installs crash handlers at load.** A static initialiser in
  `libdxrt` registers handlers for `SIGSEGV`, `SIGBUS` and `SIGABRT` that
  call `exit(1)`. Because `libalp_sdk` links `libdxrt` on V2M, this
  affects every SDK application there, DX-M1 users or not: a crash or
  `abort()` in the app, the DRP-AI runtime or an `assert` ends as a silent
  exit code 1 with no core dump, the `exit()` runs from inside a signal
  handler (not async-signal-safe, can hang), and any `SIGSEGV`/`SIGABRT`
  handler the app installed before the library loaded is replaced.
  Handlers installed after load win, so an app that needs core dumps
  reinstalls `SIG_DFL` at start-up. Read from the library's behaviour and
  symbols; the hang risk and the DRP-AI-only-process case are unverified
  on the bench.
- **`ALP_INFERENCE_BACKEND_AUTO` picks the backend from the model format.** A
  `.dxnn` (`ALP_INFERENCE_MODEL_DXNN`) goes to the DX-M1, a model compiled
  for DRP-AI (`ALP_INFERENCE_MODEL_DRPAI`) to the on-die DRP-AI3, and an
  `.onnx` (`ALP_INFERENCE_MODEL_ONNX`) to the CPU when ONNX Runtime is built
  in.
- **One model on each NPU at the same time** (DRP-AI3 + DX-M1) is what
  `examples/v2n/v2n-two-models/` does. The two stacks share no driver,
  device node, memory carve-out or IRQ; they do share the 4 A55 cores and
  DDR. Not bench-verified, and its DRP-AI half needs a RUHMI-enabled
  `libalp_sdk` (see `docs/bring-up-drpai-v2n.md`).

### Hardware prerequisites

The bring-up above depends on these being true of the SoM:

* the DX-M1's boot straps select mode 0 (flash boot);
* the DX-M1's crystal oscillator has its bias resistor populated;
* the DX-M1's NAND carries firmware 2.7.6 or later (see "DX-M1
  firmware" below).

## DX-M1 firmware

The DX-M1's application firmware lives on its own SPI NAND, separate
from the Yocto image. This module has no PMIC on the DX-M1's I2C bus.
DEEPX firmware before 2.7.3 needs one: stock builds of it leave the NPUs
dead (`dxrt_polling_ack: timeout`), and recovering needs the ROM-UART
path with the boot straps changed, which is not a field operation.
Firmware 2.7.3 and later runs without the PMIC and keeps the NPU core at
the fixed voltage the module sets (`0.75` V); there is no dynamic voltage
scaling. DX-RT 3.5.1 refuses firmware older than 2.7.6, so this image
needs 2.7.6 or later. Stock DEEPX firmware 2.8.1, M.2 build
(`m1/2.8.1/mdot2/fw.bin` in DEEPX's `dx_fw` repository), is verified on
E1M-V2M103. Units provisioned before December 2026 carry Alp Lab's
factory no-PMIC build of 2.4.0, which works on the module but is too old
for DX-RT 3.5.1.

The image brings the matching firmware with it. The `dx-m1-fw` package
installs DEEPX's `fw.bin` (fetched from `dx_fw` tag `v2.8.1`, Apache-2.0)
at `/lib/firmware/deepx/dx-m1/mdot2/fw.bin`, and
`dxm1-fw-update.service` runs `/usr/libexec/alp/dxm1-fw-update` at boot,
before `dxrt.service`. When the DX-M1 reports an older firmware version
than that file, the script writes it with `dxrt-cli -u`. A failed write is
recorded in `/var/lib/alp/dxm1-fw-update.failed` and is not retried on
later boots for the same image; remove that file to retry. The boot log
shows the outcome:

```
journalctl -u dxm1-fw-update
```

Verified on E1M-V2M103: with the factory 2.4.0 build on the DX-M1 and
DX-RT 3.5.1 installed, the script updated the DX-M1 to 2.8.1 and the next
run reported it current. `dxrt-cli -u` refuses to install an older
firmware unless the `force` sub-option is given (`-u <fw.bin>,force`).

Keep the driver, the runtime and the firmware in step: the pins in
`e1m-v2m-deepx.inc` and the `dx-m1-fw` recipe version move only
together.

### Updating the DX-M1 firmware on an EVK

The update runs on the EVK, over PCIe, from Linux. It needs no debug
probe, no UART and no strap change.

> **Warning:** never install stock DEEPX firmware older than 2.7.3 on
> this module, and never use the `force` sub-option of `dxrt-cli -u`.
> Older stock firmware leaves the NPU dead, and that cannot be recovered
> in the field.

* **New Alp Lab image.** Install the image as usual. On its first boot
  `dxm1-fw-update.service` writes the firmware the image carries when the
  DX-M1 runs an older one, before `dxrt.service` starts. Nothing else to
  do. Check the result:

  ```
  journalctl -u dxm1-fw-update
  dxrt-cli -s        # FW version : v2.8.1, NPU voltage 750 mV
  ```

* **Own Yocto image.** Build it with the current `meta-alp-sdk` and
  `meta-deepx-m1` at the commit in the `meta-alp-sdk` README. The machine
  configuration installs `dx-m1-fw` together with `dx-rt` 3.5.1, so the
  image updates the DX-M1 on its first boot, as above.

* **Current image, firmware only.** The firmware can also be updated on
  its own; DX-RT 3.2.0 runs with firmware 2.8.1. On an image with DX-RT
  3.2.0, `dxrt-cli -u` first prints a warning that stock DEEPX firmware
  does not work on this module. That warning predates firmware 2.7.3 and
  does not apply to 2.8.1. On the EVK:

  ```
  curl -LO https://raw.githubusercontent.com/DEEPX-AI/dx_fw/v2.8.1/m1/2.8.1/mdot2/fw.bin
  dxrt-cli -g fw.bin   # Board Type : M.2, Firmware Ver: 2.8.1-2.e869969
  systemctl stop dxrt
  dxrt-cli -u fw.bin
  dxrt-cli -s          # FW version : v2.8.1
  systemctl start dxrt
  ```

Applications built against DX-RT 3.2 must be rebuilt against the 3.5.1
headers before they run on the new image: DX-RT 3.5 declares its C++ API
in `dxrt/dxrt_cxx_api.h`, and `dxrt::DefaultInferenceOption` is gone.
`.dxnn` models compiled for firmware 2.4.0 keep working.

The image does not block DX-M1 firmware or configuration commands. The
shipped `dxrt-cli` prints a warning to stderr before `-u` (firmware
update), `-w` (firmware upload) and `-C` (firmware config JSON), and then
runs exactly as upstream: it names the firmware this module needs
(2.7.3 or later, 2.7.6 or later for DX-RT 3.5.1, the M.2 `mdot2` image). The `-C` warning says the firmware configuration (including
thermal throttling) is being changed and a wrong configuration can make the
NPU unusable. The library calls (`Configuration::SetFWConfigWithJson`, the
Python package, so voltage-monitor profiling) and the kernel driver are
unmodified. Built into the `e1m-v2m103-a55` image in a container; not run on a
board.

## Example apps targeting V2N-M1

All V2N examples apply.  DEEPX-specific examples land separately
as the NPU integration matures.

## Common gotchas

| Symptom                                              | Cause + fix                                                            |
|------------------------------------------------------|------------------------------------------------------------------------|
| U-Boot logs `ALP: DA9292 ...` abort / `DEEPX rail not enabled` / `DEEPX rail disabled` | 0.75 V plane shorted, or another check named in the printed register bytes failed; probe the rail directly.  See `docs/bring-up-v2n-m1.md` §2. |
| U-Boot logs `... DEEPX rail not enabled (CH2 may require EN2/P64 high before PG -- see bring-up doc)` | CH2_EN was written over I2C but PG never asserted -- possible EN2/P64 hardware gating (P64 only goes high after PG in the current sequence). See `docs/bring-up-v2n-m1.md` §2 and #2045. |
| DEEPX rails up but PCIe link never trains            | `M1_RESET` polarity wrong -- the driver default is active-low; board may need override via `deepx_dxm1_set_reset_polarity`. |
| PCIe link trains but kernel driver reports BAR errors| PCIe muxes on the wrong path -- check `PI3DBS_STATE_PATH_0` matches your board's silk-screen. |
| `dxrt::InferenceEngine` construction fails          | Check the DEEPX kernel driver (`dx_rt_npu_linux_driver`) is loaded.    |

## See also

* [`v2n.md`](v2n.md) -- the base SoM.
* [`../bring-up-v2n-m1.md`](../bring-up-v2n-m1.md) -- bench bring-up.
