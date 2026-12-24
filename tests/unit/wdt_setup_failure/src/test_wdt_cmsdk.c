/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Zephyr's CMSDK watchdog driver accepts a feed window and both pause
 * options and then ignores them, so alp_wdt_open() must refuse them
 * (issue #3271).  It also ignores the reset mode, lets a long timeout wrap
 * around and never clears its interrupt (issue #3273).
 */

#include <zephyr/ztest.h>

#include <alp/peripheral.h>
#include <alp/wdt.h>

#include "fake_wdt.h"

static void _before(void *fixture)
{
	ARG_UNUSED(fixture);
	fake_wdt_reset(fake_wdts[0]);
}

ZTEST_SUITE(alp_wdt_cmsdk, NULL, NULL, _before, NULL, NULL);

static void _expect_nosupport(const alp_wdt_config_t *cfg)
{
	alp_wdt_t *w = alp_wdt_open(cfg);

	zassert_is_null(w, "the driver would ignore this silently");
	zassert_equal(alp_last_error(), ALP_ERR_NOSUPPORT);
	zassert_equal(fake_wdts[0]->install_calls, 0);
	zassert_equal(fake_wdts[0]->setup_calls, 0);
}

ZTEST(alp_wdt_cmsdk, test_ignored_settings_are_refused)
{
	const uint32_t flags[] = { ALP_WDT_PAUSE_IN_SLEEP,
		                       ALP_WDT_PAUSE_HALTED_BY_DEBUG,
		                       ALP_WDT_PAUSE_IN_SLEEP | ALP_WDT_PAUSE_HALTED_BY_DEBUG };

	for (size_t i = 0; i < ARRAY_SIZE(flags); i++) {
		alp_wdt_config_t cfg = ALP_WDT_CONFIG_DEFAULT(0u);

		cfg.flags = flags[i];
		_expect_nosupport(&cfg);
	}

	alp_wdt_config_t cfg = ALP_WDT_CONFIG_DEFAULT(0u);

	cfg.window_min_ms = 100u;
	_expect_nosupport(&cfg);
}

ZTEST(alp_wdt_cmsdk, test_plain_timeout_still_opens)
{
	alp_wdt_config_t cfg = ALP_WDT_CONFIG_DEFAULT(0u);
	alp_wdt_t       *w   = alp_wdt_open(&cfg);

	zassert_not_null(w, "open failed: %d", alp_last_error());
	zassert_equal(alp_wdt_feed(w), ALP_OK);
	zassert_equal(fake_wdts[0]->timeout.flags, WDT_FLAG_RESET_SOC);
	zassert_equal(alp_wdt_disable(w), ALP_OK);
	alp_wdt_close(w);
}

ZTEST(alp_wdt_cmsdk, test_core_reset_is_refused)
{
	alp_wdt_config_t cfg = ALP_WDT_CONFIG_DEFAULT(0u);

	cfg.on_timeout = ALP_WDT_RESET_CPU;
	_expect_nosupport(&cfg);
}

/* UINT32_MAX / 160000, for the 160 MHz clock in cmsdk.overlay. */
#define LONGEST_MS 26843u

ZTEST(alp_wdt_cmsdk, test_timeout_that_would_wrap_is_refused)
{
	const uint32_t   too_long[] = { LONGEST_MS + 1u, 30000u, UINT32_MAX };
	alp_wdt_config_t cfg        = ALP_WDT_CONFIG_DEFAULT(0u);

	for (size_t i = 0; i < ARRAY_SIZE(too_long); i++) {
		cfg.timeout_ms = too_long[i];
		zassert_is_null(alp_wdt_open(&cfg), "%u ms", too_long[i]);
		zassert_equal(alp_last_error(), ALP_ERR_INVAL);
		zassert_equal(fake_wdts[0]->install_calls, 0);
	}

	cfg.timeout_ms = LONGEST_MS;
	alp_wdt_t *w   = alp_wdt_open(&cfg);

	zassert_not_null(w, "open failed: %d", alp_last_error());
	zassert_equal(fake_wdts[0]->timeout.window.max, LONGEST_MS);
	zassert_equal(alp_wdt_disable(w), ALP_OK);
	alp_wdt_close(w);
}

static int  _expiries;
static bool _pending_in_callback;

static void _on_expire(alp_wdt_t *wdt, void *user)
{
	ARG_UNUSED(wdt);
	zassert_equal_ptr(user, &_expiries);
	_expiries++;
	_pending_in_callback |= fake_wdt_irq_pending(fake_wdts[0]);
}

/* The first call takes longer than the period, then feeds. */
static void _overrun_then_feed(alp_wdt_t *wdt, void *user)
{
	ARG_UNUSED(user);
	if (_expiries++ == 0) fake_wdt_expire(fake_wdts[0]);
	zassert_equal(alp_wdt_feed(wdt), ALP_OK);
}

ZTEST(alp_wdt_cmsdk, test_feed_in_a_late_callback_does_not_reboot)
{
	struct fake_wdt *f   = fake_wdts[0];
	alp_wdt_config_t cfg = ALP_WDT_CONFIG_DEFAULT(0u);

	cfg.on_timeout = ALP_WDT_INTERRUPT_ONLY;
	cfg.on_expire  = _overrun_then_feed;
	_expiries      = 0;

	alp_wdt_t *w = alp_wdt_open(&cfg);

	zassert_not_null(w, "open failed: %d", alp_last_error());
	fake_wdt_expire(f);
	zassert_equal(f->reboots, 0, "the second NMI found the status already 0");
	zassert_equal(_expiries, 2, "the second expiry is handled like any other");
	zassert_equal(f->isr_entries, 2);
	zassert_false(fake_wdt_irq_pending(f));

	/* Outside the callback a feed reaches the driver again. */
	f->last_fed = -1;
	zassert_equal(alp_wdt_feed(w), ALP_OK);
	zassert_equal(f->last_fed, 0);
	zassert_equal(alp_wdt_disable(w), ALP_OK);
	alp_wdt_close(w);
}

/* Both callbacks below run past the next deadline.  They only note what they
 * saw: a failed check inside one would leave the handle open and fail the other
 * tests. */
static alp_status_t _answer;
static alp_wdt_t   *_reopened;

static void _overrun_then_disable(alp_wdt_t *wdt, void *user)
{
	ARG_UNUSED(user);
	_expiries++;
	fake_wdt_expire(fake_wdts[0]);
	_answer = alp_wdt_disable(wdt);
}

ZTEST(alp_wdt_cmsdk, test_disable_in_a_late_callback_works)
{
	struct fake_wdt *f   = fake_wdts[0];
	alp_wdt_config_t cfg = ALP_WDT_CONFIG_DEFAULT(0u);

	cfg.on_timeout = ALP_WDT_INTERRUPT_ONLY;
	cfg.on_expire  = _overrun_then_disable;
	_expiries      = 0;

	alp_wdt_t *w = alp_wdt_open(&cfg);

	zassert_not_null(w, "open failed: %d", alp_last_error());
	fake_wdt_expire(f);
	alp_wdt_close(w);
	zassert_equal(_answer, ALP_OK);
	zassert_false(f->armed, "the watchdog must be off");
	zassert_equal(fake_wdt_ctrl(f), 0u);
	zassert_equal(f->isr_entries, 2, "the NMI of the missed deadline is left over");
	zassert_equal(f->reboots, 0, "it finds the status 0");
	zassert_equal(_expiries, 1, "and must not call back");
}

/* Tests the backend only.  An application must not do this: wdt.h forbids
 * alp_wdt_close() in on_expire, because it can wait for the interrupted thread.
 * Here no thread uses the handle meanwhile. */
static void _overrun_then_reopen(alp_wdt_t *wdt, void *user)
{
	alp_wdt_config_t cfg = ALP_WDT_CONFIG_DEFAULT(0u);

	_expiries++;
	fake_wdt_expire(fake_wdts[0]);
	alp_wdt_close(wdt);
	cfg.on_timeout = *(const alp_wdt_action_t *)user;
	cfg.on_expire  = _on_expire;
	cfg.user       = &_expiries;
	_reopened      = alp_wdt_open(&cfg);
	_answer        = (_reopened == NULL) ? alp_last_error() : ALP_OK;
}

ZTEST(alp_wdt_cmsdk, test_reopen_in_a_late_callback_works)
{
	static const alp_wdt_action_t modes[] = { ALP_WDT_INTERRUPT_ONLY, ALP_WDT_RESET_SOC };
	struct fake_wdt              *f       = fake_wdts[0];

	for (size_t i = 0; i < ARRAY_SIZE(modes); i++) {
		alp_wdt_config_t cfg = ALP_WDT_CONFIG_DEFAULT(0u);

		cfg.on_timeout = ALP_WDT_INTERRUPT_ONLY;
		cfg.on_expire  = _overrun_then_reopen;
		cfg.user       = (void *)&modes[i];
		_expiries      = 0;
		_reopened      = NULL;
		f->isr_entries = 0;
		zassert_not_null(alp_wdt_open(&cfg), "open failed: %d", alp_last_error());
		fake_wdt_expire(f); /* the callback closes the handle */

		const bool     armed = f->armed;
		const uint32_t ctrl  = fake_wdt_ctrl(f);

		(void)alp_wdt_disable(_reopened);
		alp_wdt_close(_reopened);
		zassert_equal(_answer, ALP_OK);
		zassert_true(armed);
		zassert_equal(ctrl, (modes[i] == ALP_WDT_INTERRUPT_ONLY) ? 1u : 3u);
		zassert_equal(f->isr_entries, 2, "the NMI of the missed deadline is left over");
		zassert_equal(f->reboots, 0, "it finds the status 0");
		zassert_equal(_expiries, 1, "and must not reach the new handle");
	}
}

/* Open with the mode, feed, disable and close; note the control bits. */
static void _control_bits(alp_wdt_action_t mode, uint32_t *opened, uint32_t *fed)
{
	alp_wdt_config_t cfg = ALP_WDT_CONFIG_DEFAULT(0u);

	cfg.on_timeout = mode;
	cfg.on_expire  = _on_expire;
	cfg.user       = &_expiries;

	alp_wdt_t *w = alp_wdt_open(&cfg);

	*opened = fake_wdt_ctrl(fake_wdts[0]);
	(void)alp_wdt_feed(w);
	*fed = fake_wdt_ctrl(fake_wdts[0]);
	(void)alp_wdt_disable(w);
	alp_wdt_close(w);
}

ZTEST(alp_wdt_cmsdk, test_only_interrupt_only_drops_the_reset_request)
{
	uint32_t opened;
	uint32_t fed;

	for (int i = 0; i < 2; i++) { /* the second time it is a reopen */
		_control_bits(ALP_WDT_INTERRUPT_ONLY, &opened, &fed);
		zassert_equal(opened, 1u);
		zassert_equal(fed, 1u);
		_control_bits(ALP_WDT_RESET_SOC, &opened, &fed);
		zassert_equal(opened, 3u);
		zassert_equal(fed, 3u);
	}
}

/* The first call misses three deadlines. */
static void _overrun_three(alp_wdt_t *wdt, void *user)
{
	ARG_UNUSED(wdt);
	ARG_UNUSED(user);
	if (_expiries++ != 0) return;
	for (int i = 0; i < 3; i++) {
		fake_wdt_expire(fake_wdts[0]);
	}
}

ZTEST(alp_wdt_cmsdk, test_a_very_late_callback_does_not_stop_the_watchdog)
{
	struct fake_wdt *f   = fake_wdts[0];
	alp_wdt_config_t cfg = ALP_WDT_CONFIG_DEFAULT(0u);

	cfg.on_timeout = ALP_WDT_INTERRUPT_ONLY;
	cfg.on_expire  = _overrun_three;
	_expiries      = 0;

	alp_wdt_t *w = alp_wdt_open(&cfg);

	zassert_not_null(w, "open failed: %d", alp_last_error());
	fake_wdt_expire(f);
	const int after_long_call = _expiries;

	fake_wdt_expire(f);
	(void)alp_wdt_disable(w);
	alp_wdt_close(w);
	zassert_equal(after_long_call, 2, "the missed deadlines count as one expiry");
	zassert_false(f->stopped);
	zassert_equal(_expiries, 3, "the watchdog must go on");
	zassert_equal(f->reboots, 0);
}

ZTEST(alp_wdt_cmsdk, test_an_nmi_without_a_status_is_ignored)
{
	struct fake_wdt *f   = fake_wdts[0];
	alp_wdt_config_t cfg = ALP_WDT_CONFIG_DEFAULT(0u);

	cfg.on_timeout = ALP_WDT_INTERRUPT_ONLY;
	cfg.on_expire  = _on_expire;
	cfg.user       = &_expiries;
	_expiries      = 0;

	alp_wdt_t *w = alp_wdt_open(&cfg);

	zassert_not_null(w, "open failed: %d", alp_last_error());
	(void)alp_wdt_feed(w);
	fake_wdt_nmi_after_clear(f);
	const int after_feed = _expiries;

	fake_wdt_expire(f);
	const int after_expiry = _expiries;

	(void)alp_wdt_disable(w);
	fake_wdt_nmi_after_clear(f);
	alp_wdt_close(w);
	zassert_equal(f->reboots, 0, "the core would hang");
	zassert_equal(after_feed, 0, "the feed was in time");
	zassert_equal(after_expiry, 1, "the next expiry works");
	zassert_equal(_expiries, 1);
}

ZTEST(alp_wdt_cmsdk, test_an_nmi_without_a_status_is_ignored_in_reset_mode)
{
	struct fake_wdt *f   = fake_wdts[0];
	alp_wdt_config_t cfg = ALP_WDT_CONFIG_DEFAULT(0u); /* ALP_WDT_RESET_SOC */
	alp_wdt_t       *w   = alp_wdt_open(&cfg);

	zassert_not_null(w, "open failed: %d", alp_last_error());
	(void)alp_wdt_feed(w);
	fake_wdt_nmi_after_clear(f);
	(void)alp_wdt_disable(w);
	fake_wdt_nmi_after_clear(f);
	alp_wdt_close(w);
	zassert_equal(f->isr_entries, 2);
	zassert_equal(f->reboots, 0, "the core would hang");
}

/* Somebody else has started the watchdog.  The open takes it over, and its
 * disable meets the deadline before any earlier open could install the handler. */
ZTEST(alp_wdt_cmsdk, test_the_disable_of_a_takeover_does_not_reboot)
{
	struct fake_wdt *f   = fake_wdts[0];
	alp_wdt_config_t cfg = ALP_WDT_CONFIG_DEFAULT(0u);

	f->installed      = 1;
	f->armed          = true;
	f->nmi_in_disable = true;

	alp_wdt_t *w = alp_wdt_open(&cfg);

	zassert_not_null(w, "open failed: %d", alp_last_error());
	(void)alp_wdt_disable(w);
	alp_wdt_close(w);
	zassert_equal(f->isr_entries, 2);
	zassert_equal(f->reboots, 0, "the core would hang");
}

/* Somebody else has installed a timeout and not started it yet. */
ZTEST(alp_wdt_cmsdk, test_a_failed_open_leaves_the_nmi_alone)
{
	struct fake_wdt       *f       = fake_wdts[0];
	const alp_wdt_action_t modes[] = { ALP_WDT_RESET_SOC, ALP_WDT_INTERRUPT_ONLY };

	f->installed = FAKE_WDT_CHANNELS;
	for (size_t i = 0; i < ARRAY_SIZE(modes); i++) {
		alp_wdt_config_t cfg = ALP_WDT_CONFIG_DEFAULT(0u);

		cfg.on_timeout = modes[i];
		cfg.on_expire  = _on_expire;
		cfg.user       = &_expiries;
		zassert_is_null(alp_wdt_open(&cfg));
		zassert_equal(alp_last_error(), ALP_ERR_NOMEM);
		zassert_true(fake_wdt_has_driver_handler());
	}
}

#ifndef CONFIG_ALP_SDK_ALIF_SE_SOC_RESET /* with it: test_wdt_se_reset.c */
/* A reset mode must not get the clearing of ALP_WDT_INTERRUPT_ONLY, also when
 * the SDK's handler is still installed from an earlier open. */
ZTEST(alp_wdt_cmsdk, test_reset_mode_does_not_clear_the_interrupt)
{
	struct fake_wdt *f   = fake_wdts[0];
	alp_wdt_config_t cfg = ALP_WDT_CONFIG_DEFAULT(0u);

	cfg.on_expire = _on_expire;
	cfg.user      = &_expiries;
	_expiries     = 0;
	for (int i = 0; i < 2; i++) {
		cfg.on_timeout = ALP_WDT_RESET_SOC;
		f->isr_entries = 0;

		alp_wdt_t *w = alp_wdt_open(&cfg);

		fake_wdt_expire(f);
		const int  entries = f->isr_entries;
		const bool pending = fake_wdt_irq_pending(f);

		(void)alp_wdt_disable(w);
		alp_wdt_close(w);
		zassert_equal(entries, FAKE_WDT_MAX_ENTRIES);
		zassert_true(pending);

		cfg.on_timeout = ALP_WDT_INTERRUPT_ONLY; /* installs the handler */
		w              = alp_wdt_open(&cfg);
		(void)alp_wdt_disable(w);
		alp_wdt_close(w);
	}
	zassert_equal(_expiries, 0);
	zassert_equal(f->reboots, 0);
}
#endif

/* Between the start of the watchdog and the end of the open: first on a fresh
 * device, then on a reopen. */
ZTEST(alp_wdt_cmsdk, test_an_expiry_during_the_open_is_reported)
{
	struct fake_wdt *f   = fake_wdts[0];
	alp_wdt_config_t cfg = ALP_WDT_CONFIG_DEFAULT(0u);

	cfg.on_timeout     = ALP_WDT_INTERRUPT_ONLY;
	cfg.on_expire      = _overrun_three;
	f->expire_in_setup = true;
	for (int i = 0; i < 2; i++) {
		_expiries = 0;

		alp_wdt_t *w = alp_wdt_open(&cfg);

		zassert_not_null(w, "open failed: %d", alp_last_error());
		const int in_open = _expiries;

		fake_wdt_expire(f);
		alp_wdt_close(w); /* no disable: the second open has to reclaim */
		zassert_equal(in_open, 2, "one call, and one for the deadlines it missed");
		zassert_false(f->stopped, "the reset request was on during the long call");
		zassert_equal(_expiries, 3);
		zassert_equal(fake_wdt_ctrl(f), 1u);
	}
	zassert_equal(f->disable_calls, 1);
	zassert_equal(f->reboots, 0);
}

/* The slot is free again after a failed open: nobody may be called back. */
ZTEST(alp_wdt_cmsdk, test_a_failed_setup_leaves_no_callback)
{
	struct fake_wdt *f   = fake_wdts[0];
	alp_wdt_config_t cfg = ALP_WDT_CONFIG_DEFAULT(0u);

	cfg.on_timeout = ALP_WDT_INTERRUPT_ONLY;
	cfg.on_expire  = _on_expire;
	cfg.user       = &_expiries;
	_expiries      = 0;
	f->setup_err   = -EIO;
	zassert_is_null(alp_wdt_open(&cfg));
	fake_wdt_expire(f);
	const int after_failure = _expiries;

	/* The backend keeps the timeout it could not start; use it up. */
	f->setup_err = 0;

	alp_wdt_t *w = alp_wdt_open(&cfg);

	fake_wdt_expire(f);
	(void)alp_wdt_disable(w);
	alp_wdt_close(w);
	zassert_not_null(w);
	zassert_equal(after_failure, 0, "the owner of a failed open was called");
	zassert_equal(_expiries, 1);
}

ZTEST(alp_wdt_cmsdk, test_wait_for_the_clear_is_bounded)
{
	struct fake_wdt *f   = fake_wdts[0];
	alp_wdt_config_t cfg = ALP_WDT_CONFIG_DEFAULT(0u);

	cfg.on_timeout = ALP_WDT_INTERRUPT_ONLY;
	cfg.on_expire  = _on_expire;
	cfg.user       = &_expiries;
	_expiries      = 0;

	alp_wdt_t *w = alp_wdt_open(&cfg);

	zassert_not_null(w, "open failed: %d", alp_last_error());
	f->clear_fails = true;
	fake_wdt_expire(f); /* must return */
	zassert_equal(_expiries, FAKE_WDT_MAX_ENTRIES);
	f->clear_fails = false;
	zassert_equal(alp_wdt_disable(w), ALP_OK);
	alp_wdt_close(w);
}

ZTEST(alp_wdt_cmsdk, test_interrupt_only_clears_the_interrupt)
{
	struct fake_wdt *f   = fake_wdts[0];
	alp_wdt_config_t cfg = ALP_WDT_CONFIG_DEFAULT(0u);

	cfg.on_timeout       = ALP_WDT_INTERRUPT_ONLY;
	cfg.on_expire        = _on_expire;
	cfg.user             = &_expiries;
	_expiries            = 0;
	_pending_in_callback = false;

	alp_wdt_t *w = alp_wdt_open(&cfg);

	zassert_not_null(w, "open failed: %d", alp_last_error());
	for (int i = 1; i <= 3; i++) {
		fake_wdt_expire(f);
		zassert_equal(_expiries, i, "one callback per expiry");
		zassert_equal(f->isr_entries, i, "the handler would run for ever");
	}
	zassert_false(_pending_in_callback, "clear it before the callback, which may take long");

	/* The watchdog keeps running after close: nobody is told, but the
	 * interrupt still has to be cleared. */
	alp_wdt_close(w);
	zassert_true(f->armed);
	fake_wdt_expire(f);
	zassert_equal(_expiries, 3);
	zassert_equal(f->isr_entries, 4, "the handler would run for ever after close");
	zassert_equal(f->reboots, 0);
}
