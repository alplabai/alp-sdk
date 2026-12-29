/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Issue #3247: alp_uart_write_timeout() and alp_uart_close() in
 * src/uart_dispatch.c, on a backend of this file whose transmitter takes
 * `room` bytes and is then stuck.  Its write_timeout op runs the same loop as
 * the Alif backend.
 */
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/irq_offload.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <alp/backend.h>
#include <alp/peripheral.h>

#include "alp_slot_claim.h"
#include "dw_uart_tx.h"
#include "uart_ops.h"

static size_t room;
static size_t accepted;

static alp_status_t
m_open(const alp_uart_config_t *cfg, alp_uart_backend_state_t *st, alp_capabilities_t *caps)
{
	ARG_UNUSED(caps);
	st->port_id = cfg->port_id;
	return ALP_OK;
}

static alp_status_t m_write(alp_uart_backend_state_t *st, const uint8_t *data, size_t len)
{
	ARG_UNUSED(st);
	ARG_UNUSED(data);
	ARG_UNUSED(len);
	return ALP_OK;
}

/* A read that needs its whole time and then succeeds. */
static alp_status_t
m_read(alp_uart_backend_state_t *st, uint8_t *data, size_t len, uint32_t timeout_ms)
{
	ARG_UNUSED(st);
	k_msleep((int32_t)timeout_ms);
	memset(data, 0xA5, len);
	return ALP_OK;
}

static size_t m_push(void *ctx, const uint8_t *data, size_t len)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(data);
	size_t n = MIN(len, room - accepted);

	accepted += n;
	return n;
}

static uint32_t m_now(void)
{
	return (uint32_t)k_uptime_ticks();
}

static alp_status_t m_write_timeout(alp_uart_backend_state_t *st,
                                    const uint8_t            *data,
                                    size_t                    len,
                                    size_t                   *written,
                                    uint32_t                  timeout_ms)
{
	const struct alp_uart_tx_io io = {
		.push       = m_push,
		.now_ticks  = m_now,
		.sleep_tick = alp_slot_sleep_tick,
	};

	return alp_uart_tx_timed(&io, data, len, written, timeout_ms, &st->closing);
}

static const alp_uart_ops_t m_ops = {
	.open          = m_open,
	.write         = m_write,
	.read          = m_read,
	.write_timeout = m_write_timeout,
};

ALP_BACKEND_REGISTER(uart,
                     test_stuck_tx,
                     {
                         .silicon_ref = "*",
                         .vendor      = "test",
                         .priority    = 200,
                         .ops         = &m_ops,
                     });

static alp_uart_t *open_port(void)
{
	alp_uart_config_t cfg = ALP_UART_CONFIG_DEFAULT(0);

	return alp_uart_open(&cfg);
}

static uint8_t msg[20];

/* ---- One helper thread per job; all jobs report through their struct ---- */

struct job {
	alp_uart_t     *port;
	uint32_t        timeout_ms;
	alp_status_t    rc;
	size_t          written;
	struct k_thread thread;
};

static K_THREAD_STACK_DEFINE(stack_a, 2048);
static K_THREAD_STACK_DEFINE(stack_b, 2048);
static struct job job_a;
static struct job job_b;

static void do_write(void *p, void *b, void *c)
{
	struct job *j = p;

	ARG_UNUSED(b);
	ARG_UNUSED(c);
	j->rc = alp_uart_write_timeout(j->port, msg, sizeof(msg), &j->written, j->timeout_ms);
}

static void do_read(void *p, void *b, void *c)
{
	struct job *j = p;
	uint8_t     buf[4];

	ARG_UNUSED(b);
	ARG_UNUSED(c);
	j->rc = alp_uart_read(j->port, buf, sizeof(buf), j->timeout_ms);
}

static void do_close(void *p, void *b, void *c)
{
	struct job *j = p;

	ARG_UNUSED(b);
	ARG_UNUSED(c);
	alp_uart_close(j->port);
	j->rc = ALP_OK;
}

static void start(struct job       *j,
                  k_thread_stack_t *stack,
                  k_thread_entry_t  entry,
                  alp_uart_t       *port,
                  uint32_t          timeout_ms)
{
	j->port       = port;
	j->timeout_ms = timeout_ms;
	j->rc         = ALP_ERR_IO;
	j->written    = SIZE_MAX;
	k_thread_create(&j->thread,
	                stack,
	                K_THREAD_STACK_SIZEOF(stack_a),
	                entry,
	                j,
	                NULL,
	                NULL,
	                K_PRIO_PREEMPT(1),
	                0,
	                K_NO_WAIT);
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	room     = 5u;
	accepted = 0u;
}

ZTEST_SUITE(uart_write_timeout, NULL, NULL, before, NULL, NULL);

ZTEST(uart_write_timeout, test_partial_count_and_resume)
{
	alp_uart_t *port    = open_port();
	size_t      written = 77u;

	zassert_not_null(port);

	int64_t t0 = k_uptime_get();

	zassert_equal(alp_uart_write_timeout(port, msg, sizeof(msg), &written, 30u), ALP_ERR_TIMEOUT);
	zassert_equal(written, 5u);
	int64_t dt = k_uptime_get() - t0;
	zassert_true(dt >= 30 && dt <= 60, "took %lld ms", dt);

	room = sizeof(msg);
	zassert_equal(alp_uart_write_timeout(port, msg + 5, sizeof(msg) - 5, &written, 30u), ALP_OK);
	zassert_equal(written, 15u);
	alp_uart_close(port);
}

ZTEST(uart_write_timeout, test_argument_checks)
{
	alp_uart_t *port    = open_port();
	size_t      written = 77u;

	zassert_not_null(port);
	zassert_equal(alp_uart_write_timeout(NULL, msg, 1u, &written, 0u), ALP_ERR_NOT_READY);
	zassert_equal(written, 0u);

	written = 77u;
	zassert_equal(alp_uart_write_timeout(port, NULL, 1u, &written, 0u), ALP_ERR_INVAL);
	zassert_equal(written, 0u);

	written = 77u;
	zassert_equal(alp_uart_write_timeout(port, NULL, 0u, &written, 0u), ALP_OK);
	zassert_equal(written, 0u);

	/* written may be NULL on success and on a timeout. */
	zassert_equal(alp_uart_write_timeout(port, msg, 2u, NULL, 0u), ALP_OK);
	zassert_equal(alp_uart_write_timeout(port, msg, sizeof(msg), NULL, 0u), ALP_ERR_TIMEOUT);
	alp_uart_close(port);

	written = 77u;
	zassert_equal(alp_uart_write_timeout(port, msg, 1u, &written, 0u), ALP_ERR_NOT_READY);
	zassert_equal(written, 0u);
}

ZTEST(uart_write_timeout, test_backend_without_the_op)
{
	static alp_uart_ops_t without;
	alp_uart_t           *port    = open_port();
	size_t                written = 77u;

	zassert_not_null(port);
	without               = m_ops;
	without.write_timeout = NULL;
	port->state.ops       = &without;
	zassert_equal(alp_uart_write_timeout(port, msg, 1u, &written, 0u), ALP_ERR_NOSUPPORT);
	zassert_equal(written, 0u);
	zassert_equal(accepted, 0u);
	alp_uart_close(port);
}

static alp_uart_t  *isr_port;
static alp_status_t isr_rc;
static size_t       isr_written;

static void write_in_interrupt(const void *arg)
{
	ARG_UNUSED(arg);
	isr_rc = alp_uart_write_timeout(isr_port, msg, 1u, &isr_written, 0u);
}

ZTEST(uart_write_timeout, test_refused_in_an_interrupt)
{
	isr_port    = open_port();
	isr_rc      = ALP_OK;
	isr_written = 77u;
	zassert_not_null(isr_port);
	irq_offload(write_in_interrupt, NULL);
	zassert_equal(isr_rc, ALP_ERR_INVAL);
	zassert_equal(isr_written, 0u);
	zassert_equal(accepted, 0u);
	alp_uart_close(isr_port);
}

ZTEST(uart_write_timeout, test_second_writer_is_busy)
{
	alp_uart_t *port    = open_port();
	size_t      written = 77u;

	zassert_not_null(port);
	start(&job_a, stack_a, do_write, port, 100u);
	k_msleep(20);
	zassert_equal(accepted, 5u, "the first writer is not waiting");

	zassert_equal(alp_uart_write_timeout(port, msg, 1u, &written, 100u), ALP_ERR_BUSY);
	zassert_equal(written, 0u);

	zassert_ok(k_thread_join(&job_a.thread, K_SECONDS(2)));
	zassert_equal(job_a.rc, ALP_ERR_TIMEOUT);
	zassert_equal(job_a.written, 5u);

	/* The first one is gone, so the next is welcome. */
	room = 6u;
	zassert_equal(alp_uart_write_timeout(port, msg, 1u, &written, 0u), ALP_OK);
	alp_uart_close(port);
}

/* Without the closing flag this close() waits for a write that never ends. */
ZTEST(uart_write_timeout, test_close_ends_an_endless_write)
{
	alp_uart_t *port    = open_port();
	size_t      written = 0u;

	zassert_not_null(port);
	start(&job_a, stack_a, do_write, port, UINT32_MAX);
	k_msleep(50);
	zassert_equal(accepted, 5u, "the writer is not waiting");

	start(&job_b, stack_b, do_close, port, 0u);
	zassert_ok(k_thread_join(&job_b.thread, K_SECONDS(2)), "close() did not return");
	zassert_ok(k_thread_join(&job_a.thread, K_SECONDS(2)), "the write did not return");
	zassert_equal(job_a.rc, ALP_ERR_NOT_READY);
	zassert_equal(job_a.written, 5u);

	/* The pool has one slot: it must be free again, and clean. */
	alp_uart_t *again = open_port();

	zassert_equal_ptr(again, port);
	room = 5u + 3u;
	zassert_equal(alp_uart_write_timeout(again, msg, 4u, &written, 20u), ALP_ERR_TIMEOUT);
	zassert_equal(written, 3u);
	alp_uart_close(again);
}

/* A read does not look at the closing flag: close() waits for it, as before. */
ZTEST(uart_write_timeout, test_close_still_waits_for_a_read)
{
	alp_uart_t *port = open_port();

	zassert_not_null(port);
	start(&job_a, stack_a, do_read, port, 100u);
	k_msleep(20);
	alp_uart_close(port);
	zassert_ok(k_thread_join(&job_a.thread, K_NO_WAIT), "close() returned before the read");
	zassert_equal(job_a.rc, ALP_OK);
}
