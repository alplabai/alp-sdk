/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * A GATT client read/write whose answer comes after the caller's time limit
 * (alp-sdk#3254, for the fix of alp-sdk#1620 in src/backends/ble/zephyr_drv.c).
 *
 * Zephyr cannot cancel bt_gatt_read()/bt_gatt_write(): the host keeps the
 * params pointer until it calls the completion callback, also when the caller
 * left long ago.  native_sim has no peer that could be slow, so the linker
 * replaces the host calls (--wrap, see CMakeLists.txt) and this file plays the
 * peer: it keeps the params and decides when the callback runs.  The code under
 * test is the real z_gatt_read()/z_gatt_write(), called through the backend's
 * ops table.
 *
 * Time on native_sim is simulated, so "at the same tick as the deadline" is
 * exact and gives the same order in each run.
 */

#include <stdlib.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>
#include <zephyr/bluetooth/att.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>

#include "alp/backend.h"
#include "alp/ble.h"
#include "alp/peripheral.h"
#include "alp/soc_caps.h"

#include "../../../../src/backends/ble/ble_ops.h"

/* Shorter than one 50 ms wait slice of the backend (ALP_SLICE_WAIT_MS), so the
 * caller's kernel timeout IS the deadline and the peer can aim at it. */
#define LIMIT_MS 40
/* Many slices, for the test in which disconnect() ends the wait. */
#define LONG_LIMIT_MS 2000
/* How long the peer stays inside the callback in the held-callback tests. */
#define HOLD_MS 30
/* More than any pool size: stops the "fill the pool" loop if BUSY never comes. */
#define MAX_OWED    32
#define LATE_ROUNDS 64
/* Anything this close to a local variable is on the same stack. */
#define STACK_SPAN (64 * 1024)

#define CANARY     0xEEu
#define CANARY_LEN ((size_t)0x5A5A)

enum op { OP_READ, OP_WRITE };

enum peer_mode {
	PEER_SILENT,      /* the test itself answers later, or never */
	PEER_AT_ONCE,     /* answer as soon as the caller waits */
	PEER_AT_DEADLINE, /* answer peer.offset ticks from the caller's deadline */
	PEER_DISCONNECT,  /* no answer; mark the connection as closing */
};

static struct {
	enum peer_mode mode;
	int            offset;
	uint8_t        err;
	bool           empty; /* the value that the peer sends has no bytes */
	bool           hold;  /* stay inside the callback, before it signals */

	/* What the host was handed by the last call, and how often. */
	enum op  op;
	void    *params;
	unsigned calls;

	k_tid_t caller;
	bool    caller_was_waiting; /* when the callback started */
	bool    signalled;          /* the held callback reached its end */
} peer;

static const uint8_t answer[] = { 0xA1, 0xB2, 0xC3, 0xD4 };
static const uint8_t sent[]   = { 0x11, 0x22, 0x33 };

/* Buffers of the caller.  Static, so a write that comes too late is found by
 * a compare and does not crash the test. */
static uint8_t rd_buf[16];
static size_t  rd_len;
static uint8_t wr_buf[sizeof(sent)];

static const alp_ble_ops_t *ops;
static alp_ble_conn_state_t conn;
static uint32_t             limit_ms;
/* Only passed around as a pointer.  Nothing in the code under test looks
 * inside, and the host functions that would are replaced. */
static uint8_t conn_storage[8] __aligned(8);
#define FAKE_BT_CONN ((struct bt_conn *)conn_storage)

static K_SEM_DEFINE(peer_go, 0, 1);

/* ---- The Bluetooth host, as far as this test needs it -------------- */

int __wrap_bt_conn_le_create(const bt_addr_le_t                   *addr,
                             const struct bt_conn_le_create_param *create_param,
                             const struct bt_le_conn_param        *conn_param,
                             struct bt_conn                      **out)
{
	ARG_UNUSED(addr);
	ARG_UNUSED(create_param);
	ARG_UNUSED(conn_param);
	*out = FAKE_BT_CONN;
	return 0;
}

static int host_takes(struct bt_conn *c, enum op op, void *params)
{
	zassert_equal_ptr(c, FAKE_BT_CONN);
	/* The host keeps the params longer than the caller's frame lives.  Found
	 * here with a message; the late callback itself would only crash. */
	zassert_true(llabs((long long)((intptr_t)params - (intptr_t)&op)) > STACK_SPAN,
	             "the params are on the caller's stack");
	peer.op     = op;
	peer.params = params;
	peer.caller = k_current_get();
	peer.calls++;
	if (peer.mode != PEER_SILENT) {
		/* The caller is cooperative: the peer thread runs only once the
		 * caller waits for the answer. */
		k_sem_give(&peer_go);
	}
	return 0;
}

int __wrap_bt_gatt_read(struct bt_conn *c, struct bt_gatt_read_params *params)
{
	return host_takes(c, OP_READ, params);
}

int __wrap_bt_gatt_write(struct bt_conn *c, struct bt_gatt_write_params *params)
{
	return host_takes(c, OP_WRITE, params);
}

/* Calls the completion callback like gatt_read_rsp()/gatt_write_rsp() in
 * Zephyr's subsys/bluetooth/host/gatt.c. */
static void host_answers(enum op op, void *params, uint8_t err)
{
	if (op == OP_READ) {
		struct bt_gatt_read_params *p       = params;
		bool                        no_data = (err != 0u) || peer.empty;

		(void)p->func(
		    FAKE_BT_CONN, err, p, no_data ? NULL : answer, no_data ? 0u : (uint16_t)sizeof(answer));
	} else {
		struct bt_gatt_write_params *p = params;

		p->func(FAKE_BT_CONN, err, p);
	}
}

static void peer_thread(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	for (;;) {
		char state[32];

		k_sem_take(&peer_go, K_FOREVER);
		if (peer.mode == PEER_DISCONNECT) {
			__atomic_store_n(&conn.closing, true, __ATOMIC_RELEASE);
			continue;
		}
		if (peer.mode == PEER_AT_DEADLINE) {
			k_sleep(K_TIMEOUT_ABS_TICKS(k_thread_timeout_expires_ticks(peer.caller) + peer.offset));
		}
		peer.caller_was_waiting =
		    strcmp(k_thread_state_str(peer.caller, state, sizeof(state)), "pending") == 0;
		host_answers(peer.op, peer.params, peer.err);
	}
}

/* Higher priority than the test thread, like the Bluetooth RX thread over an
 * application thread: when both get ready at the same tick, this one runs first. */
static K_THREAD_DEFINE(peer_tid, 2048, peer_thread, NULL, NULL, NULL, K_PRIO_COOP(2), 0, 0);

/* Lets the callback stop right before it signals: the callback has won the
 * completion, but it is not finished. */
void __real_z_impl_k_sem_give(struct k_sem *sem);
void __wrap_z_impl_k_sem_give(struct k_sem *sem)
{
	if (peer.hold && !k_is_in_isr() && k_current_get() == peer_tid) {
		peer.hold = false;
		k_sleep(K_MSEC(HOLD_MS));
		peer.signalled = true;
	}
	__real_z_impl_k_sem_give(sem);
}

/* ---- The caller ----------------------------------------------------- */

static alp_status_t call(enum op op, enum peer_mode mode, uint16_t handle)
{
	peer.mode = mode;
	memset(rd_buf, CANARY, sizeof(rd_buf));
	rd_len = CANARY_LEN;
	memcpy(wr_buf, sent, sizeof(sent));

	alp_status_t rc = (op == OP_READ)
	                      ? ops->gatt_read(&conn, handle, rd_buf, sizeof(rd_buf), &rd_len, limit_ms)
	                      : ops->gatt_write(&conn, handle, wr_buf, sizeof(wr_buf), limit_ms);

	/* The call is over: from here the payload buffer is the caller's again. */
	memset(wr_buf, CANARY, sizeof(wr_buf));
	return rc;
}

static void assert_buffers_untouched(void)
{
	for (size_t i = 0; i < sizeof(rd_buf); ++i) {
		zassert_equal(rd_buf[i], CANARY, "the read buffer was written at %zu", i);
	}
	zassert_equal(rd_len, CANARY_LEN, "out_len was written");
	for (size_t i = 0; i < sizeof(wr_buf); ++i) {
		zassert_equal(wr_buf[i], CANARY, "the write buffer was written at %zu", i);
	}
}

static void assert_answer_arrived(enum op op)
{
	if (op == OP_READ) {
		zassert_equal(rd_len, sizeof(answer));
		zassert_mem_equal(rd_buf, answer, sizeof(answer));
	}
}

static void assert_normal_call_works(enum op op)
{
	peer.err = 0;
	zassert_equal(call(op, PEER_AT_ONCE, 1), ALP_OK, "a normal call must work again");
	zassert_true(peer.caller_was_waiting);
	assert_answer_arrived(op);
}

/* The params the host still holds must stay as they were handed over. */
static void assert_params_intact(enum op op, const void *params, uint16_t handle)
{
	if (op == OP_READ) {
		const struct bt_gatt_read_params *p = params;

		zassert_not_null(p->func);
		zassert_equal(p->handle_count, 1);
		zassert_equal(p->single.handle, handle);
	} else {
		const struct bt_gatt_write_params *p = params;

		zassert_not_null(p->func);
		zassert_equal(p->handle, handle);
		zassert_equal(p->length, sizeof(sent));
		zassert_mem_equal(p->data, sent, sizeof(sent), "the host would send other bytes");
	}
}

/* Calls without an answer until the backend refuses.  Returns how many
 * procedures the host holds now. */
static size_t fill_pool(enum op op, void *owed[MAX_OWED])
{
	for (size_t n = 0; n < MAX_OWED; ++n) {
		unsigned     before = peer.calls;
		alp_status_t rc     = call(op, PEER_SILENT, (uint16_t)(n + 1));

		assert_buffers_untouched();
		if (rc == ALP_ERR_BUSY) {
			zassert_equal(peer.calls, before, "a refused call must not reach the host");
			return n;
		}
		zassert_equal(rc, ALP_ERR_TIMEOUT);
		zassert_equal(peer.calls, before + 1);
		owed[n] = peer.params;
		for (size_t i = 0; i < n; ++i) {
			zassert_not_equal(owed[i],
			                  owed[n],
			                  "call %zu got the context that call %zu still owes the host",
			                  n,
			                  i);
		}
	}
	zassert_unreachable("the backend never refused with ALP_ERR_BUSY");
	return 0;
}

/* ---- The checks, each for read and for write ------------------------ */

static void check_late_answer(enum op op, uint8_t err)
{
	int64_t start = k_uptime_get();

	zassert_equal(call(op, PEER_SILENT, 7), ALP_ERR_TIMEOUT);
	zassert_true(k_uptime_get() - start >= LIMIT_MS, "returned before the time limit");
	assert_buffers_untouched();

	void *late = peer.params;

	assert_params_intact(op, late, 7);

	/* A call in between must work, in a context of its own. */
	assert_normal_call_works(op);
	zassert_not_equal(peer.params, late, "the context was reused before its answer came");
	assert_params_intact(op, late, 7);

	memset(rd_buf, CANARY, sizeof(rd_buf));
	rd_len = CANARY_LEN;
	host_answers(op, late, err);
	assert_buffers_untouched();

	assert_normal_call_works(op);
}

static void check_pool_full_and_back(enum op op)
{
	void *owed[MAX_OWED];
	void *again[MAX_OWED];

	size_t n = fill_pool(op, owed);

	zassert_true(n >= 2, "one late answer must not block the next call");
	for (size_t i = 0; i < n; ++i) {
		assert_params_intact(op, owed[i], (uint16_t)(i + 1));
	}

	/* One late answer gives exactly its own context back. */
	size_t mid = n / 2;

	host_answers(op, owed[mid], 0);
	assert_buffers_untouched();
	assert_normal_call_works(op);
	zassert_equal_ptr(peer.params, owed[mid], "only the answered context may be free");

	for (size_t i = 0; i < n; ++i) {
		if (i != mid) host_answers(op, owed[i], 0);
	}

	/* All of them are back: the pool is as large as at the start. */
	zassert_equal(fill_pool(op, again), n, "a context was lost");
	for (size_t i = 0; i < n; ++i) {
		host_answers(op, again[i], BT_ATT_ERR_UNLIKELY);
	}
	assert_normal_call_works(op);
}

static void check_many_late_answers(enum op op)
{
	for (int i = 0; i < LATE_ROUNDS; ++i) {
		zassert_equal(call(op, PEER_SILENT, 3), ALP_ERR_TIMEOUT, "round %d", i);
		host_answers(op, peer.params, (i % 2) ? BT_ATT_ERR_UNLIKELY : 0);
		assert_buffers_untouched();
	}
	assert_normal_call_works(op);
}

/* The answer comes some ticks before, at, and after the tick of the deadline.
 * At the deadline itself the caller's wait has already expired, but the
 * callback runs before the caller does: the callback wins, and the caller must
 * take its answer and not report a timeout. */
static void check_answer_around_deadline(enum op op, uint8_t err)
{
	for (int round = 0; round < LATE_ROUNDS; ++round) {
		int offset = (round % 5) - 2;

		peer.offset = offset;
		peer.err    = err;

		alp_status_t rc = call(op, PEER_AT_DEADLINE, 9);

		if (offset > 0) {
			zassert_equal(rc, ALP_ERR_TIMEOUT, "offset %d", offset);
			k_sleep(K_TICKS(offset + 2)); /* the late answer comes now */
			assert_buffers_untouched();
			continue;
		}
		zassert_equal(peer.caller_was_waiting,
		              offset < 0,
		              "offset %d did not hit the intended moment",
		              offset);
		zassert_equal(rc, err ? ALP_ERR_IO : ALP_OK, "offset %d: rc %d", offset, rc);
		if (err) {
			assert_buffers_untouched();
		} else {
			assert_answer_arrived(op);
		}
	}
	assert_normal_call_works(op);
}

/* The callback has won the race but is not finished.  The caller must stay
 * until it is, because the callback still uses the context. */
static void check_caller_waits_for_running_callback(enum op op)
{
	peer.offset    = 0;
	peer.err       = 0;
	peer.signalled = false;
	peer.hold      = true;

	alp_status_t rc = call(op, PEER_AT_DEADLINE, 9);

	zassert_false(peer.caller_was_waiting);
	zassert_true(peer.signalled, "the caller left while the callback was running");
	zassert_equal(rc, ALP_OK);
	assert_answer_arrived(op);
	assert_normal_call_works(op);
}

/* disconnect() of another thread ends the wait early.  For the host this is the
 * same as a timeout: its answer is still to come. */
static void check_disconnect_during_wait(enum op op)
{
	int64_t start = k_uptime_get();

	limit_ms = LONG_LIMIT_MS;
	zassert_equal(call(op, PEER_DISCONNECT, 5), ALP_ERR_NOT_READY);
	zassert_true(k_uptime_get() - start < LONG_LIMIT_MS / 2, "waited for the whole time limit");
	limit_ms     = LIMIT_MS;
	conn.closing = false;

	void *owed = peer.params;

	assert_buffers_untouched();
	assert_params_intact(op, owed, 5);

	assert_normal_call_works(op);
	zassert_not_equal(peer.params, owed, "the context was reused before its answer came");

	memset(rd_buf, CANARY, sizeof(rd_buf));
	rd_len = CANARY_LEN;
	host_answers(op, owed, BT_ATT_ERR_UNLIKELY);
	assert_buffers_untouched();
	assert_normal_call_works(op);
}

/* ---- Suite ---------------------------------------------------------- */

static void *suite_setup(void)
{
	const alp_backend_t *be = alp_backend_select("ble", ALP_SOC_REF_STR);

	zassert_not_null(be);
	zassert_equal(strcmp(be->vendor, "zephyr"), 0, "expected the zephyr_drv wildcard to win");
	ops = (const alp_ble_ops_t *)be->ops;

	alp_ble_radio_state_t radio = { .ops = ops };
	alp_ble_addr_t        addr  = { 0 };

	conn.ops = ops;
	zassert_equal(ops->connect(&radio, &addr, 0, &conn), ALP_OK);
	return NULL;
}

static void before_each(void *fixture)
{
	ARG_UNUSED(fixture);
	memset(&peer, 0, sizeof(peer));
	conn.closing = false;
	limit_ms     = LIMIT_MS;
}

ZTEST_SUITE(alp_ble_gatt_late_answer, NULL, suite_setup, before_each, NULL, NULL);

#define READ_AND_WRITE_TEST(name, ...) \
	ZTEST(alp_ble_gatt_late_answer, test_read_##name) \
	{ \
		const enum op op = OP_READ; \
		__VA_ARGS__; \
	} \
	ZTEST(alp_ble_gatt_late_answer, test_write_##name) \
	{ \
		const enum op op = OP_WRITE; \
		__VA_ARGS__; \
	}

/* A characteristic may have an empty value.  gatt_read_rsp() reports that as
 * func(conn, 0, params, NULL, 0). */
ZTEST(alp_ble_gatt_late_answer, test_read_empty_value)
{
	peer.empty = true;
	zassert_equal(call(OP_READ, PEER_AT_ONCE, 1), ALP_OK, "an empty value is not a timeout");
	zassert_equal(rd_len, 0);
	zassert_equal(rd_buf[0], CANARY);

	peer.empty = false;
	assert_normal_call_works(OP_READ);
}

/* clang-format off */
READ_AND_WRITE_TEST(late_answer, check_late_answer(op, 0))
READ_AND_WRITE_TEST(late_error_answer, check_late_answer(op, BT_ATT_ERR_UNLIKELY))
READ_AND_WRITE_TEST(pool_full_and_back, check_pool_full_and_back(op))
READ_AND_WRITE_TEST(many_late_answers, check_many_late_answers(op))
READ_AND_WRITE_TEST(answer_around_deadline, check_answer_around_deadline(op, 0))
READ_AND_WRITE_TEST(error_around_deadline, check_answer_around_deadline(op, BT_ATT_ERR_UNLIKELY))
READ_AND_WRITE_TEST(caller_waits_for_running_callback, check_caller_waits_for_running_callback(op))
READ_AND_WRITE_TEST(disconnect_during_wait, check_disconnect_during_wait(op))
/* clang-format on */
