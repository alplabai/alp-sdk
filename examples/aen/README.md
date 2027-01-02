# AEN-specific examples

Reference applications for the E1M-AEN family (lead part: Alif
Ensemble E8 -- dual-M55 + Ethos-U85/U55 NPUs, on-module ISP /
camera path, GPU2D).  Build any of these against an E1M-AEN SoM
populated on the E1M-EVK board; where an example ships a
per-example `board.yaml` (11 of the 91 directories here), that
file carries the exact SKU + board.

Examples with a `board.yaml` build from their own directory with `tan build`.
Where a `board.yaml` declares only the M55-HE
core, `tan` also builds the SDK's idle `alp-stock-shim` image for the M55-HP;
see [`docs/heterogeneous-builds.md`](../../docs/heterogeneous-builds.md).

The rest are standalone Zephyr apps, see the next section.

Apps tagged **bench** are on-silicon RAM-run validations read over SWD via the
RAM console; **regcheck/staging** apps prove a driver binds + programs its
registers (often bind-only where external wiring is HW-blocked); the rest are
full reference applications over the portable `<alp/*>` or standard Zephyr APIs.

### Build without a `board.yaml`

Build these examples from an alp-sdk checkout with
`tan build --board <qualified-target>` (tan 0.7.0 or later). Set up the checkout and its
workspace once first, with `tan bootstrap`; see
[`docs/getting-started.md`](../../docs/getting-started.md).

```sh
tan build --project examples/aen/aen-power-stop \
  --board alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he
```

- **Build directory:** `<example>/build/<core>-zephyr/build`, so
  `examples/aen/aen-power-stop/build/m55_he-zephyr/build` for the command above and
  `m55_hp-zephyr` for an M55-HP target. The image is `zephyr/zephyr.bin` (and `.elf`) in it.
  A script that takes a build directory takes this one.
- **One directory per core:** every build of the same example and core uses the same
  directory and replaces the image before it. The build stops if the directory was made for
  another board (E1M-AEN801 or E1M-AEN803); add `--pristine` to wipe it first.
- **Options:** `-D NAME=VALUE` passes a CMake option. The README of each example gives the
  options it needs.
- **Paths in options:** a relative path in `EXTRA_CONF_FILE` or `EXTRA_DTC_OVERLAY_FILE` starts
  at the example's directory. Give every other path as an absolute path (`AEN_NPU_MODEL`,
  `AEN_NPU_VELA`, `AEN_NPU_VELA_CONFIG`, `TR_A32_LAUNCH_H`): CMake resolves those from its own
  working directory, not from the example or from yours.
- **PowerShell:** the commands are written for a POSIX shell. In PowerShell, replace the `\`
  at a line end by a backtick, and write `\"` inside a value in PowerShell's own quoting.

`aen-mcuboot-smoke` is the exception: it needs sysbuild, which `tan build --board <target>` cannot
start, so it builds with `west build --sysbuild`.

### Alif Vela config for the NPU examples

The NPU examples compile their model with Arm's Vela
(`pip install ethos-u-vela==5.2.0`, the version alp-sdk pins). Vela needs a description of the chip's
memory to do that well. Alif publishes one for the Ensemble chips: `ensemble_vela.ini`, in
[`alifsemi/sdk-alif`](https://github.com/alifsemi/sdk-alif/blob/fd265af626cee512b12780981407c25763a3bf76/samples/modules/executorch/ensemble_vela.ini).
alp-sdk does not copy the file; its terms are in that repository. Download it from the root of
your alp-sdk checkout (git ignores it there):

```sh
curl -fLo ensemble_vela.ini https://raw.githubusercontent.com/alifsemi/sdk-alif/fd265af626cee512b12780981407c25763a3bf76/samples/modules/executorch/ensemble_vela.ini
```

The command is the same on Linux and Windows; in PowerShell, write `curl.exe` instead of `curl`.
Then add the file to the build with its absolute path:

```sh
tan build --project examples/aen/aen-npu-inference \
  --board alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he \
  -D AEN_NPU_VELA_CONFIG="$PWD/ensemble_vela.ini"
```

Each example selects its own sections of the file, so you do not have to set them:

| Example | System config | Memory mode |
|---|---|---|
| `aen-npu-inference`, `-alif`, `-person-mram`, `-alp`, `aen-inference-energy`, `aen-inference-latency` (Ethos-U85) | `Ethos_U85_SRAM_Only` | `Sram_Only` |
| `aen-npu-inference-alp-u55` on the M55-HE (Ethos-U55, 128-MAC) | `RTSS_HE_SRAM_Only` | `Sram_Only` |
| `aen-npu-inference-alp-u55` on the M55-HP (Ethos-U55, 256-MAC) | `RTSS_HP_SRAM_Only` | `Sram_Only` |

**Without the file** the examples still build. Vela then uses its built-in default, which describes
a different memory layout, so the commands it makes for the NPU can differ.

#### Where to install `vela`

The build runs the program `vela` by name, so it must be on `PATH`. Install it into the workspace
venv that `tan bootstrap` made (`.venv`, next to your alp-sdk checkout):

```sh
../.venv/bin/pip install ethos-u-vela==5.2.0
```

In PowerShell, the program is `..\.venv\Scripts\pip.exe`. `tan build` puts the venv's program
directory on `PATH` itself. For `west build`, activate the venv first. If `vela` is somewhere else,
add `-D AEN_NPU_VELA=<path-to-vela>` with its absolute path.

### What `RESULT PASS` means

In the `aen-npu-inference*` examples, `RESULT PASS` means only this: the inference reported no
error, and the output is not all zero. **It does not prove a right answer.** The input is all
zeros, and the output is not compared with an expected result. `aen-npu-inference-alif` and
`-person-mram` also do not clear the output tensor before the run, so old bytes in SRAM0 count as
"not zero" too.

In `aen-inference-latency` and `aen-inference-energy`, `RESULT PASS` is about the measurement; they
do not check the output. The two `regcheck` examples run no inference: they check that the NPU
answers and is clocked.

### Run `aen-npu-inference-alp` and `-alp-u55`

`aen-npu-inference-alp` (Ethos-U85, M55-HE only) and `aen-npu-inference-alp-u55` (Ethos-U55, M55-HE
or M55-HP) have no README of their own. Both build for E1M-AEN801 and E1M-AEN803 and run from
MRAM, so `tan flash --ram` refuses them. Writing them needs a J-Link and Alif's SETOOLS.

**Before you write:**

- The program goes to MRAM, at `0x80010000` for the M55-HE and `0x802B0000` for the M55-HP. It
  replaces what is there, including a Linux image.
- The new boot list (ATOC) starts only the program that you flash. Linux and programs on the other
  M55 core no longer start.
- tan does not keep a copy of the program that it replaces, and does not put the old boot list
  back. To get Linux back, write the Linux images and their boot list again from your own files.
  Check that you have them before you write: BL32 cannot be built
  from this repository alone. The steps for the E1M-AEN803 are in
  [`docs/aen-a32-linux.md`](../../docs/aen-a32-linux.md); they need the SE-UART.
- From tan v0.9.0-rc5 on, `tan flash` writes without `--confirm`, and `--dry-run` only previews.
  tan reads the board's boot list first. If a program would no longer start, or tan cannot tell,
  it asks, and only `yes` goes on. Without a terminal it stops and writes nothing. Do not add
  `--atoc-unqueryable`: it answers that question with yes. v0.9.0-rc5 is a pre-release; the tan
  installer still installs v0.8.0.
- tan v0.8.0 and v0.9.0-rc1 to rc4 need `--confirm --atoc-unqueryable` at the end of the
  `tan flash` command. They do not read the boot list, and they do not switch off a running
  watchdog before a write, so the watchdog could restart the chip in the middle of it. Instead:
  - M55-HE: use tan v0.9.0-rc5 or later, or
    `scripts/bench/aen/flash-jlink-mramxip.sh <build-dir>` (see
    [`scripts/bench/aen/README.md`](../../scripts/bench/aen/README.md)). The script needs
    `SETOOLS_DIR`. Without `SE_UART` it stops until you add `--atoc-unqueryable`, and then it
    replaces the boot list without reading it.
  - M55-HP: use tan v0.9.0-rc5 or later. No bench script writes this image.

`aen-npu-inference-alp` on the E1M-AEN803:

```sh
tan build --project examples/aen/aen-npu-inference-alp \
  --board alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he \
  -D AEN_NPU_VELA_CONFIG="$PWD/ensemble_vela.ini"
tan flash --project examples/aen/aen-npu-inference-alp --core m55_he \
  --setools-dir <setools>
```

On the E1M-AEN801:

```sh
tan build --project examples/aen/aen-npu-inference-alp \
  --board alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he \
  -D AEN_NPU_VELA_CONFIG="$PWD/ensemble_vela.ini"
tan flash --project examples/aen/aen-npu-inference-alp --core m55_he \
  --setools-dir <setools>
```

`aen-npu-inference-alp-u55` on the M55-HP of the E1M-AEN803:

```sh
tan build --project examples/aen/aen-npu-inference-alp-u55 \
  --board alp_e1m_aen803_m55_hp/ae822fa0e5597ls0/rtss_hp \
  -D AEN_NPU_VELA_CONFIG="$PWD/ensemble_vela.ini"
tan flash --project examples/aen/aen-npu-inference-alp-u55 --core m55_hp \
  --setools-dir <setools>
```

For its M55-HE, use the board `alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he` and `--core m55_he`.
For the E1M-AEN801, write `aen801` instead of `aen803` in the board name. A build directory that
was made for the other module needs `--pristine`.

The output is not on a serial port. It is in RAM, in `ram_console_buf` (2048 bytes): get its
address from `zephyr/zephyr.elf` with `arm-zephyr-eabi-nm`, then read it over SWD with
`tan probe read <address> 256 --core m55_he` (`--core m55_hp` for the M55-HP). That gives the first
1024 bytes as 32-bit words; add `0x400` to the address for the rest. Expected from
`aen-npu-inference-alp`, with numbers and addresses in place of `<...>`:

```
=== aen-npu-inference-alp (alp_inference_open -> Ethos-U85) ===
model      : person_detect_u85 (<n> bytes)
arena      : 262144 bytes @ SRAM0 (<address>)
input      : 9216 bytes @ <address> (ALP_OK)
output     : 2 bytes, argmax=<i> (val=<v>), first=<xx> <xx>
RESULT PASS: NPU inference via alp_inference_open -- model=person_detect_u85 out_bytes=2 argmax=<i>
```

`-alp-u55` prints the same lines, with `Ethos-U55` in the first line and `person_detect_u55` as the
model.

**Run on a board with this file:** on 2026-12-28, `aen-npu-inference-alp`, unchanged and built with
the linked `ensemble_vela.ini` and Vela 5.2.0, ran on one E1M-AEN803. It printed the following after
the write and again after a cold power cycle:

```
output     : 2 bytes, argmax=0 (val=72), first=48 b8
RESULT PASS: NPU inference via alp_inference_open -- model=person_detect_u85 out_bytes=2 argmax=0
```

The same model gives the same two bytes on a PC, without the NPU. The test is weak all the same: the
input is all zeros, so the run says nothing about real pictures or speed. UART5 shows only a shell
prompt, not this text.

The other examples have not been run with this version of the file. Their bench results are older
than the download link, and it is not recorded which version they used.

### Flagship + system

| Directory                                          | What it shows                                                                |
|----------------------------------------------------|------------------------------------------------------------------------------|
| [`edgeai-vision-aen`](edgeai-vision-aen/)          | End-to-end EdgeAI vision pipeline -- CSI camera -> ISP Pico -> Ethos-U55 inference -> OLED overlay. The flagship AEN demo. |
| [`aen-trace-runner`](aen-trace-runner/)            | **bench** -- Trace Runner, the exhibition endless-runner game: M55-HE game + HUD, M55-HP camera + Ethos-U55 MoveNet pose input, bare-metal Cortex-A32 3D renderer on the RK055HDMIPI4MA0 panel; built from this directory and flashed onto an E1M-AEN803 (2026W36-0009): 30.0 fps, 0 dropped frames over three cold boots (2026-09-29). |
| [`aen-mcuboot-smoke`](aen-mcuboot-smoke/)          | **bench** -- production secure-boot chain `SES -> MCUboot -> slot0 -> app` on the E8 (SE root-of-trust, `sysbuild/aen`); RESULT PASS end-to-end. |
| [`aen-hp-core-smoke`](aen-hp-core-smoke/)          | **bench** -- first light on the second M55 (RTSS-HP); the other single-core AEN apps run on the M55-HE. |
| [`aen-core-microbench`](aen-core-microbench/)      | **bench** -- DWT cycle counts on the E1M-AEN803 M55-HE (RAM-run, RAM console) and M55-HP (UART5): memcpy/memset 64 B-64 KiB aligned and misaligned, CRC-32 table vs bitwise, CRC-16 (opt-in: also on the Alif CRC engine), f32/q15 multiply-add, `k_sem` ping-pong, `memcpy` candidates (word loop, `LDM`/`STM`, Helium with the FPU on; results with the loop and branch info cache off and on are in its README). Self-describing, checksummed output; the fixed app for the #3205 build-configuration matrix. |
| [`aen-io-microbench`](aen-io-microbench/)          | **bench** -- wall time, bytes/s and CPU time left over for 4 KiB of UART TX (`alp_uart_write()`, internal loopback), SPI (internal loopback) and a read-only I2C EEPROM read, data checked, on the E1M-AEN803 M55-HE (RAM-run, RAM console). One run passed on a board; figures in [`cpu-benchmarks.md`](../../docs/bench/cpu-benchmarks.md). |
| [`aen-power-smoke`](aen-power-smoke/)              | **bench** -- Stage-A low-power smoke: architectural Cortex-M55 WFI sleep + wake, no PM subsystem. |
| [`aen-power-iwic`](aen-power-iwic/)                | **bench** -- Stage-B IWIC deep-sleep over the Alif PM layer on pinned Zephyr 4.4.0. |
| [`aen-aipm-read`](aen-aipm-read/)                  | **bench** -- READ-ONLY dump of the live RUN/STANDBY operating-point profiles via the portable `alp_power_profile_get()` (SE aiPM-backed on AEN). |
| [`aen-wdt-feed`](aen-wdt-feed/)                    | CMSDK watchdog install + feed over the upstream `arm,cmsdk-watchdog` driver (Tier-1). |
| [`aen-evk-demo`](aen-evk-demo/) | phased full-board demo on the E1M-EVK: every phase reports its own PASS/FAIL, so one failing sensor cannot hide behind a blanket `RESULT PASS` (see its README for the phase table). |

### Dual-core (B1) + IPC

| Directory                                          | What it shows                                                                |
|----------------------------------------------------|------------------------------------------------------------------------------|
| [`aen-dualcore-probe`](aen-dualcore-probe/)        | **bench** -- the decisive B1 test: does a dual-entry ATOC boot BOTH M55 cores? Heartbeat stamps in global SRAM0. |
| [`aen-dualcore-master`](aen-dualcore-master/)      | **bench** -- the SES-booted core starts the other M55 at runtime via the portable `alp_mproc_boot_core()` (SE boot service over the `seservice0` MHU on AEN). |
| [`aen-dualcore-he-master`](aen-dualcore-he-master/) | **bench** -- the reverse direction: HE releases a *deferred* HP peer via `alp_mproc_boot_core()` (service 500), the only proven way to release an HP peer. |
| [`aen-dualcore-doorbell`](aen-dualcore-doorbell/)  | **bench** -- HE->HP MHU-1 doorbell with both M55 cores live (the completion of B1). |
| [`aen-dualcore-ipc`](aen-dualcore-ipc/)            | **bench** -- bidirectional HE<->HP shared-memory request/response over a global-SRAM0 mailbox. |
| [`aen-rpc-pingpong`](aen-rpc-pingpong/)            | OpenAMP RPMsg (`ipc_service`) ping/pong between the two M55 cores over the `alif,mhuv2-mbox` MBOX driver. |
| [`aen-alp-rpc`](aen-alp-rpc/)                       | The same HP<->HE ping/pong via the portable `<alp/rpc.h>` surface instead of the raw Zephyr API. |

### Secure Enclave + security

| Directory                                          | What it shows                                                                |
|----------------------------------------------------|------------------------------------------------------------------------------|
| [`aen-se-service-info`](aen-se-service-info/)      | **staging** -- SE SERVICE transport binds + a single LCS read over the bench RAM-run flow (deliberately vendor-specific bring-up regcheck; customer code uses the portable wrappers instead). |
| [`aen-se-service-query`](aen-se-service-query/)    | **bench** -- READ-ONLY dump of the portable SE-backed surfaces: SoC identity (`<alp/hw_info.h>`), RUN/STANDBY profiles (`<alp/power.h>`), TRNG (`<alp/security.h>`). |
| [`aen-se-crypto`](aen-se-crypto/)                  | SHA-256 known-answer + AES-128-GCM round-trip + TRNG through `<alp/security.h>`, backed by the SE CryptoCell (else MbedTLS-PSA fallback). |
| [`aen-secure-element-sign`](aen-secure-element-sign/) | OPTIGA Trust M probe and Coprocessor UID read over BRD_I2C (I2C0, M55-HE). |
| [`aen-tz-secure-log-append`](aen-tz-secure-log-append/) | single-core TrustZone-M proof: the Non-Secure application can append to the audit log only through the Secure owner and cannot write the log store directly. |
| [`aen-tz-secure-log-probe`](aen-tz-secure-log-probe/) | negative proof that on one M55 the application is hardware-blocked (ARMv8-M SAU + Alif TGU) from writing the MRAM audit-log window. |

### NPU + AI accelerators

| Directory                                          | What it shows                                                                |
|----------------------------------------------------|------------------------------------------------------------------------------|
| [`aen-npu-ethosu-regcheck`](aen-npu-ethosu-regcheck/)     | **regcheck** -- presence + clock probe of the global Arm Ethos-U85 NPU (`arm,ethos-u`, ethosu85 @ 0x49042000). |
| [`aen-npu-ethosu55-regcheck`](aen-npu-ethosu55-regcheck/) | **regcheck** -- presence + clock probe of the HE-core-local Arm Ethos-U55 (128-MAC, core-private 0x400e1000). |
| [`aen-npu-inference`](aen-npu-inference/)          | **bench** -- first on-silicon NPU inference: a fused subgraph dispatched to the Ethos-U85 (256-MAC) via the Arm core driver. |
| [`aen-npu-inference-alif`](aen-npu-inference-alif/)| **bench** -- matched-runtime Vela int8 inference end-to-end via the Arm `InferenceProcess` wrapper -> TFLM; hermetic fixture. |
| [`aen-npu-inference-person-mram`](aen-npu-inference-person-mram/) | **bench** -- the real `person_detect` MobileNet (int8) end-to-end with the model resident in MRAM slot0 (production-scale). |
| [`aen-npu-inference-alp`](aen-npu-inference-alp/) | **bench** -- the real `person_detect` MobileNet on the Ethos-U85 through the portable `<alp/inference.h>` API (SDK-backed sibling of `aen-npu-inference-person-mram`). |
| [`aen-npu-inference-alp-u55`](aen-npu-inference-alp-u55/) | **bench** -- the same `<alp/inference.h>` `person_detect` run on the HE-core-local Ethos-U55. |
| [`aen-inference-latency`](aen-inference-latency/)  | **bench** -- cycles and milliseconds per inference of any Vela-compiled int8 model plus the tensor-arena high-water mark. No INA236, no I2C; console-only, fits the Flow C ITCM RAM-run for small models, and prints the `ENERGY-CFG`/`ENERGY-W` subset the tan on-device model-run capture parser reads (tan-cli#1287). |
| [`aen-inference-energy`](aen-inference-energy/)    | **bench** -- millijoules per inference, measured: picks the compute rail from the six EVK INA236 monitors, then integrates matched active/idle windows. A trivial model reports FAIL by design. |
| [`aen-gpu2d-bench`](aen-gpu2d-bench/)              | **bench** -- GPU2D software-fallback validation on the M55-HE. |

### Camera / display / media

| Directory                                          | What it shows                                                                |
|----------------------------------------------------|------------------------------------------------------------------------------|
| [`aen-camera-firstlight`](aen-camera-firstlight/)  | **bench** -- Raspberry-Pi-style CSI-2 camera first light (OV5647 / OV9281 / IMX296 / IMX335 on the E1M-EVK's J5) through the portable `<alp/camera.h>` API; OV9281 bench-verified on an E1M-AEN803 on the E1M-EVK (2026-09-21, all three modes); OV5647 bench-verified (2026-09-22, RAW10 640x480, issue #2248) -- both due for a re-bench after issue #2287 Stage B's shared CPI driver change, pending; IMX296 Stage A + Stage B (Stage B via `aen-isp-capture` / `camera-mjpeg-stream`) bench-verified (issue #2287); IMX335 raw-capture bench-verified (issue #2327, runs 316-330: 6/6 clean 1296x972 frames); also builds for the M55-HP (IMX335 on the E1M-AEN803 M55-HP bench-verified 2026-10-09) and, compile-only, the E1M-AEN401 (E4, M55-HP); IMX219 (Raspberry Pi Camera Module 2) builds only, not tested on hardware, no frame expected with the Zephyr v4.5.0 driver -- see [`docs/camera-shields.md`](../../docs/camera-shields.md). |
| [`aen-isp-capture`](aen-isp-capture/)              | **bench** -- real sensor frame through the Alif ISP-Pico (`sensor -> csi -> cam -> isp -> memory`) with AE/AWB on the E1M-AEN801/AEN803 (M55-HE); see the README for the IMX296/IMX335 overlays. |
| [`aen-isp-ov5647-viewfinder`](aen-isp-ov5647-viewfinder/) | **bench** -- the portable `<alp/camera.h>` counterpart of `aen-isp-capture`: a real OV5647 frame through the ISP-Pico (AE + AWB on). |
| [`aen-jpeg-regcheck`](aen-jpeg-regcheck/) | **regcheck** -- `<alp/jpeg.h>` backend-selection proof: software fallback on native_sim, hardware backend on silicon. |
| [`aen-isp-regcheck`](aen-isp-regcheck/)            | **staging** -- VeriSilicon ISP Pico (`vsi,isp-pico`) bind-only staging check. |
| [`aen-dsi-regcheck`](aen-dsi-regcheck/)            | **staging** -- Alif C2-MIPI-DSI display stack bind-only check (the TX twin of the CSI camera path). |
| [`aen-dsi-display`](aen-dsi-display/)              | **bench** -- live RK055HDMIPI4MA0 pixels-on-glass path through CDC200 + DesignWare MIPI-DSI + D-PHY, via the `e1m_evk_rk055hdmipi4ma0` shield. |
| [`aen-lvds-display`](aen-lvds-display/) | **bench** -- Riverdi RVT121HVDFWCA0-B 12.1" LVDS panel through the E8 MIPI-DSI chain plus a TI SN65DSI83 DSI-to-LVDS bridge on an adapter PCB. |
| [`aen-i2s-amp-alif`](aen-i2s-amp-alif/)            | Drive a tone out of the E8 audio I2S (`i2s3`) over the vendored DesignWare I2S driver (Zephyr I2S API). |
| [`aen-pdm-mic-alif`](aen-pdm-mic-alif/)            | Capture PCM from the EVK's PDM mics (MP34DT05) through the HP PDM block + the vendored `alif,alif-pdm` DMIC driver (Zephyr DMIC API). |

### Connectivity + storage

| Directory                                          | What it shows                                                                |
|----------------------------------------------------|------------------------------------------------------------------------------|
| [`aen-ethernet-link`](aen-ethernet-link/)          | Bring up the E8 GMAC (`eth_dwmac` + the `alif,ethernet` glue) and report net-if state (Zephyr net-if API). |
| [`aen-usb-firstlight`](aen-usb-firstlight/) | **bench** -- xHCI USB host enumeration driving the board `USB2_SELECT` mux. |
| [`aen-mram-flash-validate`](aen-mram-flash-validate/) | **bench** -- on-die MRAM flash erase/program/readback validation over the Tier-2 `flash_mram_alif` driver. Writes the first 1 KiB of `storage_partition` (`0x80560000`), only if that block is erased: a Linux image or stored data can be there. That check protects only this block: writing the app to slot0 (`0x80010000`) already destroys a Linux of the SDK chain. |
| [`aen-ospi-regcheck`](aen-ospi-regcheck/) | **regcheck** -- DesignWare OSPI/HexSPI controller (`snps,designware-ospi`) compile + DT-bind + register-file proof. |
| [`aen-power-domains`](aen-power-domains/)          | **bench** -- SoM power-domain runtime (#2784): quiesce the Wi-Fi/BLE coprocessor, Ethernet PHY, NOR, TMP112, RTC clock-out and backlight, hold 5 s, restore, and check each chip answers again (CC3501E PING with no `WIFI_EN` toggle, PHY ID, NOR JEDEC ID, TMP112 temperature). |
| [`aen-power-stop`](aen-power-stop/)                | **bench** -- Alif SE STOP backend (#2784, STOP passed on the E1M-AEN803): MRAM image that sleeps three times (LPTIMER, RV-3028 countdown, RV-3028 alarm), judging after each cold-boot wake the wake source, the BKRAM counter and the domain restore. |
| [`aen-cc3501e-bringup`](aen-cc3501e-bringup/)      | Host (Alif M55-HE) side of the on-module TI CC3501E Wi-Fi 6 + BLE 5.4 coprocessor bring-up (power-gate, reset, control link). |
| [`aen-cc3501e-companion-tour`](aen-cc3501e-companion-tour/) | **capstone** -- full-surface tour of the CC3501E companion API: init -> ping -> diag -> Wi-Fi scan/connect/IP -> TCP socket -> BLE enable/scan -> proxied-GPIO read. |
| [`aen-cc3501e-ble-gatt`](aen-cc3501e-ble-gatt/)    | **bench** -- CC3501E BLE GATT-SERVER path (#480) through the portable `<alp/ble.h>` surface: register/advertise/gatt read-write-notify, server-only, no live central peer. |
| [`aen-cc3501e-gatt-register`](aen-cc3501e-gatt-register/) | **bench** -- PASS/FAIL gate for `alp_ble_gatt_register_service()` (#480/#892) over the inter-chip bridge; peer-free. |
| [`aen-cc3501e-gpio`](aen-cc3501e-gpio/) | CC3501E GPIO proxy + camera-enable demo over the inter-chip SPI bridge (M55-HE host side). |
| [`aen-sdcard-file`](aen-sdcard-file/) | FatFs file write/read/list on the E1M-EVK microSD slot (J7) through the e1m_evk_microsd shield (AEN801/803 M55-HE or M55-HP, AEN401 M55-HP). |
| [`aen-cc3501e-command-sweep`](aen-cc3501e-command-sweep/) | **bench** -- exercises every opcode of the CC3501E wire protocol and measures inter-chip link throughput. |
| [`aen-cc3501e-handshake-probe`](aen-cc3501e-handshake-probe/) | **bench** -- diagnostic that discriminates competing explanations for a CC3501E link failure seen after a wire-protocol-4.0 reflash. |
| [`aen-cc3501e-silent-scan-probe`](aen-cc3501e-silent-scan-probe/) | **bench** -- tests whether one `WIFI_SCAN_START` submit survives 25 seconds of a completely silent host bus. |
| [`aen-cc3501e-connect-twice-probe`](aen-cc3501e-connect-twice-probe/) | **bench** -- tests whether a `WIFI_DISCONNECT` against a never-associated station clears the vendor SDK's `WLAN_IF_DISCONNECT_IN_PROGRESS` bit. |
| [`aen-cc3501e-socket-throughput`](aen-cc3501e-socket-throughput/) | **bench** -- end-to-end TCP socket throughput of the CC3501E, Wi-Fi association through `cc3501e_sock_recv()`. |
| [`aen-cc3501e-wedge-postmortem`](aen-cc3501e-wedge-postmortem/) | **bench** -- reproduces the CC3501E `WIFI_CONNECT_STA` wedge and captures forensic evidence while the link is still down. |
| [`aen-can-regcheck`](aen-can-regcheck/)            | **staging** -- Alif CAN-FD controller bind-only staging check (bus wiring HW-blocked). |
| [`aen-sdhc-probe`](aen-sdhc-probe/)        | Register-level bring-up probes for the E8 SD Host Controller (`snps,dwc-sdhc`) -- **on the E1M-EVK 2626-R2, `sdhc0` stays disabled; the card-path probes compile out to a pad-free clock-gate proof instead** (#2051, SD mux hardware defect); see the example's own README. Renamed from `aen-sdcard-readout` (#2051). |
| [`aen-spi-regcheck`](aen-spi-regcheck/)            | **bench** -- Alif DWC_ssi SPI driver (`alif,dwc-ssi-spi`, spi0 @ 0x48103000) register validation. |
| [`aen-uart-ns16550-loopback`](aen-uart-ns16550-loopback/) | **bench** -- upstream ns16550 UART (Alif uart3 @ 0x4901b000) loopback validation. |

### EEPROM / I2C / GPIO / bus peripherals

| Directory                                          | What it shows                                                                |
|----------------------------------------------------|------------------------------------------------------------------------------|
| [`aen-eeprom-manifest`](aen-eeprom-manifest/)      | Read + decode the on-module 24C128 Alp hardware-info manifest over SoC I2C2 (upstream `i2c_dw`) via `<alp/*>`. |
| [`aen-eeprom-provision`](aen-eeprom-provision/) | Write (and verify) the 128-byte Alp hardware-info manifest into the on-module 24C128 EEPROM -- the write sibling of `aen-eeprom-manifest`. |
| [`aen-brd-i2c-scan`](aen-brd-i2c-scan/) | **bench** -- BRD_I2C (SoC I2C0) housekeeping-bus probe over the upstream `i2c_dw` driver. |
| [`aen-i3c-regcheck`](aen-i3c-regcheck/) | **bench** -- controller-init validation of the portable `<alp/i3c.h>` surface. |
| [`aen-sensor-int-probe`](aen-sensor-int-probe/) | **bench** -- ICM-42670 / BMP581 / TCAL9538 interrupt-routing chain, end to end. |
| [`aen-bmi323-regcheck`](aen-bmi323-regcheck/) | **bench** -- diagnostic instrument for the on-module BMI323 IMU (E1M-AEN801/AEN803, M55-HE); `chips/bmi323/bmi323.c` is untouched by it. |
| [`aen-i2c2-eeprom-regcheck`](aen-i2c2-eeprom-regcheck/) | **regcheck** -- I2C2 + EEPROM over the upstream DesignWare `i2c_dw` driver (Tier-1, `snps,designware-i2c`). |
| [`aen-temp-sensor`](aen-temp-sensor/)              | Read the on-module TMP112 through the upstream Zephyr sensor API (`CONFIG_SENSOR` + `CONFIG_TMP112`, `SENSOR_CHAN_AMBIENT_TEMP`), in integer milli-degrees C. |
| [`aen-gpio-bench`](aen-gpio-bench/)                | **bench** -- GPIO over the upstream DesignWare `gpio_dw` driver (Tier-1, `snps,designware-gpio`). |
| [`aen-dma-regcheck`](aen-dma-regcheck/)            | **bench** -- ARM PL330 DMA (`arm,dma-pl330`, Tier-1): a real memory-to-memory copy through RTSS-HE local DMA2 in global SRAM0. |
| [`aen-hwsem-regcheck`](aen-hwsem-regcheck/)        | **regcheck** -- HWSEM instance 0 (`alif,hwsem`) take/give readout over the in-tree driver. |
| [`aen-crc-regcheck`](aen-crc-regcheck/)            | **regcheck** -- hardware CRC engine (`alif,crc`) known-value check via the Zephyr CRC class API. |

### Analog (ADC / DAC / comparator)

| Directory                                          | What it shows                                                                |
|----------------------------------------------------|------------------------------------------------------------------------------|
| [`aen-adc-regcheck`](aen-adc-regcheck/)            | **regcheck** -- Alif ADC driver (`alif,adc`, adc12_0 @ 0x49020000) register validation (no analog path). |
| [`aen-dac-regcheck`](aen-dac-regcheck/)            | **regcheck** -- Alif DAC driver (`alif,dac`, dac0 @ 0x49028000) register validation (no analog path). |
| [`aen-cmp-regcheck`](aen-cmp-regcheck/)            | **regcheck** -- HSCMP analog comparator (`alif,cmp`, cmp0 @ 0x49023000) internal-reference smoke. |
| [`aen-analog-validate`](aen-analog-validate/)      | **bench** -- real DAC0 -> ADC analog loopback (proves the analog path, not just registers). |

### Timers / counters / PWM / encoder

| Directory                                          | What it shows                                                                |
|----------------------------------------------------|------------------------------------------------------------------------------|
| [`aen-counter-utimer-regcheck`](aen-counter-utimer-regcheck/) | **regcheck** -- UTIMER free-running counter advances (Tier-1.5 `alif,utimer-counter`). |
| [`aen-counter-alarm-regcheck`](aen-counter-alarm-regcheck/)   | **regcheck** -- UTIMER COMPARE-A one-shot alarm callback fires (sibling of the counter check). |
| [`aen-lptimer-regcheck`](aen-lptimer-regcheck/)    | **regcheck** -- always-on LPTIMER (`alif,lptimer`, lptimer @ 0x42001000) counter readout via the `counter_*` API. |
| [`aen-pwm-utimer-pwmleds`](aen-pwm-utimer-pwmleds/)| **regcheck** -- Alif UTIMER PWM driver (consumer-node `pwm-leds` variant). |
| [`aen-qenc-readout`](aen-qenc-readout/)            | Read a quadrature encoder on the E8 UTIMER via the `alif,utimer-qdec` sensor driver (Zephyr sensor API). |

### RTC

| Directory                                          | What it shows                                                                |
|----------------------------------------------------|------------------------------------------------------------------------------|
| [`aen-rtc-regcheck`](aen-rtc-regcheck/)            | **regcheck** -- always-on LPRTC (`snps,dw-apb-rtc`, lprtc @ 0x42000000) counter readout via the `counter_*` API. |
| [`aen-rtc-calendar`](aen-rtc-calendar/)            | **bench** -- the portable `alp_rtc_set_time()` / `alp_rtc_get_time()` calendar surface over the LPRTC counter (shim). |
| [`aen-rtc-alarm`](aen-rtc-alarm/) | On-module RV-3028-C7 time + alarm interrupt over upstream Zephyr's `rtc_*` API (`CONFIG_RTC_RV3028`, ADR 0017 Tier-1). |
| [`aen-rtc-tick-probe`](aen-rtc-tick-probe/) | **bench** -- diagnostic settling whether an intermittent RV-3028-C7 seconds-field stall (#2037) is the RTC, the I2C read, or the host timebase. |
| [`aen-rtc-control2-probe`](aen-rtc-control2-probe/) | **bench** -- read-only settlement of the RV-3028-C7 `CONTROL_2` 12_24 fix. |

## Why a separate index here

The top-level [`examples/README.md`](../README.md) lists every
example.  This sub-index exists because AEN-specific examples
need an AEN-family SoM (no fallback path on V2N) -- having
them in their own directory makes that constraint visible from
the filesystem layout alone.  Cross-family examples (gpio,
i2c, pwm, ...) stay at the top level of `examples/`.

## See also

- [`docs/soms/aen.md`](../../docs/soms/aen.md) -- AEN SoM
  one-pager + supported peripherals.
- [`docs/getting-started.md`](../../docs/getting-started.md) --
  EVK bring-up flow that lands you ready to run these examples.
- [`docs/os-support-matrix.md`](../../docs/os-support-matrix.md) --
  what the SDK exposes with real AEN backends versus fallback/stub
  coverage.
