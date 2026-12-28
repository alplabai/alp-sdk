/*
 * Copyright (c) 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Board test of three earlier fixes on an E1M-AEN module (#3254):
 *
 *   #1637  alp_wdt_open() refuses a pause option the watchdog does not have,
 *          and leaves no watchdog running.
 *   #1618  A GPIO interrupt on a pin that the CC3501E proxy passes on to the
 *          Alif GPIO driver calls the right callback with the right arguments.
 *   #1619  alp_i2s_write() refuses more than one block and writes nothing.
 *
 * The program drives no pad.  It runs from RAM and does not write SRAM0 or MRAM.
 * A part that finds its hardware in use says SKIP and leaves it alone.
 *
 * Steps and expected output: docs/bench/aen-fix-probes.md.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/sys_io.h>
#include <zephyr/sys/util.h>

#include <alp/backend.h>
#include <alp/i2s.h>
#include <alp/peripheral.h>
#include <alp/soc_caps.h>
#include <alp/version.h>
#include <alp/wdt.h>

#define WDT_NODE  DT_ALIAS(alp_wdt0)
#define I2S_NODE  DT_ALIAS(alp_i2s0)
#define GPIO_NODE DT_NODELABEL(gpio13)

/* The conditions that make this program safe on a board. */
BUILD_ASSERT(!DT_NODE_HAS_PROP(I2S_NODE, pinctrl_0),
             "i2s3 must not have pinctrl-0: U46 on the E1M-EVK drives P9_3/4/5");
BUILD_ASSERT(DT_PROP(I2S_NODE, zephyr_deferred_init), "i2s3 must wait for the pad check");
BUILD_ASSERT(DT_PROP(GPIO_NODE, zephyr_deferred_init), "gpio13 must wait for the port check");
BUILD_ASSERT(DT_SAME_NODE(DT_CHOSEN(zephyr_flash), DT_NODELABEL(itcm)), "code must be in ITCM");
BUILD_ASSERT(DT_SAME_NODE(DT_CHOSEN(zephyr_sram), DT_NODELABEL(dtcm)), "data must be in DTCM");
BUILD_ASSERT(!IS_ENABLED(CONFIG_ALP_SDK_ALIF_SE_SOC_RESET),
             "a missed deadline would restart the whole chip, Linux included");

BUILD_ASSERT(!IS_ENABLED(CONFIG_ALP_SDK_SOM_POWER), "the SoM power layer sets pads at boot");
BUILD_ASSERT(!IS_ENABLED(CONFIG_SERIAL), "Linux uses UART5");

/* One register per pad, as in Zephyr's pinctrl_alif.c; bits 0..2 = function, 0 = GPIO. */
#define PAD_REG(port, pin) \
	(DT_REG_ADDR_BY_NAME(DT_NODELABEL(pinctrl), pinctrl) + (port) * 32u + (pin) * 4u)
#define PAD_FUNCTION(value) ((value) & 0x7u)

enum result {
	RESULT_PASS,
	RESULT_FAIL,
	RESULT_SKIP,
};

static const char *result_name(enum result r)
{
	switch (r) {
	case RESULT_PASS:
		return "PASS";
	case RESULT_SKIP:
		return "SKIP";
	default:
		return "FAIL";
	}
}

/* Prints one line and clears *ok if the condition is false. */
static void check(bool *ok, bool good, const char *what)
{
	printk("  %s: %s\n", good ? "ok  " : "FAIL", what);
	if (!good) *ok = false;
}

static void check_status(bool *ok, alp_status_t got, alp_status_t want, const char *what)
{
	printk("  %s: %s: %s (want %s)\n",
	       (got == want) ? "ok  " : "FAIL",
	       what,
	       alp_status_name(got),
	       alp_status_name(want));
	if (got != want) *ok = false;
}

/* ---- #1637: watchdog pause options ---- */

#define WDOGVALUE (DT_REG_ADDR(WDT_NODE) + 0x04u)
#define WDOGCTRL  (DT_REG_ADDR(WDT_NODE) + 0x08u) /* bit 0 = counter and interrupt, bit 1 = reset */

#define WDT_TIMEOUT_MS 10000u

static volatile uint32_t wdt_expiries;

static void on_expire(alp_wdt_t *wdt, void *user)
{
	ARG_UNUSED(user);
	wdt_expiries++;
	(void)alp_wdt_disable(wdt);
}

static bool wdt_is_counting(void)
{
	const uint32_t before = sys_read32(WDOGVALUE);

	k_busy_wait(100);
	return sys_read32(WDOGVALUE) != before;
}

static bool wdt_is_off(void)
{
	return (sys_read32(WDOGCTRL) & 0x3u) == 0u && !wdt_is_counting();
}

static alp_wdt_t *wdt_open(uint32_t flags, alp_status_t *rc)
{
	alp_wdt_config_t cfg = ALP_WDT_CONFIG_DEFAULT(0u);

	cfg.timeout_ms = WDT_TIMEOUT_MS;
	cfg.on_timeout = ALP_WDT_INTERRUPT_ONLY; /* never a reset */
	cfg.on_expire  = on_expire;
	cfg.flags      = flags;

	alp_wdt_t *wdt = alp_wdt_open(&cfg);

	*rc = (wdt != NULL) ? ALP_OK : alp_last_error();
	return wdt;
}

static void wdt_accepted(bool *ok)
{
	alp_status_t rc;
	alp_wdt_t   *wdt = wdt_open(0u, &rc);

	check_status(ok, rc, ALP_OK, "open with flags 0");
	if (wdt == NULL) return;
	check(ok, wdt_is_counting(), "the watchdog counts");
	check_status(ok, alp_wdt_feed(wdt), ALP_OK, "feed");
	check_status(ok, alp_wdt_disable(wdt), ALP_OK, "disable");
	alp_wdt_close(wdt);
	check(ok, wdt_is_off(), "the watchdog is off after disable and close");
}

static void wdt_refused(bool *ok, uint32_t flags, const char *what)
{
	alp_status_t rc;
	alp_wdt_t   *wdt = wdt_open(flags, &rc);

	check_status(ok, rc, ALP_ERR_NOSUPPORT, what);
	if (wdt != NULL) {
		(void)alp_wdt_disable(wdt);
		alp_wdt_close(wdt);
		return;
	}
	check(ok, wdt_is_off(), "no watchdog is running after the refusal");
}

static enum result probe_wdt(void)
{
	bool ok = true;

	printk("#1637 watchdog pause options\n");
	if (!wdt_is_off()) {
		printk("  SKIP: the watchdog is already on\n");
		return RESULT_SKIP;
	}
	wdt_accepted(&ok);
	wdt_refused(&ok, ALP_WDT_PAUSE_IN_SLEEP, "open with PAUSE_IN_SLEEP");
	wdt_accepted(&ok);
	wdt_refused(&ok, ALP_WDT_PAUSE_HALTED_BY_DEBUG, "open with PAUSE_HALTED_BY_DEBUG");
	wdt_accepted(&ok);
	check(&ok, wdt_expiries == 0u, "no deadline was missed");
	return ok ? RESULT_PASS : RESULT_FAIL;
}

/* ---- #1618: interrupt on a pin the CC3501E proxy passes on ---- */

/* DesignWare GPIO, port A. */
#define GPIO_DDR   (DT_REG_ADDR(GPIO_NODE) + 0x04u) /* 1 = output */
#define GPIO_INTEN (DT_REG_ADDR(GPIO_NODE) + 0x30u)

#define SETTLE_MS 5

struct gpio_case {
	const char *name;
	uint32_t    pin_id; /* index in the alp,pin-array node */
	uint32_t    pin;    /* of gpio13 */
	alp_gpio_t *handle;
	uint32_t    saved_pad;

	/* Written by the callback. */
	alp_gpio_t *volatile seen_handle;
	void *volatile seen_user;
	volatile uint32_t calls;
};

static struct gpio_case gpio_a = { .name = "P13_5", .pin_id = 0u, .pin = 5u };
static struct gpio_case gpio_b = { .name = "P13_4", .pin_id = 1u, .pin = 4u };

/* Two different functions.  Each one writes to its own case and not through
 * `user`, so a wrong pointer is reported instead of followed. */
static void on_edge_a(alp_gpio_t *pin, void *user)
{
	gpio_a.seen_handle = pin;
	gpio_a.seen_user   = user;
	gpio_a.calls++;
}

static void on_edge_b(alp_gpio_t *pin, void *user)
{
	gpio_b.seen_handle = pin;
	gpio_b.seen_user   = user;
	gpio_b.calls++;
}

/* Is the pad free: function GPIO, and not an output? */
static bool gpio_pad_is_free(const struct gpio_case *c)
{
	const uint32_t pad = sys_read32(PAD_REG(13u, c->pin));
	const bool     out = (sys_read32(GPIO_DDR) & BIT(c->pin)) != 0u;

	printk("  %s: pad register 0x%08x, %s\n", c->name, pad, out ? "output" : "input");
	return PAD_FUNCTION(pad) == 0u && !out;
}

/* Sets the pull and says whether the pad follows it. */
static bool gpio_pull(bool *ok, struct gpio_case *c, alp_gpio_pull_t pull)
{
	const bool         want  = (pull == ALP_GPIO_PULL_UP);
	bool               level = !want;
	const alp_status_t rc    = alp_gpio_configure(c->handle, ALP_GPIO_INPUT, pull);

	check_status(ok, rc, ALP_OK, want ? "input, pull-up" : "input, pull-down");
	k_msleep(SETTLE_MS);
	check_status(ok, alp_gpio_read(c->handle, &level), ALP_OK, "read");
	printk("  %s reads %d\n", c->name, level);
	return rc == ALP_OK && level == want;
}

static bool gpio_open_case(bool *ok, struct gpio_case *c)
{
	c->saved_pad = sys_read32(PAD_REG(13u, c->pin));
	c->handle    = alp_gpio_open(c->pin_id);
	check(ok, c->handle != NULL, "open through the proxy");
	return c->handle != NULL;
}

static void gpio_close_case(struct gpio_case *c)
{
	if (c->handle == NULL) return;
	(void)alp_gpio_irq_disable(c->handle);
	alp_gpio_close(c->handle);
	c->handle = NULL;
	sys_write32(c->saved_pad, PAD_REG(13u, c->pin));
}

/* One falling edge on `c`; `other` must not hear of it. */
static bool gpio_edge(bool *ok, struct gpio_case *c, const struct gpio_case *other)
{
	const uint32_t other_calls = other->calls;

	printk("  edge on %s\n", c->name);
	if (!gpio_pull(ok, c, ALP_GPIO_PULL_DOWN)) return false;
	printk("  %s: %u call(s)\n", c->name, c->calls);
	check(ok, c->calls != 0u, "its callback ran");
	check(ok, c->seen_handle == c->handle, "with its own handle");
	check(ok, c->seen_user == c, "with its own user pointer");
	check(ok, other->calls == other_calls, "the other callback did not run");
	return true;
}

/* Returns false if a pad does not follow its pull, so that there is no edge. */
static bool gpio_run(bool *ok)
{
	if (!gpio_open_case(ok, &gpio_a) || !gpio_open_case(ok, &gpio_b)) return true;
	if (!gpio_pull(ok, &gpio_a, ALP_GPIO_PULL_UP) || !gpio_pull(ok, &gpio_b, ALP_GPIO_PULL_UP)) {
		return false;
	}
	check_status(ok,
	             alp_gpio_irq_enable(gpio_a.handle, ALP_GPIO_EDGE_FALLING, on_edge_a, &gpio_a),
	             ALP_OK,
	             "interrupt on P13_5");
	check_status(ok,
	             alp_gpio_irq_enable(gpio_b.handle, ALP_GPIO_EDGE_FALLING, on_edge_b, &gpio_b),
	             ALP_OK,
	             "interrupt on P13_4");
	k_msleep(SETTLE_MS);
	check(ok, gpio_a.calls == 0u && gpio_b.calls == 0u, "no call before the first edge");
	return gpio_edge(ok, &gpio_a, &gpio_b) && gpio_edge(ok, &gpio_b, &gpio_a);
}

static enum result probe_gpio(void)
{
	const struct device *port = DEVICE_DT_GET(GPIO_NODE);
	const alp_backend_t *be   = alp_backend_select("gpio", ALP_SOC_REF_STR);
	const uint32_t       used = sys_read32(GPIO_INTEN);
	bool                 ok   = true;

	printk("#1618 GPIO interrupt through the CC3501E proxy\n");
	check(
	    &ok, be != NULL && strcmp(be->vendor, "ti-cc3501e") == 0, "the proxy is the GPIO backend");
	if (!ok) return RESULT_FAIL;

	const bool a_free = gpio_pad_is_free(&gpio_a);
	const bool b_free = gpio_pad_is_free(&gpio_b);
	if (used != 0u || !a_free || !b_free) {
		printk("  SKIP: gpio13 is in use, INTEN 0x%08x\n", used);
		return RESULT_SKIP;
	}
	const int err = device_init(port);
	if (err != 0) {
		printk("  FAIL: gpio13 did not start: %d\n", err);
		return RESULT_FAIL;
	}
	const bool edges = gpio_run(&ok);

	gpio_close_case(&gpio_a);
	gpio_close_case(&gpio_b);
	if (!ok) return RESULT_FAIL;
	if (!edges) {
		printk("  SKIP: a pad does not follow its pull, so something else holds it\n");
		return RESULT_SKIP;
	}
	return RESULT_PASS;
}

/* ---- #1619: I2S write larger than a block ---- */

#define I2S_FRAMES      64u
#define I2S_CHANNELS    2u
#define I2S_BLOCK_BYTES (I2S_FRAMES * I2S_CHANNELS * sizeof(int16_t))
#define GUARD_BYTES     I2S_BLOCK_BYTES
#define GUARD_VALUE     0xa5u

/* alp_i2s_open() allocates a pool of 2 blocks.  Only a write of more than 2
 * blocks can leave the pool, so the oversize write has 3. */
#define OVERSIZE_BYTES (3u * I2S_BLOCK_BYTES)

static uint8_t i2s_data[OVERSIZE_BYTES]; /* zeros, so different from GUARD_VALUE */

/* P9_3, P9_4 and P9_5 as I2S3 SDO, SCLK and WS: functions 3, 2 and 2. */
static bool i2s_pads_are_free(void)
{
	static const uint8_t i2s3_function[] = { 3u, 2u, 2u };
	bool                 free            = true;

	for (uint32_t i = 0u; i < ARRAY_SIZE(i2s3_function); ++i) {
		const uint32_t pad = sys_read32(PAD_REG(9u, 3u + i));

		printk("  P9_%u: pad register 0x%08x\n", 3u + i, pad);
		if (PAD_FUNCTION(pad) == i2s3_function[i]) free = false;
	}
	return free;
}

static bool guard_is_intact(const uint8_t *guard)
{
	for (size_t i = 0u; i < GUARD_BYTES; ++i) {
		if (guard[i] != GUARD_VALUE) return false;
	}
	return true;
}

static enum result probe_i2s(void)
{
	alp_i2s_config_t cfg = ALP_I2S_CONFIG_DEFAULT(0u);
	bool             ok  = true;

	printk("#1619 I2S write larger than a block\n");
	if (!i2s_pads_are_free()) {
		printk("  SKIP: a pad is on I2S3 from an earlier program; power-cycle first\n");
		return RESULT_SKIP;
	}
	const int err = device_init(DEVICE_DT_GET(I2S_NODE));
	if (err != 0) {
		printk("  FAIL: i2s3 did not start: %d\n", err);
		return RESULT_FAIL;
	}

	cfg.direction    = ALP_I2S_DIR_TX;
	cfg.channels     = I2S_CHANNELS;
	cfg.block_frames = I2S_FRAMES;
	alp_i2s_t *i2s   = alp_i2s_open(&cfg);

	check_status(&ok, (i2s != NULL) ? ALP_OK : alp_last_error(), ALP_OK, "open for TX");
	if (i2s == NULL) return RESULT_FAIL;

	/* Allocated right after the pool.  Without the fix, the third block of the
	 * oversize write lands here. */
	uint8_t *guard = k_malloc(GUARD_BYTES);

	check(&ok, guard != NULL, "guard allocated");
	if (guard != NULL) memset(guard, GUARD_VALUE, GUARD_BYTES);

	check_status(&ok,
	             alp_i2s_write(i2s, i2s_data, OVERSIZE_BYTES, 100u),
	             ALP_ERR_OUT_OF_RANGE,
	             "write 3 blocks at once");
	if (guard != NULL) {
		const bool intact = guard_is_intact(guard);

		check(&ok, intact, "the memory after the block pool is intact");
		/* The heap is damaged too, so do not free or close anything. */
		if (!intact) return RESULT_FAIL;
	}
	check_status(
	    &ok, alp_i2s_write(i2s, i2s_data, I2S_BLOCK_BYTES, 100u), ALP_OK, "write exactly 1 block");
	/* No alp_i2s_start(): the block stays queued and close() drops it. */
	alp_i2s_close(i2s);
	if (guard != NULL) {
		check(&ok, guard_is_intact(guard), "and still intact after the close");
		k_free(guard);
	}
	return ok ? RESULT_PASS : RESULT_FAIL;
}

int main(void)
{
	printk("aen_fix_probes, SDK %s\n", ALP_VERSION_STRING);

	const enum result wdt  = probe_wdt();
	const enum result gpio = probe_gpio();
	const enum result i2s  = probe_i2s();

	printk("RESULT #1637 %s, #1618 %s, #1619 %s\n",
	       result_name(wdt),
	       result_name(gpio),
	       result_name(i2s));
	return 0;
}
