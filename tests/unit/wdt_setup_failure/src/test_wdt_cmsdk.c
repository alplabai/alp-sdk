/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Zephyr's CMSDK watchdog driver accepts a feed window and both pause
 * options and then ignores them, so alp_wdt_open() must refuse them
 * (issue #3271).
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
	zassert_equal(alp_wdt_disable(w), ALP_OK);
	alp_wdt_close(w);
}
