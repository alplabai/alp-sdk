/*
 * Copyright (c) 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Guard for the SDK's -O2 default (#3205).  zephyr/Kconfig defaults
 * Zephyr's COMPILER_OPTIMIZATIONS choice to SPEED_OPTIMIZATIONS for an
 * image with CONFIG_ALP_SDK=y.  That only works because Zephyr sources
 * module Kconfig before Kconfig.zephyr defines the choice, so the SDK's
 * default is the first one seen.  If a Zephyr update reorders that, the
 * image silently goes back to -Os; this build then fails instead.
 */

#include <zephyr/sys/util.h>
#include <zephyr/toolchain.h>
#include <zephyr/ztest.h>

BUILD_ASSERT(IS_ENABLED(CONFIG_SPEED_OPTIMIZATIONS),
             "CONFIG_ALP_SDK=y with no optimisation pin must default to "
             "CONFIG_SPEED_OPTIMIZATIONS (zephyr/Kconfig, #3205)");

ZTEST_SUITE(alp_speed_default, NULL, NULL, NULL, NULL, NULL);

ZTEST(alp_speed_default, test_speed_is_the_default)
{
	zassert_true(IS_ENABLED(CONFIG_SPEED_OPTIMIZATIONS));
	zassert_false(IS_ENABLED(CONFIG_SIZE_OPTIMIZATIONS));
}
