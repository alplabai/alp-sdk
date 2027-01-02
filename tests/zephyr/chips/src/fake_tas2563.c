/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Fake TI TAS2563 i2c-emul target.  Byte-register echo like
 * fake_icm42670.c, plus the three things that make this part's wire
 * protocol different from a flat register file (all per TI SLASET3D,
 * April 2019 rev. January 2024):
 *
 *   1. Book/page paging (§7.3.10 "Register Organization", p.34).  The
 *      register file modelled here is book 0 / page 0 only; a write
 *      aimed anywhere else is recorded in the write log but not
 *      stored, which is all the tuning-replay tests need.  BOOK
 *      (0x7F) is reachable only from page 0 (§7.5.62, p.94), so a
 *      BOOK write from another page is NACKed -- that is how a driver
 *      that forgets to select page 0 first gets caught.
 *   2. Datasheet reset values, so a read-modify-write that clobbers a
 *      neighbouring field shows up as a wrong byte rather than as
 *      zero-vs-zero.
 *   3. The self-clearing CLR_INTP_LTCH bit (0x30 bit 2, §7.5.43
 *      Table 7-143, p.86): setting it wipes INT_LTCH0/1/3/4 and reads
 *      back as 0.
 *
 * WHAT THIS FAKE DELIBERATELY DOES NOT MODEL: read-to-clear on the
 * latched registers.  SLASET3D contradicts itself -- §7.3.12 (p.36)
 * says "Reading the latched fault status register (INT_LTCH[7:0])
 * clears the register", while the field tables for those same
 * registers (§7.5.36-§7.5.39, p.82-85) say every bit is "cleared using
 * CLR_INTP_LTCH".  This fake implements the field-table behaviour
 * only.  That is a CHOICE, not evidence: no test here can decide which
 * sentence describes the silicon, and picking the other one would
 * change nothing about that.  tas2563_read_faults()'s doc comment
 * carries the warning for callers.
 *
 * The ordered write log lets a test assert the SEQUENCE of writes,
 * not just the final register state -- which is the whole point for
 * the tuning loader (paging order) and for IV-sense enable (power the
 * sense blocks up before handing them a transmit slot).
 */

#define DT_DRV_COMPAT alp_fake_tas2563

#include <errno.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/emul.h>
#include <zephyr/drivers/i2c.h>
#include <zephyr/drivers/i2c_emul.h>

#include "fakes.h"

#define REG_PAGE       0x00u
#define REG_SW_RESET   0x01u
#define SW_RESET_BIT   0x01u
#define REG_BOOK       0x7Fu
#define REG_I2C_CKSUM  0x7Eu
#define REG_INT_CLK    0x30u
#define INT_CLK_CLR    0x04u
#define REG_LTCH_FIRST 0x24u
#define REG_LTCH_LAST  0x27u

struct fake_tas2563_data {
	uint8_t  regs[256]; /* Book 0 / page 0 only. */
	uint32_t write_count[256];
	uint8_t  cur_book;
	uint8_t  cur_page;
	uint8_t  app_mode; /* B0/P1/0x02, test-seeded via fake_tas2563_set_app_mode(). */

	struct fake_tas2563_write log[FAKE_TAS2563_LOG_MAX];
	size_t                    log_len;

	bool    fault_armed;
	uint8_t fault_book;
	uint8_t fault_page;
	uint8_t fault_reg;
};

static struct fake_tas2563_data *g_fake_tas2563;

/* Reset values, SLASET3D §7.5.x "[reset=..]" headings, p.65-94.  Only
 * the registers this driver reads back matter; the rest stay 0. */
static void seed_reg_defaults(uint8_t *regs)
{
	memset(regs, 0, 256);
	regs[0x02u] = 0x0Eu; /* PWR_CTL     §7.5.4  p.65 */
	regs[0x03u] = 0x20u; /* PB_CFG1     §7.5.5  p.66 */
	regs[0x04u] = 0xC6u; /* MISC_CFG1   §7.5.6  p.67 */
	regs[0x05u] = 0x22u; /* MISC_CFG2   §7.5.7  p.68 */
	regs[0x06u] = 0x09u; /* TDM_CFG0    §7.5.8  p.68 */
	regs[0x07u] = 0x02u; /* TDM_CFG1    §7.5.9  p.69 */
	regs[0x08u] = 0x4Au; /* TDM_CFG2    §7.5.10 p.69 */
	regs[0x09u] = 0x10u; /* TDM_CFG3    §7.5.11 p.70 */
	regs[0x0Au] = 0x13u; /* TDM_CFG4    §7.5.12 p.70 */
	regs[0x0Bu] = 0x02u; /* TDM_CFG5    §7.5.13 p.71 */
	regs[0x0Cu] = 0x00u; /* TDM_CFG6    §7.5.14 p.71 */
	regs[0x11u] = 0x7Fu; /* DSP Mode & TDM_DET §7.5.19 p.73, "[reset=7Fh]" */
	regs[0x1Au] = 0xFCu; /* INT_MASK0   §7.5.28 p.77 */
	regs[0x1Bu] = 0xA6u; /* INT_MASK1   §7.5.29 p.78 */
	regs[0x1Cu] = 0xDFu; /* INT_MASK2   §7.5.30 p.79 */
	regs[0x1Du] = 0xFFu; /* INT_MASK3   §7.5.31 p.79 */
	regs[0x30u] = 0x19u; /* INT&CLK CFG §7.5.43 p.86 */
}

/* Boot-time reset: the whole struct, including the test-harness-only
 * write log / write_count[] / fault-injection arming -- there is
 * nothing yet worth preserving. */
static void seed_defaults(struct fake_tas2563_data *d)
{
	memset(d, 0, sizeof *d);
	seed_reg_defaults(d->regs);
}

/* Software reset (SLASET3D §7.5.3, p.65): writing bit 0 of SW_RESET
 * returns every register to its POR default, and per §7.3.10 "Register
 * Organization" (p.34) book 0 / page 0 is explicitly "the default
 * setting at power up (and after a software reset)" -- not merely an
 * inference from PAGE/BOOK's own POR default of 0.  Unlike
 * seed_defaults() at boot, this must
 * NOT touch the write log, write_count[] or fault-injection arming --
 * none of that is modelled silicon state, and a mid-test reset wiping
 * a test's own bookkeeping would make the reset unobservable rather
 * than observable. */
static void apply_sw_reset(struct fake_tas2563_data *d)
{
	seed_reg_defaults(d->regs);
	d->cur_book = 0u;
	d->cur_page = 0u;
}

static void log_write(struct fake_tas2563_data *d, uint8_t reg, uint8_t val)
{
	if (d->log_len >= FAKE_TAS2563_LOG_MAX) return;
	d->log[d->log_len++] = (struct fake_tas2563_write){
		.book = d->cur_book,
		.page = d->cur_page,
		.reg  = reg,
		.val  = val,
	};
}

static int apply_write(struct fake_tas2563_data *d, uint8_t reg, uint8_t val)
{
	if (d->fault_armed && d->fault_book == d->cur_book && d->fault_page == d->cur_page &&
	    d->fault_reg == reg) {
		d->fault_armed = false;
		return -EIO;
	}

	/* BOOK is documented at page 0 only; a driver that switches book
	 * without selecting page 0 first would be addressing something
	 * else entirely. */
	if (reg == REG_BOOK && d->cur_page != 0u) return -EIO;

	log_write(d, reg, val);

	if (reg == REG_PAGE) {
		d->cur_page  = val;
		d->regs[reg] = val;
		d->write_count[reg]++;
		return 0;
	}
	if (reg == REG_BOOK) {
		d->cur_book  = val;
		d->regs[reg] = val;
		d->write_count[reg]++;
		return 0;
	}
	/* I2C_CKSUM (§7.5.61): a write sets it.  Bench-measured on a real
	 * TAS2563 (rev 0x10): every other data write to book 0x00, on any
	 * page, folds into it as CRC-8 (poly 0x07, init 0x00, over the data
	 * byte only; register addresses, PAGE/BOOK writes and reads are not
	 * counted).  Data writes to book 0x8C are not counted either; the
	 * other books were not measured and are modelled like 0x8C. */
	if (d->cur_book == 0u && d->cur_page == 0u && reg == REG_I2C_CKSUM) {
		d->regs[reg] = val;
		d->write_count[reg]++;
		return 0;
	}
	if (d->cur_book == 0u) {
		uint8_t crc = (uint8_t)(d->regs[REG_I2C_CKSUM] ^ val);
		for (int i = 0; i < 8; ++i)
			crc = (uint8_t)((crc & 0x80u) ? (crc << 1) ^ 0x07u : crc << 1);
		d->regs[REG_I2C_CKSUM] = crc;
	}

	if (d->cur_book != 0u || d->cur_page != 0u) {
		/* Off the modelled page: the write is logged (that is what
		 * the tuning-replay tests check) but there is no backing
		 * store for it. */
		return 0;
	}

	if (reg == REG_INT_CLK && (val & INT_CLK_CLR) != 0u) {
		/* CLR_INTP_LTCH is self clearing and wipes the latches. */
		for (uint8_t r = REG_LTCH_FIRST; r <= REG_LTCH_LAST; ++r)
			d->regs[r] = 0u;
		val = (uint8_t)(val & (uint8_t)~INT_CLK_CLR);
	}
	d->regs[reg] = val;
	d->write_count[reg]++;

	if (reg == REG_SW_RESET && (val & SW_RESET_BIT) != 0u) {
		/* Self clearing: apply_sw_reset() overwrites regs[REG_SW_RESET]
		 * back to its own POR default (0) along with everything else,
		 * so a readback after this returns 0 -- matching real
		 * silicon's "Bit is self clearing" (§7.5.3 Table 7-103). */
		apply_sw_reset(d);
	}
	return 0;
}

static int
fake_tas2563_transfer(const struct emul *target, struct i2c_msg *msgs, int num_msgs, int addr)
{
	(void)addr;
	struct fake_tas2563_data *d = target->data;

	if (num_msgs == 1 && (msgs[0].flags & I2C_MSG_READ) == 0) {
		if (msgs[0].len < 2) return -EIO;
		/* Single-byte writes only (§7.3.6 Figure 7-6, p.33) -- the
		 * driver deliberately does not rely on the register address
		 * auto-incrementing, so neither does this fake. */
		if (msgs[0].len != 2) return -EIO;
		return apply_write(d, msgs[0].buf[0], msgs[0].buf[1]);
	}
	if (num_msgs == 2 && (msgs[0].flags & I2C_MSG_READ) == 0 &&
	    (msgs[1].flags & I2C_MSG_READ) != 0) {
		if (msgs[0].len != 1 || msgs[1].len != 1) return -EIO;
		const uint8_t reg = msgs[0].buf[0];
		if (reg == REG_PAGE) {
			msgs[1].buf[0] = d->cur_page;
		} else if (reg == REG_BOOK) {
			msgs[1].buf[0] = d->cur_book;
		} else if (d->cur_book == 0u && d->cur_page == 1u && reg == 0x02u) {
			msgs[1].buf[0] = d->app_mode;
		} else if (d->cur_book != 0u || d->cur_page != 0u) {
			msgs[1].buf[0] = 0u;
		} else {
			msgs[1].buf[0] = d->regs[reg];
		}
		return 0;
	}
	return -EIO;
}

static const struct i2c_emul_api fake_tas2563_api = {
	.transfer = fake_tas2563_transfer,
};

static int fake_tas2563_init(const struct emul *target, const struct device *parent)
{
	(void)parent;
	struct fake_tas2563_data *d = target->data;
	g_fake_tas2563              = d;
	seed_defaults(d);
	return 0;
}

/* See fake_rv3028c7.c's comment above its FAKE_RV3028C7_DEFINE for
 * why this bare placeholder device is needed. */
#define FAKE_TAS2563_DEFINE(n) \
	static struct fake_tas2563_data fake_tas2563_data_##n; \
	DEVICE_DT_INST_DEFINE(n, NULL, NULL, NULL, NULL, POST_KERNEL, 90, NULL); \
	EMUL_DT_INST_DEFINE( \
	    n, fake_tas2563_init, &fake_tas2563_data_##n, NULL, &fake_tas2563_api, NULL);

DT_INST_FOREACH_STATUS_OKAY(FAKE_TAS2563_DEFINE)

/* ------------------------------------------------------------------ */
/* Test-side inspection API                                             */
/* ------------------------------------------------------------------ */

uint8_t fake_tas2563_get_reg(uint8_t reg)
{
	return g_fake_tas2563 ? g_fake_tas2563->regs[reg] : 0u;
}

void fake_tas2563_set_reg(uint8_t reg, uint8_t val)
{
	if (g_fake_tas2563) g_fake_tas2563->regs[reg] = val;
}

uint32_t fake_tas2563_write_count(uint8_t reg)
{
	return g_fake_tas2563 ? g_fake_tas2563->write_count[reg] : 0u;
}

uint8_t fake_tas2563_cur_book(void)
{
	return g_fake_tas2563 ? g_fake_tas2563->cur_book : 0u;
}

uint8_t fake_tas2563_cur_page(void)
{
	return g_fake_tas2563 ? g_fake_tas2563->cur_page : 0u;
}

size_t fake_tas2563_log_len(void)
{
	return g_fake_tas2563 ? g_fake_tas2563->log_len : 0u;
}

const struct fake_tas2563_write *fake_tas2563_log(size_t i)
{
	if (g_fake_tas2563 == NULL || i >= g_fake_tas2563->log_len) return NULL;
	return &g_fake_tas2563->log[i];
}

void fake_tas2563_log_reset(void)
{
	if (g_fake_tas2563) g_fake_tas2563->log_len = 0u;
}

void fake_tas2563_force_paging(uint8_t book, uint8_t page)
{
	if (g_fake_tas2563 == NULL) return;
	g_fake_tas2563->cur_book = book;
	g_fake_tas2563->cur_page = page;
}

void fake_tas2563_fail_write_at(uint8_t book, uint8_t page, uint8_t reg)
{
	if (g_fake_tas2563 == NULL) return;
	g_fake_tas2563->fault_armed = true;
	g_fake_tas2563->fault_book  = book;
	g_fake_tas2563->fault_page  = page;
	g_fake_tas2563->fault_reg   = reg;
}

void fake_tas2563_set_app_mode(uint8_t val)
{
	if (g_fake_tas2563) g_fake_tas2563->app_mode = val;
}

void fake_tas2563_reset(void)
{
	if (g_fake_tas2563) seed_defaults(g_fake_tas2563);
}
