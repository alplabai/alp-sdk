/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Timed transmit for the Synopsys DesignWare APB UART (the Alif Ensemble
 * UARTs), behind alp_uart_write_timeout() (issue #3247).
 *
 * It cannot be built on uart_poll_out(): Zephyr's ns16550 driver waits there
 * for LSR.THRE inside a spinlock, with no way out.  While the peer holds CTS
 * off, that never ends and interrupts stay locked.
 *
 * Kept in a header, with the FIFO push behind a function pointer, so
 * tests/zephyr/uart_write_timeout runs the loop that runs on the board.
 */
#ifndef ALP_SDK_SRC_BACKENDS_UART_DW_UART_TX_H
#define ALP_SDK_SRC_BACKENDS_UART_DW_UART_TX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/sys_io.h>

#include <alp/peripheral.h>

#include "dw_uart_div.h"

#define ALP_DW_UART_THR_OFF    0x00U
#define ALP_DW_UART_USR_TFNF   0x02U /* TX FIFO not full */
#define ALP_DW_UART_FIFO_DEPTH 32U   /* CPR.FIFO_MODE = 2 on the Ensemble */

/**
 * @brief Move bytes into the TX FIFO until it is full; never waits.
 *
 * Call with interrupts locked, so no other writer can take the free place
 * between the USR read and the THR write (a byte written to a full FIFO is
 * lost).  One call moves at most one FIFO depth, which bounds that time.
 * The FIFOs must be on; reading USR does not clear the LSR error flags.
 *
 * @return Bytes moved.
 */
static inline size_t alp_dw_uart_tx_push(uintptr_t base, const uint8_t *data, size_t len)
{
	size_t n = 0;

	while (n < len && n < ALP_DW_UART_FIFO_DEPTH &&
	       (sys_read32(base + ALP_DW_UART_USR_OFF) & ALP_DW_UART_USR_TFNF) != 0U) {
		sys_write32(data[n], base + ALP_DW_UART_THR_OFF);
		n++;
	}
	return n;
}

/** What alp_uart_tx_timed() needs from its surroundings. */
struct alp_uart_tx_io {
	/** Hand over what fits now, without waiting; returns the byte count. */
	size_t (*push)(void *ctx, const uint8_t *data, size_t len);
	void *ctx;
	/** System tick counter; may wrap around. */
	uint32_t (*now_ticks)(void);
	/** Give the CPU away for about one tick. */
	void (*sleep_tick)(void);
};

/**
 * @brief Time limit in ticks, rounded so that it never ends early.
 *
 * The start can lie just before a tick edge, so the first tick counted may be
 * almost no time at all: one more tick than the time itself needs.
 *
 * @return 0 for 0; UINT64_MAX (never reached) for UINT32_MAX.
 */
static inline uint64_t alp_uart_tx_limit(uint32_t timeout_ms)
{
	if (timeout_ms == 0U) {
		return 0U;
	}
	return timeout_ms == UINT32_MAX ? UINT64_MAX : k_ms_to_ticks_ceil64(timeout_ms) + 1U;
}

/**
 * @brief Push @p data until all is accepted, the time is up or the port closes.
 *
 * One push per tick: a baud rate that sends a whole FIFO in less than the
 * sleep leaves the line idle in between.
 *
 * @param io         Transmitter, clock and sleep.
 * @param data       Bytes to send.
 * @param len        Byte count.
 * @param written    Set to the bytes accepted, on every return.
 * @param timeout_ms 0 = one push, no sleep; UINT32_MAX = no deadline.
 * @param closing    Set by the closer (alp_handle_mark_closing()).
 *
 * @return ALP_OK / ALP_ERR_NOT_READY (closing) / ALP_ERR_TIMEOUT.
 */
static inline alp_status_t alp_uart_tx_timed(const struct alp_uart_tx_io *io,
                                             const uint8_t               *data,
                                             size_t                       len,
                                             size_t                      *written,
                                             uint32_t                     timeout_ms,
                                             const bool                  *closing)
{
	const uint64_t limit   = alp_uart_tx_limit(timeout_ms);
	uint32_t       last    = io->now_ticks();
	uint64_t       elapsed = 0; /* summed from differences, so a clock wrap does not matter */

	*written = 0;
	for (;;) {
		*written += io->push(io->ctx, data + *written, len - *written);
		if (*written >= len) {
			return ALP_OK;
		}
		if (__atomic_load_n(closing, __ATOMIC_ACQUIRE)) {
			return ALP_ERR_NOT_READY;
		}
		uint32_t now = io->now_ticks();

		elapsed += (uint32_t)(now - last);
		last = now;
		if (elapsed >= limit) {
			return ALP_ERR_TIMEOUT;
		}
		io->sleep_tick();
	}
}

#endif /* ALP_SDK_SRC_BACKENDS_UART_DW_UART_TX_H */
