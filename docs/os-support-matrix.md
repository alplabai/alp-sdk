# OS Support Matrix

Status keys:
- **GA** — implemented **and verified end-to-end** on real silicon, in CI.
  Verification evidence is captured in [`test-plan.md`](test-plan.md).
- **code complete (untested)** — implementation merged + CI-linted;
  no behavioural proof against real hardware yet.  See
  [`test-plan.md`](test-plan.md) for what "verified" means per row.
- **stub** — header surface compiles; functions return `ALP_ERR_NOSUPPORT`.
- **planned** — declared roadmap, no code yet.
- **n/a** — combination not targeted.

> **Calibration note (2026-06-24).** v0.8.0 ships
> silicon-verified work: V2N GD32-bridge campaign (since v0.6),
> AEN801 (E8) peripheral matrix (15/17 apps PASS on real silicon, 2
> PARTIAL hardware-gated), and cc3501e bridge (hardware SS0, real
> BLE/Wi-Fi scan, GPIO proxy, production warm-program flow) — all on
> real silicon.  The **GA** rows marking code-complete AEN-Zephyr work
> reference pre-v0.8 maturity; see the v0.8.0 CHANGELOG for what is now
> silicon-verified.

Each column targets a **`<SoM>: <core_id> <runtime>`** triple — the
SDK now builds each on-die programmable core independently.  Within
a family every SKU shares the same E1M routing and the same vendor
HAL, so a single backend covers the whole family.  See
[`README.md` § Supported hardware](../README.md#supported-hardware)
for the SKU breakdown:

- **E1M-AEN family** — `E1M-AEN301` … `E1M-AEN801` and
  `E1M-AEN803` (Alif Ensemble E3–E8; same E8 silicon as
  AEN801).  E3 / E4 are RTOS-only (no A-class); E5..E8 carry an
  A32 cluster alongside the M55 pair.
- **E1M-X V2N family** — `E1M-V2N101`..`E1M-V2N106`
  (Renesas RZ/V2N): A55 cluster + M33-SM.
- **E1M-X V2N-M1 family** — `E1M-V2M101`..`E1M-V2M106`
  (RZ/V2N + DEEPX DX-M1): same topology as V2N.

Because the per-core matrix is 9 columns wide, the per-version
tables below are split into a **Cortex-A (Yocto)** table and a
**Cortex-M (Zephyr)** table.  Read both for a given SoM to get the
full per-(library × core × runtime) picture.

## v0.1.0

### Cortex-A (Yocto)

| Library     | AEN E5..E8: a32_cluster Yocto | V2N: a55_cluster Yocto | V2N-M1: a55_cluster Yocto |
|-------------|-------------------------------|------------------------|---------------------------|
| Peripherals (I2C/SPI/GPIO/UART) | stub | stub | stub |
| Display     | stub                          | stub [^disp1]          | stub [^disp1]             |
| Camera      | stub                          | stub (planned v0.2 MIPI CSI-2) | stub (planned v0.2) |
| GUI/LVGL    | planned                       | planned                | planned                   |
| IoT         | stub                          | stub                   | stub                      |

[^disp1]: Display 1 (RK055HDMIPI4MA0, HX8394-F, 2-lane MIPI-DSI) is partly verified (kernel
    patches 0004–0006, weston image, LVGL example merged): on E1M-V2M103 (2026-09-30) `rzg2l-du`
    binds, fbcon is on fb0, `panel-himax-hx8394` is bound and DSI-1 reads connected, with no panel
    attached; a rendered frame on a panel is not yet recorded
    ([display-support-matrix.md](display-support-matrix.md), row 7).  The row flips on that pass.
    Display 2 (J28, DSI1 lane set) is permanently unavailable on V2N/V2M SoMs.

### Cortex-M (Zephyr)

| Library     | AEN E3/E4: m55_hp Zephyr | AEN E3/E4: m55_he Zephyr | AEN E5..E8: m55_hp Zephyr | AEN E5..E8: m55_he Zephyr | V2N: m33_sm Zephyr | V2N-M1: m33_sm Zephyr |
|-------------|--------------------------|--------------------------|---------------------------|---------------------------|--------------------|----------------------|
| Peripherals (I2C/SPI/GPIO/UART) | **GA** | **GA** | **GA** | **GA** | stub | stub |
| Display     | **GA** (SSD1306)         | **GA** (SSD1306)         | **GA** (SSD1306)          | **GA** (SSD1306)          | stub               | stub                 |
| Camera      | stub                     | stub                     | stub                      | stub                      | stub               | stub                 |
| GUI/LVGL    | **GA** (re-export)       | **GA** (re-export)       | **GA** (re-export)        | **GA** (re-export)        | stub               | stub                 |
| IoT         | stub (real Wi-Fi+MQTT in v0.2) | stub (real Wi-Fi+MQTT in v0.2) | stub | stub | stub | stub |

> **Note:** CMSIS-DSP is consumed directly via `arm_math.h` from app code; the SDK does not re-export it.

> **Note on the Display "GA (SSD1306)" cells:** that GA claim covers
> the **SSD1306 chip driver** (`chips/ssd1306/`, `ssd1306_*`) and
> the LVGL re-export (`<alp/gui.h>`) riding Zephyr's own display
> binding — **not** the portable `<alp/display.h>` class, whose
> backend was the NOT_IMPLEMENTED stub until issue #23 landed the
> Zephyr driver-class wrapper (see the v0.5+ surfaces table).

## v0.2.0 — landed (peripheral expansion + capability validation)

The v0.2 SDK doubles peripheral coverage from 4 to 12 wrapped
classes plus the diagnostic / validation infrastructure that
underpins them.  Surface-only deliverables ship the public header
+ a stub backend; full implementations land per the per-class
plan in `VERSIONS.md`.

### Cortex-A (Yocto)

| Library                   | AEN E5..E8: a32_cluster Yocto | V2N: a55_cluster Yocto | V2N-M1: a55_cluster Yocto |
|---------------------------|-------------------------------|------------------------|---------------------------|
| **PWM** (`<alp/pwm.h>`)   | code complete¹                | code complete¹         | code complete¹            |
| **ADC** (`<alp/adc.h>`)   | code complete¹                | code complete¹         | code complete¹            |
| **Counter / QEnc** (`<alp/counter.h>`) | code complete¹  | code complete¹         | code complete¹            |
| **I²S / SAI** (`<alp/i2s.h>`) | code complete¹ (ALSA)     | code complete¹ (ALSA) [^i2s2] | code complete¹ (ALSA) [^i2s2] |
| **CAN / CAN-FD** (`<alp/can.h>`) | code complete¹         | code complete¹         | code complete¹            |
| **RTC** (`<alp/rtc.h>`)   | code complete¹                | code complete¹         | code complete¹            |
| **Watchdog** (`<alp/wdt.h>`) | code complete¹             | code complete¹         | code complete¹            |
| **Audio** (`<alp/audio.h>`) | code complete¹              | code complete¹         | code complete¹            |
| **Camera** (`<alp/camera.h>`) | planned                   | code complete¹ [^cam1]  | code complete¹ [^cam1]     |
| **IoT** (`<alp/iot.h>`)   | **GA**                        | **GA**                 | **GA**                    |

[^i2s2]: On the E1M-X EVK the device tree offers one playback card (two
    TAS2563 amplifiers) and no capture.  It plays at the right rate on an
    E1M-V2M103; a listening test is not recorded
    ([details](e1m-x-v2n-sdk-integration.md#audio--board_id-gap-3--captured)).

[^cam1]: The Yocto/A55 camera backend (`src/backends/camera/yocto_drv.c`,
    `silicon_ref = "*"`, priority 100) is a real V4L2 + media-controller backend:
    it discovers the sensor -> CSI-2 -> capture-node chain from the media graph
    and works with any sensor that has a mainline V4L2 subdev driver (GREY8 /
    RAW8 / RAW10 only; colour formats return `ALP_ERR_NOSUPPORT`).  RAW10 is
    **bench-verified** on E1M-V2M103 with an IMX296LQ (30.00 fps at a 30 fps
    request, data matches `v4l2-ctl`); RAW8 and the direct Y8 path are not.
    Known limits: a 60 fps request settles near 40 fps (#2792), and a plain
    non-CMake static link needs `-Wl,--undefined=_alp_backend_force_camera_yocto_drv`
    or it gets the stub, plus one such option per other Linux backend;
    CMake consumers get them all automatically (#2790) and non-CMake consumers
    get them from `pkg-config --cflags --libs alp-sdk` (#2829).  The sensor must be named by an `alp-camera0`, `alp-camera1`, …
    devicetree alias (see `docs/v2n-camera-csi.md`).  The MIPI CSI-2 ISP-aware backend
    (`src/backends/camera/v2n_n44_isp.c`) is a separate **Zephyr** backend for
    the V2N `m33_sm` core (`zephyr/CMakeLists.txt:812`, opt-in via
    `CONFIG_ALP_SDK_CAMERA_V2N_N44_ISP`); it does not link on Yocto.

### Cortex-M (Zephyr)

| Library                   | AEN E3/E4: m55_hp Zephyr | AEN E3/E4: m55_he Zephyr | AEN E5..E8: m55_hp Zephyr | AEN E5..E8: m55_he Zephyr | V2N: m33_sm Zephyr | V2N-M1: m33_sm Zephyr |
|---------------------------|--------------------------|--------------------------|---------------------------|---------------------------|--------------------|----------------------|
| **PWM** (`<alp/pwm.h>`)   | **GA** (Zephyr `pwm_*`)  | **GA** (Zephyr `pwm_*`)  | **GA** (Zephyr `pwm_*`)   | **GA** (Zephyr `pwm_*`)   | stub               | stub                 |
| **ADC** (`<alp/adc.h>`)   | **GA** (Zephyr `adc_*`)  | **GA** (Zephyr `adc_*`)  | **GA** (Zephyr `adc_*`)   | **GA** (Zephyr `adc_*`)   | stub               | stub                 |
| **Counter / QEnc** (`<alp/counter.h>`) | **GA** (Zephyr `counter_*` + `sensor_*`) | **GA** (Zephyr `counter_*` + `sensor_*`) | **GA** (Zephyr `counter_*` + `sensor_*`) | **GA** (Zephyr `counter_*` + `sensor_*`) | stub | stub |
| **I²S / SAI** (`<alp/i2s.h>`) | **GA** (Zephyr `i2s_*`) | **GA** (Zephyr `i2s_*`) | **GA** (Zephyr `i2s_*`)   | **GA** (Zephyr `i2s_*`)   | stub [^i2s1]       | stub [^i2s1]         |
| **CAN / CAN-FD** (`<alp/can.h>`) | **GA** (Zephyr `can_*`) | **GA** (Zephyr `can_*`) | **GA** (Zephyr `can_*`) | **GA** (Zephyr `can_*`) | stub               | stub                 |
| **RTC** (`<alp/rtc.h>`)   | **GA** (Zephyr `rtc_*`)  | **GA** (Zephyr `rtc_*`)  | **GA** (Zephyr `rtc_*`)   | **GA** (Zephyr `rtc_*`)   | code complete¹     | code complete¹       |
| **Watchdog** (`<alp/wdt.h>`) | code complete, no reset yet [^wdt1] | code complete, no reset yet [^wdt1] | code complete, no reset yet [^wdt1] | code complete, no reset yet [^wdt1] | code complete¹     | code complete¹       |
| **Audio** (`<alp/audio.h>`) | surface declared (impl v0.2) | surface declared (impl v0.2) | surface declared (impl v0.2) | surface declared (impl v0.2) | stub | stub |
| **Camera** (`<alp/camera.h>`) | E4: compile-only; E3: no camera DT [^cam2] | no camera DT (E3, E4) [^cam2] | E8: bench-verified; E5..E7: no camera DT [^cam2] | E8: bench-verified; E5..E7: no camera DT [^cam2] | stub               | stub                 |
| **IoT** (`<alp/iot.h>`)   | **GA** (CC3501E Wi-Fi; MQTT planned) | **GA** (CC3501E Wi-Fi; MQTT planned) | **GA** (CC3501E Wi-Fi; MQTT planned) | **GA** (CC3501E Wi-Fi; MQTT planned) | stub | stub |

[^cam2]: The AEN Zephyr camera path is the portable `zephyr_video` backend
    (`src/backends/camera/zephyr_video.c`, `silicon_ref = "*"`, priority 50) plus,
    on E8, the ISP-Pico backend (`src/backends/camera/alif_isp_pico.c`, priority 100).
    Bench-verified on E8 (E1M-AEN803, E1M-EVK, J5): OV9281
    ([camera-shields.md](camera-shields.md)) and an INNO-MAKER CAM-IMX335 on both
    the M55-HE and the M55-HP (3/3 cold boots, 1296x972 RAW10, #2809).  The E4
    (E1M-AEN401) M55-HP overlay and `ensemble_e4_camera.dtsi` exist (#2809,
    compile-only, not bench-verified); there is no E4 M55-HE camera overlay, and
    E3 and E5..E7 have no camera DT or shield overlay.

[^i2s1]: There is no Zephyr driver for the RZ/V2N SSIU, so I²S has no real
    backend on the CM33.  Audio on V2N / V2N-M1 runs on the A55 through ALSA
    ([current state](e1m-x-v2n-sdk-integration.md#audio--board_id-gap-3--captured)).
    The CM33 driver waits for a product that needs it
    ([#2894](https://github.com/alplabai/alp-sdk/issues/2894)).

[^wdt1]: On E1M-AEN the watchdog hardware does not reset the chip
    ([#3273](https://github.com/alplabai/alp-sdk/issues/3273)): with
    `ALP_WDT_RESET_SOC` the core stops in the watchdog's interrupt handler.
    Measured on the M55-HE of an E1M-AEN803; the M55-HP is not confirmed.
    With `CONFIG_ALP_SDK_ALIF_SE_SOC_RESET=y` (default off) the handler asks
    the Secure Enclave to restart the whole chip, Linux included. That is
    tested on both M55 cores of an E1M-AEN803, also with an idle core
    ([results](bench/aen-wdt-expiry.md)).
    Opening, feeding and disabling work.  `ALP_WDT_INTERRUPT_ONLY` calls
    `on_expire` once per period (tested on the M55-HE of an E1M-AEN803, not on
    the M55-HP), and
    `ALP_WDT_RESET_CPU` is refused.

¹ **code complete** — migrated to the registry/dispatcher pattern with real Linux
backends in the v0.8 cycle (issue #33), which also lands the per-class
`alp_<class>_capabilities()` getter on Yocto:
RTC (`/dev/rtcN`), Watchdog (`/dev/watchdogN`), CAN (SocketCAN), PWM (`/sys/class/pwm`),
ADC (IIO sysfs), Counter (Linux Counter sysfs), I²S + Audio (ALSA `snd_pcm_*` — gated on
`libasound`, fall back to the stub when absent), RPC (OpenAMP/RPMsg userland — gated
on `open-amp`/`libmetal`, with a NOSUPPORT fallback), MQTT (libmosquitto — gated on
`libmosquitto`), and Security (OpenSSL `EVP_*` — gated on `libssl`/`libcrypto`); classes
whose gating lib is absent degrade to the priority-0 `sw_fallback` backend.  Wi-Fi + BLE
also gained dispatchers + `sw_fallback` on Yocto (closing the
declared-but-undefined `alp_wifi_capabilities` link gap) but deliberately ship **no**
real Linux backend — radio bring-up is a system-config concern (wpa_supplicant /
NetworkManager / BlueZ) and apps consume the resulting network through plain sockets.
Each backend compiles + passes an nm symbol-ownership audit where its gating lib exists
on the build host, but the **full Yocto link + on-target run are HIL-gated** (no
sysroot / real device nodes in CI; the mqtt/security backends additionally lack
`libmosquitto`/OpenSSL dev headers on the CI host, so their real paths are
compile-verified only where those are installed).  The cross-core
RPMsg proxy is a separate slice.

### Cross-cutting v0.2 capability infrastructure

| Capability                                      | Status | Notes |
|-------------------------------------------------|--------|-------|
| `alp_last_error()` thread-local                 | **GA** (Zephyr) | Stamped by every `*_open` failure path.  See ADR 0002. |
| `<alp/soc_caps.h>` generated capability tables  | **GA** | From `metadata/socs/**.json` via `gen_soc_caps.py`.  Selected by `CONFIG_ALP_SOC_<TOKEN>`. |
| `E1M_<CLASS>_COUNT` portability bounds      | **GA** | Cross-SoM-portable instance count per class.  See ADR 0004. |
| ABI snapshot diff tool                          | **GA** | `scripts/abi_snapshot.py --diff prior.json`. |
| `pr-generated-files.yml` CI workflow            | **GA** | Catches stale `soc_caps.h` / ABI snapshot. |

## v0.3.0 — declared (surfaces ship in v0.1, impl arrives in v0.3)

| Library              | Surface | Backed-by plan |
|----------------------|---------|----------------|
| BLE (`<alp/ble.h>`)  | declared| AEN CC3501E backend or Zephyr `bt` host stack |
| Security (`<alp/security.h>`) | declared | MbedTLS PSA + per-SoC HW accelerator routing |
| MProc (`<alp/mproc.h>`) | declared | Zephyr `mbox_*` — the AEN MHU is backed by alp-sdk's `alif,mhuv2-mbox` driver (dual-M55 RPMsg bench-validated on AEN801, #225) — + `hwsem_*` + shared-memory regions |

## v0.4.0 prep — landed on `main` (2026-05-11)

Yocto-side surface advances ahead of the v0.4 tag.  Each item is
gated by either a CMake `find_package` / `pkg_check_modules` check
or a default-disabled `west.yml` group, so workspaces that don't
need v0.4 fall back cleanly to the v0.3 state above.

### Cortex-A (Yocto)

| Library                              | AEN E5..E8: a32_cluster Yocto | V2N: a55_cluster Yocto | V2N-M1: a55_cluster Yocto |
|--------------------------------------|-------------------------------|------------------------|---------------------------|
| **Peripherals (I2C)** (`<alp/peripheral.h>`) | code complete (untested) — i2c-dev | code complete (untested) — i2c-dev | code complete (untested) — i2c-dev |
| **Peripherals (SPI)** (`<alp/peripheral.h>`) | code complete (untested) — spidev | code complete (untested) — spidev | code complete (untested) — spidev |
| **Peripherals (UART)** (`<alp/peripheral.h>`)| code complete (untested) — termios | code complete (untested) — termios | code complete (untested) — termios |
| **Peripherals (GPIO + IRQ)** (`<alp/peripheral.h>`) | code complete (untested) — chardev v2 + pthread `poll()` | code complete (untested) — chardev v2 + pthread `poll()` | code complete (untested) |
| **Peripherals (UART RX ringbuf)** (`<alp/peripheral.h>`) | n/a (Linux kernel already buffers) | n/a (Linux kernel already buffers) | n/a |
| **IoT — MQTT cleartext** (`<alp/iot.h>`) | code complete (untested) — libmosquitto | code complete (untested) — libmosquitto | code complete (untested) — libmosquitto |
| **IoT — MQTT TLS** (`mqtts://`)      | code complete (untested) — mosquitto_tls_set + system / pinned CA | code complete (untested) — mosquitto_tls_set + system / pinned CA | code complete (untested) |
| **IoT — Wi-Fi station** (`<alp/iot.h>`) | sw_fallback by design (system-config via wpa_supplicant/NM) | sw_fallback by design (system-config via wpa_supplicant/NM) | sw_fallback by design |
| **Audio** (`<alp/audio.h>`)          | code complete (untested) — ALSA `snd_pcm_*` | code complete (untested) — ALSA `snd_pcm_*` | code complete (untested) |
| **Security** (`<alp/security.h>`)    | code complete (KATs green; image bake pending) — OpenSSL `EVP_*` | code complete (KATs green; `drpai`-OFF `alp-image-edge` bake complete, image boot pending; see [`bring-up-drpai-v2n.md`](bring-up-drpai-v2n.md)) — OpenSSL `EVP_*` | code complete (KATs green) |
| **Mender OTA (meta-alp-sdk opt-in)**     | code complete (untested) — `require conf/distro/include/mender.inc` | code complete (untested) — `require conf/distro/include/mender.inc` | code complete (untested) |

### Cortex-M (Zephyr)

| Library                              | AEN E3/E4: m55_hp Zephyr | AEN E3/E4: m55_he Zephyr | AEN E5..E8: m55_hp Zephyr | AEN E5..E8: m55_he Zephyr | V2N: m33_sm Zephyr | V2N-M1: m33_sm Zephyr |
|--------------------------------------|--------------------------|--------------------------|---------------------------|---------------------------|--------------------|----------------------|
| **Peripherals (I2C)** (`<alp/peripheral.h>`) | **GA**          | **GA**                   | **GA**                    | **GA**                    | stub               | stub                 |
| **Peripherals (SPI)** (`<alp/peripheral.h>`) | **GA**          | **GA**                   | **GA**                    | **GA**                    | stub               | stub                 |
| **Peripherals (UART)** (`<alp/peripheral.h>`)| **GA**          | **GA**                   | **GA**                    | **GA**                    | stub               | stub                 |
| **Peripherals (GPIO + IRQ)** (`<alp/peripheral.h>`) | **GA**   | **GA**                   | **GA**                    | **GA**                    | stub               | stub                 |
| **Peripherals (UART RX ringbuf)** (`<alp/peripheral.h>`) | code complete (untested) — LwRB-backed IRQ drain | code complete (untested) — LwRB-backed IRQ drain | code complete (untested) | code complete (untested) | stub | stub |
| **IoT — MQTT cleartext** (`<alp/iot.h>`) | planned (Zephyr `mqtt_*`) | planned (Zephyr `mqtt_*`) | planned (Zephyr `mqtt_*`) | planned (Zephyr `mqtt_*`) | stub | stub |
| **IoT — MQTT TLS** (`mqtts://`)      | planned                  | planned                  | planned                   | planned                   | stub               | stub                 |
| **IoT — Wi-Fi station** (`<alp/iot.h>`) | CC3501E backend       | CC3501E backend          | CC3501E backend           | CC3501E backend           | stub               | stub                 |
| **Audio** (`<alp/audio.h>`)          | surface declared (impl v0.2) | surface declared (impl v0.2) | surface declared (impl v0.2) | surface declared (impl v0.2) | stub | stub |
| **Security** (`<alp/security.h>`)    | surface declared (impl v0.3) | surface declared (impl v0.3) | surface declared (impl v0.3) | surface declared (impl v0.3) | stub | stub |
| **mproc IPC framing** (`<alp/mproc.h>`) | code complete (untested) — placeholder 12-byte envelope; replaced by nanopb-generated codec once `extras-lwrb-nanopb` lands (interim/deferred as of v0.9, no committed version) | code complete (untested) — placeholder 12-byte envelope | code complete (untested) | code complete (untested) | stub | stub |
| **MCUboot secure-boot scaffolding**  | sysbuild profile + dev-key generator + `docs/secure-boot.md` (compile-verification gates on the in-tree `alp_e1m_aen801_m55_he` board file) | sysbuild profile + dev-key generator + `docs/secure-boot.md` | sysbuild profile + dev-key generator + `docs/secure-boot.md` | sysbuild profile + dev-key generator + `docs/secure-boot.md` | stub | stub |
| **Mender OTA (meta-alp-sdk opt-in)**     | doc-only (`mender-mcu-client` vs Hawkbit decision pending) | doc-only | doc-only | doc-only | n/a | n/a |

The Yocto MQTT / audio / security backends are each conditional on
their own `pkg_check_modules` check (`libmosquitto`, `alsa`,
`libssl libcrypto`); since the #33 registry migration, workspaces
without the matching `-dev` package on the sysroot degrade to the
priority-0 `sw_fallback` backend of the class (not the old
stub_backend.c NOSUPPORT stubs).  Per-class
`ALP_VENDOR_OVERRIDES_<CLASS>` macros in the per-class stub sources
under `src/common/stub/` let each surface roll out independently
across backends -- the currently-defined class gates include `I2C`,
`SPI`, `UART`, `GPIO`, `MQTT`, `AUDIO_IN`, `AUDIO_OUT`, `SECURITY`,
`WIFI`, `BLE`, `CAN`, `PWM`, `ADC`, `I2S`, `COUNTER`, `RTC`, `WDT`,
and `UART_RX_RINGBUF`.

## v0.5+ surfaces (listed for completeness — surface-only / untested)

These `<alp/*>` surfaces landed (public header + a backend or SW
fallback) after the v0.4-prep cut.  They are listed here so the matrix
is complete; **almost none has per-SoM HIL verification yet** (the DAC
row's E8 bench pass is the exception) — treat every row
as surface-only / untested until the matching [`test-plan.md`](test-plan.md)
row flips.  They are deliberately **not** broken out per-core × per-SoM:
asserting a status in each of the 11 cells would overclaim coverage that
hasn't been measured.

| Surface | Header(s) | Cores / backing | Status |
|---------|-----------|-----------------|--------|
| Display class | `display.h` | M (Zephyr `display_*` driver-class wrapper, `alp-display0..3` DT aliases, issue #23); A (Yocto) + baremetal: NOSUPPORT stub | Zephyr backend **code complete; bench-verified on E1M-AEN803 with the RK055HDMIPI4MA0 panel (#2199, #2204)** — native_sim ZTESTs against the upstream dummy display cover open/get_caps/blit/clear/close + degrade paths; a build-only native_sim scenario instantiates Zephyr MIPI DBI Type C (`zephyr,mipi-dbi-spi`) with an ST7789V child panel and proves the DT/Kconfig/backend wiring.  On the MIPI DBI Type C path no panel has been driven on real hardware yet.  AEN (Alif E8): no vendor backend needed -- the `e1m_evk_rk055hdmipi4ma0` shield turns the CDC200 -> DesignWare MIPI-DSI -> D-PHY chain into a Zephyr display device behind `alp-display0` (bench-verified on E1M-AEN803: colour bars and page-flips on glass, #2199/#2204; E1M-AEN801 not re-run).  V2N DSI / parallel-RGB backends still pending |
| GUI/LVGL bridge | `gui.h` (`alp_gui_lvgl_attach`, issue #23) | M (Zephyr): real LVGL v9 hand-off (`src/gui_lvgl.c`) — creates an `lv_display_t` over any `alp_display_t`, wires LVGL's flush callback to `alp_display_blit()`; `alp_gui_lvgl_detach()` (issue #3251) releases it again; `ALP_HAS_LVGL` auto-derives from `CONFIG_LVGL` via `CONFIG_ALP_SDK_HAS_LVGL`. A (Yocto) + baremetal / no-LVGL builds: guard-clause NOSUPPORT | **code complete, native_sim-tested** (`tests/zephyr/gui_lvgl/`) — a priority-255 test-double display backend proves a forced LVGL refresh reaches `alp_display_blit()`, plus NULL/unsupported-pixel-format/no-LVGL-build degrade paths. RGB565/RGB888/ARGB8888 mapped; `ALP_PIXFMT_MONO_VLSB` has no LVGL v9 equivalent and is refused. No real panel driven through this bridge yet — real-silicon bench run still pending |
| Inference dispatcher | `inference.h` + `backend.h` | M (Zephyr): registry over `tflm` / `ethos_u`; A (Yocto): dispatcher over `ort` (CPU) / `drpai` / `deepx_dxm1` | surface + registry present; the A55 **DeepX (`dxrt::InferenceEngine`)** + **DRP-AI (`MeraDrpRuntimeWrapper`)** + **CPU (ONNX Runtime, `src/yocto/inference_ort.cpp`)** backend bodies are **real** (all three run on E1M-V2M103 silicon against a CPU reference: DeepX #1262, DRP-AI #1268, ORT #1255 -- ORT with the DEEPX layer's `libonnxruntime` 1.20.1; the own recipe's former 1.28.0 also ran there, without an output comparison; the SDK backend matched the reference on the own 1.32.0 too, 2027-01-02, with a small test model and not from a baked image, #1259; link needs the Yocto sysroot; default-off CMake options — `ALP_SDK_USE_ORT_CPU` off by default in CMake, on by default in the V2M101/V2M102/V2M103/V2N101/V2N102/V2N103 images via `ALP_ENABLE_ORT_CPU` (#1259; V2M with the DEEPX runtime builds against dx-rt's libonnxruntime instead of the layer's)); `resolve_auto()` picks the backend from the model format, so an `.onnx` goes to CPU and an NPU model never falls back to it; the former M-class DRP-AI/DEEPX stubs are removed — all three A55 engines are A55-only, M-class runs TFLM (code-complete) — #58/#59; `tflm`/`ethos_u` paths still untested. An `.alpmodel` with an `onnx` target also opens on ORT when the build has zcbor, as the Yocto recipe does (#1254; not run on silicon) |
| DSP / math offload | `dsp.h` + `tmu.h` | M + A; CMSIS-DSP / libm SW fallback, GD32 FAC/CORDIC HW path on V2N | surface present; **untested** on HW |
| Storage | `storage.h` | M (LittleFS) + A (filesystem) | surface present; **untested** |
| 2D graphics | `gpu2d.h` | portable **software fallback** (real, native_sim **unit-tested**) + Alif **D/AVE 2D** backend (real, bench-verified, #916) + Linux **Mali-G31 EGL/GLES** backend for the RZ/V2N family (`yocto_gles.c`, opt-in `ALP_SDK_USE_GPU2D_GLES`, **bench-unverified**, see `docs/v2n-mali-gpu.md`) | sw_fallback `fill_rect`/`blit`/`blend` exact-pixel ZTESTs pass on native_sim + **E8 bench PASS** (RAM-run, 2026-06-17); D/AVE 2D bench-verified on E1M-AEN803 2026W36-0001 (M55-HE, 9 of 9 runs, #916; ADDITIVE/MULTIPLY blends still run on the sw fallback).  (AEN 2D engine is **D/AVE 2D** (TES D/AVE 2D), not Mali-D71; the sw fallback is also wired on `ALP_OS=yocto` plain-CMake builds (dispatcher + sw_fallback replace the NOSUPPORT stub, ctest-covered)) |
| Power management | `power.h` | M (Zephyr `pm_*`) + A; plus the Alif SE STOP/STANDBY backend on **AEN801 / AEN803 (`alif:ensemble:e8`, M55-HE and M55-HP)** and AEN401 (`alif:ensemble:e4`, M55-HP, not bench-run by Alp Lab) and the SoM power-domain runtime (`CONFIG_ALP_SDK_POWER_ALIF_SE`, default n; `CONFIG_ALP_SDK_SOM_POWER`) | surface present; **untested** except on E1M-AEN803: E8 STOP is bench-proven on the M55-HE and M55-HP, and STANDBY passed on the M55-HE (3 of 3, 2026-10-10) -- see [aen-power-domains.md](aen-power-domains.md) |
| Heterogeneous RPC | `rpc.h` (+ generated `system_ipc.h`) | A↔M over RPMsg / OpenAMP | surface + scaffold; **untested** |
| DAC | `dac.h` (split out of `adc.h` in v0.8) | M (Zephyr `dac_*`) + A (Yocto registry backend, issue #33) | Zephyr backend real — **E8 bench PASS** (`dac_alif`, v0.8.0 campaign); Yocto code-complete, HIL-gated; `alp_dac_capabilities()` additive in v0.9 (conformance-suite covered on native_sim) |
| I²C/SPI target (slave) mode | `peripheral.h` (`alp_i2c_target_*` / `alp_spi_target_*`, v0.9, `[ABI-EXPERIMENTAL]`) | M (Zephyr `i2c_target_register` / `SPI_OP_MODE_SLAVE`); Yocto + baremetal: NOSUPPORT stubs (no Linux slave-mode uAPI) | Zephyr backend real; `alp_spi_target_transceive` takes a `timeout_ms` bound (finite timeouts need `CONFIG_SPI_ASYNC` — sync-only builds answer `ALP_ERR_NOSUPPORT`) and `alp_spi_target_close` refuses `ALP_ERR_BUSY` while a transfer is in flight; drivers without target support degrade with `ALP_ERR_NOSUPPORT`; native_sim covers param-validation + degrade paths — **two-board HIL pending** |
| SDK lifecycle | `peripheral.h` (`alp_init` / `alp_deinit`, v0.9) | all OSes (thin, idempotent) | present; every `peripheral-io` example calls it first |
| SoC identity | `hw_info.h` (`alp_soc_info_read` / `alp_soc_secure_fw_ping`, v0.9, `[ABI-EXPERIMENTAL]`) | M (Alif SE-service backend on **AEN801 / `alif:ensemble:e8`**); elsewhere the SW fallback answers `soc_ref` only + NOSUPPORT | surface + E8 SE backend; **bench-gated** |
| Power profiles (operating points) | `power.h` (`alp_power_profile_get/_set`, v0.9, `[ABI-EXPERIMENTAL]`) | M (Alif SE-service backend on **AEN801 / `alif:ensemble:e8`**); NOSUPPORT elsewhere | surface + E8 SE backend; **bench-gated** (set() is brown-out-capable — treat like a firmware update) |
| Peer-core boot | `mproc.h` (`alp_mproc_boot_core`, v0.9, `[ABI-EXPERIMENTAL]`) | M (Alif SE-service boot authority on **AEN801 / `alif:ensemble:e8`**); NOSUPPORT where the platform boots peers by other means | surface + E8 SE backend; **bench-gated** |
| SDK version / ABI feature-test | `version.h` (v0.9, `[ABI-STABLE]`) | all OSes (compile-time macros + `alp_version_string()`) | present; value-sync CI-gated (`check_version_doc_sync.py`) |
| Update audit log | `update_log.h` (v0.7, `[ABI-EXPERIMENTAL]`) | M (Zephyr only today): hash-chain engine + SW tier — **NVS-persistent** when the board carves an `alp_ulog_partition` (`CONFIG_ALP_SDK_UPDATE_LOG_PERSIST`), RAM fallback otherwise; tamper-EVIDENT, not tamper-proof; Yocto/baremetal: not built | code complete (native_sim unit-tested: chain verdicts, persist-across-reinit, persisted mutation/delete tamper verdicts, full-log NOMEM-no-wrap, RAM fallback, tier selection + degrade); on-silicon persistence proof remains board-port-specific. Trusted boot-metadata append API present; provider defaults to NOSUPPORT until MCUboot shared-data / Alif SE facts are wired — #263 |
| Update audit log — HW_ENFORCED tier | `update_log.h` `ALP_UPDATE_LOG_HW_ENFORCED` (`CONFIG_ALP_SDK_UPDATE_LOG_TFM`, `CONFIG_ALP_SDK_UPDATE_LOG_AEN_M55_CLIENT`) | M: app-immutable tier — application client -> trusted owner. TF-M route uses PSA Protected Storage. AEN route uses an M55 owner that writes MRAM while the app M55 talks to it over MHU | TF-M client + PSA owner source present. AEN E4/E8 dual-M55 client/owner source present; the AEN client reports `HW_ENFORCED` only when the HP owner answers and the provisioned app-immutable profile (`CONFIG_ALP_SDK_UPDATE_LOG_AEN_M55_APP_IMMUTABLE_PROFILE`, which derives `..._FIREWALL_PROVEN` and selects `CONFIG_ALP_SDK_UPDATE_LOG_REQUIRE_HW_ENFORCED`) is selected, which asserts (the build does not check at runtime) that the board's MRAM log partition has been firewall-locked against app-core writes -- only the negative probe verifies it; a documented deployment recipe lives in the `firmware-update-log` example README. Firewall lock is OEM-authorable and **silicon-proven on E8 (2026-07-06)**: HE's master-side firewall (FC8) via the ATOC device config (allow-all + higher-priority HE-deny carve-out over the log window) makes HE bus-fault on a direct write while running normally — no SE audit-log or NV-counter mailbox needed. App-immutable, not reflash-immutable: remaining follow-up = the NV monotonic-counter rollback anchor — #111 |

## CMSIS-DSP per-SoM validation

Alp SDK does not re-export CMSIS-DSP -- application code includes
`arm_math.h` directly when DSP/math primitives are needed.  Alp's
own internals (e.g. filtering inside `<alp/audio.h>` ) optionally
pull in CMSIS-DSP when the build sets `ALP_HAS_CMSIS_DSP`
(`libraries: [cmsis-dsp]`).  On any Cortex-M core with an FPU that
choice also turns the FPU on, so the Helium (M55) or DSP-extension (M33)
kernels are used.  Either
way the validated **feature groups** depend on each SoC's
instruction set extensions:

| Family         | Core(s)                  | DSP-ext | Helium (MVE) | Validated CMSIS-DSP groups (v0.1)               |
|----------------|--------------------------|---------|--------------|-------------------------------------------------|
| E1M-AEN        | Cortex-M55 + Ethos-U55   | yes     | yes          | Filtering, Transform, Matrix, Statistics, NN.   |
| E1M-X V2N      | Cortex-A55 + DRP-AI3     | n/a (A) | n/a (NEON)   | Linux: opt-in (off by default), see below.      |
| E1M-X V2N-M1   | Cortex-A55 + DRP-AI3 + M1| n/a (A) | n/a (NEON)   | Same as V2N (M1 is an external NPU).            |

A Linux build of the SDK uses the library only with
`-DALP_SDK_BUILD_SHARED=ON -DALP_HAS_CMSIS_DSP=ON
-DALP_CMSIS_DSP_DIR=<CMSIS-DSP source tree>` (plain CMake; the shared library
only, and no recipe option yet).  On 64-bit Arm the FFT and the magnitudes then
use Neon; the FIR, the biquad and the statistics do not.

Helium-accelerated paths are only enabled when the toolchain confirms
`__ARM_FEATURE_MVE`.

---

v0.6 introduces the per-core matrix shape; ADR 0010 explains why.
The "AEN / Zephyr" style columns prior to v0.6 collapsed M55-HP +
M55-HE into a single cell; the new shape tracks each core
separately because the SDK now builds each independently.
