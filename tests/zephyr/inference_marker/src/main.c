/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * CONFIG_ALP_INFERENCE_MARKER: the `alp-inference-marker` pin is high
 * while at least one alp_inference_invoke() runs and low at any other
 * time, whatever the call returns.
 *
 * The handles are built by hand, so that invoke() can sample the pin.
 * The same file runs in three builds (see testcase.yaml): marker on,
 * marker off, and marker on with a pin that the driver refuses.  In the
 * last two the pin must never move, and the calls must return the same
 * values as in the first.
 */

#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/gpio/gpio_emul.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <alp/inference.h>

#include "../../../../src/backends/inference/inference_ops.h"
#include "alp_slot_claim.h"

#define MARKER_NODE DT_ALIAS(alp_inference_marker)

static const struct gpio_dt_spec marker = GPIO_DT_SPEC_GET(MARKER_NODE, gpios);

#define PIN_REFUSED ((DT_GPIO_FLAGS(MARKER_NODE, gpios) & GPIO_OPEN_DRAIN) != 0)

/* The level that the pin must have inside invoke(). */
#define LEVEL_BUSY ((IS_ENABLED(CONFIG_ALP_INFERENCE_MARKER) && !PIN_REFUSED) ? 1 : 0)

static int seen_during_invoke;

static int pin_level(void)
{
	return gpio_emul_output_get_dt(&marker);
}

static alp_status_t invoke_ok(alp_inference_backend_state_t *state)
{
	(void)state;
	seen_during_invoke = pin_level();
	return ALP_OK;
}

static alp_status_t invoke_err(alp_inference_backend_state_t *state)
{
	(void)state;
	seen_during_invoke = pin_level();
	return ALP_ERR_IO;
}

static K_SEM_DEFINE(slow_entered, 0, 1);
static K_SEM_DEFINE(slow_release, 0, 1);

static alp_status_t invoke_slow(alp_inference_backend_state_t *state)
{
	(void)state;
	k_sem_give(&slow_entered);
	k_sem_take(&slow_release, K_FOREVER);
	return ALP_OK;
}

static const alp_inference_ops_t ops_ok        = { .invoke = invoke_ok };
static const alp_inference_ops_t ops_err       = { .invoke = invoke_err };
static const alp_inference_ops_t ops_slow      = { .invoke = invoke_slow };
static const alp_inference_ops_t ops_no_invoke = { 0 };

static struct alp_inference make_handle(const alp_inference_ops_t *ops, uint8_t lifecycle)
{
	return (struct alp_inference){
		.state                  = { .ops = ops },
		.lifecycle              = lifecycle,
		.last_invoke_latency_us = UINT32_MAX,
		.in_use                 = true,
	};
}

/* The emulator reports 0 for a pin that is not an output.  Where the marker
 * does not own the pin, make it an output without setting a level: a stray
 * write to the pin then shows up in pin_level(). */
static void *setup(void)
{
	if (LEVEL_BUSY == 0) {
		zassert_ok(gpio_pin_configure(marker.port, marker.pin, GPIO_OUTPUT));
	}
	return NULL;
}

ZTEST_SUITE(alp_inference_marker, NULL, setup, NULL, NULL, NULL);

static void check_call(const alp_inference_ops_t *ops, alp_status_t want, int want_level)
{
	struct alp_inference h = make_handle(ops, ALP_HANDLE_LC_OPEN);

	seen_during_invoke = -1;
	zassert_equal(pin_level(), 0, "marker must be low before the call");
	zassert_equal(alp_inference_invoke(&h), want);
	zassert_equal(seen_during_invoke, want_level, "wrong level inside invoke()");
	zassert_equal(pin_level(), 0, "marker must be low after the call");
}

ZTEST(alp_inference_marker, test_boot_state)
{
	gpio_flags_t flags = 0;

	zassert_ok(gpio_emul_flags_get(marker.port, marker.pin, &flags));
	zassert_true((flags & GPIO_OUTPUT) != 0, "marker pin must be an output after boot");
	zassert_equal(pin_level(), 0);
}

ZTEST(alp_inference_marker, test_success)
{
	check_call(&ops_ok, ALP_OK, LEVEL_BUSY);
}

ZTEST(alp_inference_marker, test_backend_error)
{
	check_call(&ops_err, ALP_ERR_IO, LEVEL_BUSY);
}

ZTEST(alp_inference_marker, test_backend_without_invoke)
{
	check_call(&ops_no_invoke, ALP_ERR_NOT_IMPLEMENTED, -1);
}

ZTEST(alp_inference_marker, test_handle_not_ready)
{
	struct alp_inference closed = make_handle(&ops_ok, ALP_HANDLE_LC_UNOPENED);

	seen_during_invoke = -1;
	zassert_equal(alp_inference_invoke(NULL), ALP_ERR_NOT_READY);
	zassert_equal(alp_inference_invoke(&closed), ALP_ERR_NOT_READY);
	zassert_equal(seen_during_invoke, -1, "a closed handle must not reach the backend");
	zassert_equal(pin_level(), 0);
}

static K_THREAD_STACK_DEFINE(slow_stack, 4096);
static struct k_thread slow_thread;

static void slow_entry(void *handle, void *rc, void *unused)
{
	(void)unused;
	*(alp_status_t *)rc = alp_inference_invoke(handle);
}

/* Two handles overlap: the pin must stay high when the first one returns, and
 * go low only when the last one does. */
ZTEST(alp_inference_marker, test_overlapping_invokes)
{
	static struct alp_inference slow;
	static alp_status_t         slow_rc;
	struct alp_inference        fast = make_handle(&ops_err, ALP_HANDLE_LC_OPEN);

	slow    = make_handle(&ops_slow, ALP_HANDLE_LC_OPEN);
	slow_rc = ALP_ERR_IO;
	k_thread_create(&slow_thread,
	                slow_stack,
	                K_THREAD_STACK_SIZEOF(slow_stack),
	                slow_entry,
	                &slow,
	                &slow_rc,
	                NULL,
	                K_PRIO_PREEMPT(5),
	                0,
	                K_NO_WAIT);
	zassert_ok(k_sem_take(&slow_entered, K_SECONDS(5)));

	zassert_equal(pin_level(), LEVEL_BUSY);
	zassert_equal(alp_inference_invoke(&fast), ALP_ERR_IO);
	int level_after_fast = pin_level();

	k_sem_give(&slow_release);
	zassert_ok(k_thread_join(&slow_thread, K_SECONDS(5)));

	zassert_equal(level_after_fast, LEVEL_BUSY, "one inference still runs");
	zassert_equal(slow_rc, ALP_OK);
	zassert_equal(pin_level(), 0, "marker must be low after the last inference");
}
