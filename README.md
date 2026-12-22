# Alp SDK — Unification SDK for E1M Edge AI Modules

> Write once, run on any E1M module.

[![CI](https://github.com/alplabai/alp-sdk/actions/workflows/pr-twister.yml/badge.svg?branch=main)](https://github.com/alplabai/alp-sdk/actions/workflows/pr-twister.yml)
[![Release](https://img.shields.io/github/v/release/alplabai/alp-sdk)](https://github.com/alplabai/alp-sdk/releases)
[![License](https://img.shields.io/github/license/alplabai/alp-sdk)](LICENSE)
[![Zephyr](https://img.shields.io/badge/Zephyr-v4.5.0-blue)](docs/zephyr-version-policy.md)

**Alp SDK** gives you one C/C++ API, `<alp/...>`, across the E1M and E1M-X
edge AI modules from Alp Lab. It wraps each vendor's SDK so your application
code stays the same. Change `som.sku:` in your project's `board.yaml`,
rebuild, and ship; within a SoM family no source changes are needed.

Rendered docs: [**docs.alplab.ai/sdk/introduction**](https://docs.alplab.ai/sdk/introduction) ·
issues: [**github.com/alplabai/alp-sdk/issues**](https://github.com/alplabai/alp-sdk/issues)

## Quickstart

```bash
# An empty folder for the checkout: `tan bootstrap` builds the west workspace here.
mkdir alp-workspace && cd alp-workspace
git clone https://github.com/alplabai/alp-sdk && cd alp-sdk

# Install tan, the build CLI (Windows PowerShell: see docs/getting-started.md).
curl -fsSL https://raw.githubusercontent.com/alplabai/tan-cli/main/install.sh | sh

tan bootstrap --sdk-root "$PWD"    # one-time: west + Zephyr workspace + Python deps
tan doctor                         # check the host

# One-time: the cross toolchain real-SoM builds need (bootstrap does not install it).
( cd .. && west sdk install --gnu-toolchains arm-zephyr-eabi --no-hosttools \
    --install-dir "$PWD/zephyr-sdk" )
export ZEPHYR_SDK_INSTALL_DIR="$PWD/../zephyr-sdk"

# Build an example for its SoM (E1M-AEN801).
tan build --project examples/peripheral-io/gpio-button-led --sdk-root "$PWD"
```

Next: flashing, other SoMs, your own project (`tan init`), VS Code in
[`docs/getting-started.md`](docs/getting-started.md). All `tan` commands:
[`docs/cli.md`](docs/cli.md).

## The stack

From model to silicon; swap the SoM or the OS slice without rewriting the layer above.

```text
  ┌───────────────────────────────────────────────────────────────────────────────────────────┐
  │ E1M™ — Scalable AI Smarter Edge                                                 ⚡ Alp Lab │
  └───────────────────────────────────────────────────────────────────────────────────────────┘

  ┌───────────────┐    ┌──────────────────────────────────────────────────────────────────────┐
  │ AI Models &   │    │ Train: TensorFlow · PyTorch  →  .tflite / .onnx                      │
  │ Pipeline      │    │ Compile: tan model build  →  one .alpmodel package                   │
  │               │ ─► │    blobs: Vela (Ethos-U) · DRP-AI · dxcom · CPU/TFLM                 │
  │               │    │ Runs on-device via the SDK's Inference block ↓                       │
  └───────────────┘    └──────────────────────────────────────────────────────────────────────┘
          │
  ┌───────────────┐    ┌──────────────────────────────────────────────────────────────────────┐
  │ Dev Tooling   │    │ board.yaml → tan (planner + executor)                                │
  │               │ ─► │ tan build / flash / image · tan model build · VS Code extension      │
  └───────────────┘    └──────────────────────────────────────────────────────────────────────┘
          │
  ┌───────────────┐    ┌──────────────────────────────────────────────────────────────────────┐
  │ Alp SDK       │    │ Peripherals · Audio · Camera · Display/GUI (LVGL, GPU2D)             │
  │ <alp/*.h>     │    │ Inference: .alpmodel → Ethos-U · DRP-AI3 · DEEPX DX-M1 · CPU/TFLM    │
  │               │ ─► │ IoT/BLE · Security · Storage · HW Info · DSP/Power                   │
  │               │    │ IPC: <alp/rpc.h> · <alp/system_ipc.h> · <alp/mproc.h>                │
  │               │    │ 80+ chip drivers · vendor escape hatches <alp/ext/*>                 │
  └───────────────┘    └──────────────────────────────────────────────────────────────────────┘
          │
  ┌───────────────┐    ┌──────────────────────────────────────────────────────────────────────┐
  │ OS            │    │ Zephyr (M-class) · Yocto (A-class) · Bare-metal                      │
  │ (per-core     │ ─► │ heterogeneous = peers on the same SoM (cores:)                       │
  │  slice)       │    │                                                                      │
  └───────────────┘    └──────────────────────────────────────────────────────────────────────┘
          │
  ┌───────────────┐    ┌──────────────────────────────────────────────────────────────────────┐
  │ Vendor SDK    │    │ Alif Ensemble (AEN) · Renesas RZ/V2N · DEEPX DX-M1                   │
  │               │ ─► │ NPU runtimes: Ethos-U/Vela · DRP-AI · DEEPX dx_rt                    │
  └───────────────┘    └──────────────────────────────────────────────────────────────────────┘
          │
  ┌───────────────┐    ┌──────────────────────────────────────────────────────────────────────┐
  │ HW + HAL      │    │ E1M (35×35 mm) + E1M-X (45×65 mm) SoMs · NPU silicon                 │
  │               │ ─► │ E1M-EVK / E1M-X-EVK reference boards + vendor HALs                   │
  └───────────────┘    └──────────────────────────────────────────────────────────────────────┘
```

Full diagram: [`docs/architecture.md`](docs/architecture.md#capability-map-full-diagram).

## Supported hardware

| Family | SKUs | Silicon | AI | OS targets |
|---|---|---|---|---|
| **E1M-AEN** (E1M, 35×35 mm) | `E1M-AEN301/401/501/601/701/801`, `E1M-AEN803` | Alif Ensemble E3–E8 (Cortex-M55, optional A32, Ethos-U55; U85 on E4/E6/E8) | up to ~1024 GOPS | Zephyr · bare-metal |
| **E1M-X V2N** (45×65 mm) | `E1M-V2N101`–`V2N106` | Renesas RZ/V2N (4× A55 + M33 + DRP-AI3); N48 security option on 104–106 | 4 TOPS | Yocto (A55) · Zephyr M33¹ |
| **E1M-X V2N-M1** (45×65 mm) | `E1M-V2M101`–`V2M106` | RZ/V2N + DEEPX DX-M1; N48 on 104–106 | 4 + 25 TOPS | Yocto (A55) · Zephyr M33¹ |

¹ Zephyr M33 (system manager) tree is built on `E1M-V2N101`, `E1M-V2N104`,
`E1M-V2M101` and `E1M-V2M104`; not yet built on `V2N102`/`V2N103`/`V2N105`/`V2N106`
and `V2M102`/`V2M103`/`V2M105`/`V2M106`. Per-SKU detail:
[`docs/supported-hardware.md`](docs/supported-hardware.md),
[`docs/firmware-quickstart.md`](docs/firmware-quickstart.md),
[`docs/boards/`](docs/boards/). Pinout and mechanical spec:
[`alplabai/e1m-spec`](https://github.com/alplabai/e1m-spec).

## Portability

Swap-and-run is measured **within** a SoM family; E1M and E1M-X are separate
product lines ([ADR 0011](docs/adr/0011-intra-family-portability.md)). Results:
[`docs/portability-matrix.md`](docs/portability-matrix.md); cookbook:
[`docs/portability.md`](docs/portability.md).

## Using with VS Code

Open the repo folder and accept the recommended extensions. For `board.yaml`
schema help and a GUI configurator, install
[`alplabai/alp-sdk-vscode`](https://github.com/alplabai/alp-sdk-vscode).

## Alp Platform releases

An Alp Platform release (`YY.M.MICRO`, first line **26.11**) is one version
for a tested stack: SDK, `tan`, the VS Code extension and bridge firmware.
Details and pinning: [`docs/alp-platform.md`](docs/alp-platform.md).

## Development hosts

Linux, macOS and Windows 10/11 (PowerShell or WSL2). Real-silicon Zephyr
builds and `tan build` do **not** work on Intel Macs (`native_sim` still does).
Yocto builds need Linux or WSL2. Details:
[`docs/cross-platform-setup.md`](docs/cross-platform-setup.md).

## Status

Code merged is not verified: every claim is tracked in
[`docs/test-plan.md`](docs/test-plan.md). Silicon-verified today: the V2N
GD32 bridge, AEN801 with CC3501E, and E1M-V2M103; the rest is pre-HIL. Full
status and backlog: [`docs/project-status.md`](docs/project-status.md),
[`VERSIONS.md`](VERSIONS.md).

## Docs

[Index](docs/README.md) · [Firmware quickstart](docs/firmware-quickstart.md) ·
[Troubleshooting](docs/troubleshooting.md) · [Glossary](docs/glossary.md) ·
[Architecture](docs/architecture.md) · [OS support matrix](docs/os-support-matrix.md) ·
[Testing](docs/testing.md) · [Contributing](docs/contribution.md) ·
[Changelog](https://github.com/alplabai/alp-sdk/blob/HEAD/CHANGELOG.md)

## License

Apache License 2.0 — see [`LICENSE`](LICENSE).

Copyright 2026 Alp Lab AB.
