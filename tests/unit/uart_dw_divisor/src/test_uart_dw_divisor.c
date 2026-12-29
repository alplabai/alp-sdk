/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Issue #3135: the Alif Ensemble UART backend picks the DesignWare divisor
 * in 1/16 steps (DLH:DLL + DLF/16) instead of the rounded integer the
 * Zephyr ns16550 driver programs.  Values below are for the 100 MHz
 * syst_pclk the AEN UARTs run from.
 */
#include <stdint.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "dw_uart_div.h"

#define PCLK 100000000U

ZTEST_SUITE(uart_dw_divisor, NULL, NULL, NULL, NULL, NULL);

/* Rate the hardware produces for a divisor, in baud. */
static uint32_t rate(uint32_t pclk, const struct alp_dw_uart_div *d)
{
	return (uint32_t)(((uint64_t)pclk * 16U) / (16U * ((uint32_t)d->integer * 16U + d->frac)));
}

ZTEST(uart_dw_divisor, test_921600_uses_fraction)
{
	struct alp_dw_uart_div d = { 0 };

	zassert_true(alp_dw_uart_divisor(PCLK, 921600U, &d));
	/* Integer-only would be DLL=7: 892857 baud, -3.1 %. */
	zassert_equal(d.integer, 6U);
	zassert_equal(d.frac, 13U);
	zassert_within(rate(PCLK, &d), 921600U, 921600U / 200U, "more than 0.5 %% off");
}

ZTEST(uart_dw_divisor, test_115200)
{
	struct alp_dw_uart_div d = { 0 };

	zassert_true(alp_dw_uart_divisor(PCLK, 115200U, &d));
	zassert_equal(d.integer, 54U);
	zassert_equal(d.frac, 4U);
}

ZTEST(uart_dw_divisor, test_common_rates_within_half_percent)
{
	static const uint32_t bauds[] = { 9600U, 57600U, 230400U, 460800U, 1000000U, 1500000U };

	for (size_t i = 0; i < ARRAY_SIZE(bauds); i++) {
		struct alp_dw_uart_div d = { 0 };

		zassert_true(alp_dw_uart_divisor(PCLK, bauds[i], &d));
		zassert_within(rate(PCLK, &d), bauds[i], bauds[i] / 200U, "baud %u", bauds[i]);
	}
}

ZTEST(uart_dw_divisor, test_rejects_impossible)
{
	struct alp_dw_uart_div d = { 0 };

	zassert_false(alp_dw_uart_divisor(0U, 115200U, &d));
	zassert_false(alp_dw_uart_divisor(PCLK, 0U, &d));
	/* Above pclk / 16 there is no divisor >= 1. */
	zassert_false(alp_dw_uart_divisor(PCLK, PCLK / 8U, &d));
	/* 16-bit integer overflow. */
	zassert_false(alp_dw_uart_divisor(PCLK, 1U, &d));
}

/* alp_dw_uart_apply() against a RAM register block (reg-shift 2).  Plain
 * RAM has no DLAB banking, so DLL shares a word with RBR/THR; the tests
 * check the values left behind and the guard paths. */
static uint32_t regs[64];
#define BASE   ((uintptr_t)regs)
#define W(off) regs[(off) / 4U]

static void reset_regs(void)
{
	memset(regs, 0, sizeof(regs));
	W(0x0C) = 0x03U; /* LCR: 8N1 */
	W(0x10) = 0x0BU; /* MCR as the ns16550 driver leaves it */
}

ZTEST(uart_dw_divisor, test_apply_921600_rts_cts)
{
	reset_regs();
	zassert_equal(alp_dw_uart_apply(BASE, 2U, PCLK, 921600U, true), 0);
	zassert_equal(W(0x00), 6U, "DLL");
	zassert_equal(W(0x04), 0U, "DLH");
	zassert_equal(W(0xC0), 13U, "DLF");
	zassert_equal(W(0x0C), 0x03U, "LCR restored, DLAB clear");
	zassert_equal(W(0x10), 0x2BU, "MCR.AFCE set, rest kept");
}

ZTEST(uart_dw_divisor, test_apply_no_flow_leaves_mcr)
{
	reset_regs();
	zassert_equal(alp_dw_uart_apply(BASE, 2U, PCLK, 115200U, false), 0);
	zassert_equal(W(0x00), 54U);
	zassert_equal(W(0xC0), 4U);
	zassert_equal(W(0x10), 0x0BU);
}

ZTEST(uart_dw_divisor, test_apply_unknown_clock_clears_stale_dlf)
{
	reset_regs();
	W(0x00) = 7U;  /* the driver's integer divisor */
	W(0xC0) = 13U; /* left over from an earlier open */
	zassert_equal(alp_dw_uart_apply(BASE, 2U, 0U, 921600U, true), 0);
	zassert_equal(W(0xC0), 0U, "stale DLF must be cleared");
	zassert_equal(W(0x00), 7U, "integer divisor untouched");
	zassert_equal(W(0x10), 0x2BU, "AFCE still applied");
}

ZTEST(uart_dw_divisor, test_apply_busy_changes_nothing)
{
	reset_regs();
	W(0x7C) = 0x01U; /* USR.BUSY stuck */
	W(0x00) = 0xA5U; /* THR/DLL must not be written */
	zassert_equal(alp_dw_uart_apply(BASE, 2U, PCLK, 921600U, true), -EBUSY);
	zassert_equal(W(0x00), 0xA5U);
	zassert_equal(W(0x0C), 0x03U);
	zassert_equal(W(0xC0), 0U);
}

/* An open with another line format while the UART still sends: the driver's LCR
 * write is dropped, and nothing else reports it (issue #3247). */
ZTEST(uart_dw_divisor, test_line_format_taken)
{
	static const struct {
		uint8_t  data, stop, parity;
		uint32_t lcr;
	} formats[] = {
		{ UART_CFG_DATA_BITS_8, UART_CFG_STOP_BITS_1, UART_CFG_PARITY_NONE, 0x03U },
		{ UART_CFG_DATA_BITS_8, UART_CFG_STOP_BITS_2, UART_CFG_PARITY_NONE, 0x07U },
		{ UART_CFG_DATA_BITS_7, UART_CFG_STOP_BITS_1, UART_CFG_PARITY_EVEN, 0x1AU },
		{ UART_CFG_DATA_BITS_8, UART_CFG_STOP_BITS_1, UART_CFG_PARITY_ODD, 0x0BU },
		{ UART_CFG_DATA_BITS_5, UART_CFG_STOP_BITS_1, UART_CFG_PARITY_NONE, 0x00U },
	};

	for (size_t i = 0; i < ARRAY_SIZE(formats); i++) {
		const struct uart_config cfg = { .data_bits = formats[i].data,
			                             .stop_bits = formats[i].stop,
			                             .parity    = formats[i].parity };

		/* What LCR holds: every format in turn; only the asked one counts. */
		for (size_t j = 0; j < ARRAY_SIZE(formats); j++) {
			reset_regs();
			W(0x0C) = formats[j].lcr;
			zassert_equal(alp_dw_uart_line_format_taken(BASE, 2U, &cfg), i == j, "%zu %zu", i, j);
		}
		W(0x0C) = formats[i].lcr | 0x80U;
		zassert_false(alp_dw_uart_line_format_taken(BASE, 2U, &cfg), "DLAB left set");
	}
}

ZTEST(uart_dw_divisor, test_divisor_boundaries)
{
	struct alp_dw_uart_div d = { 0 };

	/* baud = pclk / 16: divisor exactly 1.0 */
	zassert_true(alp_dw_uart_divisor(PCLK, PCLK / 16U, &d));
	zassert_equal(d.integer, 1U);
	zassert_equal(d.frac, 0U);
	/* 15.5 sixteenths rounds up to 16, i.e. 1.0 */
	zassert_true(alp_dw_uart_divisor(31U, 2U, &d));
	zassert_equal(d.integer, 1U);
	zassert_equal(d.frac, 0U);
}
