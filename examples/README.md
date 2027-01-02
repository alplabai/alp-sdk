@page examples_index Examples

# Examples

Reference applications that double as tutorials.  Comment density
is ~50% in `src/main.c` so the source teaches by itself.  Pick the
example closest to what you want to do, copy the directory to your
project, and modify.

## Build any example

```bash
cd alp-workspace
tan build --project alp-sdk/examples/<category>/<name>   # e.g. examples/peripheral-io/gpio-button-led
```

`tan build` reads the example's `board.yaml` v2, resolves the
SoM topology, and fans out per-core slices (Zephyr / Yocto /
baremetal).  Single-OS examples fan out into one slice; heterogeneous
examples fan out into multiple slices in parallel.  See
[`docs/heterogeneous-builds.md`](../docs/heterogeneous-builds.md)
for the dual-OS walk-through and
[`docs/firmware-quickstart.md`](../docs/firmware-quickstart.md) for
the Zephyr-only fast lane.

Real-silicon boards match what
[`docs/getting-started.md`](../docs/getting-started.md) documents
per SoM family; `native_sim/native/64` covers host simulation when
no hardware is plugged in.

## Find an example by what it does

New to the SDK?  Build `hello-world`, then `gpio-button-led` -- the
two-minute "is my toolchain alive?" path.  After that, jump to the
group that matches your peripheral or use case.

Most examples are portable across E1M-X SoM families.  A bold tag
marks the ones locked to specific silicon:

* **(AEN)** -- Alif Ensemble family (Ethos-U NPU, dual-M55).
* **(V2N)** -- Renesas RZ/V2N.
* **(V2N-M1)** -- V2N plus the DEEPX DX-M1 NPU.
* **(E1M-X)** -- E1M-X form-factor pad / peripheral.

"Portable" means the board/SoM is swappable across the tagged
families -- it does not mean every example avoids naming a chip in
source.  A chip bring-up demo or a single-sensor/single-display
tutorial is expected to `#include <alp/chips/<chip>.h>` directly and
declare that chip in its `board.yaml` `chips:` list; that is the
accepted, intentional contract for this SDK (see
[`docs/portability.md`](../docs/portability.md) Sec 4.4), not
portability debt.  `scripts/check_example_portability.py` reports
this as Ring 2 ("chip-bound") or Ring 3 ("SoM-bound") -- only the
general, peripheral-agnostic Ring 1 examples are expected to stay on
the portable `<alp/peripheral.h>` + `BOARD_*` surface with no
chip-driver include.

Many examples are still `[UNTESTED]` -- they build on
`native_sim/native/64` and cross-compile, but await hardware-in-the-
loop bring-up.  Each example's own `README.md` carries its status.

Examples are grouped on disk into category subdirectories matching the
section headings below -- e.g. Peripheral I/O lives under
`examples/peripheral-io/`, Audio under `examples/audio/`, and so on.
(The `v2n/` and `aen/` platform groups predate this layout.)

### Bring-up

| Directory                | What it shows                                                                                |
|---------------------------|----------------------------------------------------------------------------------------------|
| `bringup/board-selftest`  | The app to run first on a freshly-assembled board -- answers the four questions every bring-up starts with and prints a single pass/fail report over serial, no debugger needed. |

### Peripheral I/O

The portable bus + GPIO + analog surfaces.  Start here.

| Directory                    | What it shows                                                            |
|------------------------------|--------------------------------------------------------------------------|
| `hello-world`                | Minimal "first program" -- no peripherals; just a printf heartbeat.       |
| `blink`                      | Toggle the RGB-red LED pad as plain GPIO -- start here, before anything else. |
| `gpio-button-led`            | GPIO open + configure (input + output); button + LED via the `button_led` block. |
| `i2c-scanner`                | Walk an I2C bus + report every device that ACKs.                         |
| `i2c-master`                 | Read a known I2C device (BMP581) at a known address.                     |
| `i2c-slave`                  | I2C target (slave) mode -- register-file pattern over `alp_i2c_target_open` callbacks. |
| `i2c-device-hub`             | Read every populated IC on the EVK sensor/power bus through its real chip driver -- one bus, many devices. |
| `spi-master`                 | Discrete SPI master -- write / transceive / read patterns.                |
| `spi-slave`                  | SPI target (slave) mode -- transfer-based request/response via `alp_spi_target_transceive`. |
| `spi-loopback`               | SPI MOSI ↔ MISO loopback (jumper between the two pins).                  |
| `uart-echo`                  | Open a UART; loop received bytes back to TX.                             |
| `uart-hello-world`           | Canonical "printf via UART" walkthrough -- producer-only counterpart.     |
| `uart-rx-ringbuf`            | Byte-granular IRQ-driven RX into a ring buffer (no polling).             |
| `pwm-led-fade`               | PWM channel open + sweep duty cycle.                                     |
| `adc-voltmeter`              | Sample an ADC channel; convert raw → millivolts.                         |
| `vendor-ext-composability`   | One ADC pad, three ways -- plain GPIO, portable ADC, then an *additive* Alif vendor extension. Proves `<alp/ext/...>` never locks a pad out of the portable surfaces. |
| `dac-waveform`               | Generate a sine wave on `BOARD_DAC0` -- native DAC on E1M (Alif), GD32-bridged on E1M-X (V2N). |
| `can-loopback`               | CAN(-FD) frame TX + self-reception via loopback mode.                    |
| `qenc-readout`               | Quadrature-encoder pulse counter.                                        |
| `drone-autopilot`            | Real-time PID flight controller -- IMU → cascaded PID → PWM ESCs; deterministic multi-rate loops. **(AEN; advanced -- don't fly)** |
| `alp-console`                | Shippable slot0 app: the `alp` interactive console on the SoM UART, wired to the on-module CC3501E Wi-Fi/BLE coprocessor + an RGB status LED. **(AEN)** |
| `usb-host-storage`           | USB host role via `<alp/usb.h>`, enumerating an attached mass-storage device on the E1M-AEN401 Cortex-M55-HP. Compile-only skeleton; enumeration bench-gated. **(AEN)** |

### Audio

| Directory                   | What it shows                                                               |
|-----------------------------|-----------------------------------------------------------------------------|
| `i2s-tone`                  | Generate a tone on an I2S DAC.                                              |
| `audio-loopback`            | PDM-in → I2S-out audio pass-through (low-latency).                          |
| `audio-noise-suppression`   | Real-time denoise -- I2S mic → FFT → int8 CNN gain mask → I2S out. **(V2N)** |
| `audio-wake-word`           | Always-on "Hey Alp" keyword spotting on the M55-HE core + Ethos-U55. **(AEN)** |
| `butterworth-lowpass`       | Design a 2nd-order Butterworth low-pass biquad + run it through the `<alp/dsp.h>` IIR chain stage (CMSIS-DSP on-silicon, portable C under native_sim). |
| `acoustic-anomaly-wind-turbine` | Wind-turbine nacelle acoustic anomaly detector -- acoustic + rotor-speed + bearing-pass-frequency features; paper-correct, HiL bench-gated. **(AEN)** |
| `acoustic-safety-events` | Always-listening safety/security node -- a MEMS mic classifies audible-band events into four types; paper-correct, HiL bench-gated. **(AEN)** |

### Camera / Vision

| Directory                       | What it shows                                                                 |
|---------------------------------|-------------------------------------------------------------------------------|
| `ai-camera-viewer`              | Capture frames → person-detect on the Ethos-U NPU → preview + boxes on a 240×320 ST7789 LVGL display. **(AEN)** |
| `ai-object-detection-realtime`  | Realtime YOLOv8-tiny skeleton -- camera → inference → bbox overlay + live FPS; the checked-in project runs TFLM on the M33 slice, the DX-M1 NPU needs an A55/Yocto app + compiled model (see its README). **(V2N-M1)** |

### AI / Inference

| Directory                          | What it shows                                                                |
|------------------------------------|------------------------------------------------------------------------------|
| `ai-anomaly-detection-vibration`   | Predictive maintenance -- sliding-window vibration → 1D-CNN anomaly score via TFLM. **(AEN)** |
| `aen/edgeai-vision-aen`            | On-device vision inference with Ethos-U on an AEN SoM. **(AEN)**              |
| `v2n/v2n-drpai-inference`          | DRP-AI3 on-die NPU still-frame inference through `<alp/inference.h>` -- the exhibition booth demo. **(V2N, Yocto)** |
| `v2n/v2n-gpu2d-compose`            | Fill / blit / SRC_OVER-blend ARGB8888 layers through `<alp/gpu2d.h>` -- Mali-G31 via EGL/GLES when the image has it, CPU fallback otherwise; reports which. **(V2N, Yocto)** |
| `v2n/v2n-display-bars`             | Eight colour bars through `<alp/display.h>` on DRM/KMS; takes over the screen, check the panel by eye. **(V2N / V2M, Yocto, panel not yet seen)** |
| `v2n/v2n-two-models`               | DRP-AI3 and DX-M1 running at the same time -- one model per NPU, one thread each, per-NPU latency and combined FPS. **(V2M, Yocto, not bench-verified)** |
| `v2n/v2n-m1-deepx-inference`       | DEEPX DX-M1 NPU bring-up + a single inference through `<alp/inference.h>`. **(V2N-M1)** |
| `v2n/v2n-m1-ros-perception`        | ROS 2 perception node -- detection on DEEPX with a `.dxnn`; plain V2N needs a model compiled for DRP-AI. **(V2N / V2N-M1, Yocto)** |
| `v2n/v2n-ros2-som-temperature`     | Minimal ROS 2 node: portable `alp_temperature_read_milli_c()` -> `sensor_msgs/Temperature`. `[UNTESTED]` **(V2N / V2N-M1, Yocto)** |
| `cold-chain-monitor`               | Pharma/food cold-chain integrity monitor -- BME280 T/RH/P samples → anomaly classification; paper-correct, HiL bench-gated. |
| `motor-current-signature`          | DC motor/load current-signature health monitor -- INA236 current sensing → 1D-CNN health classifier; paper-correct, HiL bench-gated. |
| `multimodal-fusion-pdm`            | Multi-sensor motor-health monitor fusing vibration (ICM-42670) + current + acoustic (PDM mic); paper-correct, HiL bench-gated. |
| `rail-predictive-maintenance`      | Rail-bogie predictive maintenance -- vibration + GNSS-position features → anomaly score; paper-correct, HiL bench-gated. |
| `visual-defect-detection`          | Camera-fed surface-inspection station flagging manufacturing defects via an autoencoder; paper-correct, HiL bench-gated. |
| `wearable-activity-fall`           | Wearable activity + fall detector -- motion features → two-stage classifier; paper-correct, HiL bench-gated. |

### Connectivity / IoT

| Directory                | What it shows                                                                     |
|--------------------------|-----------------------------------------------------------------------------------|
| `iot-connected-camera`   | End-to-end IoT -- capture a frame, publish it to MQTT.                             |
| `camera-mjpeg-stream`    | Capture, JPEG-encode, and serve an MJPEG stream over a plain BSD TCP socket -- browser/VLC/ffmpeg client, no host tool. **(AEN)** |
| `iot-dashboard`          | BME280 env samples → MQTT-over-TLS publish + a live LVGL dashboard. **(AEN)**      |
| `iot-fleet-ota`          | Secure OTA firmware update with rollback; the declarative `boot:` + `ota:` reference. |
| `firmware-update-log`    | Portable update audit log -- software tamper-evident tier everywhere, TF-M secure-owner hardware tier where the secure backend is wired. |
| `production-deployment`  | Field-product lifecycle flagship -- secure-boot + OTA + EEPROM provisioning + attestation in one `board.yaml`. |
| `modbus-server`      | ADR 0018 `libraries: [modbus]` teaching example -- one Zephyr Modbus client + server in-process over the RAW_ADU backend, no UART/RS-485/CAN/TCP needed. **(V2N)** |
| `mqtt-telemetry`     | Connected-device starting point -- bring up Wi-Fi, open an `mqtts://` MQTT client, publish telemetry on a cadence via the portable `<alp/iot.h>` surface. **(AEN)** |

### Display / GUI

Each needs a display panel wired per its `board.yaml`.

| Directory             | What it shows                                                               |
|-----------------------|-----------------------------------------------------------------------------|
| `lvgl-widgets-demo`   | Upstream `lv_demo_widgets()` -- every standard LVGL widget; app stays board-portable. |
| `lvgl-benchmark`      | Upstream `lv_demo_benchmark()` -- per-scene FPS; shows GPU2D/DMA2D accel on capable SoMs. |
| `lvgl-music-player`   | Upstream `lv_demo_music()` UI paired with the SDK audio chain (I2S + WM8960 codec). **(AEN)** |
| `drone-hud`           | Full drone telemetry HUD on a 240×320 TFT, fusing IMU + GNSS + battery via `madgwick_ahrs`. **(AEN)** |
| `lvgl-dashboard-x-evk` | Minimal LVGL 9 dashboard on the E1M-X V2N MIPI-DSI panel (RK055HDMIPI4MA0, 720×1280@60 Hz) via plain Linux DRM/KMS -- any V2x SKU works, same PCB, same panel path. **(V2N)** |

### Power / Timing

| Directory                  | What it shows                                                               |
|----------------------------|-----------------------------------------------------------------------------|
| `rtc-clock`                | Set + read the wall clock.                                                  |
| `counter-alarm`            | Free-running counter + alarm callback at a configured value.                |
| `timer-periodic-interrupt` | Re-arming periodic alarm + ISR-safe coordination pattern (flag + drain).    |
| `wdt-feed`                 | Watchdog open + feed cadence. It never stalls, so it shows no reset.        |
| `power-managed-sensor`     | Low-power node -- the `cores.<id>.power:` declarative sleep + multi-source-wakeup reference (a `board.yaml` reference: its `main.c` drives no sensor). **(AEN)** |

### Third-party libraries

How to enable and use each optional third-party library the SDK
integrates (via `board.yaml`'s top-level `libraries:` block, optionally scoped
with `cores: [<id>]`, + the
per-library profile under
[`metadata/library-profiles/`](../metadata/library-profiles/)). One
focused example per library; every one builds and runs on
`native_sim/native/64`. A few decode/parse in a CPU/RAM-backed way on
the host and document the hardware-backed path as a `board.yaml` swap
in their README.

| Directory                              | Library | What it shows                                                       |
|----------------------------------------|---------|---------------------------------------------------------------------|
| `connectivity/jsmn-json-parse`         | jsmn    | Tokenize an embedded JSON config into a typed struct.               |
| `connectivity/nanopb-encode-decode`    | nanopb  | Protobuf message encode → buffer → decode round-trip.               |
| `connectivity/coap-client-get`         | libcoap | Build a CoAP GET PDU + parse a response PDU with the real API.      |
| `connectivity/websocket-frame`         | libwebsockets | RFC 6455 masked text-frame encode/decode round-trip.         |
| `audio/minimp3-decode`                 | minimp3 | Decode an embedded MP3 blob → PCM; print sample count + RMS.        |
| `display/u8g2-oled-draw`               | u8g2    | Render text/frame/box to a RAM framebuffer; ASCII-dump it.         |
| `display/gfx-compat-blit`              | gfx_compat | Fill + blit an RGB565 buffer through the SW-fallback shim.       |
| `power-timing/littlefs-keyvalue`       | littlefs | Mount a RAM-backed LFS; write / read / list a key-value file.      |
| `peripheral-io/etl-fixed-containers`   | etl     | `etl::vector` / `etl::map` -- fixed-capacity, no heap, no STL.      |
| `peripheral-io/fmt-formatting`         | fmt     | `fmt::format_to` a fixed buffer -- no allocation, no iostream.      |
| `testing/catch2-selftest`              | Catch2  | Host unit-test binary -- `TEST_CASE`s over a pure helper.          |
| `testing/doctest-selftest`             | doctest | Header-only host unit-test binary.                                  |

Most are portable; a few reference restrictively-licensed or
Arduino-core upstreams whose full build is gated to a supported target
-- each such example's README states exactly what it does on
`native_sim` versus on silicon.

## Browse by topology / platform

The remaining examples group by **how they are built** rather than
by peripheral -- multi-core projects, and SoM-specific board bring-up.

### Multi-core & heterogeneous-OS

These declare more than one core in `board.yaml` and exercise the
orchestrator's per-core fan-out.  Each carries a per-core
subdirectory layout (`linux/`, `m33_sm/`, `m55_hp/`, ...) matching
its `cores:` keys.

| Directory                | What it shows                                                                                |
|--------------------------|----------------------------------------------------------------------------------------------|
| `rpmsg-v2n`              | V2N flagship -- A55 Yocto consumer + M33-SM Zephyr producer, framed RPC over RPMsg. **(V2N)** |
| `microros-ros2-v2n`       | micro-ROS node on the M33 publishing `std_msgs/Int32`, seen by ROS 2 on the A55 via a custom XRCE transport over RPMsg (ADR 0035; the M33 slice builds and boots, the ROS 2 round-trip is unproven). **(V2N)** |
| `rpmsg-aen`              | AEN E8 -- A32 Yocto consumer + M55-HP Zephyr producer reading on-board IMU + barometer. **(AEN)** |
| `heterogeneous-offload`  | "Why heterogeneous compute?" -- A55 delegates a 64-pt FFT to M33-SM via `alp_rpc_call`.       |
| `mproc-mailbox`          | M55-HP ↔ M55-HE mailbox round-trip -- stage payload in shared SRAM, signal via HW mailbox, read the reply. **(AEN)** |

### V2N platform

These live under `examples/v2n/` and exercise V2N-family-only
components (the GD32 supervisor MCU, the on-module PMIC fleet, the
SoM EEPROM manifest).

| Directory                       | What it shows                                                            |
|---------------------------------|--------------------------------------------------------------------------|
| `v2n/v2n-gd32-bridge-ping`      | PING + GET_VERSION round-trip on both SPI fast path + I2C management path.|
| `v2n/v2n-board-id-readout`      | Read the SoM EEPROM manifest + assert the SKU matches the firmware build. |
| `v2n/v2n-alp-rpc-responder`     | M33 `<alp/rpc.h>` echo responder for the Linux A55 (build-only). |
| `v2n/v2n-eeprom-manifest-dump`  | Hexdump + decode the 128-byte EEPROM manifest at offset 0x0000.          |
| `v2n/v2n-temp-sensor`           | Read the on-module TMP112 once per second; print degrees C.              |
| `v2n/v2n-soc-temperature`       | Read the SoC die temperature from the Linux thermal zones once per second. |
| `v2n/v2n-pwm-fan-control`       | Ramp a GD32-side PWM channel along a five-stop fan curve (25 kHz board). |
| `v2n/v2n-secure-element-sign`   | OPTIGA Trust M probe, Coprocessor UID read and raw APDU session. |
| `v2n/v2n-gd32-swd-flash`        | Host-driven SWD bit-bang -- connect, halt, erase, write, verify, reset.  |
| `v2n/v2n-brd-i2c-bringup`       | Patch-day diagnostic for the V2N SoM's BRD_I2C management bus (Renesas RIIC8) -- distinguishes a bus-level electrical fault from per-device failures; prints a PASS/FAIL/SKIP table. |
| `v2n/v2n-gd32-bridge-functional` | Single-pass functional validation of the GD32G553 supervisor-MCU bridge, followed by a forever PWM7 duty staircase as a live oscilloscope observable. **(V2N-M1)** |
| `v2n/v2n-gd32-bridge-hil-soak`  | Pass/fail soak of the whole GD32 bridge command set over the 25 MHz SPI fast path -- every opcode round-trips each cycle with self-contained verification. **(V2N-M1)** |
| `v2n/v2n-gd32-bridge-loopback`  | Jumpered Tier-B loopback validation of the GD32 supervisor bridge -- three physical jumpers close the analog + timer signal paths on real silicon. **(V2N-M1)** |
| `v2n/v2n-pmic-inspect`          | Read-only-by-default inspector for the on-module power chips (ACT88760, DA9292, TPS628640) from Linux/Yocto user-space on the V2N A55 -- rails, GPIOs, identity vs metadata; guarded `--write` actions (window-checked setpoint, enable/disable with critical rails refused, GPIO4 OTP fix, DEEPX rail sequence). |
| `v2n/v2n-power-monitor`         | Live per-rail power table from the E1M-X EVK's on-board INA236 current/voltage monitors, read from Linux/Yocto user-space on the V2N Cortex-A55. |

### AEN platform

These live under `examples/aen/` and target the E1M-AEN (Alif
Ensemble) family on the E1M-EVK board (lead part: E8).

The directories in the table below are the customer-facing catalog
of `examples/aen/` (the ones carrying a `board.yaml`).  The
remaining directories are internal bring-up/regression apps (per-driver
regcheck, bench smoke tests, dual-core internal validation) --
`board.yaml` presence is the reliable way to tell them apart, not
their filename (some of those internal dirs don't follow a
`*-regcheck`/`*-bench`/`*-smoke` naming pattern).

| Directory                       | What it shows                                                            |
|---------------------------------|--------------------------------------------------------------------------|
| `aen/edgeai-vision-aen`         | EdgeAI vision pipeline -- CSI camera -> VeriSilicon ISP Pico (vsi,isp-pico) -> Ethos-U55 -> OLED. **v0.1 skeleton: camera + Ethos-U inference are stubbed today** (see its README's Status table). |
| `aen/aen-analog-validate`       | DAC0 -> ADC loopback on-silicon analog validation via `<alp/dac.h>` + `<alp/adc.h>`, driven through the bench RAM-run + RAM-console flow. |
| `aen/aen-cc3501e-ble-gatt`      | Bench proof of the CC3501E BLE GATT-SERVER path (#480) through the portable `<alp/ble.h>` surface: register/advertise/gatt read-write-notify, server-only with no live central peer. |
| `aen/aen-cc3501e-bringup`       | Host (M55-HE) bring-up of the on-module TI CC3501E Wi-Fi 6 + BLE 5.4 coprocessor -- power, reset, `PING`/`GET_VERSION`/`GET_DIAG_INFO`. |
| `aen/aen-cc3501e-companion-tour` | Capstone full-surface tour of the CC3501E coprocessor: the portable wireless checkpoint plus every companion surface `aen-cc3501e-bringup` doesn't exercise. |
| `aen/aen-cc3501e-gatt-register` | Bench PASS/FAIL gate for `alp_ble_gatt_register_service()` (#480/#892) -- registers a service on the CC3501E's NimBLE host over the inter-chip bridge; peer-free, no central-side discovery. |
| `aen/aen-cc3501e-gpio`          | CC3501E GPIO proxy + camera-enable demo over the inter-chip SPI bridge. |
| `aen/aen-sdcard-file`          | FatFs file write/read/list on the E1M-EVK microSD slot (J7). |
| `aen/aen-eeprom-manifest`       | Read + decode the 128-byte Alp hardware-info manifest from the on-module 24C128 EEPROM over the portable `<alp/*>` API. |
| `aen/aen-eeprom-provision`      | Write (and lock down) the 128-byte Alp hardware-info manifest into the on-module 24C128 EEPROM -- the production sibling of `aen-eeprom-manifest`. |
| `aen/aen-secure-element-sign`   | OPTIGA Trust M probe and Coprocessor UID read over BRD_I2C (M55-HE). |

## Anatomy of a single-OS example

```
examples/<name>/
├── CMakeLists.txt    # Zephyr app build (alp.conf comes from `tan build`)
├── prj.conf          # mostly empty -- feature selection is in board.yaml
├── board.yaml        # SoM + board + cores + peripherals + chip drivers
├── src/
│   └── main.c        # the application code (heavily commented)
└── testcase.yaml     # (optional) twister scenario metadata
```

## Anatomy of a heterogeneous example

```
examples/<name>/
├── CMakeLists.txt        # multi-slice project marker (no add_subdirectory)
├── board.yaml            # declares 2+ cores under `cores:` + cross-core `ipc:`
├── README.md
├── <a-core-id>/          # one sub-dir per `cores.<id>` (e.g. `linux/`)
│   ├── CMakeLists.txt
│   └── src/main.c
└── <m-core-id>/          # (e.g. `m33_sm/`, `m55_hp/`)
    ├── CMakeLists.txt
    ├── prj.conf
    └── src/main.c
```

To adapt to your own project:

1. Copy the directory.
2. Edit `board.yaml`:
   * `som.sku` -- your SoM MPN.
   * `board.name` -- your board preset (or inline `board.populated`).
   * `cores.<id>.peripherals` -- what each core uses.
   * `libraries:` -- top-level library list; add `cores: [<id>]` to scope an
     entry to one core.
   * Heterogeneous projects: `ipc:` -- name a carve-out the
     orchestrator allocates from the SoM's `memory_map:`.
3. Modify each core's `src/main.c` to whatever your app needs.
4. `tan build` from your project directory.

## See also

* [`docs/firmware-quickstart.md`](../docs/firmware-quickstart.md) -- single-OS patterns.
* [`docs/heterogeneous-builds.md`](../docs/heterogeneous-builds.md) -- per-core walk-through.
* [`docs/board-config-schema.md`](../docs/board-config-schema.md) -- `board.yaml` schema reference.
* [`docs/troubleshooting.md`](../docs/troubleshooting.md) -- common errors + fixes.
