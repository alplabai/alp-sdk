/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Divisor and auto-flow-control programming for the Synopsys DesignWare
 * APB UART (the Alif Ensemble UARTs), applied by the Zephyr UART backend
 * after uart_configure().  Kept in a header, on plain sys_read32/
 * sys_write32 and a caller-supplied base, so tests/unit/uart_dw_divisor can
 * run it on the host against a RAM register block.
 *
 * The DW UART divides its clock by 16 * (DLH:DLL + DLF / 16), where DLF
 * is a 4-bit fraction (register offset 0xC0).  Zephyr's ns16550 driver
 * programs only the integer part, rounded to nearest, which is up to
 * half an integer step off: at 921600 baud from 100 MHz that is DLL=7,
 * 892857 baud, -3.1 % (issue #3135).  Picking the divisor in 1/16 steps
 * gives DLL=6, DLF=13, 917431 baud (computed), -0.45 %.
 *
 * The driver also sets MCR.AFCE only for its NS16750/NS16950 variants, so
 * RTS/CTS requests on these UARTs got no flow control (issue #3134).
 */
#ifndef ALP_SDK_SRC_BACKENDS_UART_DW_UART_DIV_H
#define ALP_SDK_SRC_BACKENDS_UART_DW_UART_DIV_H

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

#include <zephyr/drivers/uart.h>
#include <zephyr/sys/sys_io.h>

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

/* Register indices; the byte offset is index << reg-shift.  DLF and USR
 * sit at fixed byte offsets in the DW register map. */
#define ALP_DW_UART_DLL      0U
#define ALP_DW_UART_DLH      1U
#define ALP_DW_UART_LCR      3U
#define ALP_DW_UART_MCR      4U
#define ALP_DW_UART_USR_OFF  0x7CU
#define ALP_DW_UART_DLF_OFF  0xC0U
#define ALP_DW_UART_LCR_DLAB 0x80U
#define ALP_DW_UART_MCR_AFCE 0x20U
#define ALP_DW_UART_USR_BUSY 0x01U

/** Polls of USR.BUSY before giving up (each is one APB read). */
#define ALP_DW_UART_BUSY_POLLS 100000U

/**
 * @brief Program the fractional divisor and, if asked, auto RTS/CTS.
 *
 * Call with interrupts locked: while LCR.DLAB is set, RBR/IER read as
 * DLL/DLH, so the RX ISR must not run.
 *
 * Without a usable divisor (@p pclk 0, rate out of range) DLF is cleared
 * so it cannot combine with the driver's integer divisor into a wrong
 * rate; the driver's integer divisor stays.
 *
 * @param base    Register base address.
 * @param shift   reg-shift (register index -> byte offset).
 * @param pclk    UART clock in Hz, 0 if unknown.
 * @param baud    Requested baud rate.
 * @param rts_cts Set MCR.AFCE.
 *
 * @retval 0        Done.
 * @retval -EBUSY   USR.BUSY did not clear; nothing was changed.
 * @retval -EIO     Divisor registers did not read back as written.
 * @retval -ENOTSUP AFCE did not read back (UART built without auto flow
 *                  control).
 */
static inline int
alp_dw_uart_apply(uintptr_t base, uint8_t shift, uint32_t pclk, uint32_t baud, bool rts_cts)
{
#define ALP_DW_REG(idx) ((mm_reg_t)(base + ((uintptr_t)(idx) << shift)))
	struct alp_dw_uart_div div;
	bool                   have = alp_dw_uart_divisor(pclk, baud, &div);

	if (have) {
		/* A DW UART built without 16550 compatibility ignores LCR
		 * writes while busy; a dropped DLAB write would send the DLL
		 * value out as a byte. */
		uint32_t polls = 0U;
		while ((sys_read32(base + ALP_DW_UART_USR_OFF) & ALP_DW_UART_USR_BUSY) != 0U) {
			if (++polls >= ALP_DW_UART_BUSY_POLLS) {
				return -EBUSY;
			}
		}
		uint32_t lcr = sys_read32(ALP_DW_REG(ALP_DW_UART_LCR)) & ~ALP_DW_UART_LCR_DLAB;

		sys_write32(lcr | ALP_DW_UART_LCR_DLAB, ALP_DW_REG(ALP_DW_UART_LCR));
		if ((sys_read32(ALP_DW_REG(ALP_DW_UART_LCR)) & ALP_DW_UART_LCR_DLAB) == 0U) {
			return -EBUSY;
		}
		sys_write32(div.integer & 0xFFU, ALP_DW_REG(ALP_DW_UART_DLL));
		sys_write32((uint32_t)div.integer >> 8, ALP_DW_REG(ALP_DW_UART_DLH));
		uint32_t dll = sys_read32(ALP_DW_REG(ALP_DW_UART_DLL)) & 0xFFU;
		uint32_t dlh = sys_read32(ALP_DW_REG(ALP_DW_UART_DLH)) & 0xFFU;

		sys_write32(lcr, ALP_DW_REG(ALP_DW_UART_LCR));
		sys_write32(div.frac, base + ALP_DW_UART_DLF_OFF);
		if ((dll | (dlh << 8)) != div.integer ||
		    (sys_read32(base + ALP_DW_UART_DLF_OFF) & 0xFU) != div.frac) {
			return -EIO;
		}
	} else {
		sys_write32(0U, base + ALP_DW_UART_DLF_OFF);
	}

	if (rts_cts) {
		uint32_t mcr = sys_read32(ALP_DW_REG(ALP_DW_UART_MCR));

		sys_write32(mcr | ALP_DW_UART_MCR_AFCE, ALP_DW_REG(ALP_DW_UART_MCR));
		if ((sys_read32(ALP_DW_REG(ALP_DW_UART_MCR)) & ALP_DW_UART_MCR_AFCE) == 0U) {
			return -ENOTSUP;
		}
	}
	return 0;
#undef ALP_DW_REG
}

/**
 * @brief Did the UART take the line format of @p cfg?
 *
 * Zephyr's ns16550 driver writes LCR without looking at USR.BUSY and reports
 * success.  A DW UART built without 16550 compatibility drops that write while
 * it is busy, and then keeps the old format.
 *
 * Call after alp_dw_uart_apply().  With a known clock that has waited for
 * USR.BUSY, so if this returns false, the next open finds the UART idle.
 */
static inline bool
alp_dw_uart_line_format_taken(uintptr_t base, uint8_t shift, const struct uart_config *cfg)
{
	/* UART_CFG_DATA_BITS_5..8 are 0..3, as in LCR[1:0]. */
	uint32_t want = (uint32_t)cfg->data_bits & 0x3U;

	if (cfg->stop_bits == UART_CFG_STOP_BITS_2) {
		want |= 0x04U; /* STB */
	}
	if (cfg->parity == UART_CFG_PARITY_EVEN) {
		want |= 0x18U; /* PEN | EPS */
	} else if (cfg->parity == UART_CFG_PARITY_ODD) {
		want |= 0x08U; /* PEN */
	}
	return (sys_read32(base + ((uintptr_t)ALP_DW_UART_LCR << shift)) & 0xFFU) == want;
}

#endif /* ALP_SDK_SRC_BACKENDS_UART_DW_UART_DIV_H */
