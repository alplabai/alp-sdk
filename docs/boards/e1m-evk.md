# E1M EVK — SDK reference

The **E1M Development Board** (UG-E1M-001) is the official Alp Lab
board for the **E1M** (35 × 35 mm) form factor.  It exposes USB,
Ethernet, CAN, MIPI DSI, multiple camera options, audio, sensors,
M.2/PCIe, and Arduino + mikroBUS expansion — all wired so that any
E1M-conformant SoM (the E1M-AEN family today) plugs into the same board and the same SDK build
runs.  E1M-X SoMs (Renesas RZ/V2N, V2N-M1 — 45 × 65 mm, a separate
product line with its own C namespace) do **not** fit this board;
they use the [E1M-X Development Board](e1m-x-evk.md) instead.

> Source: *E1M Development Board User Guide* — UG-E1M-001 Rev. 0.1
> (April 2026), archived vendor documentation
> tree.

This file is the **SDK-side cheat sheet** for the EVK: bus map,
sensor I²C addresses, button/LED assignments, IO-expander, and the
bring-up checklist most relevant to firmware writers.  The Zephyr
board files for the AEN family SoMs on this EVK
(`alp_e1m_aen801_m55_he`, `alp_e1m_aen801_m55_hp`,
`alp_e1m_aen803_m55_he`, `alp_e1m_aen803_m55_hp`,
`alp_e1m_aen401_m55_hp`, `alp_e1m_aen601_m55_hp`) ship in-tree at
[`zephyr/boards/alp/`](../../zephyr/boards/alp/) (per
[`docs/architecture.md`](../architecture.md); there is no separate
board-file repo).

## SoM compatibility

This EVK accepts **E1M-conformant SoMs only** — the E1M and E1M-X
form factors are separate product lines (different pad counts,
different C namespaces; no cross-form-factor portability) and do
not share a board.

| SoM family       | EVK support | Notes                                                                                  |
|------------------|-------------|----------------------------------------------------------------------------------------|
| E1M-AEN (Alif Ensemble) | primary supported target | Primary bring-up target. ETH0 only (AEN family routes a single MAC).             |

E1M-X SoMs (`E1M-V2N101/102`, `E1M-V2M101/102`) target the separate
[E1M-X Development Board](e1m-x-evk.md), not this one.

## Board revisions

This page describes the 2626-R2 board (`hw_rev: r2`, the default). For the
2641-R3 board, set the top-level `hw_rev: r3` in `board.yaml`. `r3` is a
preview: no R3 board has been tested. The build then changes these things:

| Item | r3 |
|------|----|
| BMI323, ICM-42670-P, BMP581, TCAL9538 | Not on the board. The build turns their drivers off. If you connect one yourself, list it in `chips:`. |
| `EVK_I2C_ADDR_ICM42670`, `_BMI323`, `_BMP581`, `_TCAL9538_MAIN`, `_TCAL9538` | Not defined. Each has a `_NOT_ASSEMBLED` name with the r2 address. |
| `defaults.primary_imu` | None (`null`). The board has no IMU. |
| `EVK_PIN_BMI323_INT1`, `BOARD_PIN_BMI323_INT1` | Not defined. |
| `EVK_PIN_ENCODER_SW`, `BOARD_PIN_ENCODER_SW` | Not defined. The board has no encoder push switch. |
| RGB LED | Red, green and blue are on other PWM pads. |

`tan build` follows this table only from the tan version that knows the
preset key `populated_overrides`. An older tan still enables the four
drivers. Examples that use one of these parts, such as
`examples/aen/aen-bmi323-regcheck`, are for r2.

Everything else is assumed to be the same as on r2. These parts of the SDK
are not correct or not known for r3 yet:

- On r2 the TCAL9538 drives the LCD power enable, the LCD reset, the touch
  reset and the camera enable. How r3 connects these signals is unknown. Do
  not use `EVK_IOEXP_*`, `EVK_PIN_IO_EXP_INT` or `EVK_PIN_IO_EXP_RST` on
  r3, and do not expect displays or cameras that need them to work.
- The wiring of the SD card mux on r3 is not described.

## Power and rails

- **Primary power input:** barrel jack `+V_BRL`, 7 V – 15 V.
- **Secondary inputs:** USB-C J12 / J13 (each carries `USB1_VBUS` /
  `USB2_VBUS` and CC-pin straps).  Don't drive multiple inputs
  simultaneously during early bring-up — the power-OR / eFuse
  topology hasn't been verified on every assembled revision.
- **Internal rails:** `+5V`, `+3V3`, `+1V8`, `+VIO` (the plugged-in
  SoM's `VIO_OUT`, NOT carrier-selectable -- measures 1.8 V with the
  E1M-AEN SoM), `+V_ANA` (jumper-selectable from `+5V` / `+3V3` /
  `+1V8` via header **P17**; feeds only DAC header J15 and the
  OPA189 DAC buffers U23/U24 -- NOT the Arduino/mikroBUS expansion),
  `+VARD` (same jumper shape on header **P9**) -- not only the
  Arduino/mikroBUS expansion: it feeds the LSF0108 level shifters'
  `VREF_B` side through R176/R177/R178 (`VREF_A` on those shifters is
  `+VIO`), and directly supplies Arduino UART header J17 pin 1,
  encoder header J18 pin 1, header P3 pin 2, the `CK_SCL`/
  `CK_SDA` pull-ups R146/R147, U16/U17's `REFB` through R173/R174, and
  a pull-up on `CK_RST` through R175 (`CK_RST` reaches mikroBUS
  header P7 pin 2, P3 pin 3, and U17 pin B1).
  Setting P9 to `+5V` puts 5 V on J17, J18, `CK_RST`, and those I2C
  pull-ups too, not just the Arduino/mikroBUS shifters.
- **SuperCap rail:** present on `+SCAP`; useful for hold-up during
  brown-outs; `<alp/iot.h>`-level state-persistence policies should
  consult this rail when shipping examples that survive power loss.
- **PG signals:** `5V_PG`, `3V3_PG`, `1V8_PG` are exposed at test
  points and (some) on the IO expander.

## Boot, reset, debug

| Item              | Where                         | SDK interaction                                   |
|-------------------|-------------------------------|---------------------------------------------------|
| JTAG / SWD        | J2 (FTSH-105, 10-pin)         | Used by `west flash` / `west debug`.              |
| Reset button      | Tied to `PORn` on the module  | Hard reset; bypasses any SDK lifecycle.           |
| BOOT0..BOOT3 DIP  | SW1                           | Per-SKU boot mode.  E1M-AEN family ignores these (boot pads are NC on AEN per `vendors/alif/README.md`). |
| Module enable     | Header P12 (short to disable) | Drives `MODULE_EN` low → SoM stays off.           |
| Antenna           | U.FL connector                | The on-module Wi-Fi 6 + BLE 5.4 combo connects here. |

## I²C bus map (`alp-i2c0`)

The EVK shares **one I²C bus** (`I2C0.SCL` / `I2C0.SDA`, pulled up
4.7 kΩ to `+VIO`) across the on-board sensors, two TCAL9538 I/O
expanders, the INA236 current monitors, and the two TAS2563 smart
amplifiers.  All addresses below are confirmed against the EVK
schematic (UG-E1M-001) and exposed as `EVK_I2C_ADDR_*` macros in
[`<alp/boards/alp_e1m_evk.h>`](../../include/alp/boards/alp_e1m_evk.h).

| Address (7-bit) | Device                  | Macro                              | Role                                                |
|-----------------|-------------------------|------------------------------------|-----------------------------------------------------|
| `0x40`          | INA236A (U21)            | `EVK_I2C_ADDR_INA236_3V3`          | `+3V3` rail current monitor (20 mΩ shunt, 4.0 A max) |
| `0x41`          | INA236A (U31)            | `EVK_I2C_ADDR_INA236_1V8`          | `+1V8` rail current monitor (20 mΩ shunt, 4.0 A max) |
| `0x42`          | INA236A (U33)            | `EVK_I2C_ADDR_INA236_VIO`          | `+VIO` rail current monitor (50 mΩ shunt, 1.6 A max) |
| `0x47`          | BMP581 (U14)             | `EVK_I2C_ADDR_BMP581`              | Barometric pressure (SDO=1)                         |
| `0x49`          | INA236B (U34)            | `EVK_I2C_ADDR_INA236_VCAM1`        | `+V_CAM1` rail current monitor (50 mΩ shunt, 1.6 A max) |
| `0x4A`          | INA236B (U30)            | `EVK_I2C_ADDR_INA236_5V`           | `+5V` rail current monitor (20 mΩ shunt, 4.0 A max)  |
| `0x4B`          | INA236B (U32)            | `EVK_I2C_ADDR_INA236_VCAM0`        | `+V_CAM0` rail current monitor (50 mΩ shunt, 1.6 A max).  Re-strapped A0=SCL → `0x4B` **from the next batch**; PRE-RESPIN boards had it at `0x48`, colliding with the TAS2563 broadcast address (unreadable there). |
| `0x4D`          | TAS2563 (U27)            | `EVK_I2C_ADDR_TAS2563_LOW`         | Smart-amp #1 (AD0 = 10 kΩ to GND)                   |
| `0x4E`          | TAS2563 (U28)            | `EVK_I2C_ADDR_TAS2563_HIGH`        | Smart-amp #2 (AD0 = 10 kΩ to VDD)                   |
| `0x68`          | BMI323 (U13)             | `EVK_I2C_ADDR_BMI323`              | Secondary 6-axis IMU (SDO=0; no collision with ICM) |
| `0x69`          | ICM-42670-P (U12)        | `EVK_I2C_ADDR_ICM42670`            | Primary 6-axis IMU (AD0=1)                          |
| `0x71`          | TCAL9538 PCIe (U37)      | `EVK_I2C_ADDR_TCAL9538_PCIE_NOT_ASSEMBLED` | **NOT ASSEMBLED** on this EVK revision (alp-sdk#1974) -- would be the PCIe-side I/O expander (PCIe slot RST/WAKE/CLKREQ). The generator (#1980) renames the macro so the plain `EVK_I2C_ADDR_TCAL9538_PCIE` name is not defined. |
| `0x73`          | TCAL9538 main (U35)      | `EVK_I2C_ADDR_TCAL9538_MAIN`       | Main I/O expander (LCD/cam/CTP control + IMU IRQs). CORRECTED 2026-09-05 from `0x72` (alp-sdk#1974): the maintainer's EVK I2C schedule gives 1110011 = `0x73`, and 2 of 2 boards answer there and are silent at `0x72`. |

> **TMUX121 is not in this table.**  It's a passive analog/digital
> I²C bus switch — addressless, controlled via dedicated pins
> (`PCIE0_I2C.EN` from E1M `IO10`, `PCIE0_I2C.SEL` from the PCIe
> TCAL9538).  When the mux is disabled, the downstream PCIe-side
> I²C bus is isolated from `alp-i2c0` entirely.

The I²C bus is shared between **sensors and current monitors** — when
profiling power, code that reads ICM-42670-P at high rate will
contend with INA236 reads.  The SDK's `examples/profile-power-aen/`
will demonstrate the recommended interleaving.

### Sensor interrupts and IO-expander mux

The TCAL9538 IO expander (U35) drives:

| Expander pin  | Net           | Drives                                              |
|---------------|---------------|-----------------------------------------------------|
| `LCD_PWR_EN`  | output        | Display 1V8 / 3V3 enable                            |
| `LCD_RST`     | output        | Display panel reset                                 |
| `CTP_RST`     | output        | Capacitive touch reset                              |
| `CAM_EN`      | output        | Camera-module enable line, NOT the camera power rails. On the RPi connector (J5), the `CAM_EN_#` net has exactly three nodes: J5 pin 11, `Q1` pin 3 (drain), and `D45` pin 2. `Q1` is a `BSS138PW,115` N-channel MOSFET with its gate on `CAM_EN` and its source on `0V`; `R2` is a 10k gate pull-down; `D45` is a `D5V0L1B2S9-7` bidirectional 5V TVS -- an ESD clamp, not a pull-up. Nothing on this EVK can source current into pin 11: `0` (reset default, R2 holds the gate low) leaves pin 11 floating; `1` turns `Q1` on and pulls pin 11 to `0V`. **Driving pin 11 HIGH from firmware is not reachable on this carrier.** Leave `CAM_EN` at `0` so a module with its own pull-up self-enables; a module with no pull-up of its own (e.g. the InnoMaker CAM-OV5647) needs the [J5 pin 11 pull-up rework](#j5-pin-11-pull-up-rework) below, and must still see `CAM_EN = 0` afterward. |
| `S_42670.INT1`| input         | ICM-42670-P interrupt 1                             |
| `S_42670.INT2`| input         | ICM-42670-P interrupt 2                             |
| `S_42670.FSYNC`| input        | ICM-42670-P FSYNC                                   |
| `S_BMP581.INT1`| input        | BMP581 interrupt                                    |

The expander itself signals back via `IO_EXP.INT` (interrupt out)
and is reset via `IO_EXP.RST`.  Both are routed to the module.

### J5 pin 11 pull-up rework {#j5-pin-11-pull-up-rework}

Bench-proven 2026-09-22 on an E1M-AEN803 (serial 2026W36-0001) on an
E1M-EVK (hw_rev 2626-r2). Some RPi-style camera modules carry their
own pull-up on pin 11 and self-enable as soon as `CAM_EN` leaves it
floating; others do not, and stay in power-down with pin 11 floating.
Because nothing on this EVK can drive pin 11 high (see the `CAM_EN`
row above), a module without its own pull-up needs one fitted
externally, from J5 pin 11 to J5 pin 15 (`+3V3`).

Measured effect on the InnoMaker CAM-OV5647, which has no pull-up of
its own: before the rework, a full `0x08`..`0x77` sweep of the camera
I2C bus found zero devices and `alp_camera_open` returned
`ALP_ERR_IO` (an unanswered chip-ID probe now reports `ALP_ERR_NOT_READY`,
#2249). With the pull-up fitted, the sensor answers at `0x36`
with chip ID `0x5647` (registers `0x300a`/`0x300b` read `56 47`), and
the board's draw rises from 0.065-0.067 A to 0.074-0.080 A at 16.0 V.
The InnoMaker CAM-OV9281 self-enables and needs no rework.

Two cautions:

- **Size the pull-up against the module's own pull-down.** Measure
  pin 11 to GND with the board off and the cable seated. Size the
  added resistor to roughly a quarter of that measured value -- a 10k
  pull-up against a 10k pull-down divides to 1.65 V, below VIH, and
  looks like a failed rework rather than a wrong ratio.
- **Use a resistor, never a bare wire to `+3V3`.** With pin 11
  hard-tied, any firmware that asserts `CAM_EN` turns `Q1` on and
  shorts `+3V3` to ground through it.

`CAM_EN` must stay `0` after the rework too: asserting it powers the
module back down -- bench-confirmed, the I2C sweep went from 1
responder to 0 and back with `CAM_EN`.

## User interface

| Item             | Description                                                             |
|------------------|-------------------------------------------------------------------------|
| Rotary encoder   | PEC11R-4215K-S0024 — quadrature on `ENC0_X`/`ENC0_Y` plus an integrated push switch. |
| RGB LED          | 150505M173300, transistor-driven, on a `+5V` rail.                      |
| DAC outputs      | `DAC0_OUT` and `DAC1_OUT` buffered through OPA189 op-amps to header J15.|
| Comparator       | `CMP0`/`CMP1` are not broken out on a dedicated header.                 |
| `+V_ANA` select  | Header **P17**: jumper connects one of `+5V`/`+3V3`/`+1V8` (pins 1/3/5) to `+V_ANA` (pins 2/4/6); feeds only DAC header J15 and the OPA189 DAC buffers -- does not reach the Arduino/mikroBUS expansion or `+VIO`, which comes from the SoM's `VIO_OUT`. |
| `+VARD` select   | Header **P9**, same shape as P17 (pins 1/3/5 = `+5V`/`+3V3`/`+1V8`, pins 2/4/6 = `+VARD`). NOT only the Arduino/mikroBUS expansion rail: sets `VREF_B` on the LSF0108 level shifters U18/U22/U40 (through R176/R177/R178, `VREF_A` = `+VIO`), and directly supplies Arduino UART header J17 pin 1, encoder header J18 pin 1, header P3 pin 2, the `CK_SCL`/`CK_SDA` pull-ups R146/R147 and U16/U17 `REFB` (through R173/R174), and a pull-up on `CK_RST` through R175 (`CK_RST` reaches mikroBUS header P7 pin 2, P3 pin 3, and U17 pin B1). Setting P9 to `+5V` puts 5 V on all of those, not just the shifters. |

## Networking & I/O at a glance

- **Ethernet:** two RJ45 MagJacks (ARJM11C7-502-KB-EW2) wired to
  `ETH0_*` and `ETH1_*`.  E1M-AEN populates only ETH0 — the second
  jack stays dark.  Each jack carries the standard activity LEDs
  (`ETH*_LED0`, `ETH*_LED1`).
- **CAN bus:** TCAN1044A transceiver, jumpers JP1–JP4, header J9.
- **microSD:** standard slot multiplexed via a 2:1 mux (U38/U39) with
  the M.2 Key E SDIO interface. As-built, U38/U39 are stock 74LVC157
  and can NEVER pass SD through at any `VCC` -- they contend with the
  SoC's own host controller in BOTH `/E` states (same directional
  failure as the I2S mux, U46); a 3257-type bus-switch swap is
  required (see `include/alp/boards/alp_e1m_evk.h`). The select is
  hardware-strapped on r2 (not software-drivable — the default is the
  microSD slot); r1 can drive it from firmware over the CC3501E GPIO
  proxy, but doing so while header P18's jumper is fitted is a
  hardware hazard. **Off by default (#2051):** on a stock 2626-R2,
  `sdhc0` stays `status = "disabled"` in the shared SoC dtsi rather than
  fight the mux's held-low/contending pads with the SoC's own drivers;
  see `examples/aen/aen-sdhc-probe`'s README. On a board whose U38/U39
  are the reworked 74LV3257 switches the slot works: build with the
  `e1m_evk_microsd` shield, and see `examples/aen/aen-sdcard-file`.
  Reset and error notes are in "Troubleshooting: microSD" below.
- **Camera:** three options — Raspberry-Pi-compatible 15-pin CSI,
  standard MIPI B2B 34-pin, parallel DVP 24-pin — multiplexed via
  the **PI3WVR626XEBEX** 2:1 MIPI CSI mux.  Camera rails
  `+1V2_CAM`, `+2V6_CAM` are feedback-resistor-tunable.

  The mux's `SEL` pin is driven by `CAM_MUX.SEL`, which the
  EVK schematic ties to E1M `IO2` (`W2`, Alif `P12.5`).  Per
  the PI3WVR626 truth table:

      SEL = 0  -> input A (`A_MIPI_CSI_*`) routes to the SoM
      SEL = 1  -> input B (`B_MIPI_CSI_*`) routes to the SoM

  Use `EVK_PIN_CAM_MUX_SEL` from
  `<alp/boards/alp_e1m_evk.h>` plus the
  `cam_mux_pi3wvr626_*` helper in `<alp/chips/cam_mux_pi3wvr626.h>`
  to switch inputs at runtime.  The `/OE` pin is hardwired to GND
  on this board, so the output is always live.

  **Raspberry Pi camera connector (J5).**  J5 is the RPi 15-pin
  CSI-2 connector and sits on mux input **A** (`SEL = 0`).  It
  carries **2 data lanes** (the most the 15-pin pinout has), no reset
  line and no sensor clock -- RPi modules carry their own
  oscillator.  Its control I2C is E1M `I2C1` (`EVK_I2C_BUS_DSI_CSI`
  = SoC I2C1, SCL `P3_7` / SDA `P7_2`), level-shifted to 3.3 V on the
  carrier and shared with the DSI connector's touch controller.  Pin
  11 (module enable) is driven by `CAM_EN` (see the expander table
  above): keep `CAM_EN = 0` so a module with its own pull-up
  self-enables. A module with no pull-up of its own needs the
  [J5 pin 11 pull-up rework](#j5-pin-11-pull-up-rework) above fitted
  first, and must still see `CAM_EN = 0` afterward.

  > **A P/N-crossing adapter is required on E1M-AEN hw_rev r2 (2626-R2).**
  > The E1M-AEN SoM's camera connector wiring swaps the P and N wires of all
  > three MIPI CSI-2 differential pairs (clock lane and both data lanes)
  > relative to the EVK. A camera plugged straight into J5 never
  > synchronizes: the D-PHY leaves Stop-state and the sensor still answers
  > its I2C chip-ID probe, but no frame ever arrives. J4 shares the same
  > SoM pads and is expected to be affected too (not bench-tested). Build a
  > short adapter that crosses J5's 15-pin camera-connector pins 2↔3, 5↔6
  > and 8↔9 (every other pin -- the four grounds and the power/control pins
  > -- stays straight; this crossing is for J5's 15-pin RPi connector only,
  > not J4's 34-pin MIPI B2B connector); match lane lengths given the
  > 800 Mbit/s/lane rate. A future SoM revision is expected to fix this
  > at the source.

  On an E1M-AEN SoM, build a camera app with the board-side shield
  `e1m_evk_rpi_csi` paired with a sensor shield that follows
  Zephyr's Raspberry Pi camera contract, e.g. the InnoMaker CAM-OV9281,
  the RPi Camera Module 1 (OV5647), the INNO-MAKER CAM-IMX296RAW-TRIGGER
  (IMX296), or the InnoMaker CAM-IMX335-5MP (IMX335) -- all four
  bench-verified (OV9281/OV5647 due for a re-bench after issue #2287 Stage
  B's shared CPI driver change, see below):

      west build -b alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he <app> -- \
        -DSHIELD="e1m_evk_rpi_csi innomaker_cam_ov9281"
      # ... or:
      west build -b alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he <app> -- \
        -DSHIELD="e1m_evk_rpi_csi raspberry_pi_camera_module_1"
      # ... or:
      west build -b alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he <app> -- \
        -DSHIELD="e1m_evk_rpi_csi raspberry_pi_global_shutter_camera"
      # ... or:
      west build -b alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he <app> -- \
        -DSHIELD="e1m_evk_rpi_csi innomaker_cam_imx335"

  `e1m_evk_rpi_csi` wires J5 to the E8's dedicated CSI-2 receive
  D-PHY, hogs `IO2` low (input A), enables SoC I2C1 as the sensor
  bus, and points `alp-camera0` / `zephyr,camera` at the CPI.  The
  SoC side lives in the shield's per-target overlays
  (`boards/alp_e1m_aen801_m55_he_ae822fa0e5597ls0_rtss_he.overlay` and
  the AEN803 twin, both including `boards/e1m_aen.dtsi`), so the
  shield builds for the AEN801 and AEN803 M55-HE targets.  The D-PHY
  clocks are the SoC `dphy` node's four real `MIPI_CKEN` gates, so
  the shield composes with a DSI panel app without either overriding
  them.  What feeds those gates is also the D-PHY driver's job: at
  init `dphy_dw.c` enables the CGU `CLK_ENA` HFOSC (38.4 MHz PLL
  reference) and 100 MHz (CFG clock) sources and clears the VBAT
  `PWR_CTRL` D-PHY power masks, isolation and 1.8 V bypass.  At reset
  those leave the D-PHY unpowered, and the CSI-2 receiver then times
  out waiting for Stop-state.  The sensor shields and their drivers are described in
  [`docs/camera-shields.md`](../camera-shields.md), whose "Supported camera
  modules" table near the top gives the per-module mode list and bench
  status at a glance.  The
  app needs `CONFIG_ALP_SDK=y` and `CONFIG_VIDEO=y`, and a video
  buffer pool that fits in RAM (the Zephyr 2 MB default does not fit
  the HE core's DTCM).  A pool over 262136 B also needs
  `CONFIG_SYS_HEAP_AUTO=y`: Zephyr's default `SYS_HEAP_SMALL_ONLY`
  heap on the M55-HE (SRAM <= 256 KB) cannot span a bigger pool, and
  the build fails a `BUILD_ASSERT` rather than misbehave at run time.
  The E8's CPI also needs `CONFIG_VIDEO_ALIF_CAM_EXTENDED=y` (default on for
  `SOC_SERIES_E8`) to set `CAM_CFG.AXI_PORT_EN`: without it the CPI still
  raises STOP per frame but never writes one to memory, so a capture
  reports success over an untouched buffer instead of failing. RAW10
  sensors (e.g. OV5647) are delivered to memory as unpacked 16-bit samples
  (`VIDEO_PIX_FMT_SBGGR10`, pitch = width x 2), not the packed wire format.
  The CSI-2 pixel clock ceiling this board's D-PHY divider programs is
  200 MHz (400 MHz source / 2); the divider is programmed by the Alif
  clock-control patch in `zephyr/patches.yml`, so the workspace must be
  patched (`scripts/bootstrap.sh` does it).

  [`examples/aen/aen-camera-firstlight`](../../examples/aen/aen-camera-firstlight/)
  is the bench first-light app for this connector: it opens the OV9281,
  OV5647, IMX296, or IMX335 shield through `<alp/camera.h>`, starts the
  stream, and waits for one frame with a 2 s timeout, printing a CRC32
  + histogram + sample row bytes on success or a diagnosed failure
  otherwise. See its README for what each printed line means. All four
  shields are bench-verified: OV9281 (2026-09-21, an E1M-AEN803 on the
  E1M-EVK): live GREY8 frames land in memory in all three modes (640x400,
  1280x720, 1280x800), each at its configured frame rate, with the sensor
  test pattern also verified in all three; OV5647 (2026-09-22, needing the
  [J5 pin 11 pull-up rework](#j5-pin-11-pull-up-rework) above), RAW10
  640x480 -- see [`docs/camera-shields.md`](../camera-shields.md)'s
  OV5647 driver section. Both OV9281 and OV5647 are due for a re-bench
  after issue #2287 Stage B changed the shared CPI driver's
  buffer-starvation-pause behaviour -- re-bench on these two sensors is
  pending, see [`docs/camera-shields.md`](../camera-shields.md). IMX296
  (issue #2287) is Stage A + Stage B bench-verified, Stage B via
  `examples/aen/aen-isp-capture` and
  `examples/connectivity/camera-mjpeg-stream` -- see
  [`docs/camera-shields.md`](../camera-shields.md)'s IMX296 driver section
  for the full bench history. Issue #2287's IMX296 bench ran on an
  E1M-AEN803 (serial 2026W36-0001) on an E1M-EVK carrying the
  [J5 pin-11 pull-up rework](#j5-pin-11-pull-up-rework) above (the rework
  is on the EVK's J5, not the SoM, and was fitted for the OV5647 bench on
  the same board); whether the IMX296 module self-enables without that
  rework is not established. IMX335 (issue #2327) has its raw capture
  bench-verified: 6/6 consecutive clean 1296x972 RAW10 frames (runs
  316-330), 0 CSI/IPI errors on the kept frame (the discarded first frame of each start reports one `SEQ_FRAME_FATAL`, status `0x1`) -- see
  [`docs/camera-shields.md`](../camera-shields.md)'s IMX335 driver
  section. That bench also ran on the same E1M-AEN803 (serial
  2026W36-0001) on the same reworked E1M-EVK; whether the IMX335 module
  self-enables without that rework is likewise not established. The same IMX335 shield
  also captures on the M55-HP core (HP-only ATOC, 3/3 cold boots, 1296x972 RAW10,
  #2809; build line in the example README); the E1M-AEN401 (E4) HP build is
  compile-only.

  The same app also builds for Zephyr's upstream
  `raspberry_pi_camera_module_2` shield (IMX219, issue #3245). That one is not
  among the four above: it **builds only and has not been tested on
  hardware**. Its driver needs three upstream fixes carried as one patch. See
  [`docs/camera-shields.md`](../camera-shields.md)'s IMX219 section, also for
  the adapter and the unknown pin-11 behaviour.

  > **Important.**  E1M `IO2` was previously documented as the RGB
  > LED-blue channel.  That was a placeholder guess; the EVK
  > schematic confirms `IO2` is the camera mux SEL line.  The
  > actual blue-LED pin is TBD until the user confirms the LED
  > matrix wiring.
- **Audio:** two PDM microphones (MP34DT05TR-A) and two TAS2563
  Class-D amps (U27 + U28; each drives a mono speaker) with JST
  speaker headers, reachable over `I²S0` only through a mux (U46).
  As originally built, U46 is a `74LVC157ABQ,115` -- its `VCC` range
  (1.2-3.6 V) makes `+VIO` at 1.8 V IN SPEC, but the part is a
  ONE-WAY mux whose `Y` outputs drive the SoC side, so it can NEVER
  pass SoC-to-amp I2S at any `VCC`; moving its `VCC` to `+3V3` alone
  does NOT make it work, and re-enabling `i2s3` on a stock board puts
  the SoC's own I2S3 TX in contention with U46's driven outputs.  A
  working U46 needs BOTH a 3257-type bus-switch swap AND `VCC` on
  `+3V3` -- on E1M-AEN803 serial 2026W36-0002 (2026-09-15), a fitted 3257-type
  part's `VCC` was moved to `+3V3` between a silent run and an
  audible run; not established as the only difference between the
  two -- or a switch rated for 1.8 V `VCC` (untested).  Only
  amp playback audibility was checked this way; PDM mic capture and
  M.2 E-key I2S are unverified, disabling the mux or selecting M.2
  (`/E`/`S` HIGH) may not switch reliably at `+3V3`, and the same run
  showed an open TDM clock-error latch during playback plus an open
  amp auto-shutdown-after-stop issue (#2146) -- see
  `include/alp/boards/alp_e1m_evk.h`'s I2S mux block for the full
  finding.  The shared `I²S0` link is designed to carry both channels
  in a stereo frame -- U27 the left slot, U28 the right, via TAS2563
  time-slot configuration.  The amps' diagnostic feedback returns on
  `I²S0_SDI`.
- **Expansion:** Arduino headers + mikroBUS click headers, level-shifted
  through LSF0108 / LSF0102 to `+VARD`, the header-**P9**-selectable
  expansion IO rail (NOT `+V_ANA`/P17, which only feeds the DAC path).
- **PCIe / M.2:** Key M and Key E with PI3DBS12212A lane mux,
  SY75602 refclk buffer, **TMUX121NKGR** passive I²C mux
  (pin-controlled, no I²C address), and a second TCAL9538 (`0x71`)
  for the PCIe-side resets/WAKE/CLKREQ signals.
- **Display:** 40-pin MIPI DSI connector for the **RK055HDMIPI4MA0**
  720p panel (NXP-supplied reference panel; drivers are available
  from NXP's MIPI-DSI panel collection).  With an E1M-AEN SoM, add the
  `e1m_evk_rk055hdmipi4ma0` Zephyr shield (`zephyr/boards/shields/`)
  to drive it -- see `examples/aen/aen-dsi-display`, which renders at
  40.0 Hz.  The panel's first init intermittently stalls on boot (#2199);
  the shield defers it and the SDK retries it before `main()`
  (`src/zephyr/panel_init_retry.c`: up to five retries that hold RESX low and
  re-run the driver's own init, then a static-high backlight enable), so an
  app needs no code of its own.  The
  capacitive-touch controller sits on `EVK_I2C_BUS_DSI_CSI`
  (`ALP_E1M_I2C1`) and is not driven yet.
  Display status per SoM and path: [display-support-matrix.md](../display-support-matrix.md).
- **Display (alternative, LVDS panel via bridge adapter):** the same
  40-pin DSI connector (J6) can instead drive a **Riverdi
  RVT121HVDFWCA0-B** 12.1" 1280x800 native-LVDS panel through a
  maintainer-built adapter PCB carrying a **TI SN65DSI83** MIPI DSI-to-
  FlatLink(LVDS) bridge (I2C `0x2c` assumed -- ADDR-strap-selectable
  between `0x2c`/`0x2d`, unconfirmed against the adapter).  With an
  E1M-AEN SoM, add the `e1m_evk_rvt121hvdfwca0` Zephyr shield
  (`zephyr/boards/shields/`) -- see `examples/aen/aen-lvds-display`,
  which renders at ~30.06 Hz (2 DSI data lanes, **RGB888**,
  non-burst-sync-events, 36.363636 MHz pixel clock -- deliberately under
  the panel's own ~66.3 MHz native-60 Hz minimum for this bring-up; see
  the shield overlay's header comment for the clock math and a fallback
  ladder).  RGB888 + non-burst, not RGB666-packed + burst: the panel is
  VESA-24, so an 18 bpp link would show every colour at roughly 1/4
  intensity, and burst RGB888 at this pixel clock (581.8 Mbps/lane)
  exceeds the Ensemble E8's two-lane 500 Mbps application-note ceiling.
  Bench-verified end to end on 2026-10-07 through the Trace Runner on an
  E1M-AEN803 + E1M-EVK (interim build): the bridge came up and the game
  scanned out upright with the shield's `mount-rotation` of 90.  The touch
  controller's reset role is still carried over from the RK055 shield's
  role map and marked UNVERIFIED in the overlay (the game does not use
  touch).  **Bridge self-recovery:** the SN65DSI83 can reset itself to its
  defaults mid-run (panel black, backlight on); the driver health-checks CSR
  `0x0D`/`0x0A`/`0xE5` every `CONFIG_SN65DSI83_RECOVERY_INTERVAL_MS` (1000 ms)
  and replays its init (`CONFIG_SN65DSI83_RECOVERY`, default y), rate-limited to
  one per 5 s, counted by `sn65dsi83_recovery_count()` and reported with
  `printk` (the example apps keep `CONFIG_LOG` off, so it is not a `LOG_WRN`).
  When the display core hands I2C1 to another core (the Trace Runner with
  `-DTR_INPUT_NPU=ON`: the HE configures the bridge, the HP owns the bus for
  the camera) the HE never polls: the HP replays the CSR table the HE published
  (`recovery-recipe-address`, `alp,sn65dsi83-recovery`).  Replay into a live
  video stream is bench-unverified.  The panel's
  own **ILI2511** capacitive-touch controller (I2C `0x41`, same
  `EVK_I2C_BUS_DSI_CSI` bus as above) is bound by the shield
  (`ilitek,ili251x` Zephyr input driver) and POLLED: the carrier's touch
  INT lands on a CC3501E-owned pad.  HARDWARE CAVEAT: the panel's
  backlight draws ~1 A from the E1M-EVK's own +5V rail (via J6 pins
  39/40) as soon as the shield's `alp,display-backlight` node (30% PWM) runs at
  boot.  That node runs after the display chain and only when the display
  controller and the bridge are ready, so a bridge that failed to initialise
  leaves the backlight off -- check the adapter PCB's and the
  DSI FFC's current rating before powering it for any length of time on
  the unverified adapter.
- **Rotary encoder phase pads:** `ENC0_X` (A) and `ENC0_Y` (B) for
  the PEC11R-4215K-S0024 quadrature signals.  The push-switch
  (SW) is on E1M `IO4` -- `EVK_PIN_ENCODER_SW`.

## Bring-up checklist (firmware perspective)

1. Visual inspection — solder bridges around the module footprint,
   M.2 connectors, fine-pitch camera / display FFCs.
2. Power-only test (no peripherals) — apply barrel within 7–15 V,
   verify rail LEDs (`+3V3`, `+1V8`, `+VIO`, `USB_HOST_VBUS`),
   probe `5V_PG` / `3V3_PG` / `1V8_PG` test points.
3. Confirm `MODULE_EN` not held low (P12 jumper *off*).
4. Set `BOOT0..BOOT3` on SW1 per the SoM's expected boot mode.
   On AEN, leave them — the SoM ignores them.
5. SWD/JTAG: connect to J2.  Confirm the IO reference voltage is
   set on the header (`+VIO`).
6. Add peripherals one at a time — Ethernet → microSD → display →
   camera → M.2 modules.

## Troubleshooting: camera `ALP_ERR_NOSUPPORT`

`alp_camera_open FAILED: ALP_ERR_NOSUPPORT` preceded by
`Failed to set CSI pixel clock rate! ret - -134` means the Zephyr workspace
lacks alp-sdk's `zephyr/patches.yml` patches. Run `bash scripts/bootstrap.sh`
(or `west patch --dst-module zephyr apply`) and rebuild; full write-up in
[`docs/camera-shields.md`](../camera-shields.md).

## Troubleshooting: microSD

These notes apply to a board with the reworked 74LV3257 mux and the
`e1m_evk_microsd` shield.

- **Do not pulse `SD_RST` (`P14_2`) to reset the card.** The signal does
  not reach the microSD socket, and an SD card has no reset pin. With the
  mux select low (header P18 open, microSD selected), U39 channel 2
  connects it to `M2E_SDIO_RSTn`, the reset of the M.2 E-key connector. A
  pulse would reset a fitted M.2 module.
- **`disk_access_init()` returning `-134` (`-ENOTSUP`) does not say whether
  a card answered.** When CMD8 gets no valid answer, Zephyr goes on as if a
  legacy card were fitted, and a later failure ends in the same `-ENOTSUP`.
  The log decides. Build with `CONFIG_LOG=y` and
  `CONFIG_SD_LOG_LEVEL_DBG=y`:
  - `Found SDHC with CMD8 support`: a card answered, so look for the fault
    after CMD8.
  - `SD CMD8 failed with error ...` on every try: no valid answer to CMD8.
    The error number does not say why, because the SD host driver returns
    `-EIO` for every error the controller reports. Look at the driver's own
    line, `CMD error event: 0x...`:
    - Bit 16 (`0x00010000`) is a command timeout: nothing answered. Check
      the card, the mux enable (`IO20` low) and P18. An old SD 1.x card
      gives the same result, because it does not know CMD8.
    - Bit 17 (`0x00020000`) is a CRC error: an answer arrived but was
      corrupted. Check the signal quality.
- **A failing `DISK_IOCTL_GET_CARD_CID` does not prove a broken bus.** On a
  native SD host (as here), Zephyr sends CMD2 (`SD_ALL_SEND_CID`) again for
  this call. A card only answers CMD2 during identification, and after
  initialisation it has left that state. Read a sector to test the bus.

## Known design notes (to track)

- Power sheet: "Check voltage division — boots at 13 V."  Track in
  EVK errata before production.
- Boot sheet: pull-up / pull-down for boot pins must live in the
  module, not on the EVK.

## What this means for the SDK

- The **EVK overlay** lives under `tests/zephyr/peripheral/boards/`
  (`alp_e1m_aen801_m55_he_ae822fa0e5597ls0_rtss_he.overlay`, plus the
  `native_sim` overlays).  It wires the `alp-i2c0` alias, the
  `alp,pin-array` (rotary encoder, RGB LED, IO_EXP.INT), and the
  `alp-uart0` alias to EVK pins via the SoM's pinmux, and targets the
  AEN-family build (`alp_e1m_aen801_m55_he`).
- The board-level sensor drivers ship as natural-name chip drivers:
  ICM-42670-P (`chips/icm42670/`), BMI323 (`chips/bmi323/`), BMP581
  (`chips/bmp581/`) and TCAL9538 (`chips/tcal9538/`), each with a public
  header under `include/alp/chips/`.
- There is no `examples/evk-bringup/`.  The EVK is exercised by
  [`examples/aen/aen-evk-demo/`](../../examples/aen/aen-evk-demo/README.md)
  (phased full-board demo), with per-chip bring-up in
  `examples/aen/aen-bmi323-regcheck/` and
  `examples/aen/aen-sensor-int-probe/`, and the cross-board
  `examples/bringup/board-selftest/`.

## See also

- [`vendors/alif/README.md`](../../vendors/alif/README.md) — Alif
  Ensemble HAL pin (E1M-AEN family caveats: ETH0 only, no CSI1, etc.).
- [`docs/architecture.md`](../architecture.md) — full SDK layering.
- [`VERSIONS.md`](../../VERSIONS.md) — when each EVK feature
  becomes GA.
