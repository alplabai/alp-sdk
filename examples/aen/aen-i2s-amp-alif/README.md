# aen-i2s-amp-alif

Drive a tone out of the Ensemble **E8 audio I2S** (the SoC's **`i2s3`**) on the
E1M-AEN801 (M55-HE) through the vendored DesignWare I2S driver, using the standard
Zephyr **I2S API** (`i2s_configure` / `i2s_write` / `i2s_trigger`) on
`DT_ALIAS(alp_i2s0)`.

## The block

The EVK audio I2S is the SoC's **`i2s3@49017000`** (IRQ 144, clock
`ALIF_I2S3_76M8_CLK`) — per the authoritative SoM pinout
`metadata/e1m_modules/aen/from-alif.tsv`, the board's `I2S0_*` audio signals route
to `I2S3_*_A` on **P9_2/P9_3/P9_4/P9_5** (not `i2s0`, which the first cut wrongly
used). Upstream Zephyr v4.4 + `hal_alif` ship **no** DesignWare I2S driver, so
`snps,designware-i2s` is vendored from the Apache-2.0 fork (`drivers/i2s/i2s_dw.c`)
as an **ADR 0017 Tier-2** copy — FIFO/interrupt-driven (no DMA subsystem needed).

No `board.yaml`: build as described in [Build without a `board.yaml`](../README.md#build-without-a-boardyaml), for E1M-AEN801 or
E1M-AEN803 (`--board alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he`; the bench evidence below is on AEN803):

```bash
tan build --project examples/aen/aen-i2s-amp-alif \
  --board alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he
```

Or with `west build`:

```bash
west build -b alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he examples/aen/aen-i2s-amp-alif
# or: west build -b alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he examples/aen/aen-i2s-amp-alif
# flash + run per docs/aen-bench-bringup.md, then read ram_console_buf over SWD.
```

The overlay creates `i2s3@49017000`, wires `pinctrl_i2s3` (SDO=P9_3, SCLK=P9_4,
WS=P9_5), gates `ALIF_I2S3_76M8_CLK`, and aliases `alp-i2s0 → &i2s3` — **but ships
the node `status = "disabled"` by default on EVK rev 2626-R2**, see SAFETY below.

## SAFETY: `i2s3` is DISABLED by default on EVK rev 2626-R2

`I2S0_SDO`/`SCLK`/`WS` (P9_3/4/5) run through **U46, a 74LVC157 2:1 mux with no
Hi-Z state**: with `/E` high its `Y` outputs are forced **LOW**, not floated.
Those `Y` outputs are wired **backwards** for this direction — confirmed
against the netlist, they drive the SoC's own `I2S0_*` pads, not the amps or
the M.2 slot — so the moment this node's pinctrl muxes P9_3/4/5 to the I2S3
alternate function and the controller drives them, the SoC fights U46's
forced-low outputs on the same pads, **whether or not `/E` is ever asserted**.
Unlike the mux-enable-only hazard on the `aen-evk-demo` example, there is no
GPIO this app can hold to avoid it: the contention exists purely because the
node is enabled and driving.

The board overlay therefore ships `&i2s3 { status = "disabled"; };` — a
disabled node gets no `pinctrl-0` applied and no clock enabled at driver
init, so nothing drives P9_3/4/5 at all. `main.c` detects this at compile
time (`DT_NODE_HAS_STATUS(I2S_NODE, okay)`) and prints why, then exits with
`RESULT SKIPPED` instead of touching the Zephyr I2S API.

**To exercise this node once U46 is a 3257-type bus switch** (a
same-family part swap alone removes the contention hazard below,
regardless of which rail powers it -- this app never drives EN or SEL
itself, and tests only the SoC's own `i2s3` controller, not the amps).
Amp audibility is a separate, stricter condition this app does not
check: on E1M-AEN803 serial 2026W36-0002 (2026-09-15), a fitted 3257-type part's VCC
was moved to `+3V3` between a silent run and an audible run -- not
established as the only difference between the two (a switch rated
for 1.8 V VCC is the untested alternative), and even then disabling
the mux or selecting M.2 (`/E`/`S` HIGH) is untested -- see
`include/alp/boards/alp_e1m_evk.h`'s I2S mux block.
The single documented switch to re-enable this node:

```bash
tan build --project examples/aen/aen-i2s-amp-alif \
  --board alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he \
  -D EXTRA_DTC_OVERLAY_FILE=i2s3-enable-post-u46-rework.overlay
```

Or with `west build`:

```bash
# on AEN803 use -b alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he
west build -b alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he \
    examples/aen/aen-i2s-amp-alif -- \
    -DEXTRA_DTC_OVERLAY_FILE=i2s3-enable-post-u46-rework.overlay
```

## Status (with the node re-enabled, contention hazard removed)

**TX path WORKING on E8 (RESULT PASS):** `i2s_configure(TX)` / `i2s_write` ×4 /
`i2s_trigger(START)` / `i2s_trigger(DRAIN)` all return 0 and the FIFO drains **with
the 76.8 MHz audio clock ON** — the controller genuinely generates SCLK/WS/SDO and
clocks the tone out (`i2s3`, P9_3/4/5). This was the behaviour of every build of
this app before U46's backwards wiring was found; it is still correct, now gated
behind the switch above rather than run by default.

The load-bearing fix (shared with `aen-pdm-mic-alif`, whose own README has the
current PDM mic silicon status): the **76.8 MHz audio
source (HFOSCx2)** must be enabled at the CGU — the upstream Alif clockctrl only
sets per-peripheral gates and never enables this master source. The CGU 76.8 MHz
enable **and** the `I2Sx_CTRL` bit-clock divider are now handled entirely by the
Tier-1.5 clockctrl west-patch
(`zephyr/patches/zephyr/0001-clock_control_alif-master-source-expmst-i2s-setrate.patch`):
`i2s_configure()` → the `i2s_dw` driver calls `clock_control_on()` /
`clock_control_set_rate()`, and the patched clockctrl enables the master source and
divides it down to SCLK — **this example does no raw register poke**. The driver's
`clock_control` calls still tolerate `-ENOSYS`/`-ENOTSUP` so the same source builds
on SoCs whose clockctrl lacks `.set_rate` (e.g. `native_sim`).

> **For AUDIBLE amplifier output (not driver bugs; this example does not
> exercise the amps at all — see `include/alp/boards/alp_e1m_evk.h`'s I2S
> mux block for the full finding):**
> 1. **U46 mux → TAS2563, part AND rail both matter:** the I2S3 signal
>    reaches the two TAS2563 amps through a 2:1 mux (U46). The as-built
>    `74LVC157ABQ,115` is a one-way mux and can NEVER pass this direction
>    at any VCC (undervoltage is not the problem for that part — its VCC
>    range is 1.2-3.6 V). U46 must be REPLACED with a 3257-type bus switch
>    AND that switch's VCC must be on `+3V3` — on E1M-AEN803 serial
>    2026W36-0002 (2026-09-15), a fitted 3257-type part's VCC was moved from `+VIO`
>    (1.8 V, silent) to `+3V3` (audible) — not established as the only
>    difference between the two runs. `S` = IO13 →
>    **CC3501E GPIO_13**, both hw revisions; `/E` is REVISION-DEPENDENT —
>    Alif P7.1 (direct GPIO) on r1, **CC3501E GPIO_30** on r2 — per
>    `metadata/e1m_modules/E1M-AEN801.yaml`'s `pad_routes` /
>    `metadata/e1m_modules/aen/hw-revisions.yaml`. Driving a CC3501E-side
>    pin is a bridge transaction, so the CC3501E link has to be up first
>    on r2. (An earlier version of this line called `/E` "Alif P7.1,
>    drivable via GPIO" unconditionally; that was wrong for r2 boards,
>    and it mattered — it implied the mux could be enabled without the
>    bridge there.) The mux must route to the amps. The same
>    run also showed an open TDM clock-error latch
>    during playback and open issue #2146 (amps auto-shut down ~1 s
>    after I2S stops, stay off after restart) — a working mux does not
>    mean the audio path is otherwise clean.
> 2. **TAS2563 config:** the amps need their I2C ACTIVE-mode config (done by
>    `examples/peripheral-io/i2c-device-hub`) + a speaker on the output.
> 3. **Exact sample rate:** the bit-clock divider (`CLKCTL_PER_SLV` `I2S3_CTRL`) is
>    now programmed by the Tier-1.5 clockctrl `.set_rate` patch, but the *achieved*
>    SCLK rate has not yet been measured on the bench — verify it against
>    `SAMPLE_RATE_HZ` with a scope before trusting the audio pitch.

Folding the CGU 76.8 MHz enable + the divider
`.set_rate` into a Tier-1.5 clockctrl patch is the clean follow-up; Tier-2 retires
onto the opt-in fork once the amp chain is acoustically validated.
