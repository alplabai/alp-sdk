# E1M-X-EVK + V2N-M1 — making alp-sdk the single source of truth

Status of landing the bench-validated RZ/V2N (r9a09g056n48; validated on AI SDK
platform 7.1 / BSP v6.30, linux-renesas 6.1.141-cip43; the layer now
targets AI SDK v8.00 on the same kernel) carrier bring-up
into alp-sdk so a clean checkout reproduces a working board.

## Provisioning model (decided)

- **Bootloader = production-flashed by Alp** onto the SoM xSPI. The BL2
  carries SoM-fixed LPDDR4X init; customers never rebuild it. The
  customer's normal flow is **kernel + rootfs only** (Yocto → eMMC/SD).
- **Public/internal split (licensing, not secrecy):** the public,
  Apache-licensed alp-sdk carries *recipes + sources Alp owns*. The
  Renesas-derived bits — the BSP itself, the alp DDR param `.c`, the
  TF-A DDR-injection bbappend, and the prebuilt BL2/FIP `.srec` — stay
  in **alp-sdk-internal** (same reason
  the SDK never bundled the Renesas BSP / NXP / DEEPX bits). Nothing in
  BL2/FIP is secret; this is purely redistribution-rights alignment.
- **Yocto orchestration = bitbake-layers** per
  [`meta-alp-sdk/README.md`](../meta-alp-sdk/README.md) (kas retired):
  the carrier image bakes from the AI SDK v8.00 Source Code package + the
  meta-alp-sdk overlay.

## Gap status

| # | Gap | State | Where |
|---|-----|-------|-------|
| 1 | Carrier device tree | **Staged, HW-validated content** | `meta-alp-sdk/recipes-kernel/linux/` (layered `e1m-v2n-som.dtsi` → `e1m-x-evk.dtsi` → per-board `e1m-v2n101-x-evk.dts`/`e1m-v2m101-x-evk.dts`, plus kernel-source patches 0001–0007, 0010–0012 and 0015 for every machine and 0009 and 0014 for e1m-v2n101, via `linux-renesas_%.bbappend`); machine confs updated |
| 2 | Bootloader (alp DDR in BL2) | **Recipe + binary + DDR.c → alp-sdk-internal** | not in public alp-sdk (licensing) |
| 3 | Metadata values | **Audio + board_id captured**; Linux playback card in the tree, listening test pending | `metadata/boards/e1m-x-evk.yaml`, `e1m-x-evk.dtsi` |
| 4 | Errata | **Done** | `docs/errata-e1m-x-v2n.md` |
| 5 | Yocto build flow | **Base images bake**: `core-image-minimal` (2026-05-26) and `drpai`-OFF `alp-image-edge` (12118 tasks, 716 MB `.wic.gz`); `drpai`-enabled bake + on-bench boot pending | [`bring-up-drpai-v2n.md`](bring-up-drpai-v2n.md) status banner |

## What's validated vs not

- **HW-validated end-to-end** (booted on the board): the DT deltas
  (model, EVK-peripheral disables, RTL8211F-VD @ MDIO addr 2,
  RIIC3/6/7 off, audio off, USB-OVC suppression — since revised to
  PB.1-only with usb20 OVC suppressed at the controllers (spurious-oc,
  cold-boot-verified 2026-06-12), see
  [`errata-e1m-x-v2n.md`](errata-e1m-x-v2n.md) E3 revision 2026-06-12 —
  USB2.0 host kept enabled), and the alp DDR
  in BL2 (DDR 7.9 GiB, boots). The carrier dtsi/dts were also dtc-clean
  rebuilt from source.
- **WSL-baked** (bitbake-layers, BSP v6.30): the carrier
  dtsi/dts + kernel patches apply cleanly to linux-renesas 6.1.141-cip43 (SHA 6717c06c —
  the exact kernel the BSP ships, so no regen), and `core-image-minimal`
  bakes a `.wic.gz` + the carrier dtb for `MACHINE=e1m-v2n101-a55`. A few
  overlay fixes the bake surfaced are staged separately pending bench
  confirmation. A later `alp-image-edge` bake also completed (12118 tasks,
  716 MB `.wic.gz`), but with `drpai` OFF. A `drpai`-enabled
  `alp-image-edge` bake and on-bench boot of an image from this branch remain
  unverified. [`bring-up-drpai-v2n.md`](bring-up-drpai-v2n.md)'s status
  banner is the authority for the current bake state. (The TF-A DDR-injection
  bbappend + its DDR overwrite ordering live in alp-sdk-internal.)

## Audio + board_id (gap 3) — captured

The carrier audio + board-rev data has landed in
`metadata/boards/e1m-x-evk.yaml` (`audio:` block + `board_id`): the two
TAS2563 amps on `ALP_E1M_X_I2C0`, I2S on `ALP_E1M_X_I2S0`, the TMUX1574 path
mux, the `\SD_N` / `IRQ_N` control lines on E1M IOs, and `board_id` on
`ALP_E1M_X_ADC7`.

**Playback on Linux (A55) is in the tree** (#2536).  The carrier device tree
`meta-alp-sdk/recipes-kernel/linux/linux-renesas/e1m-x-evk.dtsi` has the two
`ti,tas2563` codec nodes, `&rcar_sound` and the `audio-graph-card2` sound
card `e1m-x-evk-tas2563`; `tas2563-audio.cfg` enables the codec driver.

- **Data** leaves on SSI2 (P47, `I2S0_SDO`), which feeds both amplifiers.
- **Bit and word clock** come from SSI1 (P44 `I2S0_SCLK`, P45 `I2S0_WS`).
  Kernel patch 0014 adds this SSI2-under-SSI1 case, selected by the
  `alp,shared-pin-ssi1` property on `&ssi2`.
- **Audio_CLKB** at 24.576 MHz, from the on-module 5L35023B, is the only fed
  audio clock.  Audio_CLKA and Audio_CLKC have no source here, so both are
  left out of the `&rcar_sound` clock list: with them, playback start fails
  with error -110 (#2331).

Verified on an E1M-V2M103 on the E1M-X EVK (2026-09-30, #2331): the card
registers, both amplifiers bind, and 2 s of 48 kHz stereo plays in 2.06 s
with no clock error.  **Not verified:** sound from the speakers.  No
listening test is recorded.

Not available on this carrier:

- **Capture and IV sense.**  P46 (`I2S0_SDI`, the amplifiers' SDOUT net) is
  not muxed, so that the SoC can never drive it.
- **The second I2S group (I2S1, SSI3/SSI4).**  The device tree uses three of
  its pads as GPIOs: P12 (amplifier shutdown), P04 (amplifier fault) and P15
  (USB VBUS enable).

**The CM33 has no I2S driver.**  Neither Zephyr nor this SDK has one for the
RZ/V2N SSIU, so `alp_i2s_open()` on `m33_sm` fails with
`ALP_ERR_NOT_PRESENT_ON_THIS_SOC`.  `CONFIG_ALP_SDK_I2S_SW_FALLBACK` (off by
default on hardware) only adds a stub that moves no audio.  I2S instances are
assignable per project, with the A55 as the default owner; the CM33 driver
will be written when a product needs it
([#2894](https://github.com/alplabai/alp-sdk/issues/2894)).

## Follow-ups (not blockers)

- The per-board `renesas/e1m-v2n101-x-evk.dts` / `e1m-v2m101-x-evk.dts`
  now compose up from the SoC + SoM + carrier dtsi (no longer patching the
  rzv2n-evk dtb), but still require the production bootloader's bootcmd to
  load the new per-product dtb filename. Coordinate with the bootloader landing.
- V2M (DEEPX) SKUs reuse the same DT deltas via `e1m-v2m-deepx.dtsi` +
  the `e1m-v2m101-x-evk.dts` board target — to be exercised when those
  boards are on the bench.
- Errata E1 (MDI pair reversal) and E2 (PHY addr-latch) are **layout**
  items for the next board respin; the DT carries software workarounds
  meanwhile.
