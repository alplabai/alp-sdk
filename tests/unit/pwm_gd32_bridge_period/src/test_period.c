/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Issue #1624 regression: src/backends/pwm/gd32_bridge.c's br_open() never
 * wrote the dispatcher-owned struct alp_pwm::period_ns field. pwm_dispatch.c
 * bounds-checks every alp_pwm_set_duty(pulse_ns) call against that field
 * (src/pwm_dispatch.c: `if (pulse_ns > pwm->period_ns) rc = ALP_ERR_INVAL;`),
 * so with the field left at its zeroed open-time value, every non-zero
 * pulse_ns fails -- the whole PWM duty surface was unusable on the V2N /
 * V2M product lines.
 *
 * Why this is a standalone unit test rather than an addition to
 * tests/zephyr/peripheral/src/pwm.c's alp_sdk.peripheral.v2n_supervisor
 * scenario: that scenario's prj_v2n_supervisor.conf deliberately leaves the
 * supervisor's SPI/I2C bus IDs unset, so alp_z_v2n_supervisor_acquire()
 * (src/zephyr/v2n_supervisor.c) always returns ALP_ERR_NOT_READY before
 * br_open() ever reaches the buggy line -- a ztest added there would only
 * ever see NOT_READY and pass vacuously regardless of whether the bug is
 * present. Reaching ALP_OK through the real supervisor singleton needs an
 * actual GD32 handshake over a real bus, which native_sim cannot provide
 * either. This test instead links the real br_open() directly (via the
 * backend registry, since br_open() is `static`) with the supervisor
 * acquire/release + gd32g553_pwm_* HAL seam stubbed to succeed
 * unconditionally (src/stubs.c) -- see this suite's CMakeLists.txt for why
 * the alp-sdk Zephyr module itself is not linked here.
 */

#include <zephyr/ztest.h>

#include <alp/backend.h>
#include <alp/cap_instance.h>
#include <alp/pwm.h>

#include "pwm_ops.h"

/* Normally instantiated once by src/pwm_dispatch.c; this test links
 * src/backends/pwm/gd32_bridge.c without the dispatcher, so it must supply
 * its own class-range entry for the selector (src/backend.c) to walk. */
ALP_BACKEND_DEFINE_CLASS(pwm);

extern alp_status_t stub_pwm_set_result;

/* A refusal test that fails half-way must not leave the stub refusing. */
static void reset_stub_result(void *fixture)
{
	(void)fixture;
	stub_pwm_set_result = ALP_OK;
}

ZTEST_SUITE(pwm_gd32_bridge_period, NULL, NULL, reset_stub_result, NULL, NULL);

ZTEST(pwm_gd32_bridge_period, test_br_open_writes_dispatcher_period_ns)
{
	const alp_backend_t *be = alp_backend_select("pwm", "renesas:rzv2n:n44");
	zassert_not_null(be, "gd32_bridge did not register for the V2N silicon_ref");

	const alp_pwm_ops_t *ops = (const alp_pwm_ops_t *)be->ops;
	zassert_not_null(ops);
	zassert_not_null(ops->open);

	const alp_pwm_config_t cfg = {
		.channel_id = 0u,
		.period_ns  = 1000000u, /* 1 kHz, matches the issue's repro */
		.polarity   = ALP_PWM_POLARITY_NORMAL,
	};
	struct alp_pwm     h    = { 0 };
	alp_capabilities_t caps = { 0 };

	const alp_status_t rc = ops->open(&cfg, &h.state, &caps);
	zassert_equal(rc, ALP_OK, "br_open() should succeed with the acquire stub");

	/* The bug: br_open() only ever wrote its private gd32_pwm_state_t's
	 * period_ns (be->state.be_data), never the dispatcher-owned handle
	 * field pwm_dispatch.c reads. Pre-fix this is 0 (the memset value
	 * from _alloc()); post-fix it matches the requested period. */
	zassert_equal(h.period_ns,
	              cfg.period_ns,
	              "struct alp_pwm::period_ns not set by br_open() -- got %u, want %u",
	              h.period_ns,
	              cfg.period_ns);
}

extern unsigned stub_pwm_stop_calls;
extern uint8_t  stub_pwm_stop_last_channel;

/* br_close() must release the channel's timer claim via gd32g553_pwm_stop(). */
ZTEST(pwm_gd32_bridge_period, test_br_close_stops_the_channel)
{
	const alp_backend_t *be  = alp_backend_select("pwm", "renesas:rzv2n:n44");
	const alp_pwm_ops_t *ops = (const alp_pwm_ops_t *)be->ops;

	const alp_pwm_config_t cfg  = { .channel_id = 5u, .period_ns = 1000000u };
	struct alp_pwm         h    = { 0 };
	alp_capabilities_t     caps = { 0 };
	zassert_equal(ops->open(&cfg, &h.state, &caps), ALP_OK);

	stub_pwm_stop_calls = 0u;
	ops->close(&h.state);
	zassert_equal(stub_pwm_stop_calls, 1u, "br_close did not call gd32g553_pwm_stop");
	zassert_equal(stub_pwm_stop_last_channel, 5u);
}

ZTEST(pwm_gd32_bridge_period, test_br_open_resolves_default_period_ns)
{
	/* ALP_PWM_CONFIG_DEFAULT() (include/alp/pwm.h) yields period_ns == 0
	 * ("0 = use DT default"). The bridge has no devicetree, so br_open()
	 * must resolve 0 to a concrete period the way the sw_fallback /
	 * yocto backends do (1 kHz), both in its own private state and in
	 * the dispatcher-owned handle field -- otherwise a caller using the
	 * canonical default config still gets period_ns == 0 and every
	 * non-zero duty request still fails with ALP_ERR_INVAL. */
	const alp_backend_t *be = alp_backend_select("pwm", "renesas:rzv2n:n44");
	zassert_not_null(be);
	const alp_pwm_ops_t *ops = (const alp_pwm_ops_t *)be->ops;

	alp_pwm_config_t   cfg  = ALP_PWM_CONFIG_DEFAULT(1u);
	struct alp_pwm     h    = { 0 };
	alp_capabilities_t caps = { 0 };

	const alp_status_t rc = ops->open(&cfg, &h.state, &caps);
	zassert_equal(rc, ALP_OK, "br_open() should succeed with the acquire stub");

	zassert_not_equal(h.period_ns,
	                  0u,
	                  "br_open() left the default config's period_ns at 0 -- "
	                  "every non-zero alp_pwm_set_duty() would fail ALP_ERR_INVAL");
}

extern unsigned stub_pwm_set_calls;
extern uint32_t stub_pwm_set_last_period_ns;
extern uint32_t stub_pwm_set_last_duty_ns;

/* alp_pwm_set_period() resets the duty to 0 % (<alp/pwm.h>): the bridge must
 * put duty 0 on the wire, not re-send the previous duty. */
ZTEST(pwm_gd32_bridge_period, test_br_set_period_resets_duty_to_zero)
{
	const alp_backend_t *be  = alp_backend_select("pwm", "renesas:rzv2n:n44");
	const alp_pwm_ops_t *ops = (const alp_pwm_ops_t *)be->ops;

	const alp_pwm_config_t cfg  = { .channel_id = 2u, .period_ns = 1000000u };
	struct alp_pwm         h    = { 0 };
	alp_capabilities_t     caps = { 0 };
	zassert_equal(ops->open(&cfg, &h.state, &caps), ALP_OK);
	zassert_equal(ops->set_duty(&h.state, 900000u), ALP_OK);
	zassert_equal(stub_pwm_set_last_duty_ns, 900000u);

	zassert_equal(ops->set_period(&h.state, 2000000u), ALP_OK);
	zassert_equal(stub_pwm_set_last_period_ns, 2000000u);
	zassert_equal(stub_pwm_set_last_duty_ns, 0u, "set_period must send 0 duty, not the old duty");
	ops->close(&h.state);
}

/* Longer than both GD32 limits (65.536 ms edge-aligned, 131.070 ms
 * center-aligned): firmware v0.3.0 and later answers STATUS_OUT_OF_RANGE,
 * which the host driver returns as ALP_ERR_OUT_OF_RANGE. */
#define REFUSED_PERIOD_NS 200000000u

/* A refused period must reach the caller as an error and must not replace the
 * backend's cached period: every later set_duty() puts that cache on the wire. */
ZTEST(pwm_gd32_bridge_period, test_br_set_period_refusal_keeps_old_period)
{
	const alp_backend_t *be  = alp_backend_select("pwm", "renesas:rzv2n:n44");
	const alp_pwm_ops_t *ops = (const alp_pwm_ops_t *)be->ops;

	const alp_pwm_config_t cfg  = { .channel_id = 6u, .period_ns = 1000000u };
	struct alp_pwm         h    = { 0 };
	alp_capabilities_t     caps = { 0 };
	zassert_equal(ops->open(&cfg, &h.state, &caps), ALP_OK);

	/* Accept one change first, so "last accepted" differs from the open value. */
	zassert_equal(ops->set_period(&h.state, 2000000u), ALP_OK);

	stub_pwm_set_calls    = 0u; /* br_open() already programmed the channel */
	stub_pwm_set_result   = ALP_ERR_OUT_OF_RANGE;
	const alp_status_t rc = ops->set_period(&h.state, REFUSED_PERIOD_NS);
	stub_pwm_set_result   = ALP_OK;
	zassert_equal(rc, ALP_ERR_OUT_OF_RANGE, "refusal not returned to the caller: %d", rc);
	zassert_equal(stub_pwm_set_calls, 1u);
	zassert_equal(stub_pwm_set_last_period_ns, REFUSED_PERIOD_NS);

	zassert_equal(ops->set_duty(&h.state, 500000u), ALP_OK);
	zassert_equal(stub_pwm_set_last_period_ns,
	              2000000u,
	              "set_duty sent %u ns, not the last accepted period",
	              stub_pwm_set_last_period_ns);
	zassert_equal(stub_pwm_set_last_duty_ns, 500000u);
	ops->close(&h.state);
}

/* br_open() programs the channel, so it can be refused too.  It must return the
 * error and give its state slot back: more refusals than there are slots
 * (CONFIG_ALP_SDK_MAX_PWM_HANDLES, 8 here) must not end in ALP_ERR_NOMEM. */
ZTEST(pwm_gd32_bridge_period, test_br_open_refused_period_frees_slot)
{
	const alp_backend_t *be  = alp_backend_select("pwm", "renesas:rzv2n:n44");
	const alp_pwm_ops_t *ops = (const alp_pwm_ops_t *)be->ops;

	const alp_pwm_config_t cfg  = { .channel_id = 7u, .period_ns = REFUSED_PERIOD_NS };
	alp_capabilities_t     caps = { 0 };

	stub_pwm_set_result = ALP_ERR_OUT_OF_RANGE;
	for (unsigned i = 0u; i < 9u; ++i) {
		struct alp_pwm     h  = { 0 };
		const alp_status_t rc = ops->open(&cfg, &h.state, &caps);
		zassert_equal(rc, ALP_ERR_OUT_OF_RANGE, "refused open %u returned %d", i, rc);
		zassert_is_null(h.state.be_data);
	}
}

/* alp_pwm_open() starts the channel at 0 % duty, so the bridge programs it. */
ZTEST(pwm_gd32_bridge_period, test_br_open_primes_zero_duty)
{
	const alp_backend_t *be  = alp_backend_select("pwm", "renesas:rzv2n:n44");
	const alp_pwm_ops_t *ops = (const alp_pwm_ops_t *)be->ops;

	const alp_pwm_config_t cfg  = { .channel_id = 3u, .period_ns = 1000000u };
	struct alp_pwm         h    = { 0 };
	alp_capabilities_t     caps = { 0 };

	stub_pwm_set_calls          = 0u;
	stub_pwm_set_last_duty_ns   = 123u;
	stub_pwm_set_last_period_ns = 0u;
	zassert_equal(ops->open(&cfg, &h.state, &caps), ALP_OK);
	zassert_equal(stub_pwm_set_calls, 1u, "open did not program the channel");
	zassert_equal(stub_pwm_set_last_duty_ns, 0u);
	zassert_equal(stub_pwm_set_last_period_ns, 1000000u);
	ops->close(&h.state);
}

/* The bridge has no polarity path: INVERTED is refused, NORMAL accepted. */
ZTEST(pwm_gd32_bridge_period, test_br_open_polarity)
{
	const alp_backend_t *be  = alp_backend_select("pwm", "renesas:rzv2n:n44");
	const alp_pwm_ops_t *ops = (const alp_pwm_ops_t *)be->ops;

	alp_pwm_config_t   cfg  = { .channel_id = 4u,
		                        .period_ns  = 1000000u,
		                        .polarity   = ALP_PWM_POLARITY_INVERTED };
	struct alp_pwm     h    = { 0 };
	alp_capabilities_t caps = { 0 };
	zassert_equal(ops->open(&cfg, &h.state, &caps), ALP_ERR_NOSUPPORT);

	cfg.polarity = ALP_PWM_POLARITY_NORMAL;
	zassert_equal(ops->open(&cfg, &h.state, &caps), ALP_OK);
	ops->close(&h.state);
}
