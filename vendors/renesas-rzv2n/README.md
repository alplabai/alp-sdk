# vendors/renesas-rzv2n

Vendor wrapper for the **Renesas RZ/V2N** family — backs the
**E1M-X V2N** and **E1M-X V2N-M1** SoM families (and the Industrial
Camera variant).

## SKUs covered

| Family             | SKUs                          | Renesas part            | LPDDR4X         | eMMC                       | Companion accelerator   |
|--------------------|-------------------------------|-------------------------|-----------------|----------------------------|--------------------------|
| **E1M-X V2N**      | `E1M-V2N101`, `E1M-V2N102`, `E1M-V2N103` | `R9A09G056N44GBG#AC0` | 32 / 64 Gbit | eMMC 5.1, 32 / 128 Gbit | —                        |
| **E1M-X V2N-M1**   | `E1M-V2M101`, `E1M-V2M102`, `E1M-V2M103` | `R9A09G056N44GBG#AC0` | 32 / 64 Gbit | eMMC 5.1, 32 / 128 Gbit | DEEPX DX-M1 (25 TOPS)    |
| **E1M-X V2N (N48)**    | `E1M-V2N104`, `E1M-V2N105`, `E1M-V2N106` | `R9A09G056N48GBG#AC0` | 32 / 64 Gbit | eMMC 5.1, 32 / 128 Gbit | -- (security option: A55 crypto extensions) |
| **E1M-X V2N-M1 (N48)** | `E1M-V2M104`, `E1M-V2M105`, `E1M-V2M106` | `R9A09G056N48GBG#AC0` | 32 / 64 Gbit | eMMC 5.1, 32 / 128 Gbit | DEEPX DX-M1 (25 TOPS), security option |

The N48 parts add the security IP over the N44 (datasheet R01DS0466EJ0130
Table 1.2-1 / 1.3-1).  Secure boot and the rest of the security IP need the
Renesas RZ MPU Security Package (NDA); that integration is a follow-up.  The
arm64 CE kernel crypto drivers ship on every RZ/V2N image; they bind only on
N48 (build-unverified, no N48 unit benched).

Authoritative per-SKU detail and the silicon stack live in
[`e1m-spec` Annex A.2 / A.3](https://github.com/alplabai/e1m-spec/blob/main/STANDARD.md#a2-e1m-x-v2n-family-renesas-rzv2n).

## On-module supervisory MCU (important for porting)

The V2N family carries a **separate, on-module GigaDevice `GD32G553`
Cortex-M33 IC at 216 MHz** — distinct from the Cortex-M33 core
embedded inside the Renesas RZ/V2N (200 MHz).  These are two different
CPUs:

| CPU                                       | Where it lives                   | Role                                                                           |
|-------------------------------------------|----------------------------------|--------------------------------------------------------------------------------|
| Renesas internal **Cortex-M33** @ 200 MHz | inside `R9A09G056N44GBG#AC0`     | Application-level real-time work (paired with the four A55 cores via the IPC). |
| GigaDevice **GD32G553** @ 216 MHz         | separate IC on the SoM           | Supervisory: PMIC sequencing alongside `DA9292`, on-module supervisory I/O, low-power-state orchestration. |

The Alp SDK's V2N backend talks to the **Renesas internal M33**
through the standard Zephyr / Yocto path; the supervisor `GD32G553`
runs SoM-internal firmware and is not directly addressable from
application code.  Porting docs that mention "the M33" need to be
specific about which one — these docs assume the Renesas internal
M33 unless they explicitly say "supervisor".

## Routing caveats

E1M-X V2N exposes most of the E1M-X pinout.  The relevant deltas
versus the standard's max are:

- **PCIe** — V2N silicon supports PCIe 3.0 ×2 lanes.  E1M-X exposes
  4 lanes per controller; lanes 2 and 3 of `PCIE0_*` (and all of
  `PCIE1_*`) are NC on this family.
- **PCIe sharing on V2N-M1** — the on-module DEEPX DX-M1 sits behind
  `PCIE0` internally, so external `PCIE0_*` is functionally a bridge
  share, not an independent ×4.
- **Ethernet** — both `ETH0_*` and `ETH1_*` are routed and each goes
  through an on-module Realtek `RTL8211FDI-VD-CG` PHY; board-side
  pads are post-PHY differential MDI.
- **Wi-Fi 6 + BLE 5.4** — driven by an on-module Murata `LBEE5HY2FY`
  (Type2FY, Infineon `CYW55513`); `ANT_2.4GHz`, `ANT_5GHz`, and
  `ANT_6GHz` are all populated.
- **CAN** — both `CAN0` and `CAN1` are routed. Transceiver location not
  confirmed: treat the CAN pads as direct SoC signals and
  [connect no CAN bus yet](../../docs/build-yocto-v2n.md#can-fd).
- **Boot strap** — E1M-X `BOOT3` (pad Y1) maps to Renesas
  `MD_BOOT4`, *not* `MD_BOOT3` (the chip has `MD_BOOT0/1/2/4`,
  no `MD_BOOT3`).  See
  [`examples/e1m-x-v2n-m1.som-manifest.json`](https://github.com/alplabai/e1m-spec/blob/main/examples/e1m-x-v2n-m1.som-manifest.json)
  in `e1m-spec`.

## On-module support silicon (informative)

Common to both V2N and V2N-M1:

| Role | Part |
|---|---|
| PMIC | Renesas `DA9292` (multi-channel) |
| Auxiliary I/O / supervisor MCU | GigaDevice `GD32G553` (Cortex-M33 @ 216 MHz) |
| Ethernet PHY (×2) | Realtek `RTL8211FDI-VD-CG` |
| Wi-Fi 6 + BLE 5.4 module | Murata `LBEE5HY2FY` (Type2FY, Infineon `CYW55513`) |

V2N-M1 adds:

| Role | Part |
|---|---|
| Companion AI accelerator | DEEPX `DX-M1` (PCIe-attached, 25 TOPS) |
| DX-M1 memory | 2 × LPDDR5X |
| DX-M1 storage | SPI NAND flash |

## Status

This directory's own bare-metal FSP wrappers (`gpio.c`, `i2c.c`, `spi.c`,
`uart.c`) are **stub only**.  Only `i2c.c` has a real body, gated
behind `ALP_HAS_RENESAS_FSP` (default off); `gpio.c`, `spi.c`, and
`uart.c` are empty translation units either way -- each is just the
matching FSP header include behind the same flag, with the real body
still pending v0.4.  That is not the whole V2N story, though: the MIPI CSI-2
camera path has a real registered backend elsewhere in the SDK
(`src/backends/camera/v2n_n44_isp.c`, `silicon_ref="renesas:rzv2n:n44"`
-- the sensor open/start/stop/capture/release/close calls route through
Zephyr's `video_*` API, but no V2N board defines a camera device there:
capture from the CM33 is not planned, cameras run from Linux), and the
GD32 supervisor-bridge + Yocto Linux boot stack is silicon-verified on
the V2N EVK bench (see
[`docs/verification-status.md`](../../docs/verification-status.md)).
The directory exists so the porting guide (`docs/porting-new-som.md`)
has a concrete worked example, and so the SoM column in
`docs/os-support-matrix.md` has somewhere to point.

## Yocto BSP integration

The V2N + V2N-M1 Yocto build rides on the **Renesas RZ/V2N AI SDK
(platform 7.1) on BSP v6.30** (`RTK0EF0189F06300SJ`, linux-renesas
6.1.141-cip43) -- obtained from Renesas under your own account and
licence; alp-sdk does not redistribute it.  The full build flow
(extract the Source Code package, `bitbake-layers add-layer` the
canonical set, build against the carrier MACHINE) lives in
[`meta-alp-sdk/README.md`](../../meta-alp-sdk/README.md).
`meta-alp-sdk`'s `e1m-v2n101-a55.conf` derives from Renesas's stock
`rzv2n-evk` MACHINE; carrier deltas land via the DT patches in
`meta-alp-sdk/recipes-kernel/linux/`.

## DRP-AI inference toolchain

The DRP-AI3 accelerator on V2N has a host-side compiler and a
target-side runtime; they're distributed separately under
different licenses.

- **Compiler (RUHMI / DRP-AI TVM)** -- runs on the build host,
  lowers `.tflite` / `.onnx` / `.pt` models into DRP-AI-executable
  binaries.  Apache-2.0.  Anchor at
  [`vendors/renesas-rzv2n/rzv_drp-ai_tvm/`](rzv_drp-ai_tvm/);
  upstream <https://github.com/renesas-rz/rzv_drp-ai_tvm>.
- **Runtime (EdgeCortix MERA2 + DRP-AI TVM: `mera2_runtime` /
  `drp_tvm_rt` / `tvm_runtime`)** -- runs on the V2N, shipped by the
  `meta-rz-drpai` sublayer in the Renesas AI SDK BSP v6.30.  The
  alp-sdk's `<alp/inference.h>` Yocto backend
  (`src/yocto/inference_drpai.cpp`) already links against these via
  the target sysroot when built with `ALP_SDK_USE_DRPAI_V2N=ON`
  (default off); no separate per-app pkg-config plumbing.  The
  backend is header-checked against the real
  `MeraDrpRuntimeWrapper.h` surface but is explicitly marked
  **BENCH-UNVERIFIED** in-source -- it has not run on silicon, and
  the MERA2/DRP-AI TVM runtime libs only exist on the RZ/V Yocto SDK
  sysroot, not on a plain dev host.
