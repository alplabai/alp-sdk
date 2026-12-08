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
	struct alp_dw_uart_div d = {0};

	zassert_true(alp_dw_uart_divisor(PCLK, 921600U, &d));
	/* Integer-only would be DLL=7: 892857 baud, -3.1 %. */
	zassert_equal(d.integer, 6U);
	zassert_equal(d.frac, 13U);
	zassert_within(rate(PCLK, &d), 921600U, 921600U / 200U, "more than 0.5 %% off");
}

ZTEST(uart_dw_divisor, test_115200)
{
	struct alp_dw_uart_div d = {0};

	zassert_true(alp_dw_uart_divisor(PCLK, 115200U, &d));
	zassert_equal(d.integer, 54U);
	zassert_equal(d.frac, 4U);
}

ZTEST(uart_dw_divisor, test_common_rates_within_half_percent)
{
	static const uint32_t bauds[] = { 9600U, 57600U, 230400U, 460800U, 1000000U, 1500000U };

	for (size_t i = 0; i < ARRAY_SIZE(bauds); i++) {
		struct alp_dw_uart_div d = {0};

		zassert_true(alp_dw_uart_divisor(PCLK, bauds[i], &d));
		zassert_within(rate(PCLK, &d), bauds[i], bauds[i] / 200U, "baud %u", bauds[i]);
	}
}

ZTEST(uart_dw_divisor, test_rejects_impossible)
{
	struct alp_dw_uart_div d = {0};

	zassert_false(alp_dw_uart_divisor(0U, 115200U, &d));
	zassert_false(alp_dw_uart_divisor(PCLK, 0U, &d));
	/* Above pclk / 16 there is no divisor >= 1. */
	zassert_false(alp_dw_uart_divisor(PCLK, PCLK / 8U, &d));
	/* 16-bit integer overflow. */
	zassert_false(alp_dw_uart_divisor(PCLK, 1U, &d));
}
