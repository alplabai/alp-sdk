/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Divisor arithmetic for the Synopsys DesignWare APB UART (the Alif
 * Ensemble UARTs).  Dependency-free so tests/unit/uart_dw_divisor can run
 * it on the host.
 *
 * The DW UART divides its clock by 16 * (DLH:DLL + DLF / 16), where DLF
 * is a 4-bit fraction (register offset 0xC0).  Zephyr's ns16550 driver
 * programs only the integer part, rounded to nearest, which is up to
 * half an integer step off: at 921600 baud from 100 MHz that is DLL=7,
 * 892857 baud, -3.1 % (issue #3135).  Picking the divisor in 1/16 steps
 * brings it to DLL=6, DLF=13, 917431 baud, -0.45 %.
 */
#ifndef ALP_SDK_SRC_BACKENDS_UART_DW_UART_DIV_H
#define ALP_SDK_SRC_BACKENDS_UART_DW_UART_DIV_H

#include <stdbool.h>
#include <stdint.h>

/** Integer + fractional divisor for one baud rate. */
struct alp_dw_uart_div {
	uint16_t integer; /**< DLH:DLL */
	uint8_t  frac;    /**< DLF, 0..15 */
};

/**
 * @brief Closest DW UART divisor for @p baud from clock @p pclk.
 *
 * @return false when no divisor fits (zero inputs, the rate is above
 *         pclk / 16, or the integer part overflows 16 bits).
 */
static inline bool alp_dw_uart_divisor(uint32_t pclk, uint32_t baud, struct alp_dw_uart_div *out)
{
	if (pclk == 0U || baud == 0U) {
		return false;
	}
	/* Divisor in 1/16 steps = pclk / (16 * baud) * 16 = pclk / baud. */
	uint64_t div16 = ((uint64_t)pclk + baud / 2U) / baud;

	if (div16 < 16U || (div16 >> 4) > UINT16_MAX) {
		return false;
	}
	out->integer = (uint16_t)(div16 >> 4);
	out->frac    = (uint8_t)(div16 & 0xFU);
	return true;
}

#endif /* ALP_SDK_SRC_BACKENDS_UART_DW_UART_DIV_H */
