/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Internal ABI between alp_uart dispatcher and per-backend
 * implementations.  NOT a public header.
 */

#ifndef ALP_BACKENDS_UART_OPS_H
#define ALP_BACKENDS_UART_OPS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <alp/backend.h>
#include <alp/cap_instance.h>
#include <alp/peripheral.h>

typedef struct alp_uart_ops alp_uart_ops_t;

typedef struct alp_uart_backend_state {
	void                 *dev; /* opaque backend device pointer
                                          * (const struct device * on Zephyr;
                                          * kept void* so the portable handle
                                          * does not pull in <zephyr/device.h>) */
	uint32_t              port_id;
	void                 *be_data;
	const alp_uart_ops_t *ops;
	/* Opaque back-ref (struct alp_uart_rx_ringbuf *) set while an RX
     * ring buffer is attached to this port; NULL otherwise.  Enforces
     * single-owner attach and lets the backend's close() detach it
     * before the handle is released.  Zephyr-only today -- other
     * backends never set this field. */
	void *rx_ringbuf;
	/* Sticky "an RX overrun/framing/parity error was seen while transmitting"
     * flag (issue #2934).  Accessed with __atomic builtins; set by the
     * backend's write path, consumed (read-and-clear) by the next read or
     * ring pop, which report it as ALP_ERR_IO.  Zephyr-only today. */
	uint32_t line_err;
	/* Set by alp_uart_close() so that a waiting write_timeout() returns; read
     * it with an atomic load.  Never cleared before the slot is re-claimed. */
	bool closing;
} alp_uart_backend_state_t;

struct alp_uart_ops {
	alp_status_t (*open)(const alp_uart_config_t  *cfg,
	                     alp_uart_backend_state_t *state,
	                     alp_capabilities_t       *caps_out);
	alp_status_t (*write)(alp_uart_backend_state_t *state, const uint8_t *data, size_t len);
	alp_status_t (*read)(alp_uart_backend_state_t *state,
	                     uint8_t                  *data,
	                     size_t                    len,
	                     uint32_t                  timeout_ms);
	void (*close)(alp_uart_backend_state_t *state);
	/* Optional: NULL makes alp_uart_write_timeout() return ALP_ERR_NOSUPPORT.
	 * Set *written on every return, poll state->closing while waiting, and
	 * never call uart_poll_out() or anything else that cannot stop. */
	alp_status_t (*write_timeout)(alp_uart_backend_state_t *state,
	                              const uint8_t            *data,
	                              size_t                    len,
	                              size_t                   *written,
	                              uint32_t                  timeout_ms);
};

struct alp_uart {
	alp_uart_backend_state_t state;
	const alp_backend_t     *backend;
	alp_capabilities_t       cached_caps;
	/* lifecycle/active_ops drive the generic open/op/close guard in
	 * src/common/alp_slot_claim.h (alp_handle_op_enter/leave/
	 * begin_close, issue #629) -- placed before in_use so the atomic-
	 * claim zeroing in src/uart_dispatch.c (memset up to
	 * offsetof(..., in_use)) resets both on every fresh claim. */
	uint8_t  lifecycle;
	uint32_t active_ops;
	bool     tx_timed_busy; /* one alp_uart_write_timeout() at a time */
	bool     in_use;
};

#endif /* ALP_BACKENDS_UART_OPS_H */
