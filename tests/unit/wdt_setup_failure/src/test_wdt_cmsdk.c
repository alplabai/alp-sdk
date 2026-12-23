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
	_pending_in_callback |= fake_wdts[0]->irq_pending;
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
		zassert_false(f->irq_pending, "the handler would run for ever");
	}
	zassert_false(_pending_in_callback, "clear it before the callback, which may take long");

	/* The watchdog keeps running after close: nobody is told, but the
	 * interrupt still has to be cleared. */
	alp_wdt_close(w);
	zassert_true(f->armed);
	fake_wdt_expire(f);
	zassert_equal(_expiries, 3);
	zassert_false(f->irq_pending, "the handler would run for ever after close");
}
