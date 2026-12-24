/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * alp_wdt_close() in on_expire, when the interrupt has hit a call on the same
 * handle (issue #3285).  The close must not wait for that call: the interrupted
 * thread cannot go on before the callback has returned.
 *
 * A close that waits cannot hang the suite: CONFIG_ASSERT stops the program at a
 * k_sleep() in an interrupt, and testcase.yaml has a time limit.
 */

#include <zephyr/irq_offload.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <alp/peripheral.h>
#include <alp/wdt.h>

#include "alp_slot_claim.h"
#include "backends/wdt/wdt_ops.h"
#include "dispatch_hooks.h"
#include "fake_wdt.h"

BUILD_ASSERT(IS_ENABLED(CONFIG_ASSERT), "a close that waits would hang the suite");

static int          _calls;
static bool         _in_irq;
static alp_wdt_t   *_reopened;
static alp_status_t _reopen_error;

static void _count(alp_wdt_t *wdt, void *user)
{
	ARG_UNUSED(wdt);
	ARG_UNUSED(user);
	_calls++;
}

static alp_wdt_t *_open(uint32_t wdt_id, alp_wdt_expiry_cb_t cb, void *user)
{
	alp_wdt_config_t cfg = ALP_WDT_CONFIG_DEFAULT(wdt_id);

	cfg.on_timeout = ALP_WDT_INTERRUPT_ONLY;
	cfg.on_expire  = cb;
	cfg.user       = user;
	return alp_wdt_open(&cfg);
}

/* Closes its own handle, or the one `user` points to, and tries to reopen it. */
static void _close_and_reopen(alp_wdt_t *wdt, void *user)
{
	alp_wdt_t *victim = (user != NULL) ? *(alp_wdt_t **)user : wdt;

	_calls++;
	_in_irq = k_is_in_isr();
	alp_wdt_close(victim);
	_reopened     = _open((user != NULL) ? 1u : 0u, _count, NULL);
	_reopen_error = (_reopened == NULL) ? alp_last_error() : ALP_OK;
}

static void _before(void *fixture)
{
	ARG_UNUSED(fixture);
	fake_wdt_reset(fake_wdts[0]);
	fake_wdt_reset(fake_wdts[1]);
	_calls        = 0;
	_in_irq       = false;
	_reopened     = NULL;
	_reopen_error = ALP_OK;
}

ZTEST_SUITE(alp_wdt_close_in_irq, NULL, NULL, _before, NULL, NULL);

static void _expect_free(uint32_t wdt_id)
{
	alp_wdt_t *w = _open(wdt_id, _count, NULL);

	zassert_not_null(w, "the instance was never freed: %d", alp_last_error());
	(void)alp_wdt_disable(w);
	alp_wdt_close(w);
}

static void _close_during(alp_status_t (*call)(alp_wdt_t *))
{
	struct fake_wdt *f = fake_wdts[0];
	alp_wdt_t       *w = _open(0u, _close_and_reopen, NULL);

	zassert_not_null(w, "open failed: %d", alp_last_error());
	f->interrupted_by = f;
	f->interrupts     = 2; /* the second one comes after the close */

	const alp_status_t rc = call(w);

	zassert_true(_in_irq, "this must be tested in an interrupt");
	zassert_equal(rc, ALP_OK, "the interrupted call ends normally");
	zassert_equal(_calls, 1, "called back on a closed handle");
	zassert_is_null(_reopened, "the interrupted call still uses the slot");
	zassert_equal(_reopen_error, ALP_ERR_BUSY);

	zassert_equal(call(w), ALP_ERR_NOT_READY);
	fake_wdt_expire(f);
	zassert_equal(_calls, 1);
	_expect_free(0u);
}

ZTEST(alp_wdt_close_in_irq, test_close_during_a_feed)
{
	_close_during(alp_wdt_feed);
}

ZTEST(alp_wdt_close_in_irq, test_close_during_a_disable)
{
	_close_during(alp_wdt_disable);
}

/* The callback of one watchdog closes the other one during a feed of that. */
ZTEST(alp_wdt_close_in_irq, test_close_of_another_handle)
{
	static alp_wdt_t *other;
	alp_wdt_t        *w = _open(0u, _close_and_reopen, &other);

	other = _open(1u, _count, NULL);
	zassert_not_null(w);
	zassert_not_null(other);
	fake_wdts[1]->interrupted_by = fake_wdts[0];
	fake_wdts[1]->interrupts     = 1;
	const alp_status_t rc        = alp_wdt_feed(other);

	const alp_status_t rc_own = alp_wdt_feed(w);

	(void)alp_wdt_disable(w);
	alp_wdt_close(w);
	zassert_true(_in_irq);
	zassert_equal(rc, ALP_OK);
	zassert_equal(rc_own, ALP_OK, "the watchdog of the callback stays open");
	zassert_equal(_reopen_error, ALP_ERR_BUSY);
	_expect_free(1u);
}

static void _expire(const void *f)
{
	fake_wdt_expire((struct fake_wdt *)f);
}

/* No call in progress: the instance is free before the callback returns. */
ZTEST(alp_wdt_close_in_irq, test_close_without_a_call_is_complete_at_once)
{
	zassert_not_null(_open(0u, _close_and_reopen, NULL));
	irq_offload(_expire, fake_wdts[0]);
	zassert_true(_in_irq);
	zassert_not_null(_reopened, "reopen failed: %d", _reopen_error);
	zassert_equal(alp_wdt_feed(_reopened), ALP_OK);
	(void)alp_wdt_disable(_reopened);
	alp_wdt_close(_reopened);
}

/* The interrupt hits a call that has counted itself in and has not looked yet
 * whether the handle is open.  The count is set by hand for that.  The call is
 * then refused, and it is the last one: it has to finish the close. */
ZTEST(alp_wdt_close_in_irq, test_a_refused_call_finishes_the_close)
{
	alp_wdt_t *w = _open(0u, _close_and_reopen, NULL);

	zassert_not_null(w);
	__atomic_fetch_add(&w->active_ops, 1u, __ATOMIC_ACQ_REL);
	irq_offload(_expire, fake_wdts[0]);
	zassert_equal(_reopen_error, ALP_ERR_BUSY);

	/* One count is still in, so this one is not the last. */
	zassert_equal(alp_wdt_feed(w), ALP_ERR_NOT_READY);
	zassert_equal(
	    alp_lifecycle_get(&w->lifecycle), ALP_HANDLE_LC_CLOSING, "freed under a call in progress");

	__atomic_fetch_sub(&w->active_ops, 1u, __ATOMIC_ACQ_REL);
	zassert_equal(alp_wdt_feed(w), ALP_ERR_NOT_READY);
	zassert_equal(
	    alp_lifecycle_get(&w->lifecycle), ALP_HANDLE_LC_UNOPENED, "nobody finished the close");
	_expect_free(0u);
}

static void _closer(void *wdt, void *b, void *c)
{
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	alp_wdt_close(wdt);
}

static K_THREAD_STACK_DEFINE(_closer_stack, 2048);
static struct k_thread _closer_thread;

/* Where the next call is interrupted, once, by the deadline of its watchdog. */
static enum dispatch_point _interrupt_at;
static bool                _reopen_in_thread;

static void _opener(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	_reopened = _open(0u, _count, NULL);
}

void dispatch_hook(enum dispatch_point point)
{
	if (point != _interrupt_at) return;
	_interrupt_at = NOWHERE;
	irq_offload(_expire, fake_wdts[0]);
	if (_reopen_in_thread) {
		k_tid_t t = k_thread_create(&_closer_thread,
		                            _closer_stack,
		                            K_THREAD_STACK_SIZEOF(_closer_stack),
		                            _opener,
		                            NULL,
		                            NULL,
		                            NULL,
		                            K_PRIO_PREEMPT(1),
		                            0,
		                            K_NO_WAIT);

		(void)k_thread_join(t, K_MSEC(1000));
	}
}

static void _only_close(alp_wdt_t *wdt, void *user)
{
	ARG_UNUSED(user);
	_calls++;
	alp_wdt_close(wdt);
}

static alp_wdt_t *_open_for_interrupt(enum dispatch_point point, bool reopen_in_thread)
{
	alp_wdt_t *w = _open(0u, reopen_in_thread ? _only_close : _close_and_reopen, NULL);

	zassert_not_null(w, "open failed: %d", alp_last_error());
	_reopen_in_thread = reopen_in_thread;
	_interrupt_at     = point;
	return w;
}

/* The new handle is open, its watchdog runs, and nobody else can open it. */
static void _expect_new_handle_unharmed(alp_wdt_t *old)
{
	zassert_equal(_interrupt_at, NOWHERE, "there was no interrupt");
	zassert_equal(_calls, 1);
	zassert_not_null(_reopened);
	zassert_not_equal(_reopened, old, "the old pointer works again");
	zassert_true(fake_wdts[0]->armed, "the old call has stopped the new watchdog");
	zassert_equal(alp_wdt_feed(_reopened), ALP_OK, "the old call has closed the new handle");
	zassert_is_null(_open(0u, _count, NULL), "the old call has freed the instance");
	zassert_equal(alp_wdt_disable(_reopened), ALP_OK);
	alp_wdt_close(_reopened);
	_expect_free(0u);
}

/* The thread is inside the call but has not counted itself in, so the close in
 * the callback is complete at once.  The call must not reach the new handle. */
ZTEST(alp_wdt_close_in_irq, test_an_old_call_does_not_reach_a_new_handle)
{
	for (int in_thread = 0; in_thread <= 1; in_thread++) {
		_calls       = 0;
		alp_wdt_t *w = _open_for_interrupt(BEFORE_ENTER, in_thread != 0);

		zassert_equal(alp_wdt_disable(w), ALP_ERR_NOT_READY);
		_expect_new_handle_unharmed(w);
	}
}

ZTEST(alp_wdt_close_in_irq, test_an_old_close_does_not_reach_a_new_handle)
{
	for (int in_thread = 0; in_thread <= 1; in_thread++) {
		_calls       = 0;
		alp_wdt_t *w = _open_for_interrupt(BEFORE_CLOSE, in_thread != 0);

		alp_wdt_close(w);
		_expect_new_handle_unharmed(w);
	}
}

/* The call has left the handle, so the close in the callback is complete at once.
 * The call then looks for a close to finish and must not find that one. */
ZTEST(alp_wdt_close_in_irq, test_a_close_after_the_leave_is_done_once)
{
	for (int in_thread = 0; in_thread <= 1; in_thread++) {
		_calls       = 0;
		alp_wdt_t *w = _open_for_interrupt(AFTER_LEAVE, in_thread != 0);

		zassert_equal(alp_wdt_feed(w), ALP_OK);
		_expect_new_handle_unharmed(w);
	}
}

/* An old call has counted itself in on a closed handle.  Two opens later the same
 * handle is open again.  Taking the count back must not make it wrap. */
ZTEST(alp_wdt_close_in_irq, test_an_open_keeps_the_count_of_an_old_call)
{
	alp_wdt_t *w = _open(0u, _count, NULL);

	zassert_not_null(w);
	alp_wdt_close(w);
	__atomic_fetch_add(&w->active_ops, 1u, __ATOMIC_ACQ_REL);
	_expect_free(0u);
	alp_wdt_t *again = _open(0u, _count, NULL);

	zassert_equal(again, w, "the two handles take turns");
	alp_handle_op_leave(&w->active_ops);
	zassert_equal(__atomic_load_n(&w->active_ops, __ATOMIC_ACQUIRE), 0u);
	(void)alp_wdt_disable(again);
	alp_wdt_close(again);
}

/* In a thread nothing changes: the close waits for the calls in progress. */
ZTEST(alp_wdt_close_in_irq, test_close_in_a_thread_still_waits)
{
	alp_wdt_t *w = _open(0u, _count, NULL);

	zassert_not_null(w);
	__atomic_fetch_add(&w->active_ops, 1u, __ATOMIC_ACQ_REL);
	k_tid_t t = k_thread_create(&_closer_thread,
	                            _closer_stack,
	                            K_THREAD_STACK_SIZEOF(_closer_stack),
	                            _closer,
	                            w,
	                            NULL,
	                            NULL,
	                            K_PRIO_PREEMPT(1),
	                            0,
	                            K_NO_WAIT);

	const int  too_early = k_thread_join(t, K_MSEC(200));
	const bool claimed   = alp_lifecycle_get(&w->lifecycle) == ALP_HANDLE_LC_CLOSING;

	fake_wdt_expire(fake_wdts[0]);
	alp_handle_op_leave(&w->active_ops);
	zassert_equal(k_thread_join(t, K_MSEC(1000)), 0, "the close never ended");
	zassert_equal(too_early, -EAGAIN, "the close did not wait");
	zassert_true(claimed);
	zassert_equal(_calls, 0, "called back on a closed handle");
	_expect_free(0u);
}
