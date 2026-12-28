<!--
Copyright (c) 2026 Alp Lab AB
SPDX-License-Identifier: Apache-2.0
-->

# aen-npu-inference-person-mram — real-model Ethos-U85 inference from MRAM

Runs the **real `person_detect` MobileNet** (int8) end-to-end on the
**E1M-AEN801** (Alif Ensemble **E8**, Cortex-M55 RTSS-HE) Ethos-U85 (256-MAC),
with the model **resident in MRAM slot0**. It is the production-scale companion
to the hermetic `aen-npu-inference-alif` fixture: person_detect Vela'd for the
U85 is ~263 KiB and **overflows the 256 KiB ITCM RAM-run region**, so this
variant links into the MRAM **slot0** boot partition (`0x80010000`) and is
flashed + SE-booted via **Flow D** (J-Link direct MRAM).

The matched-runtime fix is identical to the fixture: two in-app **strong**
weak-overrides (`src/main.cpp`) — `ethosu_address_remap = local_to_global()` and
`ethosu_config_select()` returning the SRAM AXI port — drive the `ethosu_invoke`
path correctly. The model rodata lives in MRAM (XIP) and is `memcpy`'d into an
**SRAM0** buffer at boot; the NPU reads only SRAM0, `CONFIG_DCACHE=n`.

> **Bench-verified on E8 (2026-06-17):** Vela `ethos-u85-256` reports
> `CPU operators = 0 (0.0%) / NPU operators = 44 (100.0%)`, ~7.1M MACs; the SE
> boots the slot0 image and `runJob` completes with a populated output —
> `RESULT PASS: NPU inference complete -- model=person_detect_u85 runJob=OK`.

**`RESULT PASS` does not prove a right answer.** It means only that `runJob` reported no error and
that the output is not all zero. The input is all zeros, the output is not compared with an expected
result, and the output tensor is not cleared before the run, so old bytes in SRAM0 count as "not
zero" too.

## What's different from the `-alif` fixture

| | `aen-npu-inference-alif` | `aen-npu-inference-person-mram` |
| --- | --- | --- |
| Model | `tiny_int8` fixture (8 MACs) | `person_detect` MobileNet (~7.1M MACs) |
| Link / boot | ITCM RAM-run (≤256 KiB) | **MRAM slot0** `0x80010000` |
| Flash | Flow D single-blob (ITCM ATOC) | **Flow D two-blob** (app + ATOC) |
| Key Kconfig | ITCM retarget overlay (`zephyr,flash = &itcm` + `/delete-property/ zephyr,code-partition`) | — (the board `_defconfig`'s **`CONFIG_USE_DT_CODE_PARTITION=y`** links every image at the slot0 offset; nothing to set per app) |

## Build

This app intentionally keeps its two strong Ethos-U overrides in-app (`src/main.cpp`) and does not set `CONFIG_ALP_SDK_INFERENCE_BACKEND_ETHOS_U_AEN`; they are not hoisted into the backend.

Silicon-only (board `alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he`); needs the
alp-sdk, hal_alif, hal/ethos_u, and lib/tflite-micro modules plus Vela:

No `board.yaml`: build as described in [Build without a `board.yaml`](../README.md#build-without-a-boardyaml). tan finds the modules and
`vela` on `PATH`; set the variables below with `-D NAME=VALUE`. The matching overlay in `boards/`
auto-applies.

E1M-AEN801:

```sh
tan build --project examples/aen/aen-npu-inference-person-mram \
  --board alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he
# to compile the model with Alif's Vela config, add:
#   -D AEN_NPU_VELA_CONFIG=<abs>/ensemble_vela.ini
```

E1M-AEN803:

```sh
tan build --project examples/aen/aen-npu-inference-person-mram \
  --board alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he
# to compile the model with Alif's Vela config, add:
#   -D AEN_NPU_VELA_CONFIG=<abs>/ensemble_vela.ini
```

A build directory that was made for the other module needs `--pristine`.

Alif publishes `ensemble_vela.ini`; the download command is in
[Alif Vela config for the NPU examples](../README.md#alif-vela-config-for-the-npu-examples).

Or with `west build`:

```sh
west build -p always \
  -b alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he \
  examples/aen/aen-npu-inference-person-mram \
  -- \
  -DEXTRA_ZEPHYR_MODULES="<alp-sdk>;<hal_alif>;<hal/ethos_u>;<lib/tflite-micro>" \
  -DAEN_NPU_VELA=<venv>/bin/vela \
  -DAEN_NPU_VELA_CONFIG=<abs>/ensemble_vela.ini
```

For E1M-AEN803, use `-b alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he`.

`AEN_NPU_MODEL` defaults to `person_detect.tflite` from the tflite-micro module
(`${ZEPHYR_TFLITE_MICRO_MODULE_DIR}/...`); `AEN_NPU_INPUT_BYTES` defaults to 9216
(96×96×1). `gen_model.py` re-Vela's the model at configure time → `model.h`. See
`aen-npu-inference-alif/README.md` for the full `-D` table and licensing.

### Mixed NPU/CPU models

The `ethosu_utils` op-resolver registers `AddEthosU()` **plus** the common CPU
reference kernels (`SVDF`/`FullyConnected`/`Softmax`/`Quantize`), so a model whose
Vela partition leaves ops on the M55 (not just the single fused Ethos-U op) also
runs — not only 100 %-NPU models. Set `AEN_NPU_INPUT_BYTES` to the model's input
size when swapping. Bench-verified on E8 (2026-06-17) with the mixed
keyword-spotting model (6 NPU / 9 CPU ops):

```bash
tan build ... \
  -D AEN_NPU_MODEL=<abs>/tflite-micro/tensorflow/lite/micro/models/keyword_scrambled_8bit.tflite \
  -D AEN_NPU_MODEL_NAME=keyword_scrambled_u85 \
  -D AEN_NPU_INPUT_BYTES=192   # [1,96] int16
# -> RESULT PASS: runJob=OK out_bytes=8 (the SVDF/Softmax/Quantize run on the M55)
```

Sanity-check the link before flashing: `xxd -e -l 8 zephyr.bin` word 2 must read
`0x8001xxxx` (slot0). `0x8000xxxx` means the board `_defconfig`'s
`CONFIG_USE_DT_CODE_PARTITION=y` was overridden — usually a Flow C fragment or
ITCM overlay still layered on the build.

## Run (Flow D — MRAM-XIP two-blob)

Two blobs are written over SWD: the app at `0x80010000` and the signed ATOC (the
boot list). The ATOC is not in slot0. The board device trees give it its own
partition (`atoc_partition`), and the address inside it is parsed per build, never
hardcoded:

| Module | M55-HE slot0 (`slot0_partition`) | ATOC partition (`atoc_partition`) |
|---|---|---|
| E1M-AEN801 | `0x80010000` up to `0x802B0000` | 32 KiB from `0x80578000` |
| E1M-AEN803 | `0x80010000` up to `0x802B0000` | 32 KiB from `0x80578000` |

The SES boot ROM (re-run by the `RSetType 2` pin reset) verifies + boots the app. See
[`docs/aen-bench-bringup.md`](../../../docs/aen-bench-bringup.md) §Flow D.

**Before you write:**

- The program goes to `0x80010000` in MRAM and replaces what is there, including a
  Linux image.
- The new boot list starts only this program. Linux and programs on the M55-HP no
  longer start.
- tan does not keep a copy of the program that it replaces, and does not put the old
  boot list back. To get Linux back, write the Linux images and their boot list again
  from your own files. Check that you have them before you write: BL32 cannot be built
  from this repository alone. The steps for the E1M-AEN803 are in
  [`docs/aen-a32-linux.md`](../../../docs/aen-a32-linux.md); they need the SE-UART.
- From tan v0.9.0-rc5 on, `tan flash` writes without `--confirm`, and `--dry-run` only
  previews. tan reads the board's boot list first. If a program would no longer start,
  or tan cannot tell, it asks, and only `yes` goes on. Without a terminal it stops and
  writes nothing. Do not add `--atoc-unqueryable`: it answers that question with yes.
  v0.9.0-rc5 is a pre-release; the tan installer still installs v0.8.0.
- tan v0.8.0 and v0.9.0-rc1 to rc4 need `--confirm --atoc-unqueryable` at the end of
  the `tan flash` command. They do not read the boot list, and they do not switch off
  a running watchdog before a write, so the watchdog could restart the chip in the
  middle of it. Instead, use tan v0.9.0-rc5 or later, or
  `scripts/bench/aen/flash-jlink-mramxip.sh <build-dir>` (see
  [`scripts/bench/aen/README.md`](../../../scripts/bench/aen/README.md)). The script needs
  `SETOOLS_DIR`. Without `SE_UART` it stops until you add `--atoc-unqueryable`, and then it
  replaces the boot list without reading it.

Writing needs a J-Link and Alif's SETOOLS. The command is the same for both modules;
it writes the program that you built last:

```sh
tan flash --project examples/aen/aen-npu-inference-person-mram --core m55_he \
  --setools-dir <setools>
```

The build above prints to UART5 (P3_4 / P3_5, 115200 8N1) and has no
`ram_console_buf`. To read the text over SWD instead, without a serial adapter,
build with the RAM console, from the root of the checkout:

```sh
tan build --project examples/aen/aen-npu-inference-person-mram \
  --board alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he \
  -D EXTRA_CONF_FILE="$PWD/scripts/bench/aen/aen-bench-shared.conf"
```

On the E1M-AEN803:

```sh
tan build --project examples/aen/aen-npu-inference-person-mram \
  --board alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he \
  -D EXTRA_CONF_FILE="$PWD/scripts/bench/aen/aen-bench-shared.conf"
```

The text is then in `ram_console_buf` (16384 bytes), and not on UART5. The image
still runs from MRAM, so write it with the `tan flash` command above;
`tan flash --ram` refuses it.
To read it, get the address of `ram_console_buf` from `zephyr/zephyr.elf` with
`arm-zephyr-eabi-nm`, then run `tan probe read <address> 256 --core m55_he`. That
gives the first 1024 bytes as 32-bit words. Expected:

```
=== aen-npu-inference-person-mram (matched runtime, MRAM slot0) ===
model      : person_detect_u85 (<n> bytes)
arena      : 262144 bytes @ SRAM0 (<address>)
npu ready  : 1 (Ethos-U85 @0x49042000)
input      : 9216 bytes (zero-filled, SRAM0)
output     : 2 bytes, argmax=<i> (val=<v>), first[0..1]=<xx> <xx>
RESULT PASS: NPU inference complete -- model=person_detect_u85 runJob=OK out_bytes=2 argmax=<i> npu_ready=1
```

`<n>` depends on Vela and its config: 262784 with Vela 5.2.0 and Alif's `ensemble_vela.ini`.
