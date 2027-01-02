/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * TI TAS2563 smart Class-D speaker amp driver.  See
 * <alp/chips/tas2563.h> for the public API.
 *
 * Every register address, bit position and reset value below cites
 * TI SLASET3D ("TAS2563 6.1W Boosted Class-D Audio Amplifier With
 * Integrated DSP and IV Sense", April 2019, revised January 2024).
 * Section/table/page numbers are that revision's.  The header's
 * "Verification status" says which parts have run on silicon.
 */

#include <string.h>

#include "alp/chips/tas2563.h"

/* Register map, book 0 / page 0 -- SLASET3D §7.5.1 "Register Summary
 * Table Page=0x00", p.64-65. */
#define TAS2563_REG_PAGE      0x00u /* Device page          (§7.5.2,  p.65). */
#define TAS2563_REG_SW_RESET  0x01u /* Software reset       (§7.5.3,  p.65). */
#define TAS2563_REG_PWR_CTL   0x02u /* Power control        (§7.5.4,  p.65). */
#define TAS2563_REG_PB_CFG1   0x03u /* Playback config 1    (§7.5.5,  p.66). */
#define TAS2563_REG_MISC_CFG1 0x04u /* Misc configuration 1 (§7.5.6,  p.67). */
#define TAS2563_REG_TDM_CFG0  0x06u /* TDM configuration 0  (§7.5.8,  p.68). */
#define TAS2563_REG_TDM_CFG1  0x07u /* TDM configuration 1  (§7.5.9,  p.69). */
#define TAS2563_REG_TDM_CFG2  0x08u /* TDM configuration 2  (§7.5.10, p.69). */
#define TAS2563_REG_TDM_CFG5  0x0Bu /* TDM TX V-sense slot  (§7.5.13, p.71). */
#define TAS2563_REG_TDM_CFG6  0x0Cu /* TDM TX I-sense slot  (§7.5.14, p.71). */
#define TAS2563_REG_TDM_DET   0x11u /* DSP Mode & TDM_DET, RO (§7.5.19, p.73). */
#define TAS2563_REG_INT_MASK0 0x1Au /* Interrupt mask 0     (§7.5.28, p.77). */
#define TAS2563_REG_INT_LTCH0 0x24u /* Latched interrupts 0 (§7.5.36, p.82). */
#define TAS2563_REG_INT_LTCH1 0x25u /* Latched interrupts 1 (§7.5.37, p.83). */
#define TAS2563_REG_INT_LTCH3 0x26u /* Latched interrupts 2 (§7.5.38, p.84). */
#define TAS2563_REG_INT_LTCH4 0x27u /* Latched interrupts 3 (§7.5.39, p.84). */
#define TAS2563_REG_INT_CLK   0x30u /* INT & CLK CFG        (§7.5.43, p.86). */
#define TAS2563_REG_MISC      0x32u /* IRQZ pin polarity    (§7.5.45, p.87). */
#define TAS2563_REG_TG_CFG0   0x3Fu /* Tone generator       (§7.5.50, p.89). */
#define TAS2563_REG_REVID     0x7Du /* Revision + PG ID, RO (§7.5.60, p.93). */
#define TAS2563_REG_I2C_CKSUM 0x7Eu /* B0/P0 I2C checksum, RW (§7.5.61 Table 7-161, p.93). */

/* B0 / P1 / 0x02: ROM vs tuning program select.  NOT in SLASET3D -- the
 * source is a TI E2E answer (unverified, thread not yet cited) plus
 * the first write of every PPC3 program block (0x20).  Read-only here. */
#define TAS2563_PAGE_APP_MODE       1u
#define TAS2563_REG_APP_MODE        0x02u
#define TAS2563_APP_MODE_TUNING_BIT 0x20u
#define TAS2563_REG_BOOK            0x7Fu /* Device book          (§7.5.62, p.94). */

/* PWR_CTL (0x02) fields -- §7.5.4 Table 7-104, p.66.  MODE is bits
 * 1..0 ONLY; bit 2 is VSNS_PD and bit 3 is ISNS_PD, so a mode change
 * must not reach past 0x03 or it silently powers the IV-sense blocks
 * up or down as a side effect. */
#define TAS2563_PWR_CTL_MODE_MASK 0x03u
#define TAS2563_PWR_CTL_SENSE_PD  0x0Cu /* ISNS_PD (bit 3) | VSNS_PD (bit 2). */

/* PB_CFG1 (0x03) -- §7.5.5 Table 7-105, p.66-67.  AMP_LEVEL is bits
 * 5..1, reset 10h = 16.0 dBV (8.92 Vpk).  The table enumerates 01h
 * (8.5 dBV / 3.76 Vpk) through 1Ch (22 dBV / 17.8 Vpk) in 0.5 dBV
 * steps and marks 1Dh-1Fh Reserved; 00h is not listed at all. */
#define TAS2563_PB_CFG1_AMP_LEVEL_MASK  0x3Eu
#define TAS2563_PB_CFG1_AMP_LEVEL_SHIFT 1u

/* MISC_CFG1 (0x04) -- §7.5.6 Table 7-106, p.68.  IRQZ_PU is bit 3,
 * reset 0h (internal 20 kOhm pull-up disabled; §7.3.12 Figure 7-10,
 * p.36 and Table 7-12, p.37). */
#define TAS2563_MISC_CFG1_IRQZ_PU 0x08u

/* TDM_CFG0 (0x06) -- §7.5.8 Table 7-108, p.69.  SAMP_RATE is bits
 * 3..1; AUTO_RATE (bit 4), RAMP_RATE (bit 5) and CLASSD_SYNC (bit 6)
 * are deliberately left at their reset values. */
#define TAS2563_TDM_CFG0_SAMP_RATE_MASK  0x0Eu
#define TAS2563_TDM_CFG0_SAMP_RATE_SHIFT 1u

/* TDM_CFG1 (0x07) -- §7.5.9 Table 7-109, p.69.  RX_JUSTIFY bit 6,
 * RX_OFFSET bits 5..1, RX_EDGE bit 0 (left at reset: rising edge). */
#define TAS2563_TDM_CFG1_RX_JUSTIFY       0x40u
#define TAS2563_TDM_CFG1_RX_OFFSET_SHIFT  1u
#define TAS2563_TDM_CFG1_RX_FRAMING_FIELD 0x7Eu /* RX_JUSTIFY | RX_OFFSET. */

/* TDM_CFG2 (0x08) -- §7.5.10 Table 7-110, p.70.  RX_SCFG bits 5..4,
 * RX_WLEN bits 3..2, RX_SLEN bits 1..0.  IVMON_LEN (bits 7..6) is
 * left at its reset value 01b = 16 bits. */
#define TAS2563_TDM_CFG2_RX_FIELDS  0x3Fu
#define TAS2563_TDM_CFG2_SCFG_SHIFT 4u
#define TAS2563_TDM_CFG2_WLEN_SHIFT 2u
#define TAS2563_TDM_CFG2_SLEN_SHIFT 0u

/* TDM_CFG5 (0x0B) / TDM_CFG6 (0x0C) -- §7.5.13 Table 7-113 and
 * §7.5.14 Table 7-114, p.71.  Bit 6 is the per-measurement transmit
 * enable, bits 5..0 the transmit time slot. */
#define TAS2563_TDM_SENSE_TX        0x40u
#define TAS2563_TDM_SENSE_SLOT_MASK 0x3Fu
#define TAS2563_TDM_SENSE_FIELD     0x7Fu /* TX enable | slot. */

/* DSP Mode & TDM_DET (0x11), read-only -- §7.5.19 Table 7-119, p.73.
 * FS_RATIO is bits 6..3 (detected SBCLK:FSYNC ratio), FS_RATE is bits
 * 2..0 (detected TDM sample rate); bit 7 is reserved.  Reset value
 * 7Fh is itself "no valid clock has ever been detected": FS_RATIO =
 * Fh ("Invalid ratio") and FS_RATE = 7h ("Error condition").
 *
 * §7.4.2 Table 7-23 "PCM Audio Sample Rates" (p.40) and Table 7-24
 * "PCM SBCLK to FSYNC Ratio" (pp.40-41) DISAGREE with this register's
 * own field table (Table 7-119) at the edges of both fields: Table
 * 7-23 marks FS_RATE 000b/010b Reserved where Table 7-119 gives them
 * real rates -- the same contradiction samp_rate_code() above follows
 * Table 7-108 through for the write side; Table 7-24 marks FS_RATIO
 * 0h-3h Reserved and Fh "Error Condition" where Table 7-119 decodes
 * 00h-03h as ratios 16/24/32/48 and 0Fh specifically as "Invalid
 * ratio".  tas2563_read_tdm_detect() decodes per Table 7-119, the
 * register's OWN field description -- what the silicon reports back on
 * this exact read -- rather than picking a table silently; Tables
 * 7-23/7-24 mark those same codes Reserved for CONFIGURATION (what
 * tas2563_configure_i2s() may legally write to SAMP_RATE, a different
 * field), which is a different question from what this read-only
 * register may report having detected.  0Bh-0Eh is Reserved in both
 * tables and decodes the same as 0Fh: no ratio reported. */
#define TAS2563_TDM_DET_FS_RATIO_MASK    0x78u
#define TAS2563_TDM_DET_FS_RATIO_SHIFT   3u
#define TAS2563_TDM_DET_FS_RATE_MASK     0x07u
#define TAS2563_TDM_DET_FS_RATE_SHIFT    0u
#define TAS2563_TDM_DET_FS_RATIO_INVALID 0x0Fu /* Table 7-119: "Invalid ratio". */
#define TAS2563_TDM_DET_FS_RATE_ERROR    0x07u /* Table 7-119: "Error condition". */

/* INT_MASK0 (0x1A) -- §7.5.28, p.77.  Reset value FCh (1111 1100b):
 * bits 1..0 (OVER_CURRENT/OVER_TEMP) are already 0 = unmasked, bit 2
 * (TDM clock error, aligned with INT_LTCH0[2] / TAS2563_FAULT_TDM_CLOCK,
 * §7.5.36 p.82) is 1 = masked.  0 unmasks a bit. */
#define TAS2563_INT_MASK0_TDM_CLOCK 0x04u

/* INT & CLK CFG (0x30) -- §7.5.43 Table 7-143, p.86.  CLR_INTP_LTCH
 * is the self-clearing bit 2 (§7.3.12 Table 7-11, p.37);
 * IRQZ_PIN_CFG is bits 1..0, 01b = assert on unmasked LATCHED
 * interrupts (§7.3.12 Table 7-14, p.37). */
#define TAS2563_INT_CLK_CLR_LTCH      0x04u
#define TAS2563_INT_CLK_PIN_CFG_MASK  0x03u
#define TAS2563_INT_CLK_PIN_CFG_LATCH 0x01u

/* A page holds 128 registers and the device map is book/page paged --
 * §7.3.10 "Register Organization", p.34.  0x00 is PAGE
 * on every page, so a tuning stream may not carry it.  0x7F is BOOK on
 * page 0 only (§7.5.62, p.94); on every other page it is a data
 * register, and real PPC3 blocks write it (#2580). */
#define TAS2563_TUNING_REG_MIN 0x01u
#define TAS2563_TUNING_REG_MAX 0x7Fu

static alp_status_t reg_read(tas2563_t *ctx, uint8_t reg, uint8_t *val_out)
{
	return alp_i2c_write_read(ctx->bus, ctx->addr, &reg, 1, val_out, 1);
}

static alp_status_t reg_write(tas2563_t *ctx, uint8_t reg, uint8_t val)
{
	uint8_t buf[2] = { reg, val };
	return alp_i2c_write(ctx->bus, ctx->addr, buf, sizeof(buf));
}

/* Read-modify-write of the bits in @p mask.  Every configuration
 * register this driver touches shares a byte with reserved bits or
 * with fields another function owns, so a blind write is never
 * correct here. */
static alp_status_t reg_update(tas2563_t *ctx, uint8_t reg, uint8_t mask, uint8_t val)
{
	uint8_t      cur = 0;
	alp_status_t s   = reg_read(ctx, reg, &cur);
	if (s != ALP_OK) return s;
	return reg_write(ctx, reg, (uint8_t)((cur & (uint8_t)~mask) | (val & mask)));
}

static alp_status_t select_page(tas2563_t *ctx, uint8_t page)
{
	return reg_write(ctx, TAS2563_REG_PAGE, page);
}

/* Point the device back at book 0 / page 0, the map every other
 * function in this driver addresses.  BOOK lives at page 0
 * (§7.5.62, p.94), so the page write has to come first. */
static alp_status_t select_book0_page0(tas2563_t *ctx)
{
	alp_status_t s = select_page(ctx, 0);
	if (s != ALP_OK) return s;
	return reg_write(ctx, TAS2563_REG_BOOK, 0);
}

/* Table 7-3: only the four AD0/SPICLK strap options identify a real,
 * individually-addressable chip.  TAS2563_I2C_ADDR_BROADCAST (0x48) is
 * deliberately excluded here -- not because these ops only read (they
 * don't: select_page(), called by every function below, WRITEs the page
 * register first, and set_mode() ends on a write too), but because 0x48
 * does not pin down exactly one physical chip the way a strap address
 * does.  Whatever answers a transaction at 0x48 -- every TAS2563 on the
 * bus, an unrelated device strapped there by coincidence (a real EVK
 * pre-respin had an INA236 there, #1846), or nothing -- is undefined
 * from this per-instance context's point of view, for a write as much
 * as for a read.
 *
 * This is the ONLY place addr is validated: tas2563_init() calls it
 * before ctx->addr is ever assigned (below), and every other
 * bus-touching function (read_revision, set_mode) gates on
 * ctx->initialised rather than re-checking the address -- that flag is
 * set true only after this check has already passed, so excluding 0x48
 * here is sufficient for the whole life of the context.
 *
 * A future group-write helper that targets every chip on the bus at
 * once BY DESIGN (e.g. a synchronized MODE_CTRL broadcast across a
 * stereo pair) is free to accept TAS2563_I2C_ADDR_BROADCAST on its own
 * terms -- this per-instance, single-chip context must not. */
static bool addr_is_valid(uint8_t addr)
{
	return addr >= TAS2563_I2C_ADDR_GND_DIRECT && addr <= TAS2563_I2C_ADDR_VDD_DIRECT;
}

alp_status_t tas2563_init(tas2563_t *ctx, alp_i2c_t *bus, uint8_t addr_7bit, alp_gpio_t *sd_n)
{
	if (ctx == NULL || bus == NULL) return ALP_ERR_INVAL;
	if (!addr_is_valid(addr_7bit)) return ALP_ERR_INVAL;
	memset(ctx, 0, sizeof(*ctx));
	ctx->bus  = bus;
	ctx->addr = addr_7bit;
	ctx->sd_n = sd_n;

	/* If we own the SD_N pin, drive it high to RELEASE hardware
	 * shutdown.  If sd_n == NULL the caller is managing that line
	 * elsewhere (or it's tied permanently asserted on the board).
	 *
	 * Write BEFORE configure, THEN write again after: on the AEN801 EVK,
	 * SD_N is gpio5, a `snps,designware-gpio` (`zephyr/dts/alif/
	 * ensemble_e8_peripherals.dtsi`).  Its `dw_pin_config()`
	 * (`drivers/gpio/gpio_dw.c`) switches direction to output FIRST and
	 * only touches the data register for `GPIO_OUTPUT_INIT_HIGH`/`_LOW`
	 * -- `ALP_GPIO_OUTPUT` alone carries neither flag (see
	 * `_to_gpio_flags()`, `src/backends/gpio/zephyr_drv.c`), so
	 * configuring before writing at all would switch direction to
	 * output while the data register still held its reset-time level
	 * (not verified as 0 on this board's actual AE822 silicon -- the
	 * DesignWare IP's data-register reset value is a synthesis
	 * parameter; the fix below does not depend on which it is), driving
	 * an unplanned pulse onto SD_N -- a net shared with U28 on this
	 * board (see "Shared SD_N / IRQZ nets" above) -- for however long
	 * the two calls take.  The first write, before configure, closes
	 * that glitch window on real gpio_dw silicon: `alp_gpio_write()` has
	 * no dependency on the pin already being configured
	 * (`src/gpio_dispatch.c` gates only on the handle's open/closed
	 * lifecycle), and `gpio_dw_port_set_bits_raw()` writes the data
	 * register unconditionally, independent of direction -- but ONLY if
	 * sd_n is declared GPIO_ACTIVE_HIGH (see
	 * include/alp/chips/tas2563.h's "sd_n must be declared
	 * GPIO_ACTIVE_HIGH" note; no in-tree board passes a non-NULL sd_n
	 * today, so this precondition is currently unexercised, not
	 * unverified-and-live).  It is NOT sufficient by itself on every
	 * backend, though: Zephyr's `gpio_emul` (native_sim, this test
	 * suite) masks `port_set_bits_raw()`'s write against the pins
	 * CURRENTLY configured as output, so a write issued before
	 * configure is silently dropped there IF the pin is not already
	 * configured as output from an earlier state (rather than
	 * redundant, as on gpio_dw) -- the opposite failure mode, and one
	 * this fake's shared per-device state makes order-dependent across
	 * test cases (see test_tas2563_init_writes_sd_n_before_configuring_it,
	 * tests/zephyr/chips/src/test_audio.c, which pre-arms the pin so the
	 * drop is guaranteed rather than incidental).  The
	 * second write, after configure, is what makes the final state
	 * correct on backends like that one; it costs one redundant
	 * register write on gpio_dw, where the first write already landed.
	 * Verified against the Zephyr/DesignWare and gpio_emul backends
	 * only: the sw_fallback and testing GPIO backends have no real pin
	 * to glitch either way, but the CC3501E GPIO proxy's behaviour on a
	 * write before its remote side has ever been configured is
	 * UNVERIFIED. */
	if (sd_n != NULL) {
		alp_status_t s = alp_gpio_write(sd_n, true); /* AMP.ENABLE high -> release HW shutdown */
		if (s != ALP_OK) return s;
		s = alp_gpio_configure(sd_n, ALP_GPIO_OUTPUT, ALP_GPIO_PULL_NONE);
		if (s != ALP_OK) return s;
		s = alp_gpio_write(sd_n, true); /* re-assert: see the write-before-configure note above */
		if (s != ALP_OK) return s;
		/* SLASET3D §7.3.11.1 / §9.2: I2C is disabled in Hardware
		 * Shutdown, and SDZ needs TAS2563_RESET_SETTLE_US to settle
		 * (OTP load) before the first I2C access below.  This only
		 * RELEASES shutdown -- if SDZ was already high (R138's
		 * pull-up, or a warm restart that never asserted it), no
		 * hardware reset actually happens on this path; performing an
		 * actual hardware reset (an explicit low pulse) is the
		 * caller's job, not this function's -- see "Shared SD_N /
		 * IRQZ nets" above for why this function must not pulse a pin
		 * it may share with another amp. */
		alp_delay_us(TAS2563_RESET_SETTLE_US);
	}

	/* Select book 0 / page 0 first: BOOK survives software shutdown
	 * (§7.3.11.2, p.34) -- Hardware Shutdown, unlike software shutdown,
	 * loses every register (§7.3.11.1, p.34) -- so a device left
	 * mid-tuning by previous firmware and then only ever software-shut
	 * down could have BOOK non-zero, and SW_RESET (like every other
	 * control register this driver touches) only lives at book 0 /
	 * page 0. */
	alp_status_t s = select_book0_page0(ctx);
	if (s != ALP_OK) return s;

	/* Software reset (SLASET3D §7.5.3, p.65): bit 0 of SW_RESET,
	 * self-clearing, resets every register to its POR default.  SLAA954
	 * "TAS2563 End System Integration Guide" §3.1 Case 1 recommends a
	 * software reset before initialization, for reliable operation (its
	 * hardware-reset recommendation is the caller's job -- see the
	 * sd_n branch above, which only RELEASES shutdown, not a reset).
	 * This runs before anything else init configures, since it wipes
	 * whatever came before it -- including, incidentally, PAGE/BOOK
	 * back to 0, which is already where the select above left them.
	 * SLASET3D does not call out any special ACK behaviour for this
	 * write; it is a normal single-byte write like every other one in
	 * this driver.  §9.2's 100 us OTP-load floor applies here exactly
	 * as it does after a hardware reset. */
	s = reg_write(ctx, TAS2563_REG_SW_RESET, 0x01u);
	if (s != ALP_OK) return s;
	alp_delay_us(TAS2563_RESET_SETTLE_US);

	/* I2C connectivity probe via REVID on BOOK 0 / PAGE 0. */
	uint8_t rev = 0;
	s           = reg_read(ctx, TAS2563_REG_REVID, &rev);
	if (s != ALP_OK) return s;

	/* Park the amplifier in software shutdown before handing the
	 * context back.  The software reset above already restores PWR_CTL
	 * to its POR default (Eh, MODE = 10b -- §7.5.4 Table 7-104, p.66),
	 * so this write is redundant on every path that reaches it today --
	 * kept anyway as an explicit, cheap statement of the state this
	 * function hands back, in case a future change ever makes the reset
	 * above conditional again. */
	s = reg_update(ctx, TAS2563_REG_PWR_CTL, TAS2563_PWR_CTL_MODE_MASK, TAS2563_MODE_SHUTDOWN);
	if (s != ALP_OK) return s;

	ctx->initialised = true;
	return ALP_OK;
}

alp_status_t tas2563_read_revision(tas2563_t *ctx, uint8_t *rev_out)
{
	if (ctx == NULL || !ctx->initialised) return ALP_ERR_NOT_READY;
	if (rev_out == NULL) return ALP_ERR_INVAL;
	alp_status_t s = select_page(ctx, 0);
	if (s != ALP_OK) return s;
	return reg_read(ctx, TAS2563_REG_REVID, rev_out);
}

alp_status_t tas2563_set_mode(tas2563_t *ctx, tas2563_mode_t mode)
{
	if (ctx == NULL || !ctx->initialised) return ALP_ERR_NOT_READY;
	/* Refuse anything outside the three modelled encodings.  The
	 * fourth documented value, MODE = 11b, runs load diagnostics
	 * into the speaker terminals and then leaves the device ACTIVE
	 * (§7.3.11.5, p.35) -- not somewhere a stray integer should be
	 * able to put a 10 W amplifier. */
	if (mode != TAS2563_MODE_ACTIVE && mode != TAS2563_MODE_MUTE && mode != TAS2563_MODE_SHUTDOWN) {
		return ALP_ERR_INVAL;
	}
	alp_status_t s = select_page(ctx, 0);
	if (s != ALP_OK) return s;
	return reg_update(ctx, TAS2563_REG_PWR_CTL, TAS2563_PWR_CTL_MODE_MASK, (uint8_t)mode);
}

alp_status_t tas2563_set_hw_enable(tas2563_t *ctx, bool enable)
{
	if (ctx == NULL || !ctx->initialised) return ALP_ERR_NOT_READY;
	if (ctx->sd_n == NULL) return ALP_ERR_NOSUPPORT;
	return alp_gpio_write(ctx->sd_n, enable);
}

alp_status_t tas2563_set_amp_level(tas2563_t *ctx, uint8_t level_code)
{
	if (ctx == NULL || !ctx->initialised) return ALP_ERR_NOT_READY;
	/* Table 7-105 (p.67) enumerates 01h..1Ch and marks 1Dh-1Fh
	 * Reserved; 00h is not listed at all.  Both ends are refused
	 * rather than written -- an unlisted code on a Class-D output
	 * stage is not something to find out about through a speaker. */
	if (level_code < TAS2563_AMP_LEVEL_MIN || level_code > TAS2563_AMP_LEVEL_MAX) {
		return ALP_ERR_OUT_OF_RANGE;
	}
	alp_status_t s = select_page(ctx, 0);
	if (s != ALP_OK) return s;
	return reg_update(ctx,
	                  TAS2563_REG_PB_CFG1,
	                  TAS2563_PB_CFG1_AMP_LEVEL_MASK,
	                  (uint8_t)(level_code << TAS2563_PB_CFG1_AMP_LEVEL_SHIFT));
}

/* ------------------------------------------------------------------ */
/* I2S / TDM receive configuration                                     */
/* ------------------------------------------------------------------ */

/* SAMP_RATE[2:0] -- §7.5.8 Table 7-108, p.69.  Each encoding covers
 * one 44.1 kHz rate and one 48 kHz rate; which of the pair is running
 * is a clock fact, not a register fact, so both map to the same code.
 *
 * SLASET3D CONTRADICTS ITSELF ON TWO OF THESE CODES, and this driver
 * follows the register field table.  §7.4.2 Table 7-23 "PCM Audio
 * Sample Rates" (p.40) marks 000b and 010b Reserved, while §7.5.8
 * Table 7-108 (p.69) -- the field description for the very bits being
 * written -- lists them as 7.35/8 kHz and 22.05/24 kHz.  A third
 * source, §1 "Features" (p.1), advertises "8kHz to 96kHz Sample
 * Rates", which backs 000b; NOTHING outside Table 7-108 backs 010b.
 * Both are still emitted rather than refused: picking a side on a
 * datasheet self-contradiction with no silicon to measure would be a
 * guess either way, and refusing a rate the field table documents is
 * the more surprising of the two guesses.  A caller who cares should
 * read back FS_RATE (§7.5.19, p.73) once there is hardware -- it
 * reports what the part actually detected.
 *
 * Two more facts from Table 7-23 and its surrounding text (p.40) that
 * do not change the mapping but do change what a caller should
 * expect: 110b (176.4/192 kHz) is annotated "supported only by QFN
 * device package" -- the fitted TAS2563RPP is the QFN, so it applies
 * here, but a DSBGA build would not have it -- and 192 kHz is
 * internally down-sampled to 96 kHz, so content above 40 kHz must not
 * be applied at that rate or it aliases. */
static alp_status_t samp_rate_code(uint32_t hz, uint8_t *code_out)
{
	switch (hz) {
	case 7350u:
	case 8000u:
		*code_out = 0u;
		return ALP_OK;
	case 14700u:
	case 16000u:
		*code_out = 1u;
		return ALP_OK;
	case 22050u:
	case 24000u:
		*code_out = 2u;
		return ALP_OK;
	case 29400u:
	case 32000u:
		*code_out = 3u;
		return ALP_OK;
	case 44100u:
	case 48000u:
		*code_out = 4u;
		return ALP_OK;
	case 88200u:
	case 96000u:
		*code_out = 5u;
		return ALP_OK;
	case 176400u:
	case 192000u:
		*code_out = 6u;
		return ALP_OK;
	default:
		return ALP_ERR_OUT_OF_RANGE;
	}
}

/* RX_WLEN[1:0] and RX_SLEN[1:0] -- §7.5.10 Table 7-110, p.70.
 *
 * Slot length is NOT simply word length.  SLASET3D §7.4.2 "TDM Port"
 * (p.39) states outright: "The device supports 2 time slots at 32
 * bits in width and 4 or 8 time slots at 16, 24 or 32 bits in width."
 * A 2-slot frame has exactly ONE legal slot width, 32 bits, no matter
 * how narrow the WORD inside it is (the word sits left-justified
 * within the slot by default, RX_JUSTIFY, §7.5.9).  This is not
 * academic for `channels == 2`: the Alif DW I2S3 peripheral
 * (zephyr/drivers/i2s/i2s_dw.c) hardcodes a 32-cycle word-select
 * length (`.cfg.wss_len = WSS_LEN`) and derives its bit clock as
 * `sclk = 2 * 32 * sample_rate` -- SBCLK/FSYNC is always 64, a 2-slot
 * frame, independent of @ref alp_i2s_config_t.word_bits.  Mapping a
 * 16-bit word to a 16-bit slot there (the old word-equals-slot rule)
 * put `RX_SLOT_R` (TDM_CFG3 reset `10h`, §7.5.11) on the PADDING half
 * of a 64-bit frame, not the actual right-channel word.  (The Alif
 * I2S3 bit-clock divider this depends on is itself BENCH-UNVERIFIED --
 * see i2s_dw.c's own alp-sdk comment on `clock_control_set_rate` -- so
 * the SBCLK/FSYNC ratio actually achieved on real silicon has not been
 * measured either; this fix corrects the register programming for the
 * ratio the driver source says it configures.)
 *
 * For any other channel count, §7.4.2 allows 16/24/32-bit slots at
 * every word width (4- or 8-slot TDM), so word-equals-slot stays the
 * default there.  This driver has no host bus that has ever opened
 * more than 2 channels, so `channels == 2` is the narrowest rule that
 * fixes the one case this driver actually exercises, not a general
 * TDM slot-width policy for frame widths nothing here uses yet.
 *
 * Table 7-110 also encodes 20-bit words (RX_WLEN = 01b).  It is
 * deliberately NOT mapped here: <alp/i2s.h> documents
 * alp_i2s_config_t.word_bits as 16/24/32, so no host bus this
 * function is paired with can be opened at 20 bits, and a mapping
 * that cannot be reached through the real API is a mapping that
 * cannot be tested.  20-bit lands in the ALP_ERR_OUT_OF_RANGE arm
 * with every other unencodable width. */
static alp_status_t
word_len_codes(uint8_t bits, uint8_t channels, uint8_t *wlen_out, uint8_t *slen_out)
{
	switch (bits) {
	case 16u:
		*wlen_out = 0u;
		break;
	case 24u:
		*wlen_out = 2u;
		break;
	case 32u:
		*wlen_out = 3u;
		break;
	default:
		return ALP_ERR_OUT_OF_RANGE;
	}

	if (channels == 2u) {
		*slen_out = 2u; /* 32-bit slot: the only one a 2-slot frame supports. */
		return ALP_OK;
	}

	switch (bits) {
	case 16u:
		*slen_out = 0u;
		return ALP_OK;
	case 24u:
		*slen_out = 1u;
		return ALP_OK;
	default:
		*slen_out = 2u; /* 32u, already validated above. */
		return ALP_OK;
	}
}

alp_status_t tas2563_configure_i2s(tas2563_t              *ctx,
                                   const alp_i2s_config_t *host_cfg,
                                   tas2563_rx_channel_t    channel)
{
	if (ctx == NULL || !ctx->initialised) return ALP_ERR_NOT_READY;
	if (host_cfg == NULL) return ALP_ERR_INVAL;
	if (channel != TAS2563_RX_SLOT_FROM_ADDR && channel != TAS2563_RX_LEFT &&
	    channel != TAS2563_RX_RIGHT && channel != TAS2563_RX_DOWNMIX) {
		return ALP_ERR_INVAL;
	}

	/* RX_OFFSET / RX_JUSTIFY -- fields defined in §7.5.9 Table 7-109
	 * (p.69), but the OFFSET VALUES come from §7.4.2 (p.41), which
	 * states the mapping outright: RX_OFFSET is "typically set to a
	 * value of 0 for Left Justified format and 1 for an I2S format".
	 * That sentence is the source for the two offsets below; the
	 * table only says what the field means.
	 *
	 * RX_JUSTIFY selects justification WITHIN the slot (0 = left,
	 * 1 = right, Table 7-109), which is the whole difference between
	 * left- and right-justified framing; both share the frame start,
	 * so right-justified takes the same zero offset as left.  That
	 * last step is DERIVED -- p.41's sentence covers only I2S and
	 * Left Justified -- and is the one framing value here not read
	 * off a table. */
	uint8_t rx_framing;
	switch (host_cfg->format) {
	case ALP_I2S_FMT_I2S:
		rx_framing = 1u << TAS2563_TDM_CFG1_RX_OFFSET_SHIFT;
		break;
	case ALP_I2S_FMT_LEFT_JUSTIFIED:
		rx_framing = 0u;
		break;
	case ALP_I2S_FMT_RIGHT_JUSTIFIED:
		rx_framing = TAS2563_TDM_CFG1_RX_JUSTIFY;
		break;
	default:
		/* ALP_I2S_FMT_PCM_SHORT / _PCM_LONG: TDM_CFG1 has no
		 * field that expresses a short- or long-frame-sync PCM
		 * frame, so there is nothing to write.  Refused rather
		 * than silently framed as I2S. */
		return ALP_ERR_NOSUPPORT;
	}

	uint8_t      rate_code = 0;
	alp_status_t s         = samp_rate_code(host_cfg->sample_rate_hz, &rate_code);
	if (s != ALP_OK) return s;

	uint8_t wlen = 0, slen = 0;
	s = word_len_codes(host_cfg->word_bits, host_cfg->channels, &wlen, &slen);
	if (s != ALP_OK) return s;

	s = select_page(ctx, 0);
	if (s != ALP_OK) return s;

	s = reg_update(ctx,
	               TAS2563_REG_TDM_CFG0,
	               TAS2563_TDM_CFG0_SAMP_RATE_MASK,
	               (uint8_t)(rate_code << TAS2563_TDM_CFG0_SAMP_RATE_SHIFT));
	if (s != ALP_OK) return s;

	s = reg_update(ctx, TAS2563_REG_TDM_CFG1, TAS2563_TDM_CFG1_RX_FRAMING_FIELD, rx_framing);
	if (s != ALP_OK) return s;

	return reg_update(ctx,
	                  TAS2563_REG_TDM_CFG2,
	                  TAS2563_TDM_CFG2_RX_FIELDS,
	                  (uint8_t)(((uint8_t)channel << TAS2563_TDM_CFG2_SCFG_SHIFT) |
	                            (uint8_t)(wlen << TAS2563_TDM_CFG2_WLEN_SHIFT) |
	                            (uint8_t)(slen << TAS2563_TDM_CFG2_SLEN_SHIFT)));
}

alp_status_t tas2563_configure_iv_sense(tas2563_t *ctx, bool enable, uint8_t v_slot, uint8_t i_slot)
{
	if (ctx == NULL || !ctx->initialised) return ALP_ERR_NOT_READY;
	if (enable && (v_slot > TAS2563_TDM_SENSE_SLOT_MASK || i_slot > TAS2563_TDM_SENSE_SLOT_MASK)) {
		return ALP_ERR_OUT_OF_RANGE;
	}

	alp_status_t s = select_page(ctx, 0);
	if (s != ALP_OK) return s;

	if (enable) {
		/* Power the sense blocks up first (ISNS_PD/VSNS_PD are
		 * reset HIGH = powered down, §7.5.4 Table 7-104, p.66),
		 * then hand each measurement a transmit slot -- never a
		 * slot enabled against a powered-down block. */
		s = reg_update(ctx, TAS2563_REG_PWR_CTL, TAS2563_PWR_CTL_SENSE_PD, 0u);
		if (s != ALP_OK) return s;
		s = reg_update(ctx,
		               TAS2563_REG_TDM_CFG5,
		               TAS2563_TDM_SENSE_FIELD,
		               (uint8_t)(TAS2563_TDM_SENSE_TX | v_slot));
		if (s != ALP_OK) return s;
		return reg_update(ctx,
		                  TAS2563_REG_TDM_CFG6,
		                  TAS2563_TDM_SENSE_FIELD,
		                  (uint8_t)(TAS2563_TDM_SENSE_TX | i_slot));
	}

	/* Tearing down runs the other way: stop transmitting, then power
	 * the blocks down.  Slot numbers are left as they were. */
	s = reg_update(ctx, TAS2563_REG_TDM_CFG5, TAS2563_TDM_SENSE_TX, 0u);
	if (s != ALP_OK) return s;
	s = reg_update(ctx, TAS2563_REG_TDM_CFG6, TAS2563_TDM_SENSE_TX, 0u);
	if (s != ALP_OK) return s;
	return reg_update(ctx, TAS2563_REG_PWR_CTL, TAS2563_PWR_CTL_SENSE_PD, TAS2563_PWR_CTL_SENSE_PD);
}

/* ------------------------------------------------------------------ */
/* Fault pin (IRQ_N) + latched fault readback                          */
/* ------------------------------------------------------------------ */

alp_status_t tas2563_arm_fault_irq(tas2563_t *ctx, bool chip_internal_pullup)
{
	if (ctx == NULL || !ctx->initialised) return ALP_ERR_NOT_READY;

	alp_status_t s = select_page(ctx, 0);
	if (s != ALP_OK) return s;

	s = reg_update(ctx,
	               TAS2563_REG_MISC_CFG1,
	               TAS2563_MISC_CFG1_IRQZ_PU,
	               chip_internal_pullup ? TAS2563_MISC_CFG1_IRQZ_PU : 0u);
	if (s != ALP_OK) return s;

	s = reg_update(
	    ctx, TAS2563_REG_INT_CLK, TAS2563_INT_CLK_PIN_CFG_MASK, TAS2563_INT_CLK_PIN_CFG_LATCH);
	if (s != ALP_OK) return s;

	/* TDM clock error is masked at reset (INT_MASK0 = FCh, bit 2) and
	 * nothing else in this driver unmasks it (#2140) -- a caller
	 * arming the fault IRQ wants that fault reaching both the pin and
	 * tas2563_read_faults(), not silently discarded. */
	return reg_update(ctx, TAS2563_REG_INT_MASK0, TAS2563_INT_MASK0_TDM_CLOCK, 0u);
}

alp_status_t
tas2563_configure_fault_pin(tas2563_t *ctx, alp_gpio_t *irq_n, bool chip_internal_pullup)
{
	if (ctx == NULL || !ctx->initialised) return ALP_ERR_NOT_READY;
	if (irq_n == NULL) return ALP_ERR_INVAL;

	/* IRQ_N is open drain and only ever pulls low (§7.3.12
	 * Figure 7-10, p.36), so the host side needs a pull-up to see a
	 * released pin as high. */
	alp_status_t s = alp_gpio_configure(irq_n, ALP_GPIO_INPUT, ALP_GPIO_PULL_UP);
	if (s != ALP_OK) return s;

	s = tas2563_arm_fault_irq(ctx, chip_internal_pullup);
	if (s != ALP_OK) return s;

	ctx->irq_n = irq_n;
	return ALP_OK;
}

alp_status_t tas2563_fault_asserted(tas2563_t *ctx, bool *asserted_out)
{
	if (ctx == NULL || !ctx->initialised) return ALP_ERR_NOT_READY;
	if (asserted_out == NULL) return ALP_ERR_INVAL;
	if (ctx->irq_n == NULL) return ALP_ERR_NOSUPPORT;

	bool         level = false;
	alp_status_t s     = alp_gpio_read(ctx->irq_n, &level);
	if (s != ALP_OK) return s;
	*asserted_out = !level; /* Active low (§7.3.12 Table 7-13, p.37). */
	return ALP_OK;
}

alp_status_t tas2563_read_faults(tas2563_t *ctx, uint32_t *faults_out)
{
	if (ctx == NULL || !ctx->initialised) return ALP_ERR_NOT_READY;
	if (faults_out == NULL) return ALP_ERR_INVAL;

	alp_status_t s = select_page(ctx, 0);
	if (s != ALP_OK) return s;

	/* Byte-aligned pass-through: INT_LTCH0/1/3/4 land in bytes
	 * 0/1/2/3 of the result, so every TAS2563_FAULT_* bit sits where
	 * the datasheet table puts it and nothing is re-encoded. */
	static const uint8_t ltch_regs[4] = {
		TAS2563_REG_INT_LTCH0, TAS2563_REG_INT_LTCH1, TAS2563_REG_INT_LTCH3, TAS2563_REG_INT_LTCH4
	};
	uint32_t faults = 0;
	for (unsigned i = 0; i < 4u; ++i) {
		uint8_t v = 0;
		s         = reg_read(ctx, ltch_regs[i], &v);
		if (s != ALP_OK) return s;
		faults |= (uint32_t)v << (8u * i);
	}
	*faults_out = faults;
	return ALP_OK;
}

/* FS_RATIO[3:0] -- §7.5.19 Table 7-119, p.73.  00h..0Ah decode to real
 * ratios; 0Bh-0Eh (Reserved) and 0Fh (TAS2563_TDM_DET_FS_RATIO_INVALID)
 * both decode to 0, meaning "no ratio to report" -- see the field
 * macros' comment above for why this driver decodes per this table
 * rather than Table 7-24. */
static uint32_t tdm_det_ratio_value(uint8_t code)
{
	switch (code) {
	case 0x00u:
		return 16u;
	case 0x01u:
		return 24u;
	case 0x02u:
		return 32u;
	case 0x03u:
		return 48u;
	case 0x04u:
		return 64u;
	case 0x05u:
		return 96u;
	case 0x06u:
		return 128u;
	case 0x07u:
		return 192u;
	case 0x08u:
		return 256u;
	case 0x09u:
		return 384u;
	case 0x0Au:
		return 512u;
	default:
		return 0u; /* 0Bh-0Eh Reserved, 0Fh Invalid ratio. */
	}
}

/* FS_RATE[2:0] -- §7.5.19 Table 7-119, p.73.  Each code covers one
 * 44.1 kHz-family rate and one 48 kHz-family rate, same ambiguity as
 * samp_rate_code() above: which of the pair is actually running is not
 * something this register (or this driver) can tell apart, so both
 * bounds of the detected pair are reported.  7h ("Error condition",
 * TAS2563_TDM_DET_FS_RATE_ERROR) reports both as 0. */
static void tdm_det_rate_hz(uint8_t code, uint32_t *low_hz_out, uint32_t *high_hz_out)
{
	static const uint32_t low[7]  = { 7350u, 14700u, 22050u, 29400u, 44100u, 88200u, 176400u };
	static const uint32_t high[7] = { 8000u, 16000u, 24000u, 32000u, 48000u, 96000u, 192000u };
	if (code < 7u) {
		*low_hz_out  = low[code];
		*high_hz_out = high[code];
	} else {
		*low_hz_out  = 0u;
		*high_hz_out = 0u;
	}
}

alp_status_t tas2563_read_tdm_detect(tas2563_t *ctx, tas2563_tdm_detect_t *detect_out)
{
	if (ctx == NULL || !ctx->initialised) return ALP_ERR_NOT_READY;
	if (detect_out == NULL) return ALP_ERR_INVAL;

	alp_status_t s = select_page(ctx, 0);
	if (s != ALP_OK) return s;

	uint8_t reg = 0;
	s           = reg_read(ctx, TAS2563_REG_TDM_DET, &reg);
	if (s != ALP_OK) return s;

	uint8_t fs_ratio =
	    (uint8_t)((reg & TAS2563_TDM_DET_FS_RATIO_MASK) >> TAS2563_TDM_DET_FS_RATIO_SHIFT);
	uint8_t fs_rate =
	    (uint8_t)((reg & TAS2563_TDM_DET_FS_RATE_MASK) >> TAS2563_TDM_DET_FS_RATE_SHIFT);

	detect_out->sbclk_fsync_ratio = tdm_det_ratio_value(fs_ratio);
	tdm_det_rate_hz(fs_rate, &detect_out->sample_rate_low_hz, &detect_out->sample_rate_high_hz);

	/* "No valid clock" per §7.5.19's own reset-state semantics: the
	 * reset value 7Fh IS FS_RATIO=Fh (no ratio decoded, sbclk_fsync_ratio
	 * == 0 above) AND FS_RATE=7h (TAS2563_TDM_DET_FS_RATE_ERROR).  Either
	 * one on its own already means there is nothing usable in this
	 * readback, so clock_valid requires both fields to decode to
	 * something real. */
	detect_out->clock_valid =
	    (detect_out->sbclk_fsync_ratio != 0u) && (fs_rate != TAS2563_TDM_DET_FS_RATE_ERROR);

	return ALP_OK;
}

alp_status_t tas2563_clear_faults(tas2563_t *ctx)
{
	if (ctx == NULL || !ctx->initialised) return ALP_ERR_NOT_READY;
	alp_status_t s = select_page(ctx, 0);
	if (s != ALP_OK) return s;
	return reg_update(ctx, TAS2563_REG_INT_CLK, TAS2563_INT_CLK_CLR_LTCH, TAS2563_INT_CLK_CLR_LTCH);
}

alp_status_t tas2563_resume(const tas2563_t *ctx)
{
	/* Cast away const: both calls below only reach the bus through
	 * ctx->bus/ctx->addr, which this function does not mutate itself --
	 * see the header's rationale for why the pointer is const here even
	 * though the callees it forwards to are not. */
	tas2563_t *mutable_ctx = (tas2563_t *)ctx;

	/* Clear the latches FIRST: the datasheet's own field tables
	 * (§7.5.36-§7.5.39, cited in tas2563_clear_faults()'s doc) tie a
	 * shutdown-causing fault to CLR_INTP_LTCH, not to MODE, so clearing
	 * after going ACTIVE would leave a stale TDM-clock-error latch that
	 * re-arms the very shutdown this function exists to undo. */
	alp_status_t s = tas2563_clear_faults(mutable_ctx);
	if (s != ALP_OK) return s;
	return tas2563_set_mode(mutable_ctx, TAS2563_MODE_ACTIVE);
}

/* ------------------------------------------------------------------ */
/* Tuning-blob replay                                                  */
/* ------------------------------------------------------------------ */

/* Book 0 / page 0 registers a tuning stream may not write.  Everything
 * here is a control register this driver or its caller owns, not a DSP
 * coefficient, and each one can be changed without any readback saying
 * so:
 *
 *   SW_RESET (0x01, §7.5.3 p.65)  self-clearing; returns EVERY register
 *       to POR mid-load, silently undoing the I2S, IV-sense and fault
 *       configuration the caller set up before calling.
 *   PWR_CTL  (0x02, §7.5.4 p.66)  the operating mode -- a blob must not
 *       be able to bring the amplifier out of shutdown.
 *   MISC     (0x32, §7.5.45 Table 7-145 p.87)  IRQZ_POL, reset 1h =
 *       active low.  Flipping it inverts the pin without touching
 *       anything tas2563_fault_asserted() reads, so every subsequent
 *       fault poll would report the opposite of the truth.
 *   TG_CFG0  (0x3F, §7.5.50 p.89)  the tone generator: the one other
 *       register in the map that makes the part produce sound on its
 *       own once the caller goes ACTIVE.
 *
 * PB_CFG1 (0x03, AMP_LEVEL) is deliberately NOT on this list even
 * though it is the loudest register in the part.  Output level is
 * exactly what a smart-amp tuning is for; blocking it would make this
 * function refuse real PPC3 tunings, which is worse than the hazard.
 * The hazard is handled the other way round -- tas2563_set_amp_level()
 * exists so a caller can set the level explicitly AFTER loading, and
 * the header says so. */
static bool tuning_reg_is_reserved(const tas2563_tuning_reg_t *r)
{
	if (r->book != 0u || r->page != 0u) return false;
	/* I2C_CKSUM: a write resets the running checksum (Table 7-161), so a
	 * blob carrying it would invalidate tas2563_load_tuning_verified(). */
	return r->reg == TAS2563_REG_I2C_CKSUM || r->reg == TAS2563_REG_SW_RESET ||
	       r->reg == TAS2563_REG_PWR_CTL || r->reg == TAS2563_REG_MISC ||
	       r->reg == TAS2563_REG_TG_CFG0;
}

/* A record is rejected if it would write one of this function's own
 * paging registers, or one of the driver-owned control registers
 * above. */
static bool tuning_record_is_legal(const tas2563_tuning_reg_t *r)
{
	if (r->reg < TAS2563_TUNING_REG_MIN || r->reg > TAS2563_TUNING_REG_MAX) return false;
	if (r->reg == TAS2563_REG_BOOK && r->page == 0u) return false;
	return !tuning_reg_is_reserved(r);
}

alp_status_t tas2563_load_tuning(tas2563_t                  *ctx,
                                 const tas2563_tuning_reg_t *records,
                                 size_t                      count,
                                 size_t                     *failed_index_out)
{
	if (ctx == NULL || !ctx->initialised) return ALP_ERR_NOT_READY;
	if (count == 0u) return ALP_OK;
	if (records == NULL) return ALP_ERR_INVAL;

	/* Validate the whole stream before touching the bus: a bad
	 * record 900 entries in must not leave 899 coefficients
	 * half-applied. */
	for (size_t i = 0; i < count; ++i) {
		if (!tuning_record_is_legal(&records[i])) {
			if (failed_index_out != NULL) *failed_index_out = i;
			return ALP_ERR_INVAL;
		}
	}

	alp_status_t s = select_book0_page0(ctx);
	if (s != ALP_OK) return s;

	uint8_t cur_book = 0, cur_page = 0;
	size_t  i = 0;
	for (; i < count; ++i) {
		const tas2563_tuning_reg_t *r = &records[i];

		if (r->book != cur_book) {
			/* BOOK is only reachable from page 0 of the
			 * current book (§7.5.62, p.94). */
			s = select_page(ctx, 0);
			if (s == ALP_OK) s = reg_write(ctx, TAS2563_REG_BOOK, r->book);
			if (s != ALP_OK) break;
			cur_book = r->book;
			cur_page = 0;
		}
		if (r->page != cur_page) {
			s = select_page(ctx, r->page);
			if (s != ALP_OK) break;
			cur_page = r->page;
		}
		s = reg_write(ctx, r->reg, r->val);
		if (s != ALP_OK) break;
	}

	if (s != ALP_OK) {
		if (failed_index_out != NULL) *failed_index_out = i;
		(void)select_book0_page0(ctx); /* Leave the map where callers expect it. */
		return s;
	}
	return select_book0_page0(ctx);
}

alp_status_t tas2563_load_tuning_verified(tas2563_t                  *ctx,
                                          const tas2563_tuning_reg_t *records,
                                          size_t                      count,
                                          uint8_t                     expected_cksum,
                                          size_t                     *failed_index_out,
                                          uint8_t                    *cksum_read_out)
{
	if (ctx == NULL || !ctx->initialised) return ALP_ERR_NOT_READY;
	if (count == 0u) return ALP_OK;
	if (records == NULL) return ALP_ERR_INVAL;

	/* Reject a bad stream before the checksum is zeroed. */
	for (size_t i = 0; i < count; ++i) {
		if (!tuning_record_is_legal(&records[i])) {
			if (failed_index_out != NULL) *failed_index_out = i;
			return ALP_ERR_INVAL;
		}
	}

	/* Bus errors outside the record loop report SIZE_MAX, so a caller can
	 * tell them from a checksum mismatch (failed index == count). */
	alp_status_t s = select_book0_page0(ctx);
	if (s == ALP_OK) s = reg_write(ctx, TAS2563_REG_I2C_CKSUM, 0x00u);
	if (s != ALP_OK) {
		if (failed_index_out != NULL) *failed_index_out = SIZE_MAX;
		return s;
	}

	s = tas2563_load_tuning(ctx, records, count, failed_index_out);
	if (s != ALP_OK) return s; /* load_tuning already restored B0/P0. */

	/* Covers the book 0x00 writes only: the part does not count data
	 * written to book 0x8C (measured, #2580). */
	uint8_t got = 0;
	s           = reg_read(ctx, TAS2563_REG_I2C_CKSUM, &got);
	if (s != ALP_OK) {
		if (failed_index_out != NULL) *failed_index_out = SIZE_MAX;
		return s;
	}
	if (cksum_read_out != NULL) *cksum_read_out = got;
	if (got != expected_cksum) {
		if (failed_index_out != NULL) *failed_index_out = count;
		return ALP_ERR_IO;
	}
	return ALP_OK;
}

alp_status_t tas2563_read_tuning_mode(tas2563_t *ctx, bool *tuning_out)
{
	if (ctx == NULL || !ctx->initialised) return ALP_ERR_NOT_READY;
	if (tuning_out == NULL) return ALP_ERR_INVAL;

	uint8_t      v = 0;
	alp_status_t s = select_page(ctx, TAS2563_PAGE_APP_MODE);
	if (s == ALP_OK) s = reg_read(ctx, TAS2563_REG_APP_MODE, &v);
	alp_status_t s2 = select_page(ctx, 0);
	if (s != ALP_OK) return s;
	if (s2 != ALP_OK) return s2;
	*tuning_out = (v & TAS2563_APP_MODE_TUNING_BIT) != 0u;
	return ALP_OK;
}

void tas2563_deinit(tas2563_t *ctx)
{
	if (ctx == NULL) return;
	if (ctx->initialised) {
		if (ctx->sd_n != NULL) {
			(void)alp_gpio_write(ctx->sd_n, false); /* HW shutdown on close */
		} else {
			/* No hardware line to drop -- fall back to software
			 * shutdown rather than leave the Class-D running. */
			if (select_page(ctx, 0) == ALP_OK) {
				(void)reg_update(
				    ctx, TAS2563_REG_PWR_CTL, TAS2563_PWR_CTL_MODE_MASK, TAS2563_MODE_SHUTDOWN);
			}
		}
	}
	ctx->initialised = false;
	ctx->bus         = NULL;
	ctx->irq_n       = NULL;
}
