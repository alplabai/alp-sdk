<!--
Copyright (c) 2026 Alp Lab AB
SPDX-License-Identifier: Apache-2.0
-->

# aen-npu-inference — Ethos-U85 inference (E1M-AEN801)

The first on-silicon NPU inference example for the **E1M-AEN801** (Alif Ensemble
**E8**, Cortex-M55 RTSS-HE): a Vela-compiled int8 model flows through TFLM's
`MicroInterpreter`, whose Ethos-U custom-op resolver (`AddEthosU()`) dispatches
the fused subgraph onto the Ethos-U85 (256-MAC) via the Arm Ethos-U core driver
(`ethosu_invoke`). It is the inference follow-up to `aen-npu-ethosu-regcheck`
(which proved the U85 is present + clocked).

> **Looking for the bench-validated `RESULT PASS`?** The residual
> `ethosu_invoke=1` this app used to return is fixed by alp-sdk's AEN Ethos-U
> backend (`src/backends/inference/ethos_u_aen.cpp`, enabled by
> `CONFIG_ALP_SDK_INFERENCE_BACKEND_ETHOS_U_AEN=y` in `prj.conf`), which
> supplies the strong `ethosu_address_remap`/`ethosu_config_select` overrides
> the Arm core driver needs for this board's all-in-SRAM0 layout. Measured
> 2026-07-28: Vela's `--memory-mode Sram_Only` is NOT that fix by itself. The
> Vela config described below works the same way in all NPU examples.

## Build

Silicon-only example. It needs the alp-sdk, hal_alif, hal/ethos_u, and
lib/tflite-micro modules plus the Vela toolchain at build time:

No `board.yaml`: build as described in [Build without a `board.yaml`](../README.md#build-without-a-boardyaml). tan finds the modules and
`vela` on `PATH`; set the variables in the table below with `-D NAME=VALUE`. For E1M-AEN803, use
`--board alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he`; the matching overlay in `boards/` auto-applies.

```sh
tan build --project examples/aen/aen-npu-inference \
  --board alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he
# to compile the model with Alif's Vela config, add:
#   -D AEN_NPU_VELA_CONFIG=<abs>/ensemble_vela.ini
```

Alif publishes `ensemble_vela.ini`; the download command is in
[Alif Vela config for the NPU examples](../README.md#alif-vela-config-for-the-npu-examples).

Or with `west build`:

```sh
west build -p always \
  -b alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he \
  examples/aen/aen-npu-inference \
  -- \
  -DEXTRA_ZEPHYR_MODULES="<alp-sdk>;<hal_alif>;<hal/ethos_u>;<lib/tflite-micro>" \
  -DAEN_NPU_VELA=<venv>/bin/vela \
  -DAEN_NPU_VELA_CONFIG=<abs>/ensemble_vela.ini
```

`-D` cache overrides (see `CMakeLists.txt` for defaults):

| Var | Purpose |
| --- | --- |
| `AEN_NPU_VELA` | Vela executable (default: `vela` on `PATH`, falling back to the in-tree `.venv-vela/bin/vela` if `PATH` has none). |
| `AEN_NPU_VELA_CONFIG` | Absolute path of Alif's `ensemble_vela.ini` (default: unset) — see *Vela system-config*. |
| `AEN_NPU_MODEL` | Input `.tflite` (default: the repo `tiny_int8.tflite` fixture). |
| `AEN_NPU_MODEL_NAME` | Embedded model identity string printed on the `RESULT` line. |
| `AEN_NPU_ACCEL` | Vela `--accelerator-config` (default `ethos-u85-256`). |

`gen_model.py` Vela-compiles `AEN_NPU_MODEL` at configure time and emits
`model.h` into the build tree (a `const` rodata array `memcpy`'d into an
uninitialized **SRAM0** buffer at boot — the Ethos-U DMA cannot reach the DTCM
that is the board's default `zephyr,sram`, and initialized `SRAM0` sections are
**not** init-copied). No model data is committed.

## Vela system-config (`ensemble_vela.ini` from Alif)

`ensemble_vela.ini` describes the memory of the Alif Ensemble chips to Vela. It
declares the `Ethos_U85_SRAM_*` system-configs and the memory modes. Alif
publishes it in [`alifsemi/sdk-alif`](https://github.com/alifsemi/sdk-alif);
alp-sdk does not copy it, and its terms are in that repository. Download it as
shown in
[Alif Vela config for the NPU examples](../README.md#alif-vela-config-for-the-npu-examples),
then pass its absolute path as `AEN_NPU_VELA_CONFIG`.

- **Default (`AEN_NPU_VELA_CONFIG` empty):** the `--config` flag is omitted and
  Vela uses its **built-in system-config**. The build still succeeds, but the
  command stream differs from the one made with the Alif config (CMake prints a
  `WARNING`).
- **With the path supplied:** `gen_model.py` adds `--config <ini>`,
  `--system-config Ethos_U85_SRAM_Only` and `--memory-mode Sram_Only`. Vela then
  compiles for a model and arena in on-chip SRAM, which is where this example
  puts them.

A repository `.gitignore` rule (`ensemble_vela.ini`, `**/ensemble_vela.ini`)
keeps a downloaded copy out of your commits.

## Run (bench)

You need only the module and a J-Link: build with the RAM console, run the image
from RAM, and tan reads the text (`ram_console_buf`) over SWD. MRAM is not
written. From the root of the checkout:

```sh
tan build --project examples/aen/aen-npu-inference \
  --board alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he \
  -D EXTRA_CONF_FILE="$PWD/scripts/bench/aen/aen-bench-shared.conf"
tan flash --project examples/aen/aen-npu-inference \
  --ram --core m55_he --ram-console --wait 5 --confirm --format json
```

The text is in `ramConsole.text`; it must end with a `RESULT PASS` line.

**`RESULT PASS` does not prove a right answer.** It means only that the inference reported no error
and that the output is not all zero. The input is all zeros, and the output is not compared with an
expected result.

Linux must not be in the board's boot list: this example uses SRAM0, which older
Linux images use too. `tan flash --ram` (tan 0.9.0 or later) cannot tell them
from newer ones, so it refuses the image as long as Linux is in the list, also
when Linux is stopped. Flash a boot package without Linux, restart the board and
try again. See
[On-chip SRAM belongs to the M55 cores](../../../docs/aen-a32-linux.md#on-chip-sram-belongs-to-the-m55-cores).

The other way: without `EXTRA_CONF_FILE`, the same text goes to UART5
(P3_4 / P3_5, 115200 8N1) and the image has no `ram_console_buf`; for that, boot
it from MRAM as in [`docs/aen-bench-bringup.md`](../../../docs/aen-bench-bringup.md).
