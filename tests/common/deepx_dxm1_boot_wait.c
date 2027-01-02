/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Unit checks for the boot wait in deepx_dxm1_bring_up() (issue #3252).
 *
 * The wait used to be one alp_delay_us(boot_us) call.  On Zephyr that is
 * k_busy_wait(), so the default 50 ms kept every lower-priority thread off
 * the CPU.  Whole milliseconds must go to alp_delay_ms(), which sleeps, and
 * only the remainder below 1 ms may stay on alp_delay_us().
 *
 * Like eeprom_24c128_secure_page.c, this file does NOT link alp::sdk: it
 * compiles the two chip drivers directly and supplies recording fakes for
 * the functions they call (alp_gpio_write, alp_delay_us, alp_delay_ms).
 *
 * Build with:
 *   cmake -B build -DALP_OS=yocto     -DALP_BUILD_TESTS=ON
 *   cmake --build build --target alp_test_deepx_dxm1_boot_wait
 *   ctest --test-dir build -R alp_test_deepx_dxm1_boot_wait
 *
 * or, under -DALP_OS=baremetal, the target is instead
 * alp_test_baremetal_deepx_dxm1_boot_wait.
 */

#include <stdbool.h>
#include <stdint.h>

#include "alp/chips/deepx_dxm1.h"
#include "alp/chips/pi3dbs12212.h"
#include "alp/peripheral.h"

#include "test_assert.h"

/* `alp_gpio_t` is opaque in the public header, and the fakes never
 * dereference a handle, so any distinct non-NULL pointers will do. */
static int g_pins[3];
#define PIN_RESET ((alp_gpio_t *)&g_pins[0])
#define PIN_PD    ((alp_gpio_t *)&g_pins[1])
#define PIN_SEL   ((alp_gpio_t *)&g_pins[2])

static bool     g_reset_level;         /* last level written to M1_RESET */
static bool     g_reset_level_at_wait; /* that level when the first wait began */
static uint32_t g_slept_ms;            /* sum of the alp_delay_ms() arguments */
static uint32_t g_spun_us;             /* sum of the alp_delay_us() arguments */
static uint32_t g_longest_spin_us;     /* largest single alp_delay_us() argument */

alp_status_t alp_gpio_write(alp_gpio_t *pin, bool level)
{
	if (pin == PIN_RESET) g_reset_level = level;
	return ALP_OK;
}

static void note_wait(uint32_t duration)
{
	if (duration != 0u && g_slept_ms == 0u && g_spun_us == 0u) {
		g_reset_level_at_wait = g_reset_level;
	}
}

void alp_delay_ms(uint32_t ms)
{
	note_wait(ms);
	g_slept_ms += ms;
}

void alp_delay_us(uint32_t us)
{
	note_wait(us);
	g_spun_us += us;
	if (us > g_longest_spin_us) g_longest_spin_us = us;
}

static void bring_up(uint32_t boot_us)
{
	pi3dbs12212_t mux;
	deepx_dxm1_t  ctx;

	ALP_ASSERT_EQ_INT(pi3dbs12212_init(&mux, PIN_PD, PIN_SEL), ALP_OK);
	ALP_ASSERT_EQ_INT(deepx_dxm1_init(&ctx, PIN_RESET, &mux, PI3DBS_STATE_PATH_0), ALP_OK);

	g_slept_ms            = 0u;
	g_spun_us             = 0u;
	g_longest_spin_us     = 0u;
	g_reset_level_at_wait = false;
	ALP_ASSERT_EQ_INT(deepx_dxm1_bring_up(&ctx, boot_us), ALP_OK);
	ALP_ASSERT_TRUE(g_reset_level); /* active-low reset released */
}

static void test_default_boot_time_sleeps(void)
{
	bring_up(DEEPX_DXM1_DEFAULT_BOOT_US);
	ALP_ASSERT_EQ_INT(g_slept_ms, 50);
	ALP_ASSERT_EQ_INT(g_spun_us, 0);
	/* The boot time counts from the reset release, not from before it. */
	ALP_ASSERT_TRUE(g_reset_level_at_wait);
}

static void test_below_one_millisecond_spins(void)
{
	bring_up(999u);
	ALP_ASSERT_EQ_INT(g_slept_ms, 0);
	ALP_ASSERT_EQ_INT(g_spun_us, 999);
	ALP_ASSERT_TRUE(g_reset_level_at_wait);
}

static void test_one_millisecond_sleeps(void)
{
	bring_up(1000u);
	ALP_ASSERT_EQ_INT(g_slept_ms, 1);
	ALP_ASSERT_EQ_INT(g_spun_us, 0);
}

/* The two parts must add up to the request: rounding down to whole
 * milliseconds would return before the firmware is up. */
static void test_remainder_is_not_lost(void)
{
	static const uint32_t boot_us[] = { 1001u, 1500u, 50999u, UINT32_MAX };
	for (size_t i = 0; i < sizeof(boot_us) / sizeof(boot_us[0]); ++i) {
		bring_up(boot_us[i]);
		ALP_ASSERT_TRUE((uint64_t)g_slept_ms * 1000u + g_spun_us == boot_us[i]);
		ALP_ASSERT_TRUE(g_longest_spin_us < 1000u);
	}
}

static void test_zero_skips_the_wait(void)
{
	bring_up(0u);
	ALP_ASSERT_EQ_INT(g_slept_ms, 0);
	ALP_ASSERT_EQ_INT(g_spun_us, 0);
}

int main(void)
{
	test_default_boot_time_sleeps();
	test_below_one_millisecond_spins();
	test_one_millisecond_sleeps();
	test_remainder_is_not_lost();
	test_zero_skips_the_wait();

	ALP_TEST_SUMMARY();
}
