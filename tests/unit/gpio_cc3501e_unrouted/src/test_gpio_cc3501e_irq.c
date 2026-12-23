/* SPDX-License-Identifier: Apache-2.0
 *
 * Regression test for issue #1618: an edge on a pin opened through the
 * CC3501E GPIO proxy must reach the callback the application registered, with
 * the handle it opened and its own user pointer.
 *
 * The proxy delegates every pin outside cc3501e_gpio_routes[] to the Zephyr
 * GPIO backend, whose ISR thunk finds the callback through the owning handle.
 * Before the fix that owner was computed from the proxy's nested state, so the
 * thunk read its callback from memory outside any handle.  On native_sim/64
 * that memory reads as NULL and the edge is lost, which is what these tests
 * catch; a layout where it is not NULL makes the thunk jump to it.
 *
 * A pin that IS in the route table has no edge path to the host at all; the
 * last test pins down that it refuses instead of arming nothing silently.
 *
 * The emulated GPIO controller runs the callbacks inside
 * gpio_emul_input_set(), so every check can follow the edge directly.
 */

#include <stddef.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio/gpio_emul.h>
#include <zephyr/ztest.h>

#include <alp/chips/cc3501e.h>
#include <alp/e1m_pinout.h>
#include <alp/peripheral.h>

#include "cc3501e_proxy_internal.h"

#define PIN_A      ALP_E1M_GPIO_IO2
#define PIN_B      ALP_E1M_GPIO_IO5
#define PIN_ROUTED ALP_E1M_GPIO_IO15

/* Strong override of the WEAK empty table.  It only takes effect once a bridge
 * is attached, so the other suite in this image still delegates every pin. */
const cc3501e_gpio_route_t cc3501e_gpio_routes[]    = { { .pin_id = PIN_ROUTED, .cc35_gpio = 1u } };
const size_t               cc3501e_gpio_route_count = 1u;

/* The overlay maps pin id N to line N of this controller. */
static const struct device *const s_port = DEVICE_DT_GET(DT_NODELABEL(gpio_emul0));

typedef struct {
	unsigned    calls;
	alp_gpio_t *pin;
	void       *user;
} cb_record_t;

static cb_record_t s_rec_a;
static cb_record_t s_rec_b;
static int         s_user_a;
static int         s_user_b;
static alp_gpio_t *s_a;
static alp_gpio_t *s_b;

static void on_edge_a(alp_gpio_t *pin, void *user)
{
	s_rec_a.calls++;
	s_rec_a.pin  = pin;
	s_rec_a.user = user;
}

static void on_edge_b(alp_gpio_t *pin, void *user)
{
	s_rec_b.calls++;
	s_rec_b.pin  = pin;
	s_rec_b.user = user;
}

static void set_level(uint32_t pin_id, int level)
{
	zassert_ok(gpio_emul_input_set(s_port, (gpio_pin_t)pin_id, level));
}

static alp_gpio_t *open_low_input(uint32_t pin_id)
{
	alp_gpio_t *h = alp_gpio_open(pin_id);

	zassert_not_null(h);
	zassert_equal(alp_gpio_configure(h, ALP_GPIO_INPUT, ALP_GPIO_PULL_NONE), ALP_OK);
	set_level(pin_id, 0);
	return h;
}

static void irq_before(void *fixture)
{
	ARG_UNUSED(fixture);
	s_rec_a = (cb_record_t){ 0 };
	s_rec_b = (cb_record_t){ 0 };
}

/* Also runs after a failed assertion, so no handle or armed interrupt leaks
 * into the next test. */
static void irq_after(void *fixture)
{
	ARG_UNUSED(fixture);
	alp_gpio_close(s_a);
	alp_gpio_close(s_b);
	s_a = NULL;
	s_b = NULL;
	cc3501e_proxy_test_reset_bridge_ctx();
}

ZTEST_SUITE(alp_gpio_cc3501e_irq, NULL, NULL, irq_before, irq_after, NULL);

ZTEST(alp_gpio_cc3501e_irq, test_edge_runs_callback_once_with_handle_and_user)
{
	s_a = open_low_input(PIN_A);
	zassert_equal(alp_gpio_irq_enable(s_a, ALP_GPIO_EDGE_RISING, on_edge_a, &s_user_a), ALP_OK);
	zassert_equal(s_rec_a.calls, 0u, "arming alone must not run the callback");

	set_level(PIN_A, 1);
	zassert_equal(s_rec_a.calls, 1u, "calls=%u", s_rec_a.calls);
	zassert_equal_ptr(s_rec_a.pin, s_a);
	zassert_equal_ptr(s_rec_a.user, &s_user_a);

	/* The falling edge was not asked for. */
	set_level(PIN_A, 0);
	zassert_equal(s_rec_a.calls, 1u, "calls=%u", s_rec_a.calls);
}

ZTEST(alp_gpio_cc3501e_irq, test_two_pins_keep_their_own_callbacks)
{
	s_a = open_low_input(PIN_A);
	s_b = open_low_input(PIN_B);
	zassert_equal(alp_gpio_irq_enable(s_a, ALP_GPIO_EDGE_RISING, on_edge_a, &s_user_a), ALP_OK);
	zassert_equal(alp_gpio_irq_enable(s_b, ALP_GPIO_EDGE_RISING, on_edge_b, &s_user_b), ALP_OK);

	set_level(PIN_B, 1);
	zassert_equal(s_rec_a.calls, 0u, "calls=%u", s_rec_a.calls);
	zassert_equal(s_rec_b.calls, 1u, "calls=%u", s_rec_b.calls);
	zassert_equal_ptr(s_rec_b.pin, s_b);
	zassert_equal_ptr(s_rec_b.user, &s_user_b);

	set_level(PIN_A, 1);
	zassert_equal(s_rec_a.calls, 1u, "calls=%u", s_rec_a.calls);
	zassert_equal_ptr(s_rec_a.pin, s_a);
	zassert_equal_ptr(s_rec_a.user, &s_user_a);
	zassert_equal(s_rec_b.calls, 1u, "calls=%u", s_rec_b.calls);
}

ZTEST(alp_gpio_cc3501e_irq, test_disabled_irq_ignores_edge_until_enabled_again)
{
	s_a = open_low_input(PIN_A);
	zassert_equal(alp_gpio_irq_enable(s_a, ALP_GPIO_EDGE_RISING, on_edge_a, &s_user_a), ALP_OK);
	zassert_equal(alp_gpio_irq_disable(s_a), ALP_OK);

	set_level(PIN_A, 1);
	zassert_equal(s_rec_a.calls, 0u, "calls=%u", s_rec_a.calls);

	/* Shows that the silence above came from the disable, not from a dead pin. */
	set_level(PIN_A, 0);
	zassert_equal(alp_gpio_irq_enable(s_a, ALP_GPIO_EDGE_RISING, on_edge_b, &s_user_b), ALP_OK);
	set_level(PIN_A, 1);
	zassert_equal(s_rec_a.calls, 0u, "calls=%u", s_rec_a.calls);
	zassert_equal(s_rec_b.calls, 1u, "calls=%u", s_rec_b.calls);
	zassert_equal_ptr(s_rec_b.pin, s_a);
	zassert_equal_ptr(s_rec_b.user, &s_user_b);
}

ZTEST(alp_gpio_cc3501e_irq, test_close_with_armed_irq_ignores_later_edge)
{
	/* No alp_gpio_irq_disable() first: close itself has to disarm the pin.  The
	 * platform backend decides that from the owner's edge field, the second read
	 * through the owner pointer that #1618 made wrong. */
	s_a = open_low_input(PIN_A);
	zassert_equal(alp_gpio_irq_enable(s_a, ALP_GPIO_EDGE_RISING, on_edge_a, &s_user_a), ALP_OK);
	alp_gpio_close(s_a);
	s_a = NULL;

	set_level(PIN_A, 1);
	zassert_equal(s_rec_a.calls, 0u, "calls=%u", s_rec_a.calls);

	/* PIN_B now reuses the released slots; PIN_A must not reach its callback. */
	set_level(PIN_A, 0);
	s_b = open_low_input(PIN_B);
	zassert_equal(alp_gpio_irq_enable(s_b, ALP_GPIO_EDGE_RISING, on_edge_b, &s_user_b), ALP_OK);
	set_level(PIN_A, 1);
	zassert_equal(s_rec_a.calls, 0u, "calls=%u", s_rec_a.calls);
	zassert_equal(s_rec_b.calls, 0u, "calls=%u", s_rec_b.calls);
	set_level(PIN_B, 1);
	zassert_equal(s_rec_b.calls, 1u, "calls=%u", s_rec_b.calls);
}

ZTEST(alp_gpio_cc3501e_irq, test_routed_pin_refuses_irq)
{
	/* Neither open nor enable_irq on a routed pin sends anything over the
	 * bridge, so a zeroed context without a bus is enough. */
	static cc3501e_t s_idle_ctx;

	zassert_equal(alp_gpio_cc3501e_attach(&s_idle_ctx), ALP_OK);
	s_a = alp_gpio_open(PIN_ROUTED);
	zassert_not_null(s_a);
	zassert_equal(alp_gpio_irq_enable(s_a, ALP_GPIO_EDGE_RISING, on_edge_a, &s_user_a),
	              ALP_ERR_NOSUPPORT);
}
