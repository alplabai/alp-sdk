/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file tas2563.h
 * @brief Texas Instruments TAS2563 smart Class-D mono speaker amp.
 *
 * @par Driver status: [partial-impl] -- connectivity probe + reset
 *   sequencing, mode control, output level, tuning-blob replay, I2S/
 *   IV-sense configuration, fault-pin handling.  Not implemented:
 *   PPC3 export parsing (by design, see @ref tas2563_load_tuning) and
 *   a host-computed `I2C_CKSUM` (the caller passes the expected value
 *   to @ref tas2563_load_tuning_verified, which also says what that
 *   check does NOT cover).
 *   Matches `driver_status: partial` in
 *   `metadata/chips/tas2563.yaml`.
 *
 * @par Why an in-tree driver, not the upstream one: an upstream Zephyr
 *   TAS2563 driver exists (zephyrproject-rtos/zephyr#103148, merge
 *   commit `95bcb74aa`, merged 2026-05-01) but is not present in this
 *   repo's pinned Zephyr revision (`west.yml`, `v4.4.1`, tagged
 *   2026-06-10) -- `95bcb74aa` is not an ancestor of `v4.4.1`
 *   (`git merge-base --is-ancestor 95bcb74aa v4.4.1` fails), so it is
 *   main-only and was never backported to the v4.4 release branch.  By
 *   maintainer decision (#2077), this repo keeps its own portable
 *   `<alp/chips>` driver over `alp_i2c`/`alp_gpio` for now rather than
 *   adopting the upstream one.
 *
 * @par Verification status: split, because only part of this driver has
 *   run on silicon.  Most of it is checked by register-protocol ZTests
 *   against a fake built from the datasheet
 *   (tests/zephyr/chips/src/fake_tas2563.c); those prove consistency
 *   with the document, not correctness.
 *   - Run on a real TAS2563 (rev 0x10): playback through two amps
 *     (the sound test of `examples/aen/aen-trace-runner`), and
 *     @ref tas2563_load_tuning_verified and
 *     @ref tas2563_read_tuning_mode with short test streams (#2580).
 *   - Measured on two real parts, but with a bench script and not with
 *     this driver: the `I2C_CKSUM` value and the tuning mode readback
 *     after a complete PPC3 program block (#2580).
 *   - Still [UNTESTED]: a complete PPC3 tuning loaded by this driver,
 *     and sound played with a tuning.
 *
 * @par Datasheet: every register address, bit field, reset value and
 *   mode encoding below is cited to TI **SLASET3D** ("TAS2563 6.1W
 *   Boosted Class-D Audio Amplifier With Integrated DSP and IV
 *   Sense", April 2019, revised January 2024).  Section, table and
 *   page references in this header and in `chips/tas2563/tas2563.c`
 *   are to that revision.  A value measured on silicon says so where
 *   it is given.
 *
 * Digital input I2S + I2C control + algorithm-driven smart-amp
 * features (DRC, DSP, EQ, IV-sense feedback for excursion +
 * thermal protection).  This driver is intentionally thin --
 * smart-amp tuning runs in TI's PPC3 (PurePath Console) host
 * tool, which generates a binary "tuning blob" that the host
 * MCU streams into the chip via I2C.
 *
 * @par Safe by default.  This part can drive roughly 10 W peak into a
 *   4 ohm load (SLASET3D §1 "Features", p.1), so nothing in this API
 *   starts the Class-D stage on its own:
 *     - @ref tas2563_init leaves the amp in **software shutdown**
 *       (`PWR_CTL.MODE = 10b`, which is also the part's own reset
 *       value -- SLASET3D §7.5.4 Table 7-104, p.66).  Only an
 *       explicit @ref tas2563_set_mode with @ref TAS2563_MODE_ACTIVE
 *       makes the amp switch.
 *     - @ref tas2563_set_mode refuses any encoding outside the three
 *       modes in @ref tas2563_mode_t; in particular it will not let a
 *       caller land on `MODE = 11b`, which runs load diagnostics into
 *       the speaker terminals and then leaves the device ACTIVE
 *       (SLASET3D §7.3.11.5, p.35).
 *     - @ref tas2563_load_tuning refuses any record that writes
 *       `SW_RESET`, `PWR_CTL`, `MISC` (`IRQZ_POL`) or `TG_CFG0`, so a
 *       caller-supplied tuning blob cannot bring the amp out of
 *       shutdown, reset away the caller's configuration, invert the
 *       fault pin under @ref tas2563_fault_asserted, or arm the tone
 *       generator behind the caller's back.
 *     - The IV-sense blocks are also powered down at reset
 *       (`PWR_CTL.VSNS_PD`/`ISNS_PD`, both `1h` -- SLASET3D §7.5.4
 *       Table 7-104, p.66); @ref tas2563_configure_iv_sense powers
 *       them up explicitly.
 *
 *   @warning The output level is NOT low by default, and this is the
 *   one place a caller with speakers attached has to act.
 *   `PB_CFG1.AMP_LEVEL` powers up at `10h` = 16.0 dBV / 8.92 Vpk
 *   (SLASET3D §7.5.5 Table 7-105, p.67) -- roughly 9.9 W peak into
 *   4 ohm, near the top of the part's range, and only 6 dB below the
 *   `1Ch` = 22 dBV / 17.8 Vpk maximum.  Call
 *   @ref tas2563_set_amp_level with a level you have chosen for your
 *   enclosure BEFORE the first @ref tas2563_set_mode with
 *   @ref TAS2563_MODE_ACTIVE.  A tuning blob may also set this
 *   register -- deliberately, since output level is what a smart-amp
 *   tuning is for -- so set the level AFTER
 *   @ref tas2563_load_tuning, not before, if you use both.
 *
 * @par Shared SD_N / IRQZ nets -- a real board, not a driver bug.
 *   This context and its API model ONE physical chip, but a board is
 *   free to tie AMP.ENABLE and/or AMP.FAULT together across two amps
 *   (the E1M-EVK does: `metadata/boards/e1m-evk.yaml`, both nets
 *   shared between U27 and U28).  This driver does not detect or guard
 *   that sharing -- doing so across independent @ref tas2563_t
 *   instances would need a registry this driver does not keep.
 *   Instead, the contract is on the caller:
 *     - Pass @p sd_n to **at most one** instance per physical SD_N net.
 *       Every other instance on that net passes NULL and leaves SD_N
 *       ownership -- including @ref tas2563_deinit and
 *       @ref tas2563_set_hw_enable, both of which toggle the pin -- to
 *       the caller or to the one instance that owns it.  Driving a
 *       shared SD_N low resets EVERY amp on that net (SLASET3D
 *       §7.3.11.1: "All registers loose state in this mode").
 *     - A shared IRQZ pin tells you *that* one of the amps on it
 *       faulted, never *which*.  Disambiguating requires reading each
 *       instance's own @ref tas2563_read_faults over I2C.
 *     - Initialise the instance that owns @p sd_n FIRST.  @ref
 *       tas2563_init releases hardware shutdown for every amp on a
 *       shared net the moment it drives SD_N high, so an instance
 *       initialised with @p sd_n = NULL on that same net must not run
 *       before the owning instance's @ref tas2563_init has already
 *       done so.
 *
 * @par GPIO write-before-AND-after-configure ordering matters here.
 *   `alp_gpio_configure(sd_n, ALP_GPIO_OUTPUT, ...)` sets direction
 *   only -- Zephyr's `GPIO_OUTPUT` flag is documented upstream (not in
 *   this repo) as "no change to the output state." That is true of the
 *   FLAG, but not of every backend's data register: on the AEN801 EVK,
 *   SD_N is a `snps,designware-gpio` pin, and that backend's
 *   `dw_pin_config()` (`drivers/gpio/gpio_dw.c`) switches direction to
 *   output BEFORE touching the data register, and only touches it at
 *   all for `GPIO_OUTPUT_INIT_HIGH`/`_LOW` -- neither of which
 *   `ALP_GPIO_OUTPUT` alone carries.  Configuring before writing at all
 *   would therefore expose the data register's reset-time level as an
 *   output the instant direction flips, before any write ever runs --
 *   an unplanned pulse on a pin that may be shared with another amp
 *   (see above).  That reset-time level is not verified as `0` on this
 *   board's actual silicon (AE822): the DesignWare GPIO IP's data
 *   register reset value is a synthesis-time parameter, not something
 *   read back here, so it is possible in principle for it to reset
 *   `1` instead -- the fix below is correct regardless of which, since
 *   it never relies on the reset value being any particular level.
 *   @ref tas2563_init writes high BEFORE configuring to close that
 *   window on gpio_dw: `alp_gpio_write()` has no dependency on the pin
 *   already being configured, and `gpio_dw_port_set_bits_raw()` writes
 *   the data register unconditionally, independent of direction.  That
 *   first write is not sufficient on every backend, though: Zephyr's
 *   `gpio_emul` masks a write against the pins CURRENTLY configured as
 *   output, so a write issued before configure is silently DROPPED
 *   there IF the pin is not already configured as output from some
 *   earlier state (rather than redundant, as on gpio_dw) -- the
 *   opposite failure mode, and one this fake's shared per-device state
 *   makes order-dependent across test cases (see
 *   `test_tas2563_init_writes_sd_n_before_configuring_it` in
 *   `tests/zephyr/chips/src/test_audio.c`, which pre-arms the pin so
 *   the drop is guaranteed rather than incidental).  @ref
 *   tas2563_init therefore writes high a SECOND time, after
 *   configuring, so the final state is correct on both kinds of
 *   backend; the second write costs one redundant register access on
 *   gpio_dw, where the first already landed.  Verified against the
 *   Zephyr/DesignWare and `gpio_emul` backends only -- the
 *   `sw_fallback` and `testing` GPIO backends have no real pin to
 *   glitch either way, but the CC3501E GPIO proxy's behaviour on a
 *   write issued before its remote side has ever been configured is
 *   UNVERIFIED.
 *
 * @par @p sd_n must be declared GPIO_ACTIVE_HIGH in its devicetree
 *   pin-array entry, matching SD_N's real polarity (high = enabled).
 *   Zephyr only applies a `GPIO_ACTIVE_LOW` pin-array entry's
 *   inversion inside `gpio_pin_configure()` (it updates the driver's
 *   `invert` bitmask there, not before) -- so on an ACTIVE_LOW entry,
 *   the pre-configure write above would go out at the RAW (uninverted)
 *   level while the post-configure write would correctly invert,
 *   blipping the physical pin from one level to the other and ending
 *   on the wrong one.  This is not a live bug on the E1M-EVK: no
 *   in-tree board declares `P5_2` (AMP_ENABLE) in its `alp,pin-array`
 *   at all today (both in-tree callers of @ref tas2563_init pass
 *   `sd_n = NULL`, per "Shared SD_N / IRQZ nets" above), and this
 *   header's own test overlay declares its `sd_n` test pin
 *   `GPIO_ACTIVE_HIGH` (`tests/zephyr/chips/boards/native_sim_native_64.overlay`).
 *   It is a real precondition on any future caller that DOES pass a
 *   real `sd_n`, recorded here rather than left implicit.
 *
 * v0.3 driver scope:
 *   - I2C connectivity probe (read CHIP_ID).
 *   - Software shutdown / mute / unmute via the MODE_CTRL
 *     register.
 *   - Hardware enable via SD_N (an external GPIO; the caller
 *     supplies an alp_gpio_t handle bound to the EVK's
 *     `EVK_PIN_AMP_ENABLE`).
 *
 * v0.3.x adds:
 *   - tuning-blob replay (@ref tas2563_load_tuning): a book/page/
 *     register record stream, applied one register per I2C
 *     transaction.  Converting a TI PPC3 export into that record
 *     stream is a host-side step and is deliberately NOT in this
 *     driver -- see @ref tas2563_load_tuning.
 *   - an output-level setter (@ref tas2563_set_amp_level) -- see the
 *     warning above.
 *   - I2S configuration (@ref tas2563_configure_i2s) derived from the
 *     same @ref alp_i2s_config_t the caller opened the host bus with,
 *     plus the IV-sense return path (@ref tas2563_configure_iv_sense):
 *     the host's I2S TX feeds the amp's SDIN, the amp's SDOUT feeds
 *     IV-sense data back on the host's I2S RX.
 *   - fault-pin handling (@ref tas2563_configure_fault_pin,
 *     @ref tas2563_arm_fault_irq, @ref tas2563_fault_asserted,
 *     @ref tas2563_read_faults, @ref tas2563_clear_faults) for the
 *     open-drain IRQ_N on the EVK's `EVK_PIN_AMP_FAULT`, routed through
 *     host SoC GPIO with an internal pull-up.
 *
 * I2C addresses (TAS2563 Table 7-3):
 *   AD0/SPICLK = GND       -> 0x4C
 *   AD0/SPICLK = 10k to GND -> 0x4D
 *   AD0/SPICLK = 10k to VDD -> 0x4E
 *   AD0/SPICLK = VDD       -> 0x4F
 *   Global broadcast        -> 0x48 (write-only; see
 *                                    TAS2563_I2C_ADDR_BROADCAST --
 *                                    NOT accepted by tas2563_init(), #1846)
 */

#ifndef ALP_CHIPS_TAS2563_H
#define ALP_CHIPS_TAS2563_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "alp/i2s.h"
#include "alp/peripheral.h"

#ifdef __cplusplus
extern "C" {
#endif

#define TAS2563_I2C_ADDR_GND_DIRECT 0x4Cu
#define TAS2563_I2C_ADDR_GND_PULL   0x4Du
#define TAS2563_I2C_ADDR_VDD_PULL   0x4Eu
#define TAS2563_I2C_ADDR_VDD_DIRECT 0x4Fu
/** Global broadcast/general-call address (write-only per the
 *  datasheet).  Documented for reference only -- tas2563_init()
 *  rejects it with ALP_ERR_INVAL.  0x48 does not pin down exactly one
 *  physical chip the way a strap address does, and every bus-touching
 *  op this driver exposes (init, read_revision, set_mode) both reads
 *  AND writes through ctx->addr -- select_page() writes the page
 *  register first on every one of them.  Whatever answers at 0x48
 *  (every TAS2563 on the bus, an unrelated device strapped there by
 *  coincidence -- e.g. an INA236 on a real EVK pre-respin, #1846 --
 *  or nothing) is undefined for a per-instance context, regardless of
 *  direction. */
#define TAS2563_I2C_ADDR_BROADCAST 0x48u

/** Minimum settle time after EITHER a hardware reset (SDZ going high) OR
 *  a software reset (the self-clearing `SW_RESET` bit, SLASET3D §7.5.3),
 *  before the next I2C access, in microseconds.  One constant for both
 *  because SLASET3D §9.2 "Power Supply Sequencing" states one floor for
 *  both: "After a hardware or software reset additional commands to the
 *  device should be delayed for 100 uS to allow the OTP to load. The
 *  above sequence should be completed before any I2C operation."  I2C is
 *  disabled for the whole time the part sits in Hardware Shutdown
 *  (§7.3.11.1).  This value is chosen deliberately above that 100 us
 *  floor.
 *
 *  @ref tas2563_init applies it twice when it owns @c sd_n (once after
 *  driving SDZ high, once after its own software reset) and once when it
 *  does not (software reset only).  A caller that owns SD_N externally
 *  (passes @c sd_n as NULL) must additionally wait at least this long,
 *  after releasing SDZ, before calling @ref tas2563_init -- see that
 *  function's precondition below. */
#define TAS2563_RESET_SETTLE_US 200u

/** Operating-mode enum mapped onto the chip's `PWR_CTL.MODE[1:0]`
 *  field (SLASET3D §7.5.4 Table 7-104, p.66; §7.3.11.6 Table 7-8,
 *  p.35).  The fourth documented encoding, `11b` "Load Diagnostics
 *  followed by device ACTIVE", is deliberately absent: it drives the
 *  speaker terminals and then leaves the amp switching, which is not
 *  something a caller should be able to reach by passing a stray
 *  integer.  @ref tas2563_set_mode rejects it. */
typedef enum {
	TAS2563_MODE_ACTIVE   = 0x00, /**< Audio amplification active. */
	TAS2563_MODE_MUTE     = 0x01, /**< PWM muted, register state preserved. */
	TAS2563_MODE_SHUTDOWN = 0x02, /**< Software shutdown, lowest IDD. */
} tas2563_mode_t;

/**
 * @name `PB_CFG1.AMP_LEVEL` bounds accepted by @ref tas2563_set_amp_level
 *
 * SLASET3D §7.5.5 Table 7-105 (p.67) enumerates the level codes in
 * 0.5 dBV steps from `01h` = 8.5 dBV (3.76 Vpk) to `1Ch` = 22 dBV
 * (17.8 Vpk), marks `1Dh`-`1Fh` Reserved, and does not list `00h` at
 * all.  Power-on value is `10h` = 16.0 dBV (8.92 Vpk).  Codes between
 * the two bounds are passed through unnamed: naming 28 of them would
 * be a second copy of a datasheet table, and a second copy is a second
 * thing to get wrong.
 * @{
 */
#define TAS2563_AMP_LEVEL_MIN 0x01u /**< 8.5 dBV (3.76 Vpk), the quietest listed. */
#define TAS2563_AMP_LEVEL_POR 0x10u /**< 16.0 dBV (8.92 Vpk), the power-on value. */
#define TAS2563_AMP_LEVEL_MAX 0x1Cu /**< 22 dBV (17.8 Vpk), the loudest listed. */
/** @} */

/**
 * Which TDM/I2S receive slot the amp takes its playback audio from --
 * `TDM_CFG2.RX_SCFG[5:4]` (SLASET3D §7.5.10 Table 7-110, p.70).  The
 * part is mono, so a stereo host stream has to be told which half this
 * chip plays.
 *
 * @warning @ref TAS2563_RX_SLOT_FROM_ADDR is NOT a safe default for a
 *   stereo pair on a minimal (2-slot, 2x 32-bit) I2S/TDM frame -- see
 *   @ref tas2563_configure_i2s / `word_len_codes()`
 *   (`chips/tas2563/tas2563.c`) for why a `channels == 2` host bus is
 *   always programmed with 32-bit slots regardless of word width.
 *   SLASET3D §7.4.2 (p.42) states the default source is "mono from the
 *   time slot equal to the I2C base address offset," and Table 7-3
 *   (p.30) gives four (address, strap) rows; `offset = address -
 *   0x4C` (0x4C=0, 0x4D=1, 0x4E=2, 0x4F=3) is INFERRED from those four
 *   rows, not a formula the datasheet states outright.  A 2-slot frame
 *   only has slots 0 and 1: address 0x4C lands on slot 0 (the left
 *   slot), 0x4D on slot 1 (the right slot), and 0x4E/0x4F fall
 *   entirely outside the frame -- §7.4.2 (p.42) again: "If time slot
 *   selections places reception either partially or fully beyond the
 *   frame boundary, the receiver will return a null sample equivalent
 *   to a digitally muted sample."  So on a CORRECTLY 32-bit-slotted
 *   2-slot frame with the EVK's U27 (0x4D) / U28 (0x4E) pair,
 *   `FROM_ADDR` puts U27 on the right slot and leaves U28 permanently
 *   muted -- explicit @ref TAS2563_RX_LEFT / @ref TAS2563_RX_RIGHT is
 *   what a stereo pair on a 2-slot frame needs; `FROM_ADDR` only works
 *   as-is on a frame with at
 *   least (address offset + 1) slots.
 */
typedef enum {
	TAS2563_RX_SLOT_FROM_ADDR = 0x0, /**< Slot = I2C address offset. */
	TAS2563_RX_LEFT           = 0x1, /**< Mono, left channel. */
	TAS2563_RX_RIGHT          = 0x2, /**< Mono, right channel. */
	TAS2563_RX_DOWNMIX        = 0x3, /**< Stereo downmix (L+R)/2. */
} tas2563_rx_channel_t;

/**
 * @name Latched fault bits returned by @ref tas2563_read_faults
 *
 * The four latched-interrupt registers are passed through
 * byte-aligned, so a bit's position here is its position in the
 * datasheet register: `INT_LTCH0` (0x24) occupies bits 0..7,
 * `INT_LTCH1` (0x25) bits 8..15, `INT_LTCH3` (0x26) bits 16..23 and
 * `INT_LTCH4` (0x27) bits 24..31.  Nothing is re-encoded, so each
 * macro can be checked against its datasheet table directly.
 *
 * SLASET3D §7.5.36 Table 7-136 p.82-83 (0x24), §7.5.37 Table 7-137
 * p.83-84 (0x25), §7.5.38 Table 7-138 p.84 (0x26), §7.5.39
 * Table 7-139 p.85 (0x27).
 * @{
 */
#define TAS2563_FAULT_OVER_TEMP         (1u << 0)  /**< 0x24[0] over-temperature error. */
#define TAS2563_FAULT_OVER_CURRENT      (1u << 1)  /**< 0x24[1] Class-D over-current error. */
#define TAS2563_FAULT_TDM_CLOCK         (1u << 2)  /**< 0x24[2] TDM clock error. */
#define TAS2563_FAULT_LIMITER_ACTIVE    (1u << 3)  /**< 0x24[3] limiter active. */
#define TAS2563_FAULT_VBAT_BELOW_INFL   (1u << 4)  /**< 0x24[4] VBAT below limiter inflection. */
#define TAS2563_FAULT_LIMITER_MAX_ATTN  (1u << 5)  /**< 0x24[5] limiter max attenuation. */
#define TAS2563_FAULT_LIMITER_INF_HOLD  (1u << 6)  /**< 0x24[6] limiter infinite hold. */
#define TAS2563_FAULT_LIMITER_MUTE      (1u << 7)  /**< 0x24[7] limiter muted the audio. */
#define TAS2563_FAULT_VBAT_BROWNOUT     (1u << 8)  /**< 0x25[0] VBAT brown-out detected. */
#define TAS2563_FAULT_BROWNOUT_ACTIVE   (1u << 9)  /**< 0x25[1] brown-out protection active. */
#define TAS2563_FAULT_BROWNOUT_SHUTDOWN (1u << 10) /**< 0x25[2] brown-out triggered shutdown. */
#define TAS2563_FAULT_SPK_OPEN_LOAD     (1u << 11) /**< 0x25[3] load-diag status 01b: open load. */
#define TAS2563_FAULT_SPK_SHORT_LOAD    (1u << 12) /**< 0x25[4] load-diag status 10b: short load. */
#define TAS2563_FAULT_LOAD_DIAG_DONE    (1u << 13) /**< 0x25[5] load diagnostics completed. */
#define TAS2563_FAULT_DEVICE_POWER_UP   (1u << 16) /**< 0x26[0] device power-up event. */
#define TAS2563_FAULT_CP_PG             (1u << 17) /**< 0x26[1] charge-pump power-good event. */
#define TAS2563_FAULT_BOOST_OV_CLAMP    (1u << 18) /**< 0x26[2] boost over-voltage clamp. */
#define TAS2563_FAULT_DC_DETECT         (1u << 19) /**< 0x26[3] DC detect. */
#define TAS2563_FAULT_PLL_LOCK          (1u << 20) /**< 0x26[4] PLL lock event. */
#define TAS2563_FAULT_VBAT_POR          (1u << 21) /**< 0x26[5] VBAT power-on-reset. */
#define TAS2563_FAULT_BOOST_CLOCK       (1u << 22) /**< 0x26[6] boost clock error. */
#define TAS2563_FAULT_DAC_MOD_CLOCK     (1u << 23) /**< 0x26[7] DAC modulator clock error. */
#define TAS2563_FAULT_ASI2_CLOCK        (1u << 27) /**< 0x27[3] ASI2 clock error. */
#define TAS2563_FAULT_PDM_MIC_CLOCK     (1u << 28) /**< 0x27[4] PDM mic clock error. */
#define TAS2563_FAULT_DEVICE_POWER_DOWN (1u << 31) /**< 0x27[7] device power-down event. */

/** The faults the datasheet states drive the part into software
 *  shutdown on its own: TDM clock error, die over-temperature and
 *  Class-D over-current (SLASET3D §7.3.12, p.35-36), plus the
 *  brown-out protection shutdown flag (§7.5.37 Table 7-137, p.83).
 *  Provided so a fault handler can ask "did the amp stop?" without
 *  re-deriving the set. */
#define TAS2563_FAULT_SHUTDOWN_CAUSES \
	(TAS2563_FAULT_OVER_TEMP | TAS2563_FAULT_OVER_CURRENT | TAS2563_FAULT_TDM_CLOCK | \
	 TAS2563_FAULT_BROWNOUT_SHUTDOWN)
/** @} */

/**
 * Live decode of `DSP Mode & TDM_DET` (0x11, read-only), returned by
 * @ref tas2563_read_tdm_detect.  See that function's doc for the
 * "no valid clock" reset state and the Table 7-119 vs Table 7-23/7-24
 * datasheet self-contradiction it decodes through.
 */
typedef struct {
	/** false when the register still reads its "no valid clock"
	 *  state -- @c sbclk_fsync_ratio decoded to 0 (Reserved/Invalid
	 *  FS_RATIO) or the FS_RATE Error condition, or both, as at
	 *  reset (7Fh). */
	bool clock_valid;
	/** Detected SBCLK:FSYNC ratio -- one of 16, 24, 32, 48, 64, 96,
	 *  128, 192, 256, 384, 512 -- or 0 when FS_RATIO decodes to
	 *  Reserved (0Bh-0Eh) or Invalid ratio (0Fh). */
	uint32_t sbclk_fsync_ratio;
	/** Low member of the detected sample-rate pair (e.g. 44100 of
	 *  "44.1/48 kHz"), or 0 on the FS_RATE Error condition.  FS_RATE
	 *  cannot distinguish which member of its pair is actually
	 *  running, same ambiguity as @ref tas2563_configure_i2s'
	 *  SAMP_RATE encoding. */
	uint32_t sample_rate_low_hz;
	/** High member of the detected sample-rate pair (e.g. 48000 of
	 *  "44.1/48 kHz"), or 0 on the FS_RATE Error condition. */
	uint32_t sample_rate_high_hz;
} tas2563_tdm_detect_t;

/**
 * One register write in a tuning stream.  The device's memory map is
 * paged, so a coefficient write is only addressable as the triple
 * (book, page, register).  SLASET3D §7.3.10 "Register Organization"
 * (p.34) states the two inner sizes -- "Each page contains 128 bytes
 * and each book contains 256 pages" -- and does not state a book
 * count; that 256 books exist comes from `BOOK[7:0]`, whose field
 * table enumerates 00h..FFh (§7.5.62 Table 7-162, p.94).
 */
typedef struct {
	uint8_t book; /**< Value for the `BOOK` register, 0x7F on page 0. */
	uint8_t page; /**< Value for the `PAGE` register, 0x00. */
	uint8_t reg;  /**< Target register, 0x01..0x7F (see @ref tas2563_load_tuning). */
	uint8_t val;  /**< Byte to write. */
} tas2563_tuning_reg_t;

typedef struct {
	bool        initialised;
	alp_i2c_t  *bus;
	uint8_t     addr;
	alp_gpio_t *sd_n;  /**< AMP.ENABLE pin (active-high; drive
	                        low to assert SD_N hardware shutdown). */
	alp_gpio_t *irq_n; /**< AMP.FAULT pin (open-drain, active low);
	                        NULL until @ref tas2563_configure_fault_pin. */
} tas2563_t;

/**
 * @brief Probe the chip, release hardware shutdown if we own SD_N,
 *        software-reset it, and leave the amp in software shutdown.
 *
 * This RELEASES hardware shutdown when it owns @p sd_n -- it does not
 * perform a hardware reset.  If SDZ was already high (R138's pull-up
 * on the E1M-EVK, or a warm restart that never asserted it), driving
 * it high again is a no-op electrically; SLAA954 "TAS2563 End System
 * Integration Guide" §3.1 Case 1's recommended hardware reset (an
 * actual low-then-high pulse) is then the CALLER's responsibility, not
 * this function's -- pulsing a pin this function may not exclusively
 * own (see "Shared SD_N / IRQZ nets" above) is not this function's
 * call to make.
 *
 * This DOES unconditionally perform a software reset (`SW_RESET`,
 * SLASET3D §7.5.3) after book 0 / page 0 is selected and before
 * anything else is configured -- the other half of SLAA954 §3.1 Case
 * 1's recommendation, and the one part of it this function can always
 * do regardless of what it does or does not own.  `SW_RESET` returns
 * every register to its POR default, so this runs before any other
 * write in this function, followed by the @ref TAS2563_RESET_SETTLE_US
 * wait §9.2 requires.  Nothing in SLASET3D says the write itself is
 * NACKed or otherwise handled specially -- it is a normal single-byte
 * write like any other register write in this driver, though whether
 * it actually ACKs on real silicon is unverified.
 *
 * @warning Calling this again on an already-initialised amp wipes any
 *   tuning (@ref tas2563_load_tuning), I2S configuration (@ref
 *   tas2563_configure_i2s) and IV-sense configuration (@ref
 *   tas2563_configure_iv_sense) already loaded -- the software reset
 *   above returns every register to its POR default, unconditionally.
 *
 * @param[out] ctx       Driver context (output; populated on success).
 * @param[in]  bus       Open I2C bus handle the amp sits on.
 * @param[in]  addr_7bit 7-bit I2C address of a single strap-selected
 *                       chip (TAS2563_I2C_ADDR_GND_DIRECT ..
 *                       TAS2563_I2C_ADDR_VDD_DIRECT).
 *                       TAS2563_I2C_ADDR_BROADCAST is rejected --
 *                       validated here, once, before ctx->addr is
 *                       ever assigned; every later call trusts
 *                       ctx->initialised instead of re-checking the
 *                       address.  0x48 does not identify a single
 *                       chip, and this context both reads and writes
 *                       through ctx->addr, so neither direction is
 *                       safe there (#1846).
 * @param[in]  sd_n      Open GPIO handle bound to AMP.ENABLE.  May
 *                       be NULL if the caller drives SD_N
 *                       elsewhere (or if the pin is tied permanently
 *                       to V+).  @b Must not be passed to more than
 *                       one @ref tas2563_t instance that shares the
 *                       same physical SD_N net -- see "Shared SD_N /
 *                       IRQZ nets" in this file's overview.  Must be
 *                       declared `GPIO_ACTIVE_HIGH` in its devicetree
 *                       pin-array entry -- see "sd_n must be declared
 *                       GPIO_ACTIVE_HIGH" in this file's overview.
 *
 * @pre SDZ must have been high for at least @ref
 *      TAS2563_RESET_SETTLE_US before the first I2C access (SLASET3D
 *      §7.3.11.1 / §9.2).  If @p sd_n is non-NULL, this function drives
 *      SDZ and applies that wait itself.  If @p sd_n is NULL, SD_N is
 *      owned elsewhere and the CALLER must have released it at least
 *      that long ago before calling this function -- it has no way to
 *      know when an externally-owned pin actually went high.
 *
 * @note This does not select ROM vs Smart Amp/Tuning mode, because
 *   SLASET3D documents no select register.  The mode can be reported
 *   with @ref tas2563_read_tuning_mode (undocumented B0/P1/0x02).
 *
 * @return ALP_OK on a successful probe.
 * @retval ALP_ERR_INVAL  ctx or bus is NULL, or addr_7bit is not one
 *                        of the four strap constants.
 * @retval (other)        Whatever status the I2C connectivity probe's
 *                        bus call returned, propagated verbatim --
 *                        typically ALP_ERR_IO (NACK / bus fault),
 *                        ALP_ERR_NOT_READY (bus handle closed) or
 *                        ALP_ERR_NOSUPPORT.  See @ref alp_i2c_write
 *                        and @ref alp_i2c_write_read for the full set.
 * @retval ALP_ERR_BUSY   On the Yocto backend (`src/yocto/peripheral_i2c.c`),
 *                        this specific status means a KERNEL DRIVER
 *                        already owns @p addr_7bit on this bus -- its
 *                        `ioctl(I2C_SLAVE)` fails `EBUSY` (kernel
 *                        `i2c_check_addr_busy()`, walking the adapter's
 *                        client list) before this driver ever issues a
 *                        transaction, and that verbatim propagation is
 *                        the same #2077 contract as the other retvals
 *                        above -- no separate detection code needed.
 *                        On the E1M-X-EVK (V2N family) this happens
 *                        when the `ti,tas2563` ALSA codec node in
 *                        `e1m-x-evk.dtsi` is bound at i2c0@0x4d/0x4e:
 *                        the kernel sound card and this userspace
 *                        driver cannot both control the same amp, so
 *                        do NOT retry or fall back to another address
 *                        on this status -- pick one owner per board/
 *                        MACHINE (see issue #2331 item 1).  Zephyr/CM33
 *                        targets have no such kernel client and do not
 *                        exercise this path.
 *
 * sd_n configure/write failures also pass their own status straight
 * through, same as the connectivity probe.
 *
 * After the probe succeeds, init writes `PWR_CTL.MODE = 10b`
 * (software shutdown) rather than assuming it.  The unconditional
 * software reset above already restores `PWR_CTL` to its POR default
 * (`Eh`, `MODE = 10b` -- SLASET3D §7.5.4 Table 7-104, p.66), so this
 * write is redundant on every path that reaches it today -- kept
 * anyway as an explicit, cheap statement of the state this function
 * hands back, in case a future change ever makes the software reset
 * above conditional again.
 */
alp_status_t tas2563_init(tas2563_t *ctx, alp_i2c_t *bus, uint8_t addr_7bit, alp_gpio_t *sd_n);

/** @brief Read the chip's revision register (a no-op-ish sanity check). */
alp_status_t tas2563_read_revision(tas2563_t *ctx, uint8_t *rev_out);

/**
 * @brief Switch operating mode via a read-modify-write of
 *        `PWR_CTL.MODE[1:0]`.
 *
 * Touches bits 1..0 only; `ISNS_PD`/`VSNS_PD` (bits 3..2) and the
 * rest of `PWR_CTL` are preserved, so changing mode does not disturb
 * the IV-sense power state set by @ref tas2563_configure_iv_sense
 * (SLASET3D §7.5.4 Table 7-104, p.66).
 *
 * @param[in] ctx   Initialised context.
 * @param[in] mode  One of @ref tas2563_mode_t.
 *
 * @return ALP_OK, or the underlying bus status.
 * @retval ALP_ERR_NOT_READY ctx is NULL or not initialised.
 * @retval ALP_ERR_INVAL     @p mode is not one of the three
 *                           @ref tas2563_mode_t encodings -- notably
 *                           `11b`, load diagnostics followed by
 *                           device ACTIVE, is refused.
 */
alp_status_t tas2563_set_mode(tas2563_t *ctx, tas2563_mode_t mode);

/**
 * @brief Drive AMP.ENABLE high (resume) or low (hardware shutdown).
 *
 * Bypasses MODE_CTRL -- when SD_N is low, the chip is in HW
 * shutdown regardless of MODE_CTRL.  Useful for fast power-down
 * during a fault or for staging the boot sequence.
 *
 * @warning If this instance's @p sd_n net is shared with another amp
 *   (see "Shared SD_N / IRQZ nets" above), this also puts THAT amp
 *   into hardware shutdown.
 */
alp_status_t tas2563_set_hw_enable(tas2563_t *ctx, bool enable);

/**
 * @brief Set the Class-D output level (`PB_CFG1.AMP_LEVEL`).
 *
 * The one knob in this API that decides how loud the part gets, and
 * the reason it exists is that the power-on value is not quiet:
 * `10h` = 16.0 dBV / 8.92 Vpk, roughly 9.9 W peak into 4 ohm and only
 * 6 dB below the maximum (SLASET3D §7.5.5 Table 7-105, p.67).  A
 * caller with speakers attached should call this with a level chosen
 * for the enclosure before the first @ref tas2563_set_mode with
 * @ref TAS2563_MODE_ACTIVE -- and after @ref tas2563_load_tuning if
 * both are used, since a tuning may legitimately set this register
 * too.
 *
 * Read-modify-write of bits 5..1 only; `DIS_DC_BLOCKER` (bit 6) and
 * the reserved bits keep their values.
 *
 * @note @b Mode-dependent, per TI's application notes (not SLASET3D
 *   itself): SLAA953 §1.9 (p.9), a note box, states in full: "Amplifier
 *   Level cannot be changed in Smart Amp/Tuning Mode. In order to
 *   change it, user must enter ROM mode in Test and Measurement panel
 *   in the Device Home page."  "Test and Measurement panel" and
 *   "Device Home page" are PPC3 GUI elements -- this is a PPC3-tool
 *   workflow note, not a documented register-level rule.  SLASET3D
 *   does mention ROM mode (PCM playback table, p.11, "Group Delay (ROM
 *   MODE)") but not this restriction.  This function does not enforce
 *   it.  It can only report the mode, via the unverified B0/P1/0x02
 *   readback of @ref tas2563_read_tuning_mode; SLASET3D documents no
 *   register that selects it (the one register whose name suggests it, `DSP Mode & TDM_DET`
 *   at 0x11 / §7.5.19, is read-only TDM clock-detection readback
 *   (`FS_RATIO`/`FS_RATE`, correctly documented, despite its title, and
 *   decoded by @ref tas2563_read_tdm_detect) and has no mode-select
 *   field).  A caller in Smart Amp/Tuning mode that
 *   calls this and gets `ALP_OK` should not assume the level actually
 *   changed on the part -- confirm via PPC3, outside this driver's
 *   knowledge, per SLAA953's workflow note above.
 *
 * @param[in] ctx         Initialised context.
 * @param[in] level_code  Datasheet `AMP_LEVEL[4:0]` code,
 *                        @ref TAS2563_AMP_LEVEL_MIN ..
 *                        @ref TAS2563_AMP_LEVEL_MAX, in 0.5 dBV steps
 *                        from 8.5 dBV.  Not a dB value -- the
 *                        datasheet's own code, so a reader can check
 *                        it against Table 7-105 without arithmetic.
 *
 * @return ALP_OK, or the underlying bus status.
 * @retval ALP_ERR_NOT_READY    ctx is NULL or not initialised.
 * @retval ALP_ERR_OUT_OF_RANGE @p level_code is `00h`, or falls in the
 *                              Reserved `1Dh`-`1Fh` range, or is
 *                              wider than the 5-bit field.
 */
alp_status_t tas2563_set_amp_level(tas2563_t *ctx, uint8_t level_code);

/**
 * @brief Tell the amp what the host I2S bus is doing.
 *
 * Translates the @ref alp_i2s_config_t the caller passed to
 * @ref alp_i2s_open into the amp's `TDM_CFG0`/`TDM_CFG1`/`TDM_CFG2`
 * registers so both ends of SDIN agree on rate, word width and
 * framing.  The amp is a receiver on this link -- it never sources
 * SBCLK or FSYNC -- so this is bookkeeping, not clock configuration.
 *
 * What is written (all read-modify-write, reserved bits preserved):
 *   - `TDM_CFG0.SAMP_RATE[3:1]` from @c sample_rate_hz.  The encoding
 *     is shared between the 44.1 kHz and 48 kHz families (e.g. `100b`
 *     is "44.1/48 kHz"), so 44100 and 48000 write the same value
 *     (SLASET3D §7.5.8 Table 7-108, p.69).
 *   - `TDM_CFG1.RX_OFFSET[5:1]` and `TDM_CFG1.RX_JUSTIFY` from
 *     @c format.  The fields are defined in §7.5.9 Table 7-109 (p.69)
 *     but the offset VALUES come from §7.4.2 (p.41), which states the
 *     mapping outright: `RX_OFFSET` is "typically set to a value of 0
 *     for Left Justified format and 1 for an I2S format".  So: one
 *     SBCLK of offset and left justification for
 *     @ref ALP_I2S_FMT_I2S; zero offset and left justification for
 *     @ref ALP_I2S_FMT_LEFT_JUSTIFIED; zero offset and RIGHT
 *     justification for @ref ALP_I2S_FMT_RIGHT_JUSTIFIED.  That last
 *     one is derived, not read off a table -- p.41's sentence covers
 *     only the first two, and `RX_JUSTIFY` is what selects
 *     justification within the slot.
 *   - `TDM_CFG2.RX_WLEN[3:2]` and `TDM_CFG2.RX_SLEN[1:0]` from
 *     @c word_bits, and `TDM_CFG2.RX_SCFG[5:4]` from @p channel
 *     (§7.5.10 Table 7-110, p.70).
 *
 * What is deliberately left alone: `TDM_CFG0.AUTO_RATE` keeps its
 * reset value (`0b`, auto rate detection *enabled*), so the amp still
 * measures the incoming clock and `SAMP_RATE` acts as a declaration
 * rather than an override; `CLASSD_SYNC`/`RAMP_RATE` stay at reset,
 * which is what makes the 44.1-vs-48 distinction irrelevant above
 * (§7.5.8 Table 7-108, p.69).  Slot length is set equal to word
 * length because @ref alp_i2s_config_t has no separate slot field --
 * a frame that carries 24-bit words in 32-bit slots needs a direct
 * `TDM_CFG2` write, not this helper.  Table 7-110's 20-bit `RX_WLEN`
 * encoding is not mapped: `word_bits` is documented 16/24/32, so no
 * host bus this pairs with can be opened at 20 bits, and 20 lands in
 * @ref ALP_ERR_OUT_OF_RANGE with every other unencodable width.
 *
 * Two Table 7-23 (§7.4.2, p.40) caveats the rate mapping does not
 * change but a caller should know: that table marks the `000b`
 * (7.35/8 kHz) and `010b` (22.05/24 kHz) encodings **Reserved**, while
 * the Table 7-108 field description lists them as real rates -- the
 * driver follows the field table and emits both, see
 * `chips/tas2563/tas2563.c`'s `samp_rate_code()` for the full
 * reasoning.  And 192 kHz is internally down-sampled to 96 kHz
 * (p.40), so content above 40 kHz must not be applied at that rate.
 *
 * @param[in] ctx      Initialised context.
 * @param[in] host_cfg The config the host I2S bus was opened with.
 * @param[in] channel  Which receive slot this mono amp plays.
 *
 * @return ALP_OK, or the underlying bus status.
 * @retval ALP_ERR_NOT_READY    ctx is NULL or not initialised.
 * @retval ALP_ERR_INVAL        @p host_cfg is NULL, or @p channel is
 *                              not a @ref tas2563_rx_channel_t value.
 * @retval ALP_ERR_OUT_OF_RANGE @c sample_rate_hz or @c word_bits has
 *                              no encoding in Table 7-108/7-110.
 * @retval ALP_ERR_NOSUPPORT    @c format is a PCM frame-sync format
 *                              (@ref ALP_I2S_FMT_PCM_SHORT /
 *                              @ref ALP_I2S_FMT_PCM_LONG).  `TDM_CFG1`
 *                              has no field expressing a short- or
 *                              long-frame-sync PCM frame, so there is
 *                              nothing to write; refused rather than
 *                              silently framed as I2S.
 */
alp_status_t tas2563_configure_i2s(tas2563_t              *ctx,
                                   const alp_i2s_config_t *host_cfg,
                                   tas2563_rx_channel_t    channel);

/**
 * @brief Enable or disable the IV-sense return path on SDOUT.
 *
 * The amp measures speaker voltage and current and transmits them
 * back to the host on its TDM TX pin, which is the host's I2S RX.
 * Two things have to line up for that data to appear: the sense
 * blocks must be powered (`PWR_CTL.VSNS_PD`/`ISNS_PD`, both `1h` =
 * powered *down* at reset -- SLASET3D §7.5.4 Table 7-104, p.66), and
 * each measurement needs a transmit slot (`TDM_CFG5.VSNS_TX` +
 * `VSNS_SLOT[5:0]`, `TDM_CFG6.ISNS_TX` + `ISNS_SLOT[5:0]` --
 * §7.5.13 Table 7-113 and §7.5.14 Table 7-114, p.71).  This does
 * both, in that order, so a slot is never enabled against a
 * powered-down sense block.
 *
 * Sample width on the wire is `TDM_CFG2.IVMON_LEN[7:6]`, left at its
 * reset value `01b` = 16 bits (§7.5.10 Table 7-110, p.70).
 *
 * @param[in] ctx     Initialised context.
 * @param[in] enable  true powers up both sense blocks and enables
 *                    both transmit slots; false disables both slots
 *                    and powers both blocks back down.
 * @param[in] v_slot  Voltage-sense transmit slot, 0..63.  Ignored
 *                    when @p enable is false.
 * @param[in] i_slot  Current-sense transmit slot, 0..63.  Ignored
 *                    when @p enable is false.
 *
 * @return ALP_OK, or the underlying bus status.
 * @retval ALP_ERR_NOT_READY    ctx is NULL or not initialised.
 * @retval ALP_ERR_OUT_OF_RANGE @p v_slot or @p i_slot exceeds 63, the
 *                              width of the 6-bit slot fields.
 */
alp_status_t
tas2563_configure_iv_sense(tas2563_t *ctx, bool enable, uint8_t v_slot, uint8_t i_slot);

/**
 * @brief Point the chip's IRQZ output at the latched interrupt
 *        registers and unmask the TDM clock fault, without touching
 *        any host GPIO.
 *
 * This is the chip-side half of @ref tas2563_configure_fault_pin,
 * split out for boards where the host pin is not reachable via
 * alp_gpio -- routed to a bridge MCU, shared with a peripheral this
 * driver doesn't model, or otherwise outside `board.yaml`'s
 * `e1m_routes:` -- so the caller owns the pin itself and only needs
 * the amp's side armed. `ctx->irq_n` is left untouched by this call,
 * so @ref tas2563_fault_asserted keeps returning ALP_ERR_NOSUPPORT
 * until something else binds it.
 *
 * IRQ_N is an open-drain output that pulls low on an unmasked fault
 * and therefore needs a pull-up to IOVDD; the part has a 20 kOhm
 * internal one behind `MISC_CFG1.IRQZ_PU` (bit 3, reset `0h` =
 * disabled -- SLASET3D §7.3.12 Figure 7-10 p.36, §7.5.6 Table 7-106
 * p.68, §7.3.12 Table 7-12 p.37).
 *
 * `INT & CLK CFG.IRQZ_PIN_CFG[1:0]` is set to `01b`, "assert on any
 * unmasked latched interrupts" -- also the reset value -- so a fault
 * holds the pin low until @ref tas2563_clear_faults, rather than
 * pulsing (§7.5.43 Table 7-143, p.86).
 *
 * The four `INT_MASK` registers are otherwise left at their reset
 * values, which already leave the other safety-critical events
 * unmasked: over-temperature and over-current (`INT_MASK0` = `FCh`),
 * VBAT brown-out and speaker open/short load (`INT_MASK1` = `A6h`),
 * VBAT POR (`INT_MASK2` = `DFh`) -- SLASET3D §7.5.28-§7.5.31, p.77-80.
 * TDM clock error (`INT_MASK0[2]`) is the one bit `FCh` leaves masked,
 * so this function clears it explicitly (#2140) -- without that write,
 * `INT_MASK` still gates the IRQZ pin only: @ref TAS2563_FAULT_TDM_CLOCK
 * still latches into `INT_LTCH0[2]` and @ref tas2563_read_faults still
 * reports it, but IRQ_N never asserts for a TDM clock fault, so a
 * caller relying on the pin (rather than polling @ref
 * tas2563_read_faults directly) never sees one.
 *
 * @param[in] ctx                  Initialised context.
 * @param[in] chip_internal_pullup Enable the amp's own 20 kOhm
 *                                 pull-up.  Pass false when the board
 *                                 already fits an external pull-up on
 *                                 IRQ_N -- e.g. the E1M-EVK's 0x4D/0x4E
 *                                 pair, which share IRQZ on P5_0 behind
 *                                 R124 (`metadata/boards/e1m-evk.yaml`).
 *
 * @note The `INT_MASK0` unmask this function performs is per CHIP, not
 *   per net: on a shared IRQZ net (see "Shared SD_N / IRQZ nets"
 *   above), call this on EVERY amp sharing the net -- arming only one
 *   still leaves the others' TDM clock faults masked from the shared
 *   pin.
 *
 * @return ALP_OK, or the underlying bus status.
 * @retval ALP_ERR_NOT_READY ctx is NULL or not initialised.
 */
alp_status_t tas2563_arm_fault_irq(tas2563_t *ctx, bool chip_internal_pullup);

/**
 * @brief Bind the amp's open-drain IRQ_N to a host GPIO and arm the
 *        chip side via @ref tas2563_arm_fault_irq.
 *
 * Configures the host pin as an input with its own internal pull-up,
 * matching the EVK routing of `EVK_PIN_AMP_FAULT`, then delegates the
 * chip-register programming (IRQZ pull-up, latch pin-cfg, TDM-clock
 * unmask) to @ref tas2563_arm_fault_irq -- see that function's doc for
 * what gets written and why. Only after both succeed is @p irq_n
 * recorded in @p ctx, so @ref tas2563_fault_asserted has something to
 * read.
 *
 * @param[in] ctx                  Initialised context.
 * @param[in] irq_n                Open GPIO handle bound to
 *                                 AMP.FAULT.  Stored in @p ctx.
 * @param[in] chip_internal_pullup Enable the amp's own 20 kOhm
 *                                 pull-up.  Pass false when the board
 *                                 already fits an external pull-up on
 *                                 IRQ_N.
 *
 * @note If @p irq_n's net is shared with another amp (see "Shared
 *   SD_N / IRQZ nets" above), a pin assertion means only that ONE of
 *   the amps on it faulted -- read each instance's own @ref
 *   tas2563_read_faults over I2C to find out which. Also see @ref
 *   tas2563_arm_fault_irq's note on arming every amp on a shared net.
 *
 * @return ALP_OK, or the underlying bus/GPIO status.
 * @retval ALP_ERR_NOT_READY ctx is NULL or not initialised.
 * @retval ALP_ERR_INVAL     @p irq_n is NULL.
 */
alp_status_t
tas2563_configure_fault_pin(tas2563_t *ctx, alp_gpio_t *irq_n, bool chip_internal_pullup);

/**
 * @brief Is the fault pin currently asserted?
 *
 * A pin-level read only -- no I2C traffic, so it is cheap enough for
 * a polling loop or an IRQ callback.  IRQ_N is active low
 * (SLASET3D §7.3.12 Table 7-13, p.37), so a low pin reads as
 * asserted.
 *
 * @param[in]  ctx          Initialised context with a fault pin bound.
 * @param[out] asserted_out Receives true when IRQ_N is low.
 *
 * @return ALP_OK, or the underlying GPIO status.
 * @retval ALP_ERR_NOT_READY  ctx is NULL or not initialised.
 * @retval ALP_ERR_INVAL      @p asserted_out is NULL.
 * @retval ALP_ERR_NOSUPPORT  No fault pin was bound.
 */
alp_status_t tas2563_fault_asserted(tas2563_t *ctx, bool *asserted_out);

/**
 * @brief Read the four latched-interrupt registers as one bitmask.
 *
 * Reads `INT_LTCH0` (0x24), `INT_LTCH1` (0x25), `INT_LTCH3` (0x26)
 * and `INT_LTCH4` (0x27) and packs them byte-aligned into bits
 * 0..7 / 8..15 / 16..23 / 24..31 -- see the `TAS2563_FAULT_*` macros.
 *
 * @warning SLASET3D CONTRADICTS ITSELF ON WHAT THIS READ DOES TO THE
 *   LATCHES, so this function promises neither behaviour.  §7.3.12
 *   (p.36) says plainly: "Reading the latched fault status register
 *   (INT_LTCH[7:0]) clears the register."  The field tables for the
 *   same registers say the opposite -- every bit in §7.5.36-§7.5.39
 *   (p.82-85) is described as "cleared using CLR_INTP_LTCH", which is
 *   what @ref tas2563_clear_faults writes.  If p.36 is right this call
 *   is destructive: a second reader, or a retry after a transient bus
 *   error, sees zero and the fault is gone.  If the field tables are
 *   right, bits persist until @ref tas2563_clear_faults.  Nobody has
 *   run this on silicon and no test can decide it (the fake models the
 *   field-table behaviour, which is a choice, not evidence), so treat
 *   one read as possibly the only chance to see a given fault: capture
 *   the returned mask and work from that copy rather than re-reading
 *   and assuming the second read agrees.
 *
 * Does not require a fault pin; the latched registers are readable
 * whether or not IRQ_N is wired.
 *
 * @note `INT_MASK` gates the IRQZ / fault pin, not the live or latched
 *   readback.  SLASET3D §7.4.x (p.35): "the IRQZ pin will assert low if
 *   the clock error interrupt mask register bit is set low
 *   (INT_MASK[2])... The clock fault is also available for readback in
 *   the live or latched fault status registers (INT_LIVE[2] and
 *   INT_LTCH[2])" -- worded identically for over-temp (`INT_MASK[0]`)
 *   and over-current (`INT_MASK[1]`).  A masked fault still sets its
 *   `INT_LTCH` bit; this function reports it regardless of mask state.
 *   Measured on E1M-AEN803 serial 2026W36-0002 (`aen-evk-demo` phase 11, built at
 *   `cfeafd148`, i.e. before #2140 unmasked anything): with
 *   `INT_MASK0` at its POR value `FCh` (TDM clock error still masked),
 *   the TDM clock-error bit latched in `INT_LTCH0` on both amps
 *   (`tas2563_read_faults()` returned `0x80510004`) while `AMP_FAULT`
 *   stayed high throughout -- latch set, pin silent.  @ref
 *   tas2563_configure_fault_pin unmasking `INT_MASK0[2]` (#2140) only
 *   changes whether TDM clock error also reaches the pin; it was
 *   already visible to this function before that change.  Per-register
 *   POR mask values, for reference: `INT_MASK0` = `FCh` (over-temp and
 *   over-current unmasked to the pin, TDM clock masked to the pin),
 *   `INT_MASK1` = `A6h` (VBAT brown-out / speaker open-short), and
 *   `INT_MASK2` = `DFh` (VBAT POR) -- SLASET3D §7.5.28-§7.5.31,
 *   p.77-80.  `INT_MASK3` (`FFh`) masks everything it covers from the
 *   pin, and nothing in this driver unmasks it; those bits still latch
 *   and this function still reports them.  Also remember the
 *   read-clears-the-latch question the @warning above raises: if
 *   reading really does clear `INT_LTCH`, a second call returning zero
 *   is not evidence the first reading was spurious -- capture and keep
 *   the first result rather than re-reading to "confirm" it.
 *
 * @param[in]  ctx        Initialised context.
 * @param[out] faults_out Receives the packed fault bitmask.
 *
 * @return ALP_OK, or the underlying bus status.
 * @retval ALP_ERR_NOT_READY ctx is NULL or not initialised.
 * @retval ALP_ERR_INVAL     @p faults_out is NULL.
 */
alp_status_t tas2563_read_faults(tas2563_t *ctx, uint32_t *faults_out);

/**
 * @brief Live readback of the auto-rate detection engine -- what TDM
 *        clock the amp currently sees, decoded from `DSP Mode & TDM_DET`
 *        (0x11, read-only, SLASET3D §7.5.19 Table 7-119, p.73).
 *
 * This answers a DIFFERENT question from @ref tas2563_read_faults'
 * @ref TAS2563_FAULT_TDM_CLOCK -- that bit is a LATCHED history of clock
 * faults, cleared only by @ref tas2563_clear_faults.  It latches on
 * every TDM clock fault regardless of `INT_MASK0[2]`; unmasking that bit
 * via @ref tas2563_configure_fault_pin (#2140) only routes the fault to
 * IRQZ / `AMP_FAULT` as well, it does not change whether the latch sets.
 * This function is an unlatched, always-readable, live snapshot of the
 * detector's current state -- it answers "what is the clock doing right
 * now", not "did a clock fault ever happen".  Neither replaces the
 * other; a caller diagnosing a TDM clock problem wants both.
 *
 * @par Why a live readback matters here.  SLASET3D's TDM Port section
 *   (p.40) states the part "employs a robust clock fault detection
 *   engine that will automatically volume ramp down the playback path
 *   if FSYNC does not match the configured sample rate (AUTO_RATE
 *   enabled) or the ratio of SBCLK to FSYNC is not supported" -- that
 *   same auto-rate detection engine is what populates `FS_RATIO`/
 *   `FS_RATE` here, so this readback reflects what the part is actually
 *   measuring on the wire, not a history of shutdown-causing events.
 *
 * @par The "no valid clock" reset state.  `DSP Mode & TDM_DET` resets to
 *   `7Fh`: `FS_RATIO = Fh` ("Invalid ratio") and `FS_RATE = 7h` ("Error
 *   condition").  That reset value IS the "no valid clock" answer this
 *   function reports as @c clock_valid == false -- a freshly-reset part
 *   with nothing driving SBCLK/FSYNC reads exactly this state, with no
 *   special-casing needed to recognise it.
 *
 * @par Datasheet self-contradiction, on the READ side this time.
 *   The same shape as @ref tas2563_configure_i2s' rate mapping.
 *   §7.4.2 Table 7-23 "PCM Audio Sample Rates" (p.40) and Table 7-24
 *   "PCM SBCLK to FSYNC Ratio" (pp.40-41) disagree with Table 7-119 --
 *   the register's OWN field description -- at the edges of both
 *   fields: Table 7-23 marks `FS_RATE` `000b`/`010b` Reserved where
 *   Table 7-119 gives them real rates (7.35/8 kHz, 22.05/24 kHz); Table
 *   7-24 marks `FS_RATIO` `0h`-`3h` Reserved and `Fh` "Error Condition"
 *   where Table 7-119 decodes `00h`-`03h` as ratios 16/24/32/48 and
 *   `0Fh` specifically as "Invalid ratio".  This function decodes per
 *   Table 7-119, since it is what the silicon reports back on this
 *   exact read; Tables 7-23/7-24 mark those same codes Reserved for
 *   CONFIGURATION -- what @ref tas2563_configure_i2s may legally write
 *   to `SAMP_RATE`, a different field -- which is a different question
 *   from what this read-only register may report having detected.
 *   `0Bh`-`0Eh` is Reserved in both tables and decodes the same as
 *   `0Fh`: @c sbclk_fsync_ratio reads 0, no ratio reported.
 *
 * @param[in]  ctx         Initialised context.
 * @param[out] detect_out  Receives the decoded live state.
 *
 * @return ALP_OK, or the underlying bus status.
 * @retval ALP_ERR_NOT_READY ctx is NULL or not initialised.
 * @retval ALP_ERR_INVAL     @p detect_out is NULL.
 */
alp_status_t tas2563_read_tdm_detect(tas2563_t *ctx, tas2563_tdm_detect_t *detect_out);

/**
 * @brief Clear every latched fault and release IRQ_N.
 *
 * Sets the self-clearing `CLR_INTP_LTCH` bit (bit 2 of `INT & CLK
 * CFG`, 0x30 -- SLASET3D §7.5.43 Table 7-143, p.86; §7.3.12
 * Table 7-11, p.37).  A fault whose cause is still present will
 * simply latch again on the next event.
 *
 * @param[in] ctx  Initialised context.
 *
 * @return ALP_OK, or the underlying bus status.
 * @retval ALP_ERR_NOT_READY ctx is NULL or not initialised.
 */
alp_status_t tas2563_clear_faults(tas2563_t *ctx);

/**
 * @brief Clear latched faults and bring the amp back to
 *        @ref TAS2563_MODE_ACTIVE after a TDM/I2S clock loss.
 *
 * @par Why this exists.  The part enters software shutdown on its own
 *   when any of @ref TAS2563_FAULT_SHUTDOWN_CAUSES latches -- in
 *   particular a TDM clock error (SLASET3D §7.3.12, p.35-36) -- and
 *   nothing in the audio stack re-arms it afterwards.  On the E1M-EVK
 *   (E1M-AEN803 serial 2026W36-0002), both amps were observed to self-transition
 *   `PWR_CTL` from `0Ch` (MODE ACTIVE) to `0Eh` (MODE SHUTDOWN) within
 *   roughly 100 ms of the I2S bit clock stopping -- already `0Eh` at a
 *   +100 ms poll, `0Ch` still at +0 ms -- and to still read `0Eh`
 *   (SHUTDOWN) 3000 ms after @ref alp_audio_out_stop with no restart,
 *   with no self-heal observed at 200/500/1500 ms restart gaps either
 *   (#2146).  The bit clock stops on every deliberate I2S stop path
 *   (`zephyr/drivers/i2s/i2s_dw.c` `tx_stream_disable()` calls
 *   `i2s_clock_disable()`), so a restart after one needs this call to be
 *   heard again.  Since #2149 a mid-playback underrun no longer stops it:
 *   the ISR's underrun exit keeps `CER.CLKEN` set on that one path, so a
 *   write gap alone no longer puts the amps into SHUTDOWN.  Since #2205 an
 *   RX start on the same I2S controller that pre-empts running playback
 *   takes that same keep-clock exit.
 *
 * @par Precondition: the TDM/I2S bit clock and FSYNC must already be
 *   running when this is called -- clearing the latch before the clock
 *   is back lets the same fault re-latch immediately.  With
 *   `<alp/audio.h>`'s @ref alp_audio_out_t, call this AFTER the first
 *   successful write following a start or restart, not right after
 *   @ref alp_audio_out_start itself: since #2132, `alp_audio_out_start()`
 *   with nothing queued only arms a pending start, and the real START
 *   (and the bit clock with it) does not fire until the first write.
 *   Calling this before that first write goes out finds no clock
 *   running and clears a latch that has nothing to keep it clear.
 *
 * @par Ordering contract: mute or shut down the amp before calling
 *   @ref alp_audio_out_stop -- otherwise it falls into the device's own
 *   clock-error shutdown (observed within ~100 ms) instead of a
 *   commanded one -- and after @ref alp_audio_out_start, call this
 *   function only once the first write has succeeded and only while
 *   the stream keeps being fed.  On the E1M-EVK, in three trials where
 *   the probe called @ref tas2563_resume and then stopped the stream
 *   within milliseconds, the maintainer heard three "kicks"; the bench
 *   evidence does not separate a power-up pop from a shutdown-on-clock-
 *   loss transient, so which one caused it is unclear (#2146).
 *
 * Order matters internally, and this function fixes it: it clears the
 * latches via @ref tas2563_clear_faults (the same self-clearing
 * `CLR_INTP_LTCH` bit, `INT & CLK CFG` 0x30 bit 2) before calling
 * @ref tas2563_set_mode with @ref TAS2563_MODE_ACTIVE, not after --
 * clearing after going ACTIVE would leave a shutdown-causing latch
 * from the last clock loss standing, ready to re-trip the part the
 * instant a masked interrupt re-evaluates it.
 *
 * @param[in] ctx  Initialised context.  Not mutated by this call
 *                 itself (only @c bus / @c addr are read to reach the
 *                 device); the parameter is `const` for that reason,
 *                 even though the two calls it forwards to are not.
 *
 * @return ALP_OK, or the underlying bus status from whichever of
 *         @ref tas2563_clear_faults / @ref tas2563_set_mode failed
 *         first.
 * @retval ALP_ERR_NOT_READY ctx is NULL or not initialised.  MODE is
 *                            not written in this case, or in any case
 *                            where the latch clear itself fails --
 *                            @ref tas2563_set_mode is only reached
 *                            once @ref tas2563_clear_faults has
 *                            returned ALP_OK.
 */
alp_status_t tas2563_resume(const tas2563_t *ctx);

/**
 * @brief Replay a tuning register stream into the chip.
 *
 * @warning Calling @ref tas2563_init again on an already-tuned amp
 *   wipes whatever this function loaded -- @ref tas2563_init's
 *   unconditional software reset returns every register to its POR
 *   default, tuning coefficients included.  Reload the tuning after
 *   any re-init, not just the first init.
 *
 * Smart-amp tuning (EQ, DRC, excursion and thermal models) lives in
 * on-chip DSP coefficient pages that TI's PPC3 host tool produces.
 * This function applies such a tuning as an explicit sequence of
 * (book, page, register, value) writes: it tracks the currently
 * selected book and page and only re-selects them when a record
 * changes them, then writes each register with a single-byte write
 * (SLASET3D §7.3.6 Figure 7-6, p.33).  One transaction per register is
 * a choice, not a limit of the part: SLASET3D §7.3.5 "Single-Byte and
 * Multiple-Byte Transfers" (p.32) states that "the register issued
 * then serves as the starting point, and the amount of data
 * subsequently transmitted... determines to how many registers are
 * written."  A bench script wrote a PPC3 block to two real parts with
 * such bursts, and the checksum matched (#2580).  This driver writes
 * single bytes, so a burst of an export must be expanded to one record
 * per register.
 *
 * @par Not included: parsing TI's PPC3 export container.
 *   Converting a PPC3 `.bin`/`.cfg` export into a
 *   @ref tas2563_tuning_reg_t array is a host-side step, not part of
 *   this driver: the export format is a TI tool format, described
 *   nowhere in SLASET3D, and writing a parser for it without a real
 *   export to check against would be guesswork.  Feed this function
 *   an array your build produced from the export.  Per-unit speaker
 *   calibration (measuring each assembled unit's actual speaker
 *   parameters and provisioning a matching tuning) is a separate,
 *   out-of-scope concern this function has no part in either -- it
 *   only replays whatever @ref tas2563_tuning_reg_t array the caller's
 *   provisioning step already produced.
 *
 * @par Cost.  Four bytes of storage per register written.  A large
 *   DSP tuning is thousands of registers, so a big blob is expensive
 *   in flash in this form; a packed encoding with multi-byte
 *   writes is not implemented.
 *
 * @par Write verification.
 *   See @ref tas2563_load_tuning_verified -- this function alone does
 *   not verify.
 *
 * @par Why no host-side checksum.
 *   SLASET3D §7.5.61 (p.93) documents `I2C_CKSUM` as 8 bits, RW,
 *   "updated on writes to other registers on all books and pages,"
 *   but not the algorithm.  Real parts (rev 0x10) do not do what that
 *   sentence says.  Measured: CRC-8, polynomial 0x07, init 0x00, over
 *   the DATA bytes written to book 0x00 only.  Register-address bytes,
 *   PAGE (0x00) writes, BOOK (0x7F on page 0) writes, reads, and data
 *   writes to book 0x8C are not counted.  Books other than 0x00 and 0x8C were
 *   not measured.  A checksum computed here from the same records
 *   could not find a record that was already wrong in the caller's
 *   array, so the expected byte comes from the caller.
 *
 * Book and page are restored to 0 before returning, on both the
 * success and the failure path, because every other function in this
 * driver assumes book 0 / page 0.
 *
 * @param[in]  ctx               Initialised context.
 * @param[in]  records           Tuning records, applied in order.
 * @param[in]  count             Number of records.  Zero is a no-op
 *                               that still returns ALP_OK.
 * @param[out] failed_index_out  On a non-OK return caused by a record,
 *                               receives the index of the offending
 *                               record.  Untouched on ALP_OK.  May be
 *                               NULL.
 *
 * @return ALP_OK, or the underlying bus status.
 * @retval ALP_ERR_NOT_READY ctx is NULL or not initialised.
 * @retval ALP_ERR_INVAL     @p records is NULL with a non-zero
 *                           @p count; or a record targets `PAGE`
 *                           (0x00, on any page) or `BOOK` (0x7F on
 *                           page 0 of any book), which are this
 *                           function's own bookkeeping registers
 *                           (0x7F on another page is a data register
 *                           and is accepted); or
 *                           a record targets one of the driver-owned
 *                           control registers in book 0 / page 0 --
 *                           `SW_RESET` (0x01), `PWR_CTL` (0x02),
 *                           `MISC` (0x32, `IRQZ_POL`), `TG_CFG0`
 *                           (0x3F) or `I2C_CKSUM` (0x7E, a write
 *                           resets the running checksum).  Each of those changes something
 *                           the caller believes it configured, with
 *                           no readback saying so: the operating mode,
 *                           a full register reset mid-load, the
 *                           polarity @ref tas2563_fault_asserted
 *                           assumes, or the tone generator.
 *                           `PB_CFG1` (0x03, `AMP_LEVEL`) is
 *                           deliberately NOT blocked -- output level
 *                           is what a smart-amp tuning is for, and
 *                           blocking it would refuse real PPC3
 *                           exports; use @ref tas2563_set_amp_level
 *                           afterwards instead.
 */
alp_status_t tas2563_load_tuning(tas2563_t                  *ctx,
                                 const tas2563_tuning_reg_t *records,
                                 size_t                      count,
                                 size_t                     *failed_index_out);

/**
 * @brief @ref tas2563_load_tuning plus an `I2C_CKSUM` check of the
 *        book 0x00 writes against a caller-supplied value.
 *
 * Same sequence as Linux `tasdev_load_blk()` (sound/soc/codecs/tas2781-fmwlib.c)
 * and TI's vendor driver: select B0/P0, write 0 to `I2C_CKSUM`
 * (0x7E, SLASET3D §7.5.61 Table 7-161, p.93), replay the records, read
 * 0x7E back, compare with @p expected_cksum.
 *
 * @warning ALP_OK does not prove the whole tuning.  The device counts
 *   only the data bytes written to book 0x00 (see @ref
 *   tas2563_load_tuning).  A wrong or lost write to book 0x8C does not
 *   change 0x7E and is NOT noticed; only a write that the device does
 *   not acknowledge is reported, as a bus error.  A stream without any
 *   book 0x00 record always reads back 0x00.  This driver does not
 *   read other books back, because it has no evidence that their
 *   registers return the written value.
 *
 * @par Which value to pass.
 *   - For a block of a linux-firmware TAS2563 file: `YChkSum` of the
 *     block header, NOT `PChkSum`.  In the one block that was loaded
 *     into real parts, 0x7E was equal to `YChkSum`, and `PChkSum` was
 *     a different value.  Such a block contains bursts: expand each
 *     one to one record per register first, in the same order.
 *   - For your own records: CRC-8, polynomial 0x07, init 0x00, no
 *     reflection, no final XOR, over the `val` bytes of all records
 *     with `book == 0`, in array order.  Leave out every other record.
 *
 * @par Retry contract.  A mismatch returns ALP_ERR_IO with
 *   @p failed_index_out == @p count and the readback in
 *   @p cksum_read_out.  The caller retries the whole call -- Linux and
 *   TI's driver do up to 6 attempts with a 2 ms pause; no retry is done
 *   here.  Bus errors return their own status without touching
 *   @p cksum_read_out; a bus error on the 0x7E reset or readback sets
 *   @p failed_index_out to SIZE_MAX, so a mismatch (index == @p count)
 *   is never confused with a bus failure.
 *
 * @note Bench result (real TAS2563, rev 0x10): a wrong expected value
 *   gives ALP_ERR_IO with the correct @p failed_index_out; a correct one
 *   gives ALP_OK.  That run used short book 0x00 streams.  The rule for
 *   other books comes from one complete PPC3 program block (4717 data
 *   bytes to book 0x00, 5196 to book 0x8C), written to two parts by a
 *   bench script: both read back the CRC-8 of the book 0x00 bytes.
 *
 * @param[in]  ctx               Initialised context.
 * @param[in]  records           Tuning records (same rules as @ref
 *                               tas2563_load_tuning; a record writing
 *                               B0/P0/0x7E is rejected).
 * @param[in]  count             Number of records.  Zero is a no-op
 *                               returning ALP_OK without a check.
 * @param[in]  expected_cksum    Expected `I2C_CKSUM` of the book 0x00
 *                               writes ("Which value to pass" above).
 * @param[out] failed_index_out  Offending record index on a record
 *                               error; @p count on a checksum mismatch;
 *                               SIZE_MAX on a bus error at the 0x7E
 *                               reset or readback.  May be NULL.
 * @param[out] cksum_read_out    Receives the value read from 0x7E once
 *                               the readback succeeds.  May be NULL.
 *
 * @retval ALP_OK            Every write was acknowledged, and the
 *                           checksum of the book 0x00 writes matched.
 * @retval ALP_ERR_IO        Checksum mismatch (see above) or bus error.
 * @retval ALP_ERR_NOT_READY ctx is NULL or not initialised.
 * @retval ALP_ERR_INVAL     As @ref tas2563_load_tuning.
 */
alp_status_t tas2563_load_tuning_verified(tas2563_t                  *ctx,
                                          const tas2563_tuning_reg_t *records,
                                          size_t                      count,
                                          uint8_t                     expected_cksum,
                                          size_t                     *failed_index_out,
                                          uint8_t                    *cksum_read_out);

/**
 * @brief Report whether a tuning (RAM) program or ROM mode is active.
 *
 * Read-only: reads B0/P1/0x02 and returns bit 5 (`0x20`) in
 * @p tuning_out; `0x00` = ROM mode.  The register is NOT in SLASET3D.
 * It comes from a TI E2E answer (thread URL still to be recorded;
 * unverified) and from the first write of every PPC3 program block in
 * linux-firmware (`0x20`).  Measured on two real parts: `0x00` after a
 * software reset, `0x20` after a complete PPC3 program block.
 * That `0x00` means ROM mode rests on the E2E answer alone.
 * Switching modes is deliberately not offered: TI's SLAA954 §3.5
 * requires HW+SW reset and a full program reload to leave tuning mode.
 * @ref tas2563_init always does the software reset.  Leaving tuning
 * mode by a write to this register was not tested.
 * Restores page 0 before returning.
 *
 * @param[in]  ctx         Initialised context.
 * @param[out] tuning_out  true = tuning/RAM program, false = ROM mode.
 *
 * @retval ALP_OK            @p tuning_out written.
 * @retval ALP_ERR_NOT_READY ctx is NULL or not initialised.
 * @retval ALP_ERR_INVAL     @p tuning_out is NULL.
 */
alp_status_t tas2563_read_tuning_mode(tas2563_t *ctx, bool *tuning_out);

/**
 * @brief Release the driver context.  Drops SD_N before returning.
 *
 * When no SD_N pin was supplied there is no hardware line to drop, so
 * deinit falls back to writing software shutdown instead of leaving a
 * possibly-active amplifier behind.
 *
 * @warning If this instance's @p sd_n net is shared with another amp
 *   (see "Shared SD_N / IRQZ nets" above), this also puts THAT amp
 *   into hardware shutdown -- do not call with a shared @p sd_n while
 *   another instance on the same net needs to keep running.
 */
void tas2563_deinit(tas2563_t *ctx);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* ALP_CHIPS_TAS2563_H */
