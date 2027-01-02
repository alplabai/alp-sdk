# V2N / V2N-M1-specific examples

Reference applications that exercise E1M-X-V2N-family hardware
(Renesas RZ/V2N quad-A55 + Cortex-M33 + DRP-AI NPU, GD32G553 supervisor
MCU, on-module PMIC fleet, OPTIGA Trust M secure element, eMMC +
xSPI NOR storage, dual Gigabit Ethernet, on-module RTC + temp
sensor).  Build any of these against an E1M-X-V2N SKU on the
E1M-X-EVK board.

V2N-M1 SKUs add the DEEPX-DXM1 NPU rail; the bring-up delta is
captured in [`docs/bring-up-v2n-m1.md`](../../docs/bring-up-v2n-m1.md).

| Directory                                              | What it shows                                                                |
|--------------------------------------------------------|------------------------------------------------------------------------------|
| [`v2n-gd32-bridge-ping`](v2n-gd32-bridge-ping/)        | PING + GET_VERSION handshake against the GD32 supervisor over the 25 MHz SPI fast path (BRD_I2C not opened). The canonical first build on V2N. |
| [`v2n-gd32-bridge-functional`](v2n-gd32-bridge-functional/) | Single-pass FUNCTIONAL validation -- drive each bridge surface with a known stimulus and assert the value back (sqrt/sin/TRNG/ADC-reject/PWM readback), then a live PWM7 staircase for the scope. |
| [`v2n-gd32-bridge-loopback`](v2n-gd32-bridge-loopback/) | Jumpered Tier-B LOOPBACK -- three copper jumpers route a bridge OUTPUT back into a bridge INPUT to prove the analog + timer signal paths end to end. |
| [`v2n-gd32-bridge-hil-soak`](v2n-gd32-bridge-hil-soak/) | Pass/fail soak of the WHOLE GD32 bridge command set over the 25 MHz SPI fast path -- every opcode round-trips each cycle with a self-contained verification. |
| [`v2n-board-id-readout`](v2n-board-id-readout/)        | Read the 128-byte SoM EEPROM manifest + assert the runtime SKU matches the firmware build's expected SKU.                                       |
| [`v2n-alp-rpc-responder`](v2n-alp-rpc-responder/)      | Cortex-M33 `<alp/rpc.h>` echo responder for the Linux A55, over the `alp,ipc-v2n-rpmsg` ipc_service backend (build-only; V2N/V2M bench TBD). |
| [`v2n-brd-i2c-bringup`](v2n-brd-i2c-bringup/)          | Patch-day diagnostic for the SoM's BRD_I2C management bus (Renesas RIIC8) -- scan, separate bus-level faults from per-device failures, then read-only probe every populated IC. Linux/Yocto app; no `testcase.yaml`, not built or gated by CI. |
| [`v2n-eeprom-manifest-dump`](v2n-eeprom-manifest-dump/)| Hexdump + structured decode of the EEPROM manifest at offset 0x0000 (magic, schema_version, family, sku, hw_rev, serial, mfg_year/mfg_month/mfg_day, CRC32).            |
| [`v2n-temp-sensor`](v2n-temp-sensor/)                  | Read the on-module TMP112 once per second and print degrees Celsius. Linux/Yocto app; no `testcase.yaml`, not built or gated by CI. |
| [`v2n-pwm-fan-control`](v2n-pwm-fan-control/)          | Ramp a GD32-side PWM channel along a five-stop fan curve (fixed 25 kHz PWM frequency, 0--100 % duty interpolation).                                          |
| [`v2n-secure-element-sign`](v2n-secure-element-sign/)  | OPTIGA Trust M probe, Coprocessor UID read and raw APDU session (host library). Linux/Yocto app; no `testcase.yaml`, not built or gated by CI. |
| [`v2n-gd32-swd-flash`](v2n-gd32-swd-flash/)            | Host-driven SWD bit-bang on the GD32 supervisor -- connect, halt, mass-erase, program, verify, reset.                                            |
| [`v2n-drpai-inference`](v2n-drpai-inference/)          | DRP-AI3 inference on the V2N A55 cluster (Linux/Yocto app; no `testcase.yaml`, not built or gated by CI). |
| [`v2n-m1-deepx-inference`](v2n-m1-deepx-inference/)    | DEEPX DX-M1 NPU bring-up + single inference through `<alp/inference.h>` on a V2N-M1 SoM. native_sim exercises the NOSUPPORT framing; the V2N-M1 target is `build_only: true` until the customer-side DEEPX `dx_rt` runtime integration ships. |
| [`v2n-m1-ros-perception`](v2n-m1-ros-perception/)      | ROS 2 perception node for V2N + V2N-M1 (DEEPX DX-M1 over PCIe on V2N-M1 with a `.dxnn`; V2N refuses a `.dxnn` and needs a model compiled for DRP-AI). `[UNTESTED]` -- no `testcase.yaml`; not built or gated by CI. |
| [`v2n-ros2-som-temperature`](v2n-ros2-som-temperature/)  | Minimal ROS 2 node using only the portable `<alp/temperature.h>` API (`sensor_msgs/Temperature`). `[UNTESTED]` -- no `testcase.yaml`; not built or gated by CI. |
| [`v2n-pmic-inspect`](v2n-pmic-inspect/)                | Read-only-by-default inspector for the on-module ACT88760 / DA9292 / TPS628640 from a Linux/Yocto user-space app on the V2N A55; guarded `--write` actions go through the metadata-generated limits tables. No `testcase.yaml`; not built or gated by CI. |
| [`v2n-gpu2d-compose`](v2n-gpu2d-compose/)              | Fill / blit / SRC_OVER-blend ARGB8888 layers through `<alp/gpu2d.h>`; Mali-G31 via EGL/GLES when the image has it, CPU fallback otherwise, and says which. `[UNTESTED]`; no `testcase.yaml`; not built or gated by CI. |
| [`v2n-display-bars`](v2n-display-bars/)              | Eight colour bars through `<alp/display.h>` on DRM/KMS; takes over the screen, check the panel by eye. Run on an E1M-V2M103 up to KMS, panel not seen; no `testcase.yaml`; not built or gated by CI. |
| [`v2n-power-monitor`](v2n-power-monitor/)              | Live per-rail power table (3V3/1V8/VCAM3 via on-board INA236s, +5V via the INA228) from a Linux/Yocto user-space app on the V2N A55. No `testcase.yaml`; not built or gated by CI. |
| [`v2n-soc-temperature`](v2n-soc-temperature/) | Print the SoC die (junction) temperature once per second from Linux/Yocto user space on the A55 via `alp_temperature_read_die_milli_c()` (not the on-module TMP112). |
| [`v2n-two-models`](v2n-two-models/) | DRP-AI3 and DEEPX DX-M1 running two models at the same time on an E1M-V2M, one thread each, through `<alp/inference.h>`; `[UNTESTED on silicon]`. |

## Why a separate index here

The top-level [`examples/README.md`](../README.md) lists every
example.  This sub-index exists because V2N-specific examples
need V2N-family hardware (GD32 supervisor, OPTIGA, dual PHY,
on-module RTC) that doesn't exist on AEN.  Keeping them
under `examples/v2n/` makes that constraint visible from the
filesystem layout alone.  Cross-family examples (gpio, i2c,
pwm, audio, ...) stay at the top level of `examples/`.

## See also

- [`docs/soms/v2n.md`](../../docs/soms/v2n.md) -- V2N SoM
  one-pager + supported peripherals.
- [`docs/soms/v2n-m1.md`](../../docs/soms/v2n-m1.md) -- V2N-M1
  delta (DEEPX rail bring-up).
- [`docs/bring-up-v2n.md`](../../docs/bring-up-v2n.md) --
  step-by-step V2N hardware bring-up flow.
- [`docs/bring-up-v2n-m1.md`](../../docs/bring-up-v2n-m1.md) --
  DEEPX-rail addendum for V2N-M1 SKUs.
- [`docs/gd32-bridge.md`](../../docs/gd32-bridge.md) +
  [`docs/gd32-bridge-protocol.md`](../../docs/gd32-bridge-protocol.md)
  -- the GD32 supervisor protocol the v2n-gd32-* examples
  exercise.
