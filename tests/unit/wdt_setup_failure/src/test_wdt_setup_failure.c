/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * A failed wdt_setup() must not use up the driver's timeout channels
 * (issue #3250).  Runs the real src/backends/wdt/zephyr_drv.c over the
 * fake drivers in fake_wdt.c.
 */

#include <errno.h>

#include <zephyr/ztest.h>

#include <alp/peripheral.h>
#include <alp/wdt.h>

#include "fake_wdt.h"

/* More failed opens than the fake has channels. */
#define RETRIES (FAKE_WDT_CHANNELS + 2)

static void _expire_cb(alp_wdt_t *wdt, void *user)
{
	ARG_UNUSED(wdt);
	ARG_UNUSED(user);
}

static void _expect_refused(const alp_wdt_config_t *cfg, alp_status_t want)
{
	zassert_is_null(alp_wdt_open(cfg));
	zassert_equal(alp_last_error(), want, "got %d, want %d", alp_last_error(), want);
}

/* The backend remembers a kept channel between tests, as it would between
 * two opens.  A good open + disable + close is the public way to clear it,
 * so every test ends with this. */
static void _open_feed_release(const alp_wdt_config_t *cfg, int want_channel)
{
	struct fake_wdt *f = fake_wdts[cfg->wdt_id];

	f->setup_err = 0;
	alp_wdt_t *w = alp_wdt_open(cfg);
	zassert_not_null(w, "open failed: %d", alp_last_error());
	zassert_equal(alp_wdt_feed(w), ALP_OK);
	zassert_equal(f->last_fed, want_channel);
	zassert_equal(f->installed, 1, "an unfed second channel would reset the board");
	zassert_equal(alp_wdt_disable(w), ALP_OK);
	alp_wdt_close(w);
}

static void _before(void *fixture)
{
	ARG_UNUSED(fixture);
	fake_wdt_reset(fake_wdts[0]);
	fake_wdt_reset(fake_wdts[1]);
}

ZTEST_SUITE(alp_wdt_setup_failure, NULL, NULL, _before, NULL, NULL);

ZTEST(alp_wdt_setup_failure, test_failed_opens_do_not_use_up_channels)
{
	struct fake_wdt *f   = fake_wdts[0];
	alp_wdt_config_t cfg = ALP_WDT_CONFIG_DEFAULT(0u);

	f->setup_err = -EIO;
	for (int i = 0; i < RETRIES; ++i) {
		_expect_refused(&cfg, ALP_ERR_IO);
		zassert_equal(f->installed, 1, "open %d leaked a channel", i);
	}
	zassert_equal(f->setup_calls, RETRIES);
	zassert_equal(f->disable_calls, 0, "wdt_disable() is device-wide");

	_open_feed_release(&cfg, 0);

	/* The kept channel is spent: the next open installs its own. */
	int installs = f->install_calls;
	_open_feed_release(&cfg, 0);
	zassert_equal(f->install_calls, installs + 1);
}

ZTEST(alp_wdt_setup_failure, test_retry_without_the_refused_pause_flag)
{
	struct fake_wdt *f   = fake_wdts[0];
	alp_wdt_config_t cfg = ALP_WDT_CONFIG_DEFAULT(0u);

	/* The example from the issue: the driver cannot pause.  Dropping the
	 * flag leaves the timeout itself unchanged, so the channel is reused. */
	cfg.flags    = ALP_WDT_PAUSE_IN_SLEEP;
	f->setup_err = -ENOTSUP;
	_expect_refused(&cfg, ALP_ERR_NOSUPPORT);

	cfg.flags = 0u;
	_open_feed_release(&cfg, 0);
	zassert_equal(f->install_calls, 1);
}

ZTEST(alp_wdt_setup_failure, test_different_timeout_is_refused_while_one_is_kept)
{
	struct fake_wdt *f     = fake_wdts[0];
	alp_wdt_config_t first = ALP_WDT_CONFIG_DEFAULT(0u);
	alp_wdt_config_t other;

	f->setup_err = -EIO;
	_expect_refused(&first, ALP_ERR_IO);
	f->setup_err = 0;

	other            = first;
	other.timeout_ms = first.timeout_ms + 1u;
	_expect_refused(&other, ALP_ERR_BUSY);

	other               = first;
	other.window_min_ms = 1u;
	_expect_refused(&other, ALP_ERR_BUSY);

	other            = first;
	other.on_timeout = ALP_WDT_RESET_CPU;
	_expect_refused(&other, ALP_ERR_BUSY);

	other            = first;
	other.on_timeout = ALP_WDT_INTERRUPT_ONLY;
	other.on_expire  = _expire_cb;
	_expect_refused(&other, ALP_ERR_BUSY);

	zassert_equal(f->install_calls, 1);
	zassert_equal(f->setup_calls, 1);

	_open_feed_release(&first, 0);
}

ZTEST(alp_wdt_setup_failure, test_driver_that_frees_the_timeout_gets_a_new_install)
{
	struct fake_wdt *f   = fake_wdts[1];
	alp_wdt_config_t cfg = ALP_WDT_CONFIG_DEFAULT(1u);

	f->setup_err = -EIO;
	for (int i = 0; i < RETRIES; ++i) {
		_expect_refused(&cfg, ALP_ERR_IO);
	}
	zassert_equal(f->install_calls, RETRIES);

	/* Nothing is kept, so another timeout is fine as well. */
	cfg.timeout_ms = 50u;
	_open_feed_release(&cfg, 0);
}

ZTEST(alp_wdt_setup_failure, test_known_refused_flag_never_reaches_the_driver)
{
	struct fake_wdt *f   = fake_wdts[1];
	alp_wdt_config_t cfg = ALP_WDT_CONFIG_DEFAULT(1u);

	cfg.flags = ALP_WDT_PAUSE_HALTED_BY_DEBUG;
	_expect_refused(&cfg, ALP_ERR_NOSUPPORT);
	zassert_equal(f->install_calls, 0);
	zassert_equal(f->setup_calls, 0);

	/* The flag this driver does support still goes through. */
	cfg.flags = ALP_WDT_PAUSE_IN_SLEEP;
	_open_feed_release(&cfg, 0);
}

static int _expiries;

static void _count_cb(alp_wdt_t *wdt, void *user)
{
	ARG_UNUSED(wdt);
	ARG_UNUSED(user);
	_expiries++;
}

/* What the backend does for the CMSDK driver only (issue #3273): refuse a
 * core reset and a long timeout, and feed when the deadline is missed. */
ZTEST(alp_wdt_setup_failure, test_cmsdk_rules_do_not_apply_to_other_drivers)
{
	for (uint32_t id = 0; id < ARRAY_SIZE(fake_wdts); ++id) {
		struct fake_wdt *f   = fake_wdts[id];
		alp_wdt_config_t cfg = ALP_WDT_CONFIG_DEFAULT(id);

		cfg.on_timeout = ALP_WDT_RESET_CPU;
		cfg.timeout_ms = UINT32_MAX;
		_open_feed_release(&cfg, 0);
		zassert_equal(f->timeout.flags, WDT_FLAG_RESET_CPU_CORE);
		zassert_equal(f->timeout.window.max, UINT32_MAX);

		cfg.on_timeout = ALP_WDT_INTERRUPT_ONLY;
		cfg.on_expire  = _count_cb;
		f->last_fed    = -1;
		_expiries      = 0;

		alp_wdt_t *w = alp_wdt_open(&cfg);

		zassert_not_null(w, "open failed: %d", alp_last_error());
		fake_wdt_expire(f);
		zassert_equal(_expiries, 1);
		alp_wdt_close(w);
		fake_wdt_expire(f);
		zassert_equal(_expiries, 1);
		zassert_equal(f->last_fed, -1, "the application feeds, not the backend");
	}
}
