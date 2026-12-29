/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Issue #3247: alp_dw_uart_tx_push() against a model of the DesignWare
 * registers, and alp_uart_tx_timed() -- the loop the Alif backend runs --
 * with a clock the test controls.  No real time passes here.
 */
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/sys/sys_io.h>
#include <zephyr/ztest.h>

/* ---- Register model: a TX FIFO with `room` free places ---- */

#define MODEL_BASE 0x1000u

static struct {
	size_t  room;
	size_t  count;
	size_t  lost; /* written while full, as the hardware would drop them */
	uint8_t sent[256];
	bool    bad_access;
} fifo;

static uint32_t model_read32(uintptr_t addr)
{
	if (addr != MODEL_BASE + 0x7Cu) {
		fifo.bad_access = true;
		return 0u;
	}
	/* The other USR bits must not matter: all set except TFNF. */
	return fifo.count < fifo.room ? 0xFFFFFFFFu : 0xFFFFFFFDu;
}

static void model_write32(uint32_t value, uintptr_t addr)
{
	if (addr != MODEL_BASE || value > 0xFFu) {
		fifo.bad_access = true;
		return;
	}
	if (fifo.count >= fifo.room) {
		fifo.lost++;
		return;
	}
	fifo.sent[fifo.count++] = (uint8_t)value;
}

#define sys_read32  model_read32
#define sys_write32 model_write32
#include "dw_uart_tx.h"
#undef sys_read32
#undef sys_write32

static uint8_t msg[200];

/* The limit of most cases: 50 ticks of time, plus the one for the start. */
#define LIMIT_MS ((uint32_t)k_ticks_to_ms_floor64(50u))
#define LIMIT    51u
BUILD_ASSERT(CONFIG_SYS_CLOCK_TICKS_PER_SEC <= 1000, "LIMIT_MS would round down");

/* ---- The world around the loop ---- */

static uint32_t     clock_ticks;
static uint32_t     ticks_per_sleep;
static unsigned int sleeps;
static bool         closing;
/* What happens during the sleep with this number (counted from 1). */
static unsigned int release_at;
static size_t       release_room;
static unsigned int close_at;
/* Safety net: end a loop that should have ended by itself. */
#define MAX_SLEEPS 10000u

static uint32_t test_now(void)
{
	return clock_ticks;
}

static void test_sleep(void)
{
	sleeps++;
	clock_ticks += ticks_per_sleep;
	if (sleeps == release_at) {
		fifo.room += release_room;
	}
	if (sleeps == close_at || sleeps == MAX_SLEEPS) {
		closing = true;
	}
}

static size_t test_push(void *ctx, const uint8_t *data, size_t len)
{
	return alp_dw_uart_tx_push((uintptr_t)ctx, data, len);
}

static const struct alp_uart_tx_io io = {
	.push       = test_push,
	.ctx        = (void *)(uintptr_t)MODEL_BASE,
	.now_ticks  = test_now,
	.sleep_tick = test_sleep,
};

static size_t written;

static alp_status_t timed(size_t len, uint32_t timeout_ms)
{
	written = SIZE_MAX;
	return alp_uart_tx_timed(&io, msg, len, &written, timeout_ms, &closing);
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	memset(&fifo, 0, sizeof(fifo));
	clock_ticks     = 1000u;
	ticks_per_sleep = 1u;
	sleeps          = 0u;
	closing         = false;
	release_at      = 0u;
	release_room    = 0u;
	close_at        = 0u;
	for (size_t i = 0; i < sizeof(msg); i++) {
		msg[i] = (uint8_t)(i * 7u + 1u);
	}
}

/* Whatever the case: right registers, no lost byte, the accepted bytes are
 * the first ones and in order. */
static void after(void *fixture)
{
	ARG_UNUSED(fixture);
	zassert_false(fifo.bad_access, "touched another register");
	zassert_equal(fifo.lost, 0u, "%zu bytes written to a full FIFO", fifo.lost);
	zassert_mem_equal(fifo.sent, msg, fifo.count);
	zassert_true(sleeps < MAX_SLEEPS, "the loop did not end by itself");
}

ZTEST_SUITE(uart_dw_tx, NULL, NULL, before, after, NULL);

ZTEST(uart_dw_tx, test_push_stops_when_full)
{
	fifo.room = 5u;
	zassert_equal(alp_dw_uart_tx_push(MODEL_BASE, msg, 20u), 5u);
	zassert_equal(alp_dw_uart_tx_push(MODEL_BASE, msg + 5, 15u), 0u);
	zassert_equal(fifo.count, 5u);
}

ZTEST(uart_dw_tx, test_push_stops_at_len)
{
	fifo.room = 20u;
	zassert_equal(alp_dw_uart_tx_push(MODEL_BASE, msg, 3u), 3u);
	zassert_equal(alp_dw_uart_tx_push(MODEL_BASE, msg, 0u), 0u);
	zassert_equal(fifo.count, 3u);
}

/* Interrupts are locked during a push, so it must end even if the line takes
 * the bytes as fast as they come. */
ZTEST(uart_dw_tx, test_push_moves_at_most_one_fifo)
{
	fifo.room = 200u;
	zassert_equal(alp_dw_uart_tx_push(MODEL_BASE, msg, 200u), 32u);
}

ZTEST(uart_dw_tx, test_all_accepted_at_once)
{
	fifo.room = 32u;
	zassert_equal(timed(32u, 0u), ALP_OK);
	zassert_equal(written, 32u);
	zassert_equal(sleeps, 0u);
}

ZTEST(uart_dw_tx, test_zero_timeout_never_sleeps)
{
	fifo.room = 5u;
	zassert_equal(timed(20u, 0u), ALP_ERR_TIMEOUT);
	zassert_equal(written, 5u);
	zassert_equal(sleeps, 0u);
}

ZTEST(uart_dw_tx, test_finite_timeout)
{
	fifo.room = 5u;
	zassert_equal(timed(20u, LIMIT_MS), ALP_ERR_TIMEOUT);
	zassert_equal(written, 5u);
	zassert_equal(clock_ticks - 1000u, LIMIT);
}

/* The limit is for the whole call: progress does not extend it. */
ZTEST(uart_dw_tx, test_progress_does_not_extend_the_deadline)
{
	fifo.room    = 5u;
	release_at   = 40u;
	release_room = 5u;
	zassert_equal(timed(20u, LIMIT_MS), ALP_ERR_TIMEOUT);
	zassert_equal(written, 10u);
	zassert_equal(clock_ticks - 1000u, LIMIT);
}

ZTEST(uart_dw_tx, test_partial_then_released)
{
	fifo.room    = 5u;
	release_at   = 10u;
	release_room = 100u;
	zassert_equal(timed(100u, LIMIT_MS), ALP_OK);
	zassert_equal(written, 100u);
	zassert_equal(fifo.count, 100u);
	zassert_true(sleeps < 20u, "%u sleeps", sleeps);
}

/* Room that appears during the last sleep still counts. */
ZTEST(uart_dw_tx, test_release_in_the_last_tick_is_ok)
{
	release_at   = LIMIT;
	release_room = 20u;
	zassert_equal(timed(20u, LIMIT_MS), ALP_OK);
	zassert_equal(written, 20u);
}

ZTEST(uart_dw_tx, test_forever_waits_past_any_clock_value)
{
	/* 5000 sleeps of 0x01000000 ticks: more than 19 turns of the clock. */
	ticks_per_sleep = 0x01000000u;
	release_at      = 5000u;
	release_room    = 20u;
	zassert_equal(timed(20u, UINT32_MAX), ALP_OK);
	zassert_equal(written, 20u);
	zassert_equal(sleeps, 5000u);
}

ZTEST(uart_dw_tx, test_closing_ends_the_wait_with_the_count)
{
	fifo.room = 7u;
	close_at  = 30u;
	zassert_equal(timed(20u, UINT32_MAX), ALP_ERR_NOT_READY);
	zassert_equal(written, 7u);
	zassert_equal(sleeps, 30u);
}

ZTEST(uart_dw_tx, test_clock_wrap)
{
	clock_ticks = UINT32_MAX - 20u;
	fifo.room   = 1u;
	zassert_equal(timed(20u, LIMIT_MS), ALP_ERR_TIMEOUT);
	zassert_equal(sleeps, LIMIT, "ended after %u ticks", sleeps);
}

/* The longest finite limit takes no shortcut through the 32-bit clock. */
ZTEST(uart_dw_tx, test_longest_finite_timeout)
{
	const uint64_t limit = alp_uart_tx_limit(UINT32_MAX - 1u);

	ticks_per_sleep = 0x10000001u;
	zassert_equal(timed(20u, UINT32_MAX - 1u), ALP_ERR_TIMEOUT);
	zassert_equal(sleeps, DIV_ROUND_UP(limit, 0x10000001u));
}

/* The call starts anywhere between two ticks, so the first tick may take no
 * time: the other ones alone must cover the limit, but not much more. */
ZTEST(uart_dw_tx, test_never_ends_early)
{
	static const uint32_t ms[] = { 1u, 5u, 9u, 10u, 11u, 55u, 100u, 12345u, UINT32_MAX - 1u };

	for (size_t i = 0; i < ARRAY_SIZE(ms); i++) {
		const uint64_t limit = alp_uart_tx_limit(ms[i]);

		zassert_true(k_ticks_to_us_floor64(limit - 1u) >= (uint64_t)ms[i] * 1000u, "%u ms", ms[i]);
		zassert_true(k_ticks_to_us_floor64(limit - 2u) < (uint64_t)ms[i] * 1000u, "%u ms", ms[i]);
	}
	zassert_equal(alp_uart_tx_limit(0u), 0u);
}
