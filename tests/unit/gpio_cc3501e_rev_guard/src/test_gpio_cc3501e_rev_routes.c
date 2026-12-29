/* SPDX-License-Identifier: Apache-2.0
 *
 * Issue #3162: ONE image drives the right physical pin of IO8/IO10/IO21 on
 * every buildable AEN hw_rev, selected by the identity EEPROM, and drives no
 * pin at all as long as the hw_rev is not known.
 *
 * Every test goes through alp_gpio_open() and the real
 * alp_gpio_cc3501e_attach(); only the EEPROM read is injected.  Each open is
 * followed by an attempt to drive the pin high, and the tests then check WHERE
 * the level arrived:
 *   - on the CC3501E: the linker wraps cc3501e_gpio_configure()/_write()
 *     (CMakeLists.txt), so s_bridge records the raw CC3501E GPIO;
 *   - on the Alif: the overlay maps pin id N to line N of an emulated GPIO
 *     controller.
 *
 * testcase.yaml builds this twice, with CONFIG_ALP_SDK_SOM_HW_REV "2626-r2"
 * and "2626-r1".  The built hw_rev never changes WHICH pin a pad drives, but it
 * can refuse the pad on an r1 module: IO21 because it is open on r2, IO8/IO10
 * because the devicetree gives their Alif pins for the built hw_rev only.
 *
 * The expected pins are written out here on purpose instead of read from
 * cc3501e_gpio_rev_tables[], so a wrong or swapped table fails.
 */

#include <stdint.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/gpio/gpio_emul.h>
#include <zephyr/ztest.h>

#include <alp/chips/cc3501e.h>
#include <alp/e1m_pinout.h>
#include <alp/hw_info.h>
#include <alp/peripheral.h>

#include "cc3501e_proxy_internal.h"

#define R1 "2626-r1"
#define R2 "2626-r2"

/* A board table.  IO20 is the ordinary, revision-independent route.  The IO8
 * row is wrong on every hw_rev and must be ignored: the board has no say in a
 * revision-dependent pin. */
#define RAW_WRONG 1u
const cc3501e_gpio_route_t cc3501e_gpio_routes[] = {
	{ ALP_E1M_GPIO_IO20, 26u },
	{ ALP_E1M_GPIO_IO8, RAW_WRONG },
};
const size_t cc3501e_gpio_route_count = 2u;

static const struct device *const s_port = DEVICE_DT_GET(DT_NODELABEL(gpio_emul0));
static cc3501e_t                  s_ctx;

/* What reached the CC3501E since the test began. */
static struct {
	unsigned configures;
	unsigned writes;
	uint8_t  pad;
	bool     level;
} s_bridge;

alp_status_t __wrap_cc3501e_gpio_configure(cc3501e_t                   *ctx,
                                           uint8_t                      pad,
                                           alp_cc3501e_gpio_direction_t dir,
                                           alp_cc3501e_gpio_pull_t      pull,
                                           uint32_t                     timeout_ms);
alp_status_t
__wrap_cc3501e_gpio_write(cc3501e_t *ctx, uint8_t pad, bool level, uint32_t timeout_ms);

alp_status_t __wrap_cc3501e_gpio_configure(cc3501e_t                   *ctx,
                                           uint8_t                      pad,
                                           alp_cc3501e_gpio_direction_t dir,
                                           alp_cc3501e_gpio_pull_t      pull,
                                           uint32_t                     timeout_ms)
{
	ARG_UNUSED(dir);
	ARG_UNUSED(pull);
	ARG_UNUSED(timeout_ms);
	zassert_equal_ptr(ctx, &s_ctx);
	s_bridge.configures++;
	s_bridge.pad = pad;
	return ALP_OK;
}

alp_status_t __wrap_cc3501e_gpio_write(cc3501e_t *ctx, uint8_t pad, bool level, uint32_t timeout_ms)
{
	ARG_UNUSED(timeout_ms);
	zassert_equal_ptr(ctx, &s_ctx);
	s_bridge.writes++;
	s_bridge.pad   = pad;
	s_bridge.level = level;
	return ALP_OK;
}

static const uint32_t s_rev_pins[] = { ALP_E1M_GPIO_IO8, ALP_E1M_GPIO_IO10, ALP_E1M_GPIO_IO21 };

/* Alif lines that are configured as an output. */
static uint32_t alif_outputs(void)
{
	uint32_t mask = 0u;

	for (gpio_pin_t p = 0; p < DT_PROP(DT_NODELABEL(gpio_emul0), ngpios); ++p) {
		gpio_flags_t flags;

		zassert_ok(gpio_emul_flags_get(s_port, p, &flags));
		if ((flags & GPIO_OUTPUT) != 0) mask |= BIT(p);
	}
	return mask;
}

static void reset(void *fixture)
{
	ARG_UNUSED(fixture);
	cc3501e_proxy_test_reset();
	memset(&s_bridge, 0, sizeof(s_bridge));
	for (gpio_pin_t p = 0; p < DT_PROP(DT_NODELABEL(gpio_emul0), ngpios); ++p) {
		zassert_ok(gpio_pin_configure(s_port, p, GPIO_INPUT));
	}
	zassert_equal(alif_outputs(), 0u);
}

ZTEST_SUITE(alp_gpio_cc3501e_rev_routes, NULL, NULL, reset, reset, NULL);

static void attach(alp_status_t status, const char *hw_rev)
{
	alp_hw_info_t info = { 0 };

	strncpy(info.som_hw_rev, hw_rev, sizeof(info.som_hw_rev) - 1u);
	cc3501e_proxy_test_inject_hw_info_read(status, &info);
	zassert_equal(alp_gpio_cc3501e_attach(&s_ctx), ALP_OK);
}

/* Drive an open pin high and expect it on CC3501E GPIO @p raw and nowhere else. */
static void expect_drives_bridge(alp_gpio_t *h, uint8_t raw)
{
	memset(&s_bridge, 0, sizeof(s_bridge));
	zassert_equal(alp_gpio_configure(h, ALP_GPIO_OUTPUT, ALP_GPIO_PULL_NONE), ALP_OK);
	zassert_equal(s_bridge.pad, raw, "configured CC3501E GPIO_%u, not %u", s_bridge.pad, raw);
	zassert_equal(alp_gpio_write(h, true), ALP_OK);
	zassert_equal(s_bridge.pad, raw, "drove CC3501E GPIO_%u, not %u", s_bridge.pad, raw);
	zassert_true(s_bridge.level);
	zassert_equal(s_bridge.configures, 1u);
	zassert_equal(s_bridge.writes, 1u);
	zassert_equal(alif_outputs(), 0u);
}

static void expect_bridge(uint32_t pin_id, uint8_t raw)
{
	alp_gpio_t *h = alp_gpio_open(pin_id);

	zassert_not_null(h, "IO%u: %d", pin_id, (int)alp_last_error());
	expect_drives_bridge(h, raw);
	alp_gpio_close(h);
}

static void expect_alif(uint32_t pin_id)
{
	alp_gpio_t *h = alp_gpio_open(pin_id);

	zassert_not_null(h, "IO%u: %d", pin_id, (int)alp_last_error());
	memset(&s_bridge, 0, sizeof(s_bridge));
	zassert_equal(alp_gpio_configure(h, ALP_GPIO_OUTPUT, ALP_GPIO_PULL_NONE), ALP_OK);
	zassert_equal(alp_gpio_write(h, true), ALP_OK);
	zassert_equal(alif_outputs(), BIT(pin_id));
	zassert_equal(gpio_emul_output_get(s_port, (gpio_pin_t)pin_id), 1);
	zassert_equal(s_bridge.configures + s_bridge.writes, 0u);
	alp_gpio_close(h);
	zassert_ok(gpio_pin_configure(s_port, (gpio_pin_t)pin_id, GPIO_INPUT));
}

static void expect_refused(uint32_t pin_id)
{
	memset(&s_bridge, 0, sizeof(s_bridge));
	zassert_is_null(alp_gpio_open(pin_id), "IO%u opened", pin_id);
	zassert_equal(alp_last_error(), ALP_ERR_NOSUPPORT);
	zassert_equal(s_bridge.configures + s_bridge.writes, 0u);
	zassert_equal(alif_outputs(), 0u);
}

/* The fail-closed state: the three pins refuse, IO20 still works. */
static void expect_only_common_pins(void)
{
	ARRAY_FOR_EACH(s_rev_pins, i)
	{
		expect_refused(s_rev_pins[i]);
	}
	expect_bridge(ALP_E1M_GPIO_IO20, 26u);
}

/* ------------------------------------------------------------------ */
/* The right table, from one image.                                     */
/* ------------------------------------------------------------------ */

ZTEST(alp_gpio_cc3501e_rev_routes, test_r2_module)
{
	attach(ALP_OK, R2);

	expect_bridge(ALP_E1M_GPIO_IO8, 30u);
	expect_bridge(ALP_E1M_GPIO_IO10, 35u);
	expect_refused(ALP_E1M_GPIO_IO21); /* open on r2 */
	expect_bridge(ALP_E1M_GPIO_IO20, 26u);
}

ZTEST(alp_gpio_cc3501e_rev_routes, test_r1_module)
{
	attach(ALP_OK, R1);

	expect_bridge(ALP_E1M_GPIO_IO20, 26u);
	if (strcmp(CONFIG_ALP_SDK_SOM_HW_REV, R1) == 0) {
		/* GPIO_30 is IO21 here, never IO8. */
		expect_bridge(ALP_E1M_GPIO_IO21, 30u);
		expect_alif(ALP_E1M_GPIO_IO8);
		expect_alif(ALP_E1M_GPIO_IO10);
	} else {
		/* IO21 is open on r2, so an app built for r2 must not start to drive
		 * the SD mux select here.  And its pin-array is not made for r1's
		 * Alif pins. */
		expect_refused(ALP_E1M_GPIO_IO21);
		expect_refused(ALP_E1M_GPIO_IO8);
		expect_refused(ALP_E1M_GPIO_IO10);
	}
}

/* ------------------------------------------------------------------ */
/* No table: refuse, never fall back to the built hw_rev.               */
/* ------------------------------------------------------------------ */

ZTEST(alp_gpio_cc3501e_rev_routes, test_before_attach_nothing_is_driven)
{
	ARRAY_FOR_EACH(s_rev_pins, i)
	{
		expect_refused(s_rev_pins[i]);
	}
	/* No bridge yet, so a common pin goes to the platform driver. */
	expect_alif(ALP_E1M_GPIO_IO20);
}

ZTEST(alp_gpio_cc3501e_rev_routes, test_real_read_without_eeprom_refuses)
{
	/* No injection: alp_hw_info_read() runs for real and fails, because
	 * native_sim has no I2C bus 0. */
	zassert_equal(alp_gpio_cc3501e_attach(&s_ctx), ALP_OK);
	expect_only_common_pins();
}

ZTEST(alp_gpio_cc3501e_rev_routes, test_failed_read_refuses)
{
	/* The string looks right, but the read did not vouch for it. */
	attach(ALP_ERR_IO, CONFIG_ALP_SDK_SOM_HW_REV);
	expect_only_common_pins();
}

ZTEST(alp_gpio_cc3501e_rev_routes, test_not_buildable_r3_refuses)
{
	attach(ALP_OK, "2626-r3");
	expect_only_common_pins();
}

ZTEST(alp_gpio_cc3501e_rev_routes, test_other_strings_refuse)
{
	/* r3 with its own board number, a bare key, a wrong datecode, no hw_rev. */
	static const char *const revs[] = { "2641-r3", "r2", "2641-r2", "" };

	ARRAY_FOR_EACH(revs, i)
	{
		attach(ALP_OK, revs[i]);
		expect_only_common_pins();
	}
}

/* ------------------------------------------------------------------ */
/* The choice is made once.                                             */
/* ------------------------------------------------------------------ */

ZTEST(alp_gpio_cc3501e_rev_routes, test_late_read_opens_the_pins)
{
	attach(ALP_ERR_NOT_READY, "");
	expect_only_common_pins();
	attach(ALP_OK, R2);
	expect_bridge(ALP_E1M_GPIO_IO8, 30u);
}

ZTEST(alp_gpio_cc3501e_rev_routes, test_second_attach_never_switches)
{
	attach(ALP_OK, R2);

	alp_gpio_t *h = alp_gpio_open(ALP_E1M_GPIO_IO8);

	zassert_not_null(h);

	/* A module cannot become another hw_rev: refuse both, and leave the open
	 * handle on the pin it was opened for. */
	attach(ALP_OK, R1);
	expect_only_common_pins();
	expect_drives_bridge(h, 30u);

	/* Neither does a failed read in between make room for the other one. */
	attach(ALP_ERR_IO, "");
	expect_only_common_pins();
	attach(ALP_OK, R1);
	expect_only_common_pins();
	expect_drives_bridge(h, 30u);
	alp_gpio_close(h);

	/* The same hw_rev again is fine: a re-attach after a bridge recovery. */
	attach(ALP_OK, R2);
	expect_bridge(ALP_E1M_GPIO_IO10, 35u);
}
