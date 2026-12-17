/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * <alp/peripheral.h> -- UART binding-layer smoke tests.  Extracted
 * from main.c in §C.16.  Includes the UART RX-ringbuf surface
 * (alp_uart_rx_ringbuf_*) since it sits behind the same backend.
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/serial/uart_emul.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/ztest.h>

#include "alp/peripheral.h"
#include "lsr_uart.h"

/* alp-uart1 is a zephyr,uart-emul alias -- native_sim's overlays define
 * it (boards/native_sim.overlay, boards/native_sim_native_64.overlay)
 * but a real board has no emulated UART to alias, so any target
 * without the alias must still compile this file. */
#define HAVE_UART1_NODE DT_NODE_HAS_STATUS(DT_ALIAS(alp_uart1), okay)

/* alp-uart0 is mandatory on every target this suite builds for, but
 * WHICH driver backs it is not: before Zephyr 4.5 native_sim's uart0
 * ("zephyr,native-pty-uart") implemented neither .configure nor
 * .config_get, so uart_configure() returned -ENOSYS; 4.5 added a
 * .configure that accepts anything. The RTS/CTS refusal test below
 * therefore probes the live driver instead of assuming which one it is. */

ZTEST(alp_peripheral, test_uart_open_close_roundtrip)
{
	alp_uart_t *u = alp_uart_open(&(alp_uart_config_t){
	    .port_id   = 0,
	    .baudrate  = 115200,
	    .data_bits = 8,
	    .stop_bits = 1,
	    .parity    = ALP_UART_PARITY_NONE,
	});
	zassert_not_null(u, "alp_uart_open should succeed for port_id=0");
	alp_uart_close(u);
}

ZTEST(alp_peripheral, test_uart_invalid_port_returns_null)
{
	alp_uart_t *u = alp_uart_open(&(alp_uart_config_t){ .port_id = 99 });
	zassert_is_null(u, "out-of-range port_id must yield NULL");
}

/* #1639: ALP_UART_FLOW_XON_XOFF has no Zephyr uart_config.flow_ctrl
 * equivalent (NONE / RTS_CTS / DTR_DSR / RS485 only) -- the backend
 * refuses it up front, before ever calling uart_configure(), so this
 * is deterministic on native_sim regardless of what the emulated
 * driver would otherwise accept. */
ZTEST(alp_peripheral, test_uart_open_rejects_xon_xoff_flow_control)
{
	alp_uart_t *u = alp_uart_open(&(alp_uart_config_t){
	    .port_id      = 0,
	    .baudrate     = 115200,
	    .data_bits    = 8,
	    .stop_bits    = 1,
	    .parity       = ALP_UART_PARITY_NONE,
	    .flow_control = ALP_UART_FLOW_XON_XOFF,
	});
	zassert_is_null(u, "XON/XOFF has no Zephyr flow_ctrl mapping");
	zassert_equal(alp_last_error(), ALP_ERR_NOSUPPORT, NULL);
}

/* #1639 (review follow-up): when the controller cannot attempt runtime
 * configuration at all (uart_configure() -> -ENOSYS/-ENOTSUP; native_sim's
 * uart0 did this before Zephyr 4.5), a caller that asked for real flow
 * control must be refused rather than silently getting ALP_OK for
 * devicetree-only params the driver never saw.  Skipped when the controller
 * can configure flow control. */
ZTEST(alp_peripheral, test_uart_open_rejects_rts_cts_when_controller_cannot_configure)
{
	/* Skip when uart0's controller CAN configure flow control at runtime. */
	const struct device *dev = DEVICE_DT_GET(DT_ALIAS(alp_uart0));
	struct uart_config  probe = {
	    .baudrate  = 115200,
	    .parity    = UART_CFG_PARITY_NONE,
	    .stop_bits = UART_CFG_STOP_BITS_1,
	    .data_bits = UART_CFG_DATA_BITS_8,
	    .flow_ctrl = UART_CFG_FLOW_CTRL_RTS_CTS,
	};
	int probe_rc = uart_configure(dev, &probe);

	if (probe_rc != -ENOSYS && probe_rc != -ENOTSUP) {
		ztest_test_skip();
	}

	alp_uart_t *u = alp_uart_open(&(alp_uart_config_t){
	    .port_id      = 0,
	    .baudrate     = 115200,
	    .data_bits    = 8,
	    .stop_bits    = 1,
	    .parity       = ALP_UART_PARITY_NONE,
	    .flow_control = ALP_UART_FLOW_RTS_CTS,
	});
	zassert_is_null(u, "uart0 cannot configure flow control at runtime");
	zassert_equal(alp_last_error(), ALP_ERR_NOSUPPORT, NULL);
}

/* ------------------------------------------------------------------ */
/* #626: alp_uart_read() timeout_ms contract.                          */
/*                                                                     */
/* timeout_ms == 0 is a single non-blocking poll; a positive value     */
/* bounds the ENTIRE call; a deadline reached before len bytes is     */
/* ALP_ERR_TIMEOUT even if some arrived (ALP_OK = all len, #2934) -- see*/
/* alp_uart_read() in <alp/peripheral.h> and its Yocto twin in         */
/* src/yocto/peripheral_uart.c (#595/#621).                            */
/*                                                                     */
/* port_id 1 (alp-uart1) is a zephyr,uart-emul device, not native_sim's*/
/* real uart0 -- unlike uart0, its RX FIFO can be filled directly with */
/* uart_emul_put_rx_data(), which is what lets these tests drive the   */
/* read path deterministically without a live external UART peer.     */
/* ------------------------------------------------------------------ */

#if HAVE_UART1_NODE

static const struct device *const _uart1_emul_dev = DEVICE_DT_GET(DT_ALIAS(alp_uart1));

static alp_uart_t *_open_uart1(void)
{
	/* Every RX byte from a prior test must be gone before the next
     * one opens the port -- otherwise a leftover byte would turn a
     * "no data" case into a "data available" case. */
	uart_emul_flush_rx_data(_uart1_emul_dev);
	(void)uart_err_check(_uart1_emul_dev); /* drop a latched error from a prior test */
	return alp_uart_open(&(alp_uart_config_t){
	    .port_id   = 1,
	    .baudrate  = 115200,
	    .data_bits = 8,
	    .stop_bits = 1,
	    .parity    = ALP_UART_PARITY_NONE,
	});
}

ZTEST(alp_peripheral, test_uart_read_zero_timeout_no_data_returns_immediately)
{
	alp_uart_t *u = _open_uart1();
	zassert_not_null(u, "alp_uart_open should succeed for port_id=1");

	uint8_t       byte    = 0xAAu;
	const int64_t before  = k_uptime_get();
	alp_status_t  s       = alp_uart_read(u, &byte, 1, 0);
	const int64_t elapsed = k_uptime_get() - before;

	zassert_equal(
	    s, ALP_ERR_TIMEOUT, "empty RX + timeout_ms=0 must be ALP_ERR_TIMEOUT, got %d", (int)s);
	/* Generous margin: this must be a single poll, not the old
     * accidental "block forever" (or even a short k_msleep(1) loop). */
	zassert_true(elapsed < 10, "timeout_ms=0 slept instead of polling once (%lld ms)", elapsed);

	alp_uart_close(u);
}

ZTEST(alp_peripheral, test_uart_read_zero_timeout_with_queued_byte_returns_ok)
{
	alp_uart_t *u = _open_uart1();
	zassert_not_null(u);

	uint8_t sent = 0x42u;
	zassert_equal(uart_emul_put_rx_data(_uart1_emul_dev, &sent, 1), 1u);

	uint8_t      got = 0;
	alp_status_t s   = alp_uart_read(u, &got, 1, 0);
	zassert_equal(s, ALP_OK, "queued byte + timeout_ms=0 must return ALP_OK, got %d", (int)s);
	zassert_equal(got, sent);

	alp_uart_close(u);
}

ZTEST(alp_peripheral, test_uart_read_finite_timeout_no_data_bounds_the_wait)
{
	alp_uart_t *u = _open_uart1();
	zassert_not_null(u);

	uint8_t       byte    = 0;
	const int64_t before  = k_uptime_get();
	alp_status_t  s       = alp_uart_read(u, &byte, 1, 50);
	const int64_t elapsed = k_uptime_get() - before;

	zassert_equal(
	    s, ALP_ERR_TIMEOUT, "no data before deadline must be ALP_ERR_TIMEOUT, got %d", (int)s);
	zassert_true(elapsed >= 50, "finite timeout returned early (%lld ms < 50)", elapsed);
	/* One absolute deadline for the WHOLE call -- must not run away
     * into a much longer wait (generous margin for scheduler jitter). */
	zassert_true(elapsed < 500, "finite timeout ran long past its deadline (%lld ms)", elapsed);

	alp_uart_close(u);
}

ZTEST(alp_peripheral, test_uart_read_data_available_returns_promptly)
{
	alp_uart_t *u = _open_uart1();
	zassert_not_null(u);

	uint8_t sent = 0x7Eu;
	zassert_equal(uart_emul_put_rx_data(_uart1_emul_dev, &sent, 1), 1u);

	uint8_t       got     = 0;
	const int64_t before  = k_uptime_get();
	alp_status_t  s       = alp_uart_read(u, &got, 1, 1000);
	const int64_t elapsed = k_uptime_get() - before;

	zassert_equal(s, ALP_OK, "got %d", (int)s);
	zassert_equal(got, sent);
	zassert_true(elapsed < 50,
	             "read with data already queued must not wait out the deadline (%lld ms)",
	             elapsed);

	alp_uart_close(u);
}

ZTEST(alp_peripheral, test_uart_read_partial_arrival_then_deadline_returns_timeout)
{
	alp_uart_t *u = _open_uart1();
	zassert_not_null(u);

	/* Only the first of the two requested bytes ever arrives -- the
     * deadline expires with a partial read in flight.  ALP_OK means all
     * len bytes (issue #2934), so this is ALP_ERR_TIMEOUT. */
	uint8_t sent = 0x01u;
	zassert_equal(uart_emul_put_rx_data(_uart1_emul_dev, &sent, 1), 1u);

	uint8_t      buf[2] = { 0, 0 };
	alp_status_t s      = alp_uart_read(u, buf, sizeof(buf), 60);
	zassert_equal(s, ALP_ERR_TIMEOUT, "partial read at deadline must time out, got %d", (int)s);

	alp_uart_close(u);
}

/* #2934: an RX overrun must be reported, not returned as ALP_OK.  uart_emul
 * latches UART_ERROR_OVERRUN when put_rx_data() overflows its 256-byte FIFO --
 * the same condition a DW UART raises when a burst outruns the poll loop. */
ZTEST(alp_peripheral, test_uart_read_polled_overrun_reports_io_not_ok)
{
	alp_uart_t *u = _open_uart1();
	zassert_not_null(u);

	static uint8_t burst[300];
	memset(burst, 0x5a, sizeof(burst));
	zassert_equal(uart_emul_put_rx_data(_uart1_emul_dev, burst, sizeof(burst)), 256u);

	uint8_t dst[16];
	zassert_equal(alp_uart_read(u, dst, sizeof(dst), 10),
	              ALP_ERR_IO,
	              "overrun must not be reported as ALP_OK");
	/* The error is consumed by the report; the bytes that did fit are readable. */
	zassert_equal(alp_uart_read(u, dst, sizeof(dst), 10), ALP_OK);
	alp_uart_close(u);
}

/* #2934: on ns16550 (Alif UART0..3) uart_poll_in() reads LSR, which clears
 * the same OE/PE/FE latch uart_err_check() reports.  An overrun raised after
 * poll N is wiped by poll N+1, so a check only before/after the loop never sees
 * it.  port 2 is src/lsr_uart.c, whose poll_in() clears the latch the same way. */
#if DT_NODE_HAS_STATUS(DT_ALIAS(alp_uart2), okay)
ZTEST(alp_peripheral, test_uart_read_overrun_mid_loop_survives_lsr_clearing_poll)
{
	lsr_uart_reset();
	alp_uart_t *u = alp_uart_open(&(alp_uart_config_t){
	    .port_id   = 2,
	    .baudrate  = 115200,
	    .data_bits = 8,
	    .stop_bits = 1,
	    .parity    = ALP_UART_PARITY_NONE,
	});
	zassert_not_null(u);

	static const uint8_t burst[4] = { 1, 2, 3, 4 };
	lsr_uart_push(burst, sizeof(burst));
	lsr_uart_overrun_after_polls(2);

	uint8_t dst[4];
	zassert_equal(alp_uart_read(u, dst, sizeof(dst), 50),
	              ALP_ERR_IO,
	              "an overrun between polls must not be wiped by the next poll");
	alp_uart_close(u);
	lsr_uart_reset();
}

/* #2934: an overrun during TX (ns16550 poll_out clears the latch) must still be
 * reported by the next read.  Byte 1's TX latches OVERRUN; z_write's check
 * before byte 2 must latch it into the port's sticky flag, since byte 2's
 * poll_out would clear it. */
ZTEST(alp_peripheral, test_uart_write_latches_overrun_seen_during_tx_for_next_read)
{
	lsr_uart_reset();
	alp_uart_t *u = alp_uart_open(&(alp_uart_config_t){
	    .port_id   = 2,
	    .baudrate  = 115200,
	    .data_bits = 8,
	    .stop_bits = 1,
	    .parity    = ALP_UART_PARITY_NONE,
	});
	zassert_not_null(u);

	static const uint8_t tx[2] = { 0x31, 0x32 };
	static const uint8_t rx[1] = { 0x41 };
	lsr_uart_push(rx, sizeof(rx));
	lsr_uart_overrun_after_tx(1);
	zassert_equal(alp_uart_write(u, tx, sizeof(tx)), ALP_OK);

	uint8_t dst[1];
	zassert_equal(alp_uart_read(u, dst, sizeof(dst), 50), ALP_ERR_IO);
	/* Reported once. */
	zassert_equal(alp_uart_read(u, dst, sizeof(dst), 50), ALP_OK);
	alp_uart_close(u);
	lsr_uart_reset();
}
#endif /* alp-uart2 */

/* #1639 (review follow-up): uart_emul's .configure stores whatever it
 * is given and always returns 0 (drivers/serial/uart_emul.c) -- exactly
 * the "reports success but a driver could ignore the field" shape the
 * z_open() post-configure uart_config_get() readback exists to catch.
 * Because uart_emul's .config_get faithfully mirrors what was stored,
 * this asserts the OTHER half of that guard: a driver that DOES honour
 * RTS/CTS must not be false-rejected, and the value that reaches the
 * driver really is UART_CFG_FLOW_CTRL_RTS_CTS, not just whatever
 * alp_uart_open() returned. */
ZTEST(alp_peripheral, test_uart_open_rts_cts_reaches_the_driver_on_uart1)
{
	alp_uart_t *u = alp_uart_open(&(alp_uart_config_t){
	    .port_id      = 1,
	    .baudrate     = 115200,
	    .data_bits    = 8,
	    .stop_bits    = 1,
	    .parity       = ALP_UART_PARITY_NONE,
	    .flow_control = ALP_UART_FLOW_RTS_CTS,
	});
	zassert_not_null(u, "uart_emul honours flow_ctrl, open should succeed");

	struct uart_config back = { 0 };
	zassert_equal(uart_config_get(_uart1_emul_dev, &back), 0);
	zassert_equal(back.flow_ctrl,
	              UART_CFG_FLOW_CTRL_RTS_CTS,
	              "ALP_UART_FLOW_RTS_CTS must reach the driver as RTS_CTS");

	alp_uart_close(u);
}

#endif /* HAVE_UART1_NODE */

/* UART RX ringbuf: failure paths exercised on every build.  On builds
 * without CONFIG_ALP_SDK_UART_RX_RINGBUF the attach helper returns
 * NULL with ALP_ERR_NOSUPPORT regardless of arguments.  On builds with
 * the feature on, attach validates args + returns INVAL on NULL/zero
 * inputs.  Either way the binding compiles and the failure path is
 * deterministic.  Successful attach against a real device -- double
 * attach, detach, and close-cleanup -- is exercised further down under
 * native_sim's own uart0 (see the #600 section, CONFIG_ALP_SDK_UART_RX_RINGBUF
 * block); only true silicon RX byte delivery is parked behind an
 * explicitly-invoked bench run (docs/ci/HW-IN-LOOP.md). */
ZTEST(alp_peripheral, test_uart_rx_ringbuf_attach_null_port)
{
	uint8_t                buf[64];
	alp_uart_rx_ringbuf_t *rb = alp_uart_rx_ringbuf_attach(NULL, buf, sizeof(buf));
	zassert_is_null(rb, "NULL port must yield NULL");
	/* Either ALP_ERR_INVAL (feature on) or ALP_ERR_NOSUPPORT (feature off);
     * both are valid sentinels for a refused attach.  We just assert
     * "not OK" via the non-null absence of a handle above. */
}

ZTEST(alp_peripheral, test_uart_rx_ringbuf_pop_null_fails_safely)
{
	size_t       got = 99;
	uint8_t      dst[4];
	alp_status_t s = alp_uart_rx_ringbuf_pop(NULL, dst, sizeof(dst), &got);
	/* Exact code depends on whether the build has the feature on
     * (NOT_READY) or off (NOSUPPORT).  Either is a refusal -- the
     * contract is "does not write to out, zeroes got". */
	zassert_not_equal(s, ALP_OK, "NULL handle must not return ALP_OK");
	zassert_equal(got, 0u, "got must be zeroed on failure");
}

ZTEST(alp_peripheral, test_uart_rx_ringbuf_count_null_is_zero)
{
	zassert_equal(alp_uart_rx_ringbuf_count(NULL), 0u);
}

ZTEST(alp_peripheral, test_uart_rx_ringbuf_detach_null_is_safe)
{
	/* Must not crash. */
	alp_uart_rx_ringbuf_detach(NULL);
}

/* ---------- #600: exclusive ownership + parent-close cleanup -------------- */
/*
 * These run only on the CONFIG_ALP_SDK_UART_RX_RINGBUF=y +
 * CONFIG_UART_INTERRUPT_DRIVEN=y overlay (prj_uart_ringbuf.conf), where
 * port_id 0 is native_sim's real uart0 device -- attach actually
 * succeeds here (unlike the NULL/NOSUPPORT paths above), so double
 * attach, detach, reopen, and pool-reuse are all exercisable under
 * native_sim without HIL.
 */
#if defined(CONFIG_ALP_SDK_UART_RX_RINGBUF)

ZTEST(alp_peripheral, test_uart_rx_ringbuf_double_attach_rejected_busy)
{
	alp_uart_t *u = alp_uart_open(&(alp_uart_config_t){
	    .port_id   = 0,
	    .baudrate  = 115200,
	    .data_bits = 8,
	    .stop_bits = 1,
	    .parity    = ALP_UART_PARITY_NONE,
	});
	zassert_not_null(u, "alp_uart_open should succeed for port_id=0");

	static uint8_t backing_a[64];
	static uint8_t backing_b[64];

	alp_uart_rx_ringbuf_t *rb_a = alp_uart_rx_ringbuf_attach(u, backing_a, sizeof(backing_a));
	zassert_not_null(rb_a, "first attach on a real device must succeed");

	/* Second attach while the first is still live must be refused --
     * NOT silently steal the IRQ callback out from under rb_a. */
	alp_uart_rx_ringbuf_t *rb_b = alp_uart_rx_ringbuf_attach(u, backing_b, sizeof(backing_b));
	zassert_is_null(rb_b, "second attach while one is live must be refused");
	zassert_equal(alp_last_error(), ALP_ERR_BUSY);

	alp_uart_rx_ringbuf_detach(rb_a);
	alp_uart_close(u);
}

ZTEST(alp_peripheral, test_uart_rx_ringbuf_detach_then_reattach_succeeds)
{
	alp_uart_t *u = alp_uart_open(&(alp_uart_config_t){
	    .port_id   = 0,
	    .baudrate  = 115200,
	    .data_bits = 8,
	    .stop_bits = 1,
	    .parity    = ALP_UART_PARITY_NONE,
	});
	zassert_not_null(u);

	static uint8_t backing_a[64];
	static uint8_t backing_b[64];

	alp_uart_rx_ringbuf_t *rb_a = alp_uart_rx_ringbuf_attach(u, backing_a, sizeof(backing_a));
	zassert_not_null(rb_a);

	/* Explicit detach releases exclusive ownership -- a fresh attach
     * on the same port must now succeed. */
	alp_uart_rx_ringbuf_detach(rb_a);

	alp_uart_rx_ringbuf_t *rb_b = alp_uart_rx_ringbuf_attach(u, backing_b, sizeof(backing_b));
	zassert_not_null(rb_b, "attach after explicit detach must succeed");

	alp_uart_rx_ringbuf_detach(rb_b);
	alp_uart_close(u);
}

ZTEST(alp_peripheral, test_uart_close_detaches_ringbuf_without_explicit_detach)
{
	alp_uart_t *u = alp_uart_open(&(alp_uart_config_t){
	    .port_id   = 0,
	    .baudrate  = 115200,
	    .data_bits = 8,
	    .stop_bits = 1,
	    .parity    = ALP_UART_PARITY_NONE,
	});
	zassert_not_null(u);

	static uint8_t backing[64];

	alp_uart_rx_ringbuf_t *rb = alp_uart_rx_ringbuf_attach(u, backing, sizeof(backing));
	zassert_not_null(rb, "attach must succeed before exercising close cleanup");

	/* Close WITHOUT detaching first -- the parent must detach/tear
     * down the IRQ path itself so the handle can't outlive its port. */
	alp_uart_close(u);

	/* A second, caller-issued detach on the now-stale handle must be
     * a safe no-op (the pool slot was already released by close). */
	alp_uart_rx_ringbuf_detach(rb);
	zassert_equal(alp_uart_rx_ringbuf_count(rb), 0u);
}

ZTEST(alp_peripheral, test_uart_reopen_after_close_allows_fresh_attach_pool_reuse)
{
	alp_uart_t *u1 = alp_uart_open(&(alp_uart_config_t){
	    .port_id   = 0,
	    .baudrate  = 115200,
	    .data_bits = 8,
	    .stop_bits = 1,
	    .parity    = ALP_UART_PARITY_NONE,
	});
	zassert_not_null(u1);

	static uint8_t backing_1[64];
	static uint8_t backing_2[64];

	alp_uart_rx_ringbuf_t *rb1 = alp_uart_rx_ringbuf_attach(u1, backing_1, sizeof(backing_1));
	zassert_not_null(rb1);

	/* Close port A with its ring buffer still attached -- exercises
     * the same pool slot (both the UART handle pool and the ring
     * buffer pool are static arrays) being handed to a brand-new
     * logical owner afterwards. */
	alp_uart_close(u1);

	alp_uart_t *u2 = alp_uart_open(&(alp_uart_config_t){
	    .port_id   = 0,
	    .baudrate  = 115200,
	    .data_bits = 8,
	    .stop_bits = 1,
	    .parity    = ALP_UART_PARITY_NONE,
	});
	zassert_not_null(u2, "reopen after close must succeed");

	alp_uart_rx_ringbuf_t *rb2 = alp_uart_rx_ringbuf_attach(u2, backing_2, sizeof(backing_2));
	zassert_not_null(rb2,
	                 "fresh attach on the reopened port must succeed, "
	                 "not be refused by a stale back-ref surviving pool reuse");

	alp_uart_rx_ringbuf_detach(rb2);
	alp_uart_close(u2);
}

#if HAVE_UART1_NODE

/* #2934: ring overflow is counted by the ISR and reported by the next pop/read. */
ZTEST(alp_peripheral, test_uart_rx_ringbuf_overflow_reported_by_pop)
{
	alp_uart_t *u = _open_uart1();
	zassert_not_null(u);
	static uint8_t         backing[16]; /* 15 usable */
	alp_uart_rx_ringbuf_t *rb = alp_uart_rx_ringbuf_attach(u, backing, sizeof(backing));
	zassert_not_null(rb);

	static uint8_t burst[64];
	memset(burst, 0x11, sizeof(burst));
	zassert_equal(uart_emul_put_rx_data(_uart1_emul_dev, burst, sizeof(burst)), 64u);
	k_msleep(100); /* let the emul IRQ work item run the ISR */

	uint8_t dst[64];
	size_t  got = 0;
	zassert_equal(alp_uart_rx_ringbuf_pop(rb, dst, sizeof(dst), &got), ALP_ERR_IO);
	zassert_equal(got, 15u, "buffered bytes are still delivered");
	/* Reported once; the next pop is clean. */
	zassert_equal(alp_uart_rx_ringbuf_pop(rb, dst, sizeof(dst), &got), ALP_OK);
	alp_uart_close(u);
}

ZTEST(alp_peripheral, test_uart_read_overflowed_ring_reports_io)
{
	alp_uart_t *u = _open_uart1();
	zassert_not_null(u);
	static uint8_t backing[16];
	zassert_not_null(alp_uart_rx_ringbuf_attach(u, backing, sizeof(backing)));

	static uint8_t burst[64];
	memset(burst, 0x22, sizeof(burst));
	(void)uart_emul_put_rx_data(_uart1_emul_dev, burst, sizeof(burst));
	k_msleep(100);

	uint8_t dst[8];
	zassert_equal(alp_uart_read(u, dst, sizeof(dst), 50), ALP_ERR_IO);
	alp_uart_close(u);
}

/* #2934: with a ring attached read() drains the ring, blocking on the ISR
 * wake-up when the ring is not yet full. */
ZTEST(alp_peripheral, test_uart_read_drains_attached_ring)
{
	alp_uart_t *u = _open_uart1();
	zassert_not_null(u);
	static uint8_t backing[64];
	zassert_not_null(alp_uart_rx_ringbuf_attach(u, backing, sizeof(backing)));

	static const uint8_t first[4]  = { 1, 2, 3, 4 };
	static const uint8_t second[4] = { 5, 6, 7, 8 };
	(void)uart_emul_put_rx_data(_uart1_emul_dev, first, sizeof(first));
	k_msleep(50);
	uint8_t dst[8] = { 0 };
	(void)uart_emul_put_rx_data(_uart1_emul_dev, second, sizeof(second));
	zassert_equal(alp_uart_read(u, dst, sizeof(dst), 200), ALP_OK);
	zassert_mem_equal(dst, "\x01\x02\x03\x04\x05\x06\x07\x08", 8);
	/* The bytes went through the ring, not the device FIFO. */
	uint8_t spare;
	zassert_equal(uart_poll_in(_uart1_emul_dev, &spare), -1);
	alp_uart_close(u);
}

/* #2934: a hardware FIFO overrun (IRQ latency) never reaches the ring, so the
 * ISR itself must notice it via uart_err_check().  uart_emul latches OVERRUN
 * when told to; the valid bytes that did arrive are still delivered. */
ZTEST(alp_peripheral, test_uart_rx_ringbuf_isr_counts_hw_overrun)
{
	alp_uart_t *u = _open_uart1();
	zassert_not_null(u);
	static uint8_t         backing[64];
	alp_uart_rx_ringbuf_t *rb = alp_uart_rx_ringbuf_attach(u, backing, sizeof(backing));
	zassert_not_null(rb);

	static const uint8_t ten[10] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9 };
	uart_emul_set_errors(_uart1_emul_dev, UART_ERROR_OVERRUN);
	zassert_equal(uart_emul_put_rx_data(_uart1_emul_dev, ten, sizeof(ten)), 10u);
	k_msleep(100);

	uint8_t dst[32];
	size_t  got = 0;
	zassert_equal(alp_uart_rx_ringbuf_pop(rb, dst, sizeof(dst), &got), ALP_ERR_IO);
	zassert_equal(got, 10u, "valid bytes are still delivered");
	zassert_equal(alp_uart_rx_ringbuf_pop(rb, dst, sizeof(dst), &got), ALP_OK);
	alp_uart_close(u);
}

/* #2934: loss already recorded is reported BEFORE read() consumes anything. */
ZTEST(alp_peripheral, test_uart_read_reports_loss_before_consuming_ring_bytes)
{
	alp_uart_t *u = _open_uart1();
	zassert_not_null(u);
	static uint8_t         backing[64];
	alp_uart_rx_ringbuf_t *rb = alp_uart_rx_ringbuf_attach(u, backing, sizeof(backing));
	zassert_not_null(rb);

	static const uint8_t five[5] = { 9, 8, 7, 6, 5 };
	uart_emul_set_errors(_uart1_emul_dev, UART_ERROR_OVERRUN);
	(void)uart_emul_put_rx_data(_uart1_emul_dev, five, sizeof(five));
	k_msleep(100);

	uint8_t dst[5];
	zassert_equal(alp_uart_read(u, dst, sizeof(dst), 50), ALP_ERR_IO);
	zassert_equal(alp_uart_rx_ringbuf_count(rb), 5u, "IO must not have consumed the ring");
	zassert_equal(alp_uart_read(u, dst, sizeof(dst), 50), ALP_OK);
	zassert_mem_equal(dst, five, sizeof(five));
	alp_uart_close(u);
}

/* #2934: with a ring attached, an overrun latched by write() surfaces at pop(). */
ZTEST(alp_peripheral, test_uart_rx_ringbuf_pop_reports_overrun_latched_by_write)
{
	alp_uart_t *u = _open_uart1();
	zassert_not_null(u);
	static uint8_t         backing[64];
	alp_uart_rx_ringbuf_t *rb = alp_uart_rx_ringbuf_attach(u, backing, sizeof(backing));
	zassert_not_null(rb);

	uart_emul_set_errors(_uart1_emul_dev, UART_ERROR_OVERRUN);
	static const uint8_t tx = 0x55;
	zassert_equal(alp_uart_write(u, &tx, 1), ALP_OK);
	/* count == 0 after the settle time: no byte reached the ring, so the
	 * ISR had nothing to drain and recorded no overflow -- the report below
	 * can only come from z_write()'s sticky latch. */
	k_msleep(50);
	zassert_equal(alp_uart_rx_ringbuf_count(rb), 0u);

	uint8_t dst[8];
	size_t  got = 0;
	zassert_equal(alp_uart_rx_ringbuf_pop(rb, dst, sizeof(dst), &got), ALP_ERR_IO);
	zassert_equal(alp_uart_rx_ringbuf_pop(rb, dst, sizeof(dst), &got), ALP_OK);
	alp_uart_close(u);
}

/* #2934: ring path -- only part of len arrives: ALP_ERR_TIMEOUT, not ALP_OK. */
ZTEST(alp_peripheral, test_uart_read_ring_partial_at_deadline_returns_timeout)
{
	alp_uart_t *u = _open_uart1();
	zassert_not_null(u);
	static uint8_t backing[64];
	zassert_not_null(alp_uart_rx_ringbuf_attach(u, backing, sizeof(backing)));

	static const uint8_t two[2] = { 0xA1, 0xA2 };
	(void)uart_emul_put_rx_data(_uart1_emul_dev, two, sizeof(two));

	uint8_t dst[4];
	zassert_equal(alp_uart_read(u, dst, sizeof(dst), 60), ALP_ERR_TIMEOUT);
	alp_uart_close(u);
}

/* #2934: a standalone detach must not wait out a blocked ring-backed read. */
static alp_uart_t      *_blocked_port;
static volatile int64_t _blocked_ms;
static volatile int     _blocked_rc;
static K_SEM_DEFINE(_blocked_started, 0, 1);
static K_THREAD_STACK_DEFINE(_blocked_stack, 2048);
static struct k_thread _blocked_thread;

static uint32_t _blocked_timeout_ms = 5000;

static void _blocked_reader(void *a, void *b, void *c)
{
	uint8_t dst[4];
	int64_t t0 = k_uptime_get();
	k_sem_give(&_blocked_started);
	_blocked_rc = alp_uart_read(_blocked_port, dst, sizeof(dst), _blocked_timeout_ms);
	_blocked_ms = k_uptime_get() - t0;
}

static void _start_blocked_reader(alp_uart_t *u, uint32_t timeout_ms)
{
	_blocked_port       = u;
	_blocked_timeout_ms = timeout_ms;
	_blocked_rc         = 1;
	k_thread_create(&_blocked_thread,
	                _blocked_stack,
	                K_THREAD_STACK_SIZEOF(_blocked_stack),
	                _blocked_reader,
	                NULL,
	                NULL,
	                NULL,
	                K_PRIO_PREEMPT(5),
	                0,
	                K_NO_WAIT);
	zassert_equal(k_sem_take(&_blocked_started, K_MSEC(1000)), 0);
	k_msleep(50); /* reader is now waiting */
}

/* #2934: thread B's write() consumes the line error into the sticky latch while
 * thread A is already blocked in a read; A must return ALP_ERR_IO, not wait out
 * the deadline or return OK over a gap.  Polled path, lsr fixture (port 2). */
#if DT_NODE_HAS_STATUS(DT_ALIAS(alp_uart2), okay)
ZTEST(alp_peripheral, test_uart_polled_read_blocked_sees_overrun_latched_by_other_threads_write)
{
	lsr_uart_reset();
	alp_uart_t *u = alp_uart_open(&(alp_uart_config_t){
	    .port_id   = 2,
	    .baudrate  = 115200,
	    .data_bits = 8,
	    .stop_bits = 1,
	    .parity    = ALP_UART_PARITY_NONE,
	});
	zassert_not_null(u);

	_start_blocked_reader(u, 400);

	/* main is higher priority than the reader and uart ops do not yield, so
	 * this write's err_check (not the reader's) takes the latch. */
	static const uint8_t tx[2] = { 0x31, 0x32 };
	lsr_uart_overrun_after_tx(1);
	zassert_equal(alp_uart_write(u, tx, sizeof(tx)), ALP_OK);

	zassert_equal(k_thread_join(&_blocked_thread, K_MSEC(1000)), 0);
	zassert_equal(_blocked_rc, ALP_ERR_IO);
	zassert_true(_blocked_ms < 300, "read took %lld ms", (long long)_blocked_ms);
	alp_uart_close(u);
	lsr_uart_reset();
}
#endif

/* Same, ring path: the writer's latch does not signal rx_sem, so the sliced
 * wait must notice it. */
ZTEST(alp_peripheral, test_uart_ring_read_blocked_sees_overrun_latched_by_other_threads_write)
{
	alp_uart_t *u = _open_uart1();
	zassert_not_null(u);
	static uint8_t backing[64];
	zassert_not_null(alp_uart_rx_ringbuf_attach(u, backing, sizeof(backing)));

	_start_blocked_reader(u, 400);

	uart_emul_set_errors(_uart1_emul_dev, UART_ERROR_OVERRUN);
	static const uint8_t tx = 0x55;
	zassert_equal(alp_uart_write(u, &tx, 1), ALP_OK);

	zassert_equal(k_thread_join(&_blocked_thread, K_MSEC(1000)), 0);
	zassert_equal(_blocked_rc, ALP_ERR_IO);
	zassert_true(_blocked_ms < 300, "read took %lld ms", (long long)_blocked_ms);
	alp_uart_close(u);
}

ZTEST(alp_peripheral, test_uart_rx_ringbuf_detach_wakes_blocked_read)
{
	alp_uart_t *u = _open_uart1();
	zassert_not_null(u);
	static uint8_t         backing[64];
	alp_uart_rx_ringbuf_t *rb = alp_uart_rx_ringbuf_attach(u, backing, sizeof(backing));
	zassert_not_null(rb);

	_blocked_port       = u;
	_blocked_rc         = 1;
	_blocked_timeout_ms = 5000;
	k_thread_create(&_blocked_thread,
	                _blocked_stack,
	                K_THREAD_STACK_SIZEOF(_blocked_stack),
	                _blocked_reader,
	                NULL,
	                NULL,
	                NULL,
	                K_PRIO_PREEMPT(5),
	                0,
	                K_NO_WAIT);
	zassert_equal(k_sem_take(&_blocked_started, K_MSEC(1000)), 0);
	k_msleep(50); /* reader is now parked on rx_sem */

	int64_t t0 = k_uptime_get();
	alp_uart_rx_ringbuf_detach(rb);
	int64_t detach_ms = k_uptime_get() - t0;

	zassert_equal(k_thread_join(&_blocked_thread, K_MSEC(1000)), 0);
	zassert_true(detach_ms < 1000, "detach took %lld ms", (long long)detach_ms);
	zassert_true(_blocked_ms < 1000, "read returned after %lld ms", (long long)_blocked_ms);
	zassert_equal(_blocked_rc, ALP_ERR_NOT_READY);
	alp_uart_close(u);
}

#endif /* HAVE_UART1_NODE */

#endif /* CONFIG_ALP_SDK_UART_RX_RINGBUF */
