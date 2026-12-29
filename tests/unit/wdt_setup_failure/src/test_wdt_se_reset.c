/*
 * Copyright (c) 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * ALP_WDT_RESET_SOC on the CMSDK watchdog with CONFIG_ALP_SDK_ALIF_SE_SOC_RESET
 * (issue #3273): a missed deadline asks the Secure Enclave to restart the chip,
 * again and again, and never goes back to the application.
 *
 * The request is a fake here.  The backend's loop has no end, so the fake
 * leaves it with a longjmp(): at the attempt that restarts the chip, or when a
 * test has seen enough.  tests/unit/alif_se_soc_reset covers the real request.
 */

#include <errno.h>
#include <setjmp.h>

#include <zephyr/ztest.h>

#include <alp/peripheral.h>
#include <alp/wdt.h>

#include <reset_mark.h>
#include <se_soc_reset.h>

#include "fake_wdt.h"

enum { NMI_RETURNED = 0, CHIP_RESTARTED, STILL_ASKING };

#define MANY_ATTEMPTS 1000

static struct {
	bool     ready;
	int      restart_at; /* the attempt that restarts the chip, 0 = none */
	int      ret;        /* what the others return */
	int      attempts;
	bool     armed;   /* seen by the first attempt: the watchdog is running, */
	bool     pending; /* its status is set, */
	uint8_t  ctrl;    /* and these are its control bits */
	jmp_buf  way_out;
	bool     way_out_set;
	int      marks;        /* reasons noted for the next boot, */
	uint32_t mark;         /* the last one, */
	int      marked_after; /* and the attempts made before it */
} se;

bool alp_se_soc_reset_ready(void)
{
	return se.ready;
}

void alp_reset_mark_set(uint32_t mark)
{
	se.marks++;
	se.mark         = mark;
	se.marked_after = se.attempts;
}

int alp_se_soc_reset_try(void)
{
	const struct fake_wdt *f = fake_wdts[0];

	if (se.attempts++ == 0) {
		se.armed   = f->armed;
		se.pending = fake_wdt_irq_pending(f);
		se.ctrl    = (uint8_t)fake_wdt_ctrl(f);
	}
	if (se.way_out_set) {
		if (se.attempts == se.restart_at) longjmp(se.way_out, CHIP_RESTARTED);
		if (se.attempts >= MANY_ATTEMPTS) longjmp(se.way_out, STILL_ASKING);
	}
	return se.ret;
}

/* Before each test of both suites. */
static void _before_any(const struct ztest_unit_test *test, void *fixture)
{
	ARG_UNUSED(test);
	ARG_UNUSED(fixture);
	se.ready       = true;
	se.restart_at  = 1;
	se.ret         = 0;
	se.attempts    = 0;
	se.way_out_set = false;
	se.marks       = 0;
}
ZTEST_RULE(se_reset_rule, _before_any, NULL);

static void _before(void *fixture)
{
	ARG_UNUSED(fixture);
	fake_wdt_reset(fake_wdts[0]);
}

ZTEST_SUITE(alp_wdt_se_reset, NULL, NULL, _before, NULL, NULL);

static volatile int _callbacks;

static void _on_expire(alp_wdt_t *wdt, void *user)
{
	ARG_UNUSED(wdt);
	ARG_UNUSED(user);
	_callbacks++;
}

static alp_wdt_t *_open(alp_wdt_action_t mode)
{
	alp_wdt_config_t cfg = ALP_WDT_CONFIG_DEFAULT(0u);

	cfg.on_timeout = mode;
	cfg.on_expire  = _on_expire;
	return alp_wdt_open(&cfg);
}

/* Miss the deadline; how did the NMI end? */
static int _miss_deadline(void)
{
	volatile int end = NMI_RETURNED; /* volatile: written after the longjmp() */

	switch (setjmp(se.way_out)) {
	case 0:
		se.way_out_set = true;
		fake_wdt_expire(fake_wdts[0]);
		break;
	case CHIP_RESTARTED:
		end = CHIP_RESTARTED;
		break;
	default:
		end = STILL_ASKING;
		break;
	}
	fake_wdts[0]->in_isr = false;
	se.way_out_set       = false;
	return end;
}

static void _stop(alp_wdt_t *w)
{
	(void)alp_wdt_disable(w);
	alp_wdt_close(w);
}

ZTEST(alp_wdt_se_reset, test_a_missed_deadline_restarts_the_chip)
{
	struct fake_wdt *f = fake_wdts[0];
	alp_wdt_t       *w = _open(ALP_WDT_RESET_SOC);

	zassert_not_null(w, "open failed: %d", alp_last_error());
	_callbacks    = 0;
	const int end = _miss_deadline();

	_stop(w);
	zassert_equal(end, CHIP_RESTARTED);
	zassert_equal(se.attempts, 1);
	zassert_equal(f->isr_entries, 1);
	zassert_equal(f->reboots, 0);
	zassert_equal(_callbacks, 0, "no on_expire in a reset mode");
}

/* What the first request finds: the watchdog runs, nobody has cleared the
 * expiry, and the watchdog's own reset request is off already. */
ZTEST(alp_wdt_se_reset, test_the_order_before_the_first_request)
{
	alp_wdt_t *w = _open(ALP_WDT_RESET_SOC);

	zassert_not_null(w, "open failed: %d", alp_last_error());
	zassert_equal(fake_wdt_ctrl(fake_wdts[0]), 3u);
	(void)_miss_deadline();
	_stop(w);
	zassert_true(se.armed);
	zassert_true(se.pending);
	zassert_equal(se.ctrl, 1u);
}

/* hwinfo_get_reset_cause() reports it after the restart. */
ZTEST(alp_wdt_se_reset, test_the_reason_is_noted_once_before_the_first_request)
{
	alp_wdt_t *w = _open(ALP_WDT_RESET_SOC);

	zassert_not_null(w, "open failed: %d", alp_last_error());
	se.ret        = -EAGAIN;
	se.restart_at = 5;
	(void)_miss_deadline();
	_stop(w);
	zassert_equal(se.marks, 1);
	zassert_equal(se.mark, ALP_RESET_MARK_WATCHDOG);
	zassert_equal(se.marked_after, 0);
}

/* Neither a refusal nor "the request was read" ends the loop. */
ZTEST(alp_wdt_se_reset, test_a_failed_request_is_repeated)
{
	const int answers[] = { 0, -EAGAIN, -EBUSY, -ENODEV };

	for (size_t i = 0; i < ARRAY_SIZE(answers); i++) {
		alp_wdt_t *w = _open(ALP_WDT_RESET_SOC);

		zassert_not_null(w, "open failed: %d", alp_last_error());
		se.ret        = answers[i];
		se.attempts   = 0;
		se.restart_at = 5;
		const int end = _miss_deadline();

		_stop(w);
		zassert_equal(end, CHIP_RESTARTED, "answer %d", answers[i]);
		zassert_equal(se.attempts, 5);
	}
}

ZTEST(alp_wdt_se_reset, test_a_silent_secure_enclave_is_asked_for_ever)
{
	struct fake_wdt *f = fake_wdts[0];
	alp_wdt_t       *w = _open(ALP_WDT_RESET_SOC);

	zassert_not_null(w, "open failed: %d", alp_last_error());
	se.ret        = -EBUSY;
	se.restart_at = 0;
	const int end = _miss_deadline();

	_stop(w);
	zassert_equal(end, STILL_ASKING, "the NMI must not return to the application");
	zassert_equal(f->isr_entries, 1);
	zassert_equal(f->reboots, 0);
}

/* A feed or a disable at the moment of the deadline was in time. */
ZTEST(alp_wdt_se_reset, test_an_nmi_without_a_status_does_not_restart)
{
	struct fake_wdt *f = fake_wdts[0];
	alp_wdt_t       *w = _open(ALP_WDT_RESET_SOC);

	zassert_not_null(w, "open failed: %d", alp_last_error());
	(void)alp_wdt_feed(w);
	fake_wdt_nmi_after_clear(f);
	const int      after_feed = se.attempts;
	const uint32_t ctrl       = fake_wdt_ctrl(f);
	const int      end        = _miss_deadline(); /* the next one counts */
	const int      after_miss = se.attempts;

	(void)alp_wdt_disable(w);
	fake_wdt_nmi_after_clear(f);
	alp_wdt_close(w);
	zassert_equal(after_feed, 0);
	zassert_equal(se.marks, 1, "only for the missed deadline");
	zassert_equal(ctrl, 3u);
	zassert_equal(end, CHIP_RESTARTED);
	zassert_equal(after_miss, 1);
	zassert_equal(se.attempts, 1, "the disable was in time");
	zassert_equal(f->reboots, 0);
}

/* The same, but the status still reads 1 at first, because the clear is on its
 * way.  The handler reads it once and then up to 8 times more; at 9 late reads the
 * deadline counts as missed. */
ZTEST(alp_wdt_se_reset, test_a_clear_that_shows_late_does_not_restart)
{
	struct fake_wdt *f = fake_wdts[0];

	for (int reads = 1; reads <= 8; reads++) {
		alp_wdt_t *w = _open(ALP_WDT_RESET_SOC);

		zassert_not_null(w, "open failed: %d", alp_last_error());
		f->clear_shows_after  = reads;
		const int      end    = _miss_deadline();
		const bool     unused = (f->clear_shows_after != 0);
		const uint32_t ctrl   = fake_wdt_ctrl(f);

		_stop(w);
		zassert_false(unused, "the fake did not see the backend's reads");
		zassert_equal(end, NMI_RETURNED, "cleared after %d reads", reads);
		zassert_equal(se.attempts, 0);
		zassert_equal(ctrl, 3u, "the watchdog runs on as before");
	}
}

/* The watchdog runs on after a close, in the mode of the closed handle. */
ZTEST(alp_wdt_se_reset, test_a_deadline_after_close_restarts_the_chip)
{
	alp_wdt_t *w = _open(ALP_WDT_RESET_SOC);

	zassert_not_null(w, "open failed: %d", alp_last_error());
	alp_wdt_close(w);
	zassert_equal(_miss_deadline(), CHIP_RESTARTED);
}

ZTEST(alp_wdt_se_reset, test_only_the_reset_mode_restarts)
{
	for (int i = 0; i < 2; i++) { /* the second time over reopens */
		alp_wdt_t *w = _open(ALP_WDT_INTERRUPT_ONLY);

		zassert_not_null(w, "open failed: %d", alp_last_error());
		se.attempts            = 0;
		_callbacks             = 0;
		const int end          = _miss_deadline();
		const int callbacks    = _callbacks;
		const int not_expected = se.attempts;

		alp_wdt_close(w);
		zassert_equal(end, NMI_RETURNED);
		zassert_equal(callbacks, 1);
		zassert_equal(not_expected, 0);

		w = _open(ALP_WDT_RESET_SOC);
		zassert_not_null(w, "open failed: %d", alp_last_error());
		const int reset_end = _miss_deadline();

		alp_wdt_close(w);
		zassert_equal(reset_end, CHIP_RESTARTED);
	}
}

/* Without the mailboxes a missed deadline could not restart anything, so say so
 * at the open. */
ZTEST(alp_wdt_se_reset, test_open_fails_if_the_restart_is_not_ready)
{
	struct fake_wdt *f = fake_wdts[0];

	se.ready = false;
	zassert_is_null(_open(ALP_WDT_RESET_SOC));
	zassert_equal(alp_last_error(), ALP_ERR_NOT_READY);
	zassert_equal(f->install_calls, 0);
	zassert_true(fake_wdt_has_driver_handler());

	/* This mode does not need them. */
	alp_wdt_t *w = _open(ALP_WDT_INTERRUPT_ONLY);

	zassert_not_null(w, "open failed: %d", alp_last_error());
	_stop(w);
}
