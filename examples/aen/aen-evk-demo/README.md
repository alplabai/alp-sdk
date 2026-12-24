# aen-evk-demo

Phased full-board demo for the **E1M-AEN801 / E1M-AEN803** (Alif Ensemble E8,
M55-HE) on the **E1M EVK** carrier. Bench target: E1M-AEN803 serial
2026W36-0002, EVK rev 2626-R2.

## Why a phase framework

`i2c-device-hub` used to print `RESULT PASS: 13/13` while one of its sensors
was still returning its power-on-reset sentinel -- the tally counted a
successful ID *read* as a pass, not a successful *sample*. This app is
shaped to make that class of bug structurally impossible: every phase
returns exactly one of three verdicts, and the summary always reports all
three counts together so a run full of `SKIPPED` phases (empty SD slot,
nobody at the bench) never reads as a failed run.

| Verdict | Meaning |
|---|---|
| `PASS` | The phase exercised its hardware and the data was valid. |
| `SKIPPED` | The hardware it needs is absent, or no operator is present to do the physical part. **Never `PASS`.** |
| `FAIL` | The hardware is present and it misbehaved. |

## Scope of this slice

> **SAFETY (#2051): phase 9 (SD card) always returns `SKIPPED` on the
> E1M-EVK 2626-R2 now, and `sdhc0` stays DISABLED in the devicetree.** The
> 74LVC157 SDIO mux (`U38`/`U39`) has **no high-impedance state**: `/E`
> HIGH forces its outputs LOW, not Hi-Z, so its SoC-facing outputs
> (`E1M_CLK`, `E1M_CMD`, `E1M_D3..D0`, `E1M_SDIO_RST`) are held low
> whenever the mux is powered, regardless of ENABLE. Enabling `sdhc0`
> would apply SD pinctrl and start the identification clock at
> `POST_KERNEL`, before this phase ever runs -- so the maintainer decided
> to keep the controller disabled entirely (the SoC dtsi's own default)
> rather than merely leave the mux ENABLE undriven. This phase no longer
> asserts the mux ENABLE or attempts `disk_access_init()`/`fs_mount()` at
> all, and the CC3501E bridge is no longer brought up for its sake either.
> The description below (write -> read -> verify round trip) describes
> what this phase did before that defect was confirmed; see `src/main.c`'s
> `phase_sdcard()` and its file-header SAFETY note for the current,
> always-skip behaviour, and `include/alp/boards/alp_e1m_evk.h` for the
> corrected 74LVC157 behavior (an earlier revision of that header
> incorrectly described `/E` HIGH as Hi-Z/isolating).

Fourteen phases run in a fixed order. Twelve are fully implemented against
bench-proven-or-hardware-exercising drivers -- the first six, phase 7 (the
rotary encoder, an attended three-way verdict), phase 8 (the CC3501E Wi-Fi 6
/ BLE 5.4 coprocessor over the inter-chip SPI bridge), phase 9 (the microSD
card, behind its SDIO mux -- SKIPPED on 2626-R2, see the SAFETY note above),
phase 10 (RMII Ethernet through the GMAC and the on-module DP83825 PHY),
phase 11 (TAS2563 amp checks over I2C on both amps; I2S3 playback and PDM
mic capture are GATED OFF by default on this board revision -- see its own
row below for why and what it does and does not assert) and phase 13 (JPEG encode
on the Hantro VC9000E). Phase 12 (screen/DSI) is not a blind stub either: it
calls `alp_display_open()` for real and reports why it fails -- this app does
not add the display shield by default, so its build declares no
`alp-display*` alias.
Only phase 14 (NPU) is still a stub that always reports `SKIPPED` (see
`src/main.c`'s `phase_npu_stub()` header) -- code that does not fit in ITCM
is a different kind of gap from "no panel on this bench", and is described
as such rather than collapsed into one generic "not implemented".

Phase 9 no longer depends on phase 8 (#2051): it used to ride the CC3501E
GPIO proxy phase 8 brings up to reach the SD mux's ENABLE pin, but per the
SAFETY note above this phase never touches the mux at all any more, so the
CC3501E bridge is not needed for phase 9's sake -- phase 8 still runs for
its own Wi-Fi/BLE bring-up, and phases 10+ still depend on it as before.

Phase 10 also changed the image's **memory map** for every other phase -- see
[Memory map](#memory-map) before touching anything about placement.

Neither phase 13 nor phase 14 is camera-gated: the JPEG phase encodes a
synthetic gradient it builds itself and the NPU model carries its own
input. No camera module is required by, or in scope for, either.

| # | Phase | Bus / hardware | Asserts | Cannot assert |
|---|---|---|---|---|
| 1 | RTC + temperature | BRD_I2C (SoC I2C0) | RV-3028-C7 `init`/`was_cold_start`/`get_time`; seconds advance across a 1 s gap. TMP112 reading inside a plausible indoor band. | RTC accuracy/drift; TMP112 absolute accuracy (plausibility only). |
| 2 | Sensors | carrier bus (SoC I2C2) | Each of BMI323 / ICM-42670 / BMP581 is **presence-probed** first (a bounded-retry 1-byte ACK read, per #2037 -- a NACK and a transient bus fault are indistinguishable at this layer, so a single failed read is never trusted); a part that ACKs then goes through its documented startup floor, a **bounded poll** of its own data-ready flag, and a read, rejecting the documented invalid/reset sentinels (`0x8000` per axis, `0x7f7f7f` raw). Verdict is per-part `ABSENT` / `OK` / `BROKEN` / `PHANTOM` (address ACKs but a register read afterward also fails) -- only `BROKEN`/`PHANTOM` fail the phase; `ABSENT` is per-unit population, never a fault. | Sensor calibration/accuracy; motion content of the sample. |
| 3 | Power rails | carrier bus | Each of the six INA236 is presence-probed the same way as phase 2, then bus voltage, **shunt microvolts**, current, gated on `ina236_conversion_ready()` having been observed set. Same `ABSENT`/`OK`/`BROKEN`/`PHANTOM` verdict as phase 2 -- a rail this unit doesn't have fitted is reported, never counted as a failure (metadata/boards/e1m-evk.yaml:325 records real per-unit BOM variance across three E1M-AEN803 units). | Whether a 0 mV/0 uV reading is "correct" for a given rail -- `+VCAM0`/`+VCAM1` are expected 0 (no camera fitted) and `+1V8`'s 0 uV shunt is an open question this demo reports but does not resolve. |
| 4 | I/O expander polarity round-trip | carrier bus | TCAL9538: reads configuration (0x03, cached from init) and **prints** the direction it finds for P0-3 and P4-7 -- reported, never asserted against an expected value, since nothing in this demo ever configures the expander (#2098). Then a real round trip, retried up to 3 times (`IOEXP_ROUND_TRIP_ATTEMPTS`): **writes** the polarity-inversion register (0x02) twice per attempt, but only ever for `P4-P7` (`IOEXP_POLARITY_TEST_MASK`) -- the sensor-interrupt pins `aen-sensor-int-probe` already legitimately drives -- once to invert their read-back, once to restore it, and proves the write took effect by comparing the input-port (0x00) read before/during/after: `P4-P7` must flip on invert, and the WHOLE byte must come back to its pre-invert value on restore (`examples/aen/aen-evk-demo/src/ioexp_verdict.h`, unit-tested in `tests/zephyr/chips/src/test_ioexp_verdict.c`). The retry exists because P4-P7 are live sensor-interrupt lines -- phase 2 leaves the ICM42670 running at 100 Hz for the app's whole life -- so a real interrupt edge can cost one attempt without meaning the chip is broken; a wedged/absent/sentinel part still fails every attempt identically. Both register-0x02 writes are whole-register writes, so they also (harmlessly, at the register's POR default) write P0-P3's own polarity bits to 0 -- but this phase never touches the DIRECTION register (0x03) or the OUTPUT register (0x01) for P0-P3, so it never drives or reconfigures them, on any attempt or board revision. Also reads interrupt status (0x46) read-only. | Any interrupt actually routing through a sensor -- see `aen-sensor-int-probe` for that. Whether P0-P3 are actually wired/driven by a carrier's display or camera controller -- this phase only reports the expander's own config register, never the far end of those nets. Built with the `e1m_evk_rk055hdmipi4ma0` display shield, whose `lcd_exp` node gives this expander to Zephyr's GPIO driver, the phase touches no register and reports `SKIPPED` (guarded by `DT_NODE_EXISTS(DT_NODELABEL(lcd_exp))`). |
| 5 | EEPROM identity | carrier bus | 24C128 read-only: `"ALPH"` magic + `"aen"` family string at the start of the manifest. | Manifest field accuracy beyond magic/family (see `aen-eeprom-manifest` for the full CRC/field decode). |
| 6 | RGB LED | PWM0 (red) / PWM3 (green) / PWM1 (blue) | Drives each channel via `<alp/pwm.h>`, then asserts the UTIMER **register** the driver programmed (driver-enable + compare-enable bits, clock gate, run bit, a real fractional duty), then holds the colour lit for 1500 ms and names the colour it expects -- restores each channel to idle before returning. | That the LED visibly lit, and which colour it lit. The hold makes that checkable **by an operator watching the board**; the verdict itself is still the register read-back, and every channel programs identically, so a wrong `EVK_PWM_LED_*` colour mapping would still PASS. Only the eye settles the mapping. |
| 7 | Rotary encoder | QEC0 / UTIMER channel 12 (P3_0 `ENC0_X`, P3_1 `ENC0_Y`, push switch P4_3) | An **attended**, three-way verdict (`ab2a71dc3`): asks the operator to turn the knob, then samples the raw quadrature pads and the UTIMER's own `CNTR` register in parallel for `ENCODER_ATTEND_MS`. Pads toggled AND `CNTR` moved -> `PASS`. Pads toggled, `CNTR` static -> `FAIL`, further split by `CNTR_CTRL` into "never correctly armed" vs. "armed but not counting". Pads never toggled -> `SKIPPED`, not `FAIL` -- genuinely indistinguishable from here between "nobody turned the knob" and "the signal never reaches the SoC". | Whether "armed but not counting" is a QEC-channel-12 silicon limitation -- it is not, and Alif's own CMSIS driver refusing `SRC_1` for QEC channels 12-15 was the lead: `zephyr/drivers/sensor/qdec_alif/qdec_alif_utimer.c` now arms `SRC_0` for QEC channels instead, and the fix is bench-pending, not chased from this app (#2037). |
| 8 | CC3501E Wi-Fi/BLE | inter-chip SPI1 (P14_6/5/4 + hardware SS0 P14_7), WIFI_EN P15_5, nRESET P15_1_FLEX (no READY pin wired on this R2 module -- see `chips/cc3501e/cc3501e_core.c`'s `cc3501e_reply_gate()` comment) | Powers (`WIFI_EN` high) and resets the coprocessor -- **nothing answers before this**, its supply is host-gated -- then `PING` (`0x00`) with a bounded 25 x 200 ms retry, `GET_VERSION` (`0x01`) **compared on MAJOR only, accepting either `ALP_CC3501E_PROTOCOL_MAJOR` or the ADR 0033 migration-window `ALP_CC3501E_PROTOCOL_MAJOR_LEGACY`** (a MINOR delta is additive and safe, and a legacy MAJOR means this board has not been reflashed to the new wire yet -- both are reported, neither is gated), `GET_MAC` (`0x03`) checked for a structurally valid station address **and issued twice, with the two replies required to match** (structure alone cannot tell a bit-flipped MAC from a real one, and the right value is per-part so it cannot be hard-coded), `GET_CAPABILITIES` (`0x06`), a passive `WIFI_SCAN_START` (`0x10`), and `BLE_ENABLE` (`0x30`). Every return code is printed. `PASS` requires **all five** of an accepted major version, valid MAC, capabilities readable, scan round-tripped, BLE up -- a `PING` alone is explicitly not enough. | Signal quality, throughput, or that any network is reachable -- it never associates. An **empty scan is `PASS`-but-`UNCORROBORATED`**: zero networks is a statement about the RF environment, not about this board, so the gate is that the scan *round-tripped*, not that it found anything. Which colour of failure a dead link is (power / pinmux / firmware) -- the log names the three to check. |
| 9 | SD card | SD Host Controller `sdhc@48102000` (`snps,dwc-sdhc`) -- **`sdhc0` stays `status = "disabled"` in the devicetree on this board** | **SAFETY (#2051): always `SKIPPED` on the 2626-R2 EVK.** The SDIO 74LVC157 mux (`U38`/`U39`) has no high-impedance state -- its outputs face the SoC on CLK/CMD/DAT/reset and are held low whenever the mux is powered, regardless of its ENABLE (E1M `IO20` -> CC3501E `GPIO_26`) input. Rather than leave the controller enabled and merely avoid driving ENABLE, `sdhc0` is disabled outright, so no SD pinctrl is applied and no SDCLK is emitted at all. This phase no longer drives `IO20`/`GPIO_26`, brings up the CC3501E bridge for its own sake, or reaches `disk_access_init()`, `fs_mount()`, or the old `/ALPDEMO.TXT` write -> read -> verify round trip described in earlier revisions of this row -- see `phase_sdcard()`'s SAFETY comment in `src/main.c` and `examples/aen/aen-sdhc-probe` (renamed from `aen-sdcard-readout`, #2051) for the full derivation. | The mux **SELECT** (header **P18**) was already unverifiable (not software-readable) before this change; now ENABLE is not driven either, and the controller itself is disabled, so nothing about the mux or a card is asserted by this phase at all. |
| 10 | Ethernet | RMII GMAC `ethernet@48100000` + on-module TI DP83825 PHY (REFCLK P11_0, RXD0 P11_3, RXD1 P1_1, CRS_DV P6_7, TXD0 P10_4, TXD1 P10_5, TXEN P1_5, MDC/MDIO P11_2/P11_1); PHY power `E_PHY_PWRDWN` P15_4, reset `E_PHY_RESET` P11_6 | Powers and resets the PHY from a `SYS_INIT` hook that runs **before the Ethernet driver's own init** -- the RMII ref-clock AUTO probe only finds the module's external 50 MHz oscillator if the PHY is already powered when it runs, so the phase reports which source `ETH_CTRL` bit 4 latched. Then reads the PHY's real status **over MDIO** (fixed-link does no MDIO of its own), sets `RCSR` bit 7 for 50 MHz-reference RMII, restarts auto-negotiation, and gates `PASS` on **a DHCPv4 lease** -- DISCOVER/OFFER/REQUEST/ACK completes only over a genuinely bidirectional link. Prints `tx_bytes`/`rx_bytes` throughout. | That `net_if_is_carrier_ok()` means anything: with an unmanaged fixed-link PHY it is **synthetic**, it reports what devicetree hard-codes, and it reads true with the cable in your hand. It is printed labelled as such and is never gated on. Also: link speed/throughput, and whether a segment that sends us nothing is quiet or broken -- see the verdict table below. |
| 11 | TAS2563 amps (I2C); I2S playback GATED OFF by default | Two TAS2563 amps (`0x4D`/`0x4E`, `EVK_PIN_AMP_ENABLE`/`EVK_PIN_AMP_FAULT`) over the carrier I2C bus. I2S3 (`i2s3@49017000`, P9_3/4/5) -> 74LVC157 mux (CC3501E-proxied ENABLE = E1M `IO8` -> `GPIO_30` **on hw_rev 2626-r2 only** -- on r1 `IO8` is a direct Alif GPIO and `GPIO_30` is instead the carrier's SDIO mux SELECT, see the new FAIL outcome below --, SELECT = E1M `IO13` -> `GPIO_13`) -> the amps, and HP PDM (`pdm@4902d000`, P6_0/P6_1) mic capture, exist in this phase's source but are compiled out by default (`AEN_EVKDEMO_SOUND_PLAYBACK 0` in `src/main.c`). **SAFETY: on EVK rev 2626-R2, U46's `I2S0_WS`/`I2S0_SCLK`/`I2S0_SDO` nets are the mux's OUTPUTS (`1Y`/`2Y`/`3Y`), not its inputs** -- confirmed against the netlist (`E1M-EVK-2626-R2_pinmap.csv`) -- so the 74LVC157 (a unidirectional 2:1 mux) cannot route the SoC's I2S0 pins out to the amps at all, and enabling it (`/E` = `IO8` low) while the SoC's own I2S3 TX also drives those pads creates driver contention on the SoC's own output. **The 74LVC157 also has NO Hi-Z state -- `/E` high forces its outputs LOW rather than floating them** -- so the contention exists the instant the SoC's `i2s3` pinctrl is applied and the controller drives, whether or not `/E`/`IO8` is ever asserted; `AEN_EVKDEMO_SOUND_PLAYBACK` alone (an app-level gate) cannot prevent that, since Zephyr applies a node's `pinctrl-0` unconditionally at driver init for any node left enabled in devicetree. The board overlay's `i2s3` node is therefore itself `status = "disabled"` by default -- no pinctrl applied, no clock emitted -- and re-enabling it needs a second, devicetree-level switch (`-DEXTRA_DTC_OVERLAY_FILE=i2s3-enable-post-u46-rework.overlay`) in addition to `AEN_EVKDEMO_SOUND_PLAYBACK`. This phase therefore never enables the mux and never starts I2S playback on this board revision: it holds `AMP.ENABLE`, runs `tas2563_init()` on both amps, sets `tas2563_set_amp_level(TAS2563_AMP_LEVEL_MIN)` while still in software shutdown, calls `tas2563_configure_i2s()` (RX_SLEN=32-bit slot, LEFT/RIGHT mapping -- what this board's 2-slot I2S frame needs, see the `chips/tas2563/tas2563.c` `word_len_codes()` comment; whether that is sufficient for a clean TDM run is exactly what the open `INT_LTCH0`-bit-2 clock-error latch below puts in question), reads both amps' fault words over I2C before and after (any `TAS2563_FAULT_SHUTDOWN_CAUSES` bit set afterwards except `TAS2563_FAULT_TDM_CLOCK` (see #2146) is a real `FAIL`, never swallowed) plus the raw `EVK_PIN_AMP_FAULT` pin as corroboration, then `tas2563_set_mode(SHUTDOWN)` and deinits. `PASS` (I2C-only mode) requires both amps to have initialised and no shutdown-cause fault; the printed line says which mode produced the result. Setting `AEN_EVKDEMO_SOUND_PLAYBACK` to 1 additionally enables the mux, starts I2S3 + PDM, plays one ~250 ms tone ramped up from a low starting volume, and requires `tas2563_resume()` to have returned `ALP_OK` on every amp plus `sound_pdm_capture_correlated()` (`src/sound_verdict.h`) to clear a 2x-ratio-plus-floor check over a pre-tone baseline -- **do not do this on a 2626-R2 board with stock U46**; it is only correct once U46 is BOTH a 3257-type switch AND its VCC is on `+3V3`, OR a switch rated for 1.8 V VCC (untested) -- VCC alone is not the gate, a stock 74LVC157 fails by direction at any VCC. On E1M-AEN803 serial 2026W36-0002 (2026-09-15), a fitted 3257-type part's VCC was moved to `+3V3` between a silent run and an audible run; not established as the only difference between the two (see `include/alp/boards/alp_e1m_evk.h`'s I2S mux block, including the untested `/E`-or-`S`-HIGH caveat at `+3V3`, the still-unverified PDM/M.2 paths, the open TDM clock-error latch, and open issue #2146 -- amps auto-shut down ~1 s after I2S stops and stay off after restart). With playback on, before any of that runs, the phase first re-reads the module's own EEPROM identity (`alp_hw_info_read()`, independent of phase 5's own read) and refuses outright -- `FAIL`, reason `refused: hw_rev != 2626-r2 (#2138)`, `IO8` never opened -- unless it comes back an exact, CRC-valid `2626-r2`: on `2626-r1`, `IO8` is instead a direct Alif GPIO -- not CC3501E-proxied at all -- and `GPIO_30` is reached through `IO21` instead, carrying the carrier's SDIO mux SELECT, tied to `+3V3` by a fitted P18 jumper (see phase 9's row), so driving `IO8` as if it still reached `GPIO_30` here would short that CC3501E output against `+3V3` (`examples/aen/aen-evk-demo/src/hw_rev_verdict.h`). Idle-restored (amp disabled, mux left untouched) on every exit path including every failure. | With playback off (the default): a specific amplitude or frequency response, and anything about the audio path at all -- only the I2C control path is exercised. With playback on: same energy-check caveat as before -- it is a sum-of-`\|sample\|` check, not spectral, and cannot tell a 1 kHz tone from a door slam. Also not asserted either way: the second PDM mic pair (`IO`s `P11_4`/`P5_4`, channels 4/5) -- `<alp/audio.h>`'s Zephyr backend caps at 2 channels. `SOUND_SAMPLE_RATE_HZ` (16000) is below what the fitted MP34DT05TR-A mics can be clocked for natively (1.2 MHz PDM minimum, board overlay `clk-frequency-min`); since #2134 `<alp/audio.h>` opens the PDM at 32 kHz and decimates to 16 kHz in software, so `alp_audio_in_open()` at 16 kHz succeeds on this EVK (bench-verified by a standalone probe, not by this phase, which stays gated). |
| 12 | Screen (DSI) | -- (this build declares no display; see Cannot assert) | `alp_display_open()` is called for real and its concrete failure is reported, rather than skipped without trying. | A display of any kind. `<alp/display.h>`'s Zephyr backend needs a bound Zephyr display device behind an `alp-display0..3` DT alias, and this app declares none. The AEN display chain itself is in the tree: the E8 peripherals dtsi declares the CDC200 and DesignWare MIPI-DSI host nodes (disabled), and the `e1m_evk_rk055hdmipi4ma0` shield (`zephyr/boards/shields/`) turns them on with the RK055HDMIPI4MA0 panel on the EVK's display connector and maps `alp-display0` to it -- see [`aen-dsi-display`](../aen-dsi-display/). This app does not add that shield. Built WITH it (`-DSHIELD=e1m_evk_rk055hdmipi4ma0`), the open succeeds and is reported, but the phase still drives no pixels and stays `SKIPPED`; the shield also hands the TCAL9538 at `0x73` to Zephyr's `nxp,pca9538` GPIO driver (its `P0`/`P1` become the panel enable and reset), so phase 4 stands down (see its row). Without the shield, `LCD_PWR_EN`/`LCD_RST` (TCAL9538 `P0`/`P1`) are never driven -- nothing in this build could use a powered panel. |
| 13 | JPEG encode | Hantro VC9000E @ `0x49044000` (`jpeg0`) | Encodes a synthetic 64x64 NV12 gradient through `<alp/jpeg.h>`. Prints which backend won (`caps.hw_accelerated`) and **fails a software-fallback win** -- on this board the hardware encoder is the phase. Asserts the output really is a JPEG: SOI `FF D8 FF` at the start, EOI `FF D9` at the end, and a plausible length (>= 256 B, < the 6144 B source). Every return code is printed verbatim. | The image is *correct* -- the checks are structural, not a decode. The Hantro hardware-ID readback: `<alp/jpeg.h>` exposes no accessor for `JPEG_SWREG0`, and this example will not hand-roll a register poke. A mismatch against `JPEG_HW_ID` (`0x90001000`) still surfaces, as `alp_jpeg_open() == NULL` with `ALP_ERR_NOT_READY` plus the driver's own `"JPEG hardware not found (ID: 0x%08x)"` `LOG_ERR` line (this app builds `CONFIG_LOG=y`). |
| 14 | NPU inference | -- | Nothing (stub). | **The code does not fit in ITCM. Not the model, not the boot flow, and not a camera.** Measured: building this demo with `aen-npu-inference-alp`'s NPU Kconfig set (TFLM + Ethos-U + Ethos-U85-256 + the C++/libc++ pieces + the alp inference dispatch) and **no model at all** ends in `ld.bfd: region 'FLASH' overflowed by 10664 bytes`. The software stack alone overruns what is left after the other phases. Relinking into MRAM slot0 does **not** address it: the model was never the problem, and it has to live in global SRAM0 either way because the Ethos-U reads it over the SRAM AXI port. Closing the gap means dropping code the working phases need, and trustworthy phases are worth more than a tenth one thinned to fit. See the comment above `phase_npu_stub()` in `src/main.c` for what a real phase would take (the free SRAM0 window, a side-loaded blob, the `PASS` criterion). |

### Phase 10's verdicts, and why "no cable" is not a failure

A DHCP lease is the only honest `PASS` gate here, but it needs a switch with a
DHCP server on the far end, which an arbitrary bench run cannot be assumed to
have. The phase asks the PHY over MDIO what the wire is doing, and then asks
the interface's own byte counters what actually moved:

| Observation | Verdict | Why |
|---|---|---|
| No PHY answers on any of the 32 MDIO addresses | `FAIL` | The DP83825 is fitted on **every** E1M-AEN SoM. Silent means unpowered, unclocked or unreset -- our hardware, not the operator's cable. |
| PHY answers, auto-negotiation never completes | `SKIPPED` | Nobody on the other end. This is "is a cable plugged in?", the normal state of an unattended bench. |
| Link up, but the MAC transmitted **zero bytes** | `FAIL` | DHCP queued DISCOVERs and the link is up, so no frame left the part whatever is out there. Unambiguous, and the TX half of the DMA-placement failure the overlay's memory block exists to prevent. |
| Link up, TX moved, no lease | `SKIPPED` + qualifier | Either no DHCP server on this segment or a dead RX path. `rx_bytes` separates them in the log and the qualifier carries it into the summary table -- but a live switch port with no other talkers legitimately sends us nothing, so failing on it would be the mirror-image lie. |
| Link up **and** a lease acquired | `PASS` | DISCOVER/OFFER/REQUEST/ACK completes only over a genuinely bidirectional link. |

`carrier_ok` appears in none of those rows on purpose. This app exists because
an earlier example counted a successful ID read as a pass; a synthetic carrier
bit is exactly that shape of claim.

## Memory map

**Phase 10 moved the whole image's system RAM out of the M55 DTCM into the
global on-chip SRAM0 bank.** This affects every phase, so it is documented
here as well as in full in the app overlay's header.

The GMAC is a DMA bus master and the upstream DWMAC core hands it the raw CPU
pointer -- no address translation. The M55 DTCM is tightly-coupled and **not**
on the GMAC's AXI path, so descriptor rings and `net_buf`s left there are
invisible to it and **zero frames move in either direction even with the wire
link up** (bench-observed on both sides at once by `aen-ethernet-link`, which
calls this its decisive fix; the narrower mechanism below is itself
**silicon-verified on E1M-AEN803**, bench run 202 -- see that example's
README -- but this app's own SRAM0-window-sharing layout is build-verified
only, not benched).

A narrower fix now exists at the board/SoC layer: the SoC dtsi's `ethernet`
node carries `memory-region = <&sram0>;`, and
`CONFIG_ETH_DWMAC_ALIF_NET_BUF_IN_DMA_REGION` (default y) relocates
`net_pkt.c`'s `net_buf` pools alongside it -- so the descriptor rings and the
`net_buf` pool land in the `SRAM0` linker region below, the same way phase
13's JPEG buffers already do, with this overlay doing nothing extra for them.
That narrower fix is unrelated to this overlay's own reason to move system
RAM, though: main RAM (`.data`/`.bss`/`.noinit`, every stack) has nothing to
do with the GMAC and still needs a home, so the overlay's
`zephyr,sram = &sram0_sys` is unchanged. Whether the whole-RAM move could now
be dropped in favour of the generated default (`zephyr,sram = &dtcm`) is an
open question -- not measured here.

**Why not just `zephyr,sram = &sram0`** (the mechanism `aen-ethernet-link`'s
first cut used, since superseded there by the `memory-region`-scoped
placement)? Because the SoC's `sram0` node is both a `zephyr,memory-region`
(emitting the linker region the relocated Ethernet buffers *and* phase 13's
JPEG buffers land in) and, if chosen, the source of the main RAM region.
Choosing it plainly makes both start at `0x02000000`; the linker then
allocates into them independently **and does not warn** -- exactly the
hazard `zephyr/CMakeLists.txt` now FATAL_ERRORs on at configure time when
`memory-region` is left set. Measured on an earlier version of this tree
(before that guard existed), `.data`/`.bss`/`.noinit` landed on top of
`jpeg_out` and `jpeg_src` -- phase 13 writing its gradient would have
scribbled over the whole image's static state, silently.

So the overlay gives the two consumers disjoint windows of the same bank:

| Window | Contents |
|---|---|
| `0x0200_0000` + 64 KiB | The `SRAM0` linker region: `net_pkt.c`'s relocated `net_buf` pools + mem_slab bufs (`CODE_DATA_RELOCATION` NOINIT, ~19.3 KiB at `CONFIG_NET_BUF_DATA_SIZE=1536` with this app's own trimmed `CONFIG_NET_BUF_RX/TX_COUNT=6`, see `prj.conf`), the GMAC descriptor rings (512 B), and phase 13's two JPEG buffers (~14 KiB) -- measured 34576/65536 B (52.8%) used; `jpeg_out` now starts at `0x0200_4f10`, no longer at `0x0200_0000`, now that the Ethernet buffers precede it. |
| `0x0201_0000` + 512 KiB | System RAM: `.data`/`.bss`/`.noinit`, every stack (the GMAC descriptor rings and the `net_buf` pool no longer live here -- see above). |
| above that | Unused remainder of the 4 MiB bank. |

Shrinking `&sram0`'s `reg` to that 64 KiB window is the safety property, not a
tidy-up: it turns a future oversized `SRAM0`-tagged buffer into a **link error**
instead of a silent walk into system RAM. It already caught one: bench runs
203/204 (E1M-AEN803) found the Zephyr default `CONFIG_NET_BUF_DATA_SIZE=128`
silently drops any Ethernet frame needing more than 7 fragments (see the
`CONFIG_NET_BUF_*` comment in `prj.conf`); the fix, `CONFIG_NET_BUF_DATA_SIZE=1536` for
every `ETH_DWMAC_ALIF` build, applies here too and, at this app's original
`CONFIG_NET_BUF_RX/TX_COUNT=16`, overflowed this window by 320 B -- caught at
link time, not silently. `prj.conf` trims the count to 6 instead: phase 10
only needs a DHCP lease, not sustained payload throughput.

**What it costs the other phases**, stated plainly because it cannot be checked
off the bench: `CONFIG_DCACHE` is off on this silicon, so there is no cache to
soften the move -- data that used to hit single-cycle DTCM now goes to uncached
global SRAM over the fabric. Nothing becomes incorrect; things become slower.
The one phase with an inner loop tight enough to care is **phase 8**, whose
SPI1 FIFO refill feeds a 25 MHz link and whose DW-SSI master deasserts its own
chip-select if it underruns mid-frame. That is a hypothesis, not a measurement.

**If phase 8 starts failing after this change, read it as a memory-placement
regression first, not a CC3501E fault.** Phase 8 does print its own verdict, so
a hard regression is visible — but an intermittent underrun costing one frame
in fifty presents as a *flaky* phase 8 with nothing pointing at phase 10, and
the bridge has enough genuine failure modes of its own (power, pinmux, the
`READY` re-arm race, `RX_SAMPLE_DLY`) to absorb the blame. The cheap
disambiguation is to rebuild with `zephyr,sram` back on `&dtcm` and phase 10
dropped; if phase 8 goes solid, it is this memory map.

The pre-change baseline, measured on silicon, is what a good phase 8 looks like:

```
CC3501E: bridge bring-up (WIFI_EN high, nRESET pulsed, SPI1 @ 25000000 Hz) -> 0
CC3501E: PING (0x00) -> 0 after 1 attempt(s) of 25 (200 ms apart)
CC3501E: GET_VERSION (0x01) -> 0 protocol v3.1 (host built for v3.1) match
CC3501E: GET_MAC (0x03) -> 0  44:3e:8a:10:b6:a7
CC3501E: GET_CAPABILITIES (0x06) -> 0 caps=0x00000fff
CC3501E: WIFI_SCAN_START (0x10) -> 0  4 network(s) seen, 4 plausible  ok
CC3501E: BLE_ENABLE (0x30) -> 0
```

`PING` needing more than one attempt, a `GET_MAC` that comes back shifted by
a leading `0x00`, or a `GET_MAC` whose second read disagrees with the first,
are the symptoms that point at timing rather than at the coprocessor. The
disagreement case is why the MAC is read twice: sweeping `RX_SAMPLE_DLY` on
`E1M-AEN803` serial `2026W36-0002` produced a run whose reply had one bit
flipped in byte 0, and every structural test still accepted it.

## Buses

- **BRD_I2C** -- SoC I2C0, portable bus index 2 (alias `alp-i2c2`): RV-3028-C7
  `0x52`, TMP112 `0x40`. On-module housekeeping bus; SoM-specific.
- **carrier bus** -- SoC I2C2, portable bus index 0 / `ALP_E1M_I2C0` (alias
  `alp-i2c0`, pads P5_6 SCL / P5_7 SDA): BMI323 `0x68`, ICM-42670 `0x69`,
  BMP581 `0x47`, six INA236, TCAL9538 `0x73`, and the SoM's own 24C128
  manifest EEPROM `0x50` (bridge/DNP-selected onto the same physical bus).

Both are already enabled by the board layer
(`metadata/e1m_modules/aen/on-module-links.yaml`, `metadata/pinmux/aen.yaml`)
-- this app's own overlay adds nothing for either. Confusing the two buses
wastes a bench run.

Three further buses are **not** shared through `demo_ctx_t`:

- **I2S3 + HP PDM** -- phase 11's playback and mic-capture peripherals
  (`i2s3@49017000`, P9_3/4/5; `pdm@4902d000`, P6_0/P6_1), compiled in but
  unused while `AEN_EVKDEMO_SOUND_PLAYBACK` is 0 (see phase 11's row above).
  Neither node exists in the upstream SoC dtsi (see the overlay's Phase 11
  block); phase 11 owns both end to end, opened through `<alp/audio.h>`
  rather than either peripheral directly.
- **RMII + MDIO** -- phase 10's Ethernet route to the on-module DP83825 PHY.
  These *are* published by `metadata/e1m_modules/aen/alif-ethernet-phy.tsv`
  (the authoritative SoM route, **not** the Alif fork's reference route), but the `ethernet` node
  ships `status = "disabled"` in the SoC dtsi, so this app's overlay enables it
  and supplies the pin group. Phase 10 owns it end to end.
- **SPI1** -- the SoM-internal Alif <-> CC3501E inter-chip link (SCK P14_6,
  MOSI P14_5, MISO P14_4, hardware SS0 P14_7, plus `WIFI_EN` P15_5 and nRESET
  P15_1_FLEX -- no READY pin: P2_6 is not the CC3501E READY net on this R2
  module, see `chips/cc3501e/cc3501e_core.c`'s `cc3501e_reply_gate()`
  comment). Phase 8 owns it end to end: it has to power
  the coprocessor before there is anything on the far end of the bus, and no
  other phase touches it. Because these are SoM-internal nets rather than E1M
  edge pads, the board layer does **not** publish them -- this app's overlay
  declares them, transcribed from `aen-cc3501e-bringup`'s.

## RGB LED PWM routing

The netlist net labels for this LED are **wrong**; the mapping below is
bench-measured and already folded into
`<alp/boards/alp_e1m_evk_routes.h>`'s `EVK_PWM_LED_*` macros, which this app
consumes rather than re-deriving:

| Colour | Channel | UTIMER | Pad |
|---|---|---|---|
| Red | `ALP_E1M_PWM0` | utimer11, driver B | P12_7 |
| Blue | `ALP_E1M_PWM1` | utimer11, driver A | P12_6 |
| Green | `ALP_E1M_PWM3` | utimer10, driver A | P2_4 |

Red and blue share one physical UTIMER block on its two independent driver
outputs but one counter and one period: both must be set to the same period
(a different period while the sibling is active returns `-EINVAL`), and a duty
update on one never restarts the other. Green is a separate block. The PWM driver
(`zephyr/drivers/pwm/pwm_alif_utimer.c`) is marked INTERIM /
BENCH-UNVERIFIED in its own file header -- this is the first app to load it
on real silicon, which is why this phase verifies by register readback
(the same approach `aen-pwm-utimer-pwmleds` uses) instead of assuming.

## Hard constraints this app respects

- Never calls `rv3028c7_set_int_enable()` or `rv3028c7_route_clkout()` --
  both write EEPROM whose documented endurance is 100 cycles minimum at the
  hot corner.
- The EEPROM phase is read-only: `eeprom_24c128_write()` is never called.
- The I/O-expander phase never unmasks an interrupt source (0x45) -- it
  only demonstrates that the Agile-IO block answers, read-only.
- **No CC3501E activation, provisioning or firmware-flash path exists in
  this app, and none may be added.** The parts ship already activated from
  SoM provisioning, no SDK opcode can activate one, and the fuses involved
  are OR-only -- a botched activation permanently bricks a unit's secure
  boot. The driver's OTA opcodes (`cc3501e_ota_*`) are deliberately never
  called here. Radio operations -- scan, BLE enable -- are ordinary runtime
  commands and are what phase 8 is for.
- Phase 8 **never joins a network**: it scans and stops. `cc3501e_wifi_connect()`
  is not called and there are no credentials in this app or its build.

## Build

No `board.yaml`: build as described in [Build without a `board.yaml`](../README.md#build-without-a-boardyaml). For E1M-AEN803 (the bench target) use `--board alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he` instead of the AEN801 target below:

```bash
tan build --project examples/aen/aen-evk-demo \
  --board alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he
```

Or with `west build`:

```bash
source <workspace>/alp-env.sh   # ZEPHYR_BASE, toolchain
west build -b alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he \
    examples/aen/aen-evk-demo -- \
    "-DEXTRA_ZEPHYR_MODULES=<path-to-this-alp-sdk-checkout>;<path-to-hal_alif>"
```

Builds clean against this tree. Roughly two thirds of the 256 KB ITCM `FLASH`
region is used, and well under a fifth of the 512 KiB system-RAM window; check
the linker's own summary rather than a figure written down here, which is why
no byte count or percentage is quoted (two of them have already gone stale).

`SRAM0` holds phase 13's two JPEG buffers (6144 B source + 8192 B output).
They live in their own linker region and not in system RAM because the Hantro
block is an AXI bus master that cannot reach the M55's core-local DTCM -- see
phase 13's comment block in `src/main.c`, and [Memory map](#memory-map) for why
that region and system RAM now need explicitly disjoint windows.

System RAM is mostly phase 8: `sizeof(cc3501e_t)` is ~32 KB (the driver keeps
its tx/rx scratch, scan and socket buffers inside the handle), which is why that
handle is **file-static and not a stack local** -- as a local it crosses
`PSPLIM` and the M55 raises `STKOF` -> UsageFault before a line is printed.

## Console

This bench's app UART emits nothing under the Flow C RAM-run this app
targets and exports no SE-UART. `prj.conf` carries the RAM-console toggle
every sibling AEN bench app documents -- comment the four `UART_CONSOLE`
lines and uncomment the `RAM_CONSOLE` pair to read `ram_console_buf` over
SWD instead.

## Expected output shape

Phase 8's own lines, which carry the whole diagnostic for the coprocessor
(a bench run costs a reservation, so nothing is left to be inferred):

```
[evkdemo] -- Phase: CC3501E Wi-Fi 6 / BLE 5.4 (inter-chip SPI1 bridge) --
[evkdemo] CC3501E: bridge bring-up (WIFI_EN high, nRESET pulsed, SPI1 @ 25000000 Hz) -> 0
[evkdemo] CC3501E: PING (0x00) -> 0 after 1 attempt(s) of 25 (200 ms apart)
[evkdemo] CC3501E: GET_VERSION (0x01) -> 0 protocol v3.1 (host built for v3.1) match
[evkdemo] CC3501E: GET_MAC (0x03) -> 0  44:3e:8a:xx:xx:xx  OUI=44:3e:8a  plausible station MAC, and a second read agreed
[evkdemo] CC3501E: GET_CAPABILITIES (0x06) -> 0 caps=0x00000fff wifi_sta=yes ble=yes
[evkdemo] CC3501E:   scan[0] "example-ap" ch6 -52 dBm wpa2 bssid=.. ok
[evkdemo] CC3501E: WIFI_SCAN_START (0x10) -> 0  7 network(s) seen, 7 plausible  ok
[evkdemo] CC3501E: BLE_ENABLE (0x30) -> 0 (controller + NimBLE host up; left ENABLED for later phases)
[evkdemo] CC3501E: ping=ok version=ok mac=ok caps=ok scan=ok ble=ok -> PASS
```

The device-specific octets, SSIDs and counts above are **shape, not expected
values** -- the protocol version and the `44:3e:8a` OUI (MA-L Texas
Instruments; the CC3501E carries a TI factory MAC and Alp Lab holds no IEEE
OUI) are the only parts a reader should treat as characteristic.

A `v3.0` firmware against this `v3.1` host would print `major match, minor
differs` and still `PASS` -- ADR 0033 defines MINOR as additive, so the link
is compatible; ask `GET_CAPABILITIES` about features rather than the version.
Only a MAJOR skew fails, and it fails earlier: `cc3501e_reset()` refuses it
during bring-up, so the phase short-circuits with the firmware's own
major/minor rather than burning the full PING retry budget against a handle
the driver has already marked down.

Phase 10's own lines, on a bench where a cable IS plugged into a switch with a
DHCP server:

```
[evkdemo] -- Phase: Ethernet (RMII GMAC + on-module DP83825 PHY) --
[evkdemo] ETH: MAC 02:01:56:xx:xx:xx (per-boot random locally-administered, from the SoC dtsi's zephyr,random-mac-address)
[evkdemo] ETH: RMII refclk = EXTERNAL oscillator -- the PHY was powered before the probe (ETH_CTRL bit4=0)
[evkdemo] ETH: net_if_up -> 0
[evkdemo] ETH: MDIO PHY@0 id=2000a140 (DP83825 = 2000a140)
[evkdemo] ETH: PHY regs ANAR=01e1 ANLPAR=45e1 PHYSTS=0000 RCSR=0001
[evkdemo] ETH: RCSR 0x0001 -> 0x0081 (REF_CLK_SEL = 50 MHz reference)
[evkdemo] ETH: wire link UP after 2500 ms (BMSR=786d ANLPAR=45e1)
[evkdemo] ETH: admin_up=1 carrier_ok=1(SYNTHETIC, not a link proof) tx_bytes=1188 rx_bytes=684 dhcp_bound=1
[evkdemo] ETH: DHCP lease = <leased-ip> -- wire link UP and both DMA directions proven end to end
```

The addresses, register values and byte counts are **shape, not expected
values**; the DP83825 identity `2000a140` and `ETH_CTRL bit4=0` are the two
parts a reader should treat as characteristic. Note the ordering: the `PHY
regs` line is read *before* `RCSR` bit 7 is set, so it shows the pre-write
value and the next line shows the write -- a transcript where both read `0081`
is one that has been edited. On a bench with nothing plugged
in, the same phase stops after `wire link DOWN` and reports
`SKIPPED -- no carrier -- cable?`, which is a normal unattended run and not a
failure.

Phase 9's own lines. **SAFETY (#2051): this is the ONLY transcript phase 9
can produce on a 2626-R2 EVK now** -- it never reaches the mux, the
controller, or the card, regardless of what is in the slot or the P18
jumper position:

```
[evkdemo] -- Phase: SD card (74LVC157 SDIO mux -> DWC SDHC -> FAT) --
[evkdemo] SD: SKIPPED -- E1M-EVK 2626-R2's SD mux (74LVC157 U38/U39) has a confirmed hardware defect; its outputs face the SoC on CLK/CMD/DAT, so driving MUX_EN would fight the SoC's own drivers on those pads. Not attempting disk_access_init()/fs_mount(); rework pending (component change). See README.md.
```

The summary below is **ILLUSTRATIVE, not a captured run** -- it is hand-built
from `PHASES[]`'s real names and the `"phase %2zu/%2zu: %-34s %s"` format
string in `src/main.c`, for a hypothetical bench with a cable, a DHCP server,
and an operator who turned the rotary encoder when prompted. Phase 9 is
fixed at `SKIPPED` per the SAFETY note above, not hypothetical. Phase 11
here is the default build (`AEN_EVKDEMO_SOUND_PLAYBACK 0`, I2C-only) -- it
could not have closed a sound loop through the amps and mics, per the
datasheet and driver source: EVK rev 2626-R2's U46 mux is wired backwards
for playback (see phase 11's own row above), so no board configuration of
this default build ever drives a tone out or samples a mic. It has not been
captured end to end on silicon (phase 7 and phase 11 in particular -- see
the note above phase 9's own transcript):

```
[evkdemo] phase  1/14: RTC + temperature (BRD_I2C)        PASS
[evkdemo] phase  2/14: Sensors (BMI323/ICM42670/BMP581)   PASS
[evkdemo] phase  3/14: Power rails (6x INA236)            PASS
[evkdemo] phase  4/14: I/O expander polarity round-trip (TCAL9538) PASS
[evkdemo] phase  5/14: EEPROM identity (24C128)           PASS
[evkdemo] phase  6/14: RGB LED (PWM0/1/3)                 PASS
[evkdemo] phase  7/14: Rotary encoder                     PASS
[evkdemo] phase  8/14: CC3501E Wi-Fi/BLE                  PASS
[evkdemo] phase  9/14: SD card                            SKIPPED
[evkdemo] phase 10/14: Ethernet                           PASS
[evkdemo] phase 11/14: TAS2563 amps (I2C)                 PASS
[evkdemo] phase 12/14: Screen (DSI)                       SKIPPED
[evkdemo] phase 13/14: JPEG encode (Hantro VC9000E)       PASS
[evkdemo] phase 14/14: NPU inference                      SKIPPED
...
[evkdemo] RESULT: 11 PASS, 3 SKIPPED, 0 FAIL
[evkdemo] done
```

On an UNATTENDED bench -- the more common case, nobody at the knob -- phase 7
reads `Rotary encoder   SKIPPED   pads never toggled -- unattended, or signal
not reaching the SoC` instead, and the tally drops to `10 PASS, 4 SKIPPED,
0 FAIL`.

With no cable in the port, phase 10 reads
`Ethernet   SKIPPED  no carrier -- cable?` and the tally is
`9 PASS, 5 SKIPPED, 0 FAIL` -- still not a failed run.

A run with skips is not a failed run -- the three counts are always
reported together.

A phase may attach a one-line **qualifier** to its own verdict, printed after
it on both the per-phase line and in the summary table. A qualifier explains a
verdict, it is never a fourth one and never changes what a phase counts as.
Phase 8 sets one when its Wi-Fi scan comes back empty --
`CC3501E Wi-Fi/BLE   PASS    scan UNCORROBORATED -- 0 networks seen` -- and
phase 10 sets one on **every** non-`PASS` outcome, `SKIPPED` and `FAIL` alike.
That matters most for the `FAIL`s, which are otherwise indistinguishable in the
table: `Ethernet  FAIL  no PHY answered on MDIO` and
`Ethernet  FAIL  link UP but the MAC transmitted ZERO bytes` are different
bench sessions, and so are
`Ethernet  SKIPPED  no carrier -- cable?` and
`Ethernet  SKIPPED  link UP, TX ok, RX silent -- no DHCP server, or dead RX`.

## Reference

- [`examples/peripheral-io/i2c-device-hub`](../../peripheral-io/i2c-device-hub/)
  -- the data-ready-poll pattern phases 1-2 copy, and the PASS/PARTIAL bug
  this app's whole verdict design exists to avoid repeating.
- [`examples/aen/aen-sensor-int-probe`](../aen-sensor-int-probe/) --
  routed-interrupt consumer pattern for the TCAL9538 (not exercised by
  phase 4 here, which is read-only).
- [`examples/aen/aen-pwm-utimer-pwmleds`](../aen-pwm-utimer-pwmleds/) --
  the register-readback verification pattern phase 6 reuses.
- [`examples/aen/aen-jpeg-regcheck`](../aen-jpeg-regcheck/) -- the
  silicon-proven JPEG reference phase 13 follows: its file header records
  the three defects a real bench run exposed (the missing SoC select that
  lets the software fallback win, DMA buffers landing in unreachable DTCM,
  and `#ifdef`-ing the source layout instead of querying
  `alp_jpeg_caps_t::pixfmt_mask`).
- [`examples/aen/aen-ethernet-link`](../aen-ethernet-link/) -- the
  bench-verified Ethernet reference phase 10 follows (a real DHCP lease off the
  bench switch, server-side reachable). Its file header records the three
  things that had to be right and in what order: PHY power **before** the
  driver's ref-clock probe, `RCSR` bit 7 for 50 MHz-reference RMII, and the
  DMA buffers off the DTCM -- the last of which is why this app's memory map
  looks the way it does.
- [`examples/aen/aen-cc3501e-bringup`](../aen-cc3501e-bringup/) -- the
  silicon-proven host-side CC3501E bring-up phase 8 follows: its file header
  documents the wiring, the host-gated supply, the hardware-SS0 chip-select
  model, and the OPTIONAL per-phase READY gate (opt-in, NULL/unwired by
  default on this R2 module -- READY may only ADD delay, never remove it;
  see `chips/cc3501e/cc3501e_core.c`'s `cc3501e_reply_gate()` comment).
  `src/cc3501e_bridge.{c,h}` is copied from it byte-for-byte (that pair is
  the SoM bring-up *template* every AEN app copies, not a library).
- [`examples/aen/aen-cc3501e-companion-tour`](../aen-cc3501e-companion-tour/)
  and [`aen-cc3501e-ble-gatt`](../aen-cc3501e-ble-gatt/) -- the call shapes
  for the wider Wi-Fi/socket and BLE/GATT surfaces phase 8 deliberately does
  not reach into.
- [`examples/aen/aen-npu-inference-alp`](../aen-npu-inference-alp/) -- the
  NPU path phase 14 stubs out, and the reason it does.
- [`examples/aen/aen-i2s-amp-alif`](../aen-i2s-amp-alif/) -- the I2S3 overlay
  (node, pinctrl, `alp-i2s0` alias) phase 11 transcribes; its silicon-proven
  TX path (SCLK/WS/SDO genuinely toggling under the patched Tier-1.5
  clockctrl).
- [`examples/aen/aen-pdm-mic-alif`](../aen-pdm-mic-alif/) -- the HP PDM
  overlay phase 11 transcribes; that example's own README has the current
  silicon status (48 kHz rate verified; acoustic capture at 48 kHz on mic
  ch0/ch1, PDM controller 0, only now verified by a speaker-to-mic loopback
  on E1M-AEN803 serial 2026W36-0002 -- not by that example itself, see its README; the D2
  pair, HW 4/5, is register-level verified only; the per-channel gain
  default is still provisional, issue #2143) under the same patched
  clockctrl.
- [`<alp/boards/alp_e1m_evk_routes.h>`](../../../include/alp/boards/alp_e1m_evk_routes.h)
  -- `EVK_I2C_ADDR_*` / `EVK_PWM_LED_*` map.
