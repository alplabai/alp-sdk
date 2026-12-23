/*
 * Copyright (c) 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Board test of the E1M-AEN watchdog's expiry through <alp/wdt.h> (#3273).
 *
 * Zephyr's wdt_cmsdk_apb raises an NMI at a missed deadline.  Its handler
 * checks the interrupt status, and a status of 0 makes it call sys_reboot(),
 * which hangs the core.  This program runs thousands of expiries and counts
 * every NMI entry that finds a status of 0.
 *
 * Results are in g_wdt_record.  It is in DTCM and is not cleared at boot, so it
 * can be read over SWD while the core hangs, and `boots` shows a restart.  The
 * program writes to DTCM and to the watchdog only, not to SRAM0 or MRAM.
 *
 * Steps, expected values and how to read the record:
 * docs/bench/aen-wdt-expiry.md.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <cmsis_core.h>
#include <zephyr/device.h>
#include <zephyr/drivers/watchdog.h>
#include <zephyr/kernel.h>
#include <zephyr/linker/section_tags.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/sys_io.h>
#include <zephyr/sys/util.h>

#include <alp/peripheral.h>
#include <alp/wdt.h>

#define WDT_NODE     DT_ALIAS(alp_wdt0)
#define WDT_BASE     DT_REG_ADDR(WDT_NODE)
#define WDOGVALUE    (WDT_BASE + 0x04u)
#define MASKINTSTAT  (WDT_BASE + 0x14u)
#define WDT_CLOCK_HZ DT_PROP_BY_PHANDLE(WDT_NODE, clocks, clock_frequency)

/* Written out, not computed: this is what the SDK's formula is checked against. */
#define LONGEST_MS ((WDT_CLOCK_HZ == 400000000u) ? 10737u : 26843u)

#define RECORD_MAGIC   0x57445431u /* "WDT1" */
#define RECORD_VERSION 2u

/* Bits of `passed` and `failed`. */
enum step {
	STEP_A = 0, /* INTERRUPT_ONLY, 5 ms, never fed */
	STEP_B,     /* the same after close without disable */
	STEP_C,     /* reopen: INTERRUPT_ONLY, then RESET_SOC with feeding */
	STEP_D,     /* feed and disable around the deadline */
	STEP_E,     /* refusals */
	STEP_F,     /* 2000 ms period */
	STEP_G,     /* control: nobody clears the interrupt */
	STEP_H,     /* callback longer than the period, then disable and feed */
	STEP_I,     /* second control: a late callback that feeds the driver itself */
};

struct sweep_result {
	uint32_t tries;
	uint32_t in_time;   /* the deadline was not missed */
	uint32_t expired;   /* a normal expiry came first */
	uint32_t bad;       /* an NMI found the status already 0, no callback */
	int32_t  bad_first; /* lowest and highest offset with a bad try, */
	int32_t  bad_last;  /* in clock cycles from the deadline */
	uint32_t open_failed;
	uint32_t both; /* a callback and a status of 0: the handler cleared too late */
};

/* All members are 32 bits wide, so that a word dump over SWD is readable. */
struct wdt_record {
	uint32_t magic;
	uint32_t version;
	uint32_t size;
	uint32_t boots;     /* +1 at every start of this image */
	uint32_t step;      /* enum step, being run */
	uint32_t heartbeat; /* main() is alive */
	uint32_t done;      /* 1 = all steps of this image have ended */
	uint32_t passed;
	uint32_t failed;
	uint32_t callbacks;
	uint32_t nmi_entries;
	uint32_t status_zero; /* NMI entries that found the status 0 */
	uint32_t reboots;     /* sys_reboot() was called: the core hangs */
	int32_t  open_error;  /* alp_last_error() of the last failed open */

	uint32_t a_callbacks, a_ms, a_longest_gap_ms;
	uint32_t b_entries, b_callbacks, b_ms;
	uint32_t c_callbacks, c_feeds, c_entries;
	int32_t  e_reset_cpu, e_too_long, e_longest;
	uint32_t f_callbacks, f_shortest_ms, f_longest_ms, f_closed_entries;
	uint32_t f_frozen, f_reopened, f_after_disable;
	uint32_t h_callbacks, h_late, h_feed_failed, h_refused, h_long, h_after_long;

	uint32_t            d_op; /* 0 = feed, 1 = disable; written before each try */
	uint32_t            d_round;
	int32_t             d_offset;
	struct sweep_result d[2];
};
/* docs/bench/aen-wdt-expiry.md lists the word numbers. */
BUILD_ASSERT(sizeof(struct wdt_record) == 58u * sizeof(uint32_t));

__noinit volatile struct wdt_record g_wdt_record;

#define rec g_wdt_record

/* ------------------------------------------------------------------ */
/* NMI entry and reboot, both in front of the real ones               */
/* ------------------------------------------------------------------ */

typedef void (*nmi_handler_t)(void);

static nmi_handler_t driver_isr;

static void nmi_entry(void)
{
	rec.nmi_entries++;
	if (sys_read32(MASKINTSTAT) == 0u) {
		rec.status_zero++;
		if (IS_ENABLED(CONFIG_WDT_BENCH_SWALLOW)) return;
	}
	driver_isr();
}

void __real_z_arm_nmi_set_handler(nmi_handler_t handler);
void __wrap_z_arm_nmi_set_handler(nmi_handler_t handler);

void __wrap_z_arm_nmi_set_handler(nmi_handler_t handler)
{
	driver_isr = handler;
	__real_z_arm_nmi_set_handler(nmi_entry);
}

/* Replaces the weak one, which requests a system reset.  sys_reboot() would
 * go idle after this returns; spin here instead, because an idle core may lose
 * the debug port. */
void sys_arch_reboot(int type)
{
	ARG_UNUSED(type);
	rec.reboots++;
	for (;;) {
	}
}

/* ------------------------------------------------------------------ */
/* Helpers                                                            */
/* ------------------------------------------------------------------ */

static void on_expire(alp_wdt_t *wdt, void *user)
{
	ARG_UNUSED(wdt);
	ARG_UNUSED(user);
	rec.callbacks++;
}

static alp_wdt_t *open_wdt(alp_wdt_action_t action, uint32_t timeout_ms, alp_wdt_expiry_cb_t cb)
{
	alp_wdt_t *wdt = alp_wdt_open(&(alp_wdt_config_t){
	    .wdt_id     = 0u,
	    .timeout_ms = timeout_ms,
	    .on_timeout = action,
	    .on_expire  = cb,
	});

	if (wdt == NULL) rec.open_error = (int32_t)alp_last_error();
	return wdt;
}

static void begin(enum step step)
{
	rec.step = step;
	printk("[wdt] step %c\n", 'a' + (int)step);
}

static void verdict(enum step step, bool ok)
{
	/* Whatever the step was about, these two must never happen.  Only step d
	 * expects a status of 0; it accounts for each one itself. */
	if (rec.reboots != 0u || (step != STEP_D && rec.status_zero != 0u)) ok = false;
	if (ok) {
		rec.passed |= BIT(step);
	} else {
		rec.failed |= BIT(step);
	}
	printk("[wdt] step %c %s\n", 'a' + (int)step, ok ? "PASS" : "FAIL");
}

/* A busy wait, not k_msleep(): an idle core may lose the debug port, and the
 * record is read over it (docs/debugging-aen.md, section 4). */
static void pause_ms(uint32_t ms)
{
	k_busy_wait(ms * 1000u);
}

static void start_cycle_counter(void)
{
	/* Every time: a debugger that detaches can switch it off. */
	CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
	DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
}

static void busy_until(uint32_t start, uint32_t cycles)
{
	/* The bound is for a cycle counter that a debugger has stopped. */
	for (uint32_t n = 0; n < 1000000u && DWT->CYCCNT - start < cycles; n++) {
	}
}

/* Wait in the NMI handler until the interrupt status is set or clear. */
static bool wait_for_status(bool set)
{
	for (uint32_t n = 0; n < 10000000u; n++) {
		if ((sys_read32(MASKINTSTAT) != 0u) == set) return true;
	}
	return false;
}

/* Not more than one expiry per period, with 0.1 % for the clocks. */
static bool not_too_many(uint32_t count, uint32_t ms, uint32_t period_ms)
{
	return count <= ms / period_ms + ms / 1000u + 2u;
}

/* Keep main() counting while the watchdog expires. */
static uint32_t run_for(uint32_t ms)
{
	const int64_t start       = k_uptime_get();
	int64_t       last        = start;
	uint32_t      longest_gap = 0u;

	while (k_uptime_get() - start < ms) {
		pause_ms(10u);
		const int64_t now = k_uptime_get();

		longest_gap = MAX(longest_gap, (uint32_t)(now - last));
		last        = now;
		rec.heartbeat++;
	}
	return longest_gap;
}

/* ------------------------------------------------------------------ */
/* Steps a, b, c, e, h                                                */
/* ------------------------------------------------------------------ */

#define FAST_MS       5u
#define FAST_EXPIRIES 5000u
#define FAST_RUN_MS   (FAST_MS * (FAST_EXPIRIES + 100u))

static void step_e(void)
{
	begin(STEP_E);
	alp_wdt_t *wdt  = open_wdt(ALP_WDT_RESET_CPU, 1000u, NULL);
	rec.e_reset_cpu = (wdt == NULL) ? (int32_t)alp_last_error() : 0;
	alp_wdt_close(wdt);

	wdt            = open_wdt(ALP_WDT_RESET_SOC, LONGEST_MS + 1u, NULL);
	rec.e_too_long = (wdt == NULL) ? (int32_t)alp_last_error() : 0;
	alp_wdt_close(wdt);

	wdt           = open_wdt(ALP_WDT_RESET_SOC, LONGEST_MS, NULL);
	rec.e_longest = (wdt == NULL) ? (int32_t)alp_last_error() : (int32_t)alp_wdt_disable(wdt);
	alp_wdt_close(wdt);

	verdict(STEP_E,
	        rec.e_reset_cpu == ALP_ERR_NOSUPPORT && rec.e_too_long == ALP_ERR_INVAL &&
	            rec.e_longest == ALP_OK);
}

static void steps_a_b_c(void)
{
	begin(STEP_A);
	alp_wdt_t *wdt = open_wdt(ALP_WDT_INTERRUPT_ONLY, FAST_MS, on_expire);

	if (wdt == NULL) {
		verdict(STEP_A, false);
		return;
	}
	int64_t start        = k_uptime_get();
	rec.a_longest_gap_ms = run_for(FAST_RUN_MS);
	rec.a_ms             = (uint32_t)(k_uptime_get() - start);
	rec.a_callbacks      = rec.callbacks;
	verdict(STEP_A,
	        rec.a_callbacks >= FAST_EXPIRIES && not_too_many(rec.a_callbacks, rec.a_ms, FAST_MS));

	begin(STEP_B);
	alp_wdt_close(wdt); /* no disable: the watchdog keeps running */
	uint32_t callbacks = rec.callbacks;
	uint32_t entries   = rec.nmi_entries;

	start = k_uptime_get();
	(void)run_for(FAST_RUN_MS);
	rec.b_ms        = (uint32_t)(k_uptime_get() - start);
	rec.b_entries   = rec.nmi_entries - entries;
	rec.b_callbacks = rec.callbacks - callbacks;
	verdict(STEP_B,
	        rec.b_entries >= FAST_EXPIRIES && not_too_many(rec.b_entries, rec.b_ms, FAST_MS) &&
	            rec.b_callbacks == 0u);

	/* The first reopen has to disable the running watchdog.  Wait for an
	 * expiry, so that this does not happen near the next deadline. */
	begin(STEP_C);
	callbacks = rec.callbacks;
	entries   = rec.nmi_entries;
	while (rec.nmi_entries == entries) {
	}
	wdt = open_wdt(ALP_WDT_INTERRUPT_ONLY, FAST_MS, on_expire);
	if (wdt == NULL) {
		verdict(STEP_C, false);
		return;
	}
	(void)run_for(1000u);
	rec.c_callbacks = rec.callbacks - callbacks;
	(void)alp_wdt_feed(wdt);
	alp_wdt_close(wdt);

	wdt = open_wdt(ALP_WDT_RESET_SOC, 200u, NULL);
	if (wdt == NULL) {
		verdict(STEP_C, false);
		return;
	}
	entries = rec.nmi_entries;
	for (int i = 0; i < 500; i++) { /* 10 s */
		pause_ms(20u);
		rec.heartbeat++;
		if (alp_wdt_feed(wdt) == ALP_OK) rec.c_feeds++;
	}
	rec.c_entries           = rec.nmi_entries - entries;
	const alp_status_t stop = alp_wdt_disable(wdt);

	alp_wdt_close(wdt);
	verdict(STEP_C,
	        rec.c_callbacks >= 150u && rec.c_feeds == 500u && rec.c_entries == 0u &&
	            stop == ALP_OK);
}

/* Periods the long call still waits after it has missed the next deadline. */
#define LONG_PERIODS 3u

static volatile bool long_call;

/* Every second call waits until the next deadline has passed, then tries to
 * disable, which must be refused, and feeds, which must do nothing. */
static void late_callback(alp_wdt_t *wdt, void *user)
{
	ARG_UNUSED(user);
	rec.h_callbacks++;
	if (!long_call && (rec.h_callbacks % 2u) == 0u) return;
	if (!wait_for_status(true)) return;
	rec.h_late++;
	if (long_call) {
		long_call = false;
		start_cycle_counter();
		for (uint32_t ms = 0u; ms < LONG_PERIODS * FAST_MS; ms++) {
			busy_until(DWT->CYCCNT, WDT_CLOCK_HZ / 1000u);
		}
		rec.h_long++;
	}
	if (alp_wdt_disable(wdt) == ALP_ERR_BUSY) rec.h_refused++;
	if (alp_wdt_feed(wdt) != ALP_OK) rec.h_feed_failed++;
}

static void step_h(void)
{
	begin(STEP_H);
	alp_wdt_t *wdt = open_wdt(ALP_WDT_INTERRUPT_ONLY, FAST_MS, late_callback);

	if (wdt == NULL) {
		verdict(STEP_H, false);
		return;
	}
	(void)run_for(5000u);

	bool ok = true;

	if (IS_ENABLED(CONFIG_WDT_BENCH_LONG_OVERRUN)) {
		/* One call misses several deadlines, which also makes the watchdog
		 * request a reset.  It has to go on calling back afterwards. */
		long_call = true;
		(void)run_for(200u);
		const uint32_t before = rec.h_callbacks;

		(void)run_for(1000u);
		rec.h_after_long = rec.h_callbacks - before;
		ok               = rec.h_long == 1u && IN_RANGE(rec.h_after_long, 150u, 250u);
	}
	(void)alp_wdt_feed(wdt);
	(void)alp_wdt_disable(wdt);
	alp_wdt_close(wdt);
	verdict(STEP_H,
	        ok && rec.h_late >= 200u && rec.h_refused == rec.h_late && rec.h_feed_failed == 0u);
}

/* ------------------------------------------------------------------ */
/* Step d                                                             */
/* ------------------------------------------------------------------ */

/* The offset is where the call starts, counted from the deadline; the write
 * comes some hundred cycles later, so most of the sweep is before it. */
#define SWEEP_FIRST  (-1500)
#define SWEEP_LAST   300
#define SWEEP_STEP   3
#define SWEEP_ROUNDS 30u
#define SWEEP_MS     1u

static void wait_for_offset(int32_t offset)
{
	uint32_t left;

	start_cycle_counter();
	do {
		left = sys_read32(WDOGVALUE);
	} while (left > 4000u);
	busy_until(DWT->CYCCNT, (uint32_t)((int32_t)left + offset));
}

static void one_try(alp_wdt_t **wdt, uint32_t op, int32_t offset)
{
	volatile struct sweep_result *r = &rec.d[op];

	if (*wdt == NULL) *wdt = open_wdt(ALP_WDT_INTERRUPT_ONLY, SWEEP_MS, on_expire);
	if (*wdt == NULL) {
		r->open_failed++;
		return;
	}

	rec.d_op     = op;
	rec.d_offset = offset;

	const unsigned int key = irq_lock(); /* the NMI still comes through */

	(void)alp_wdt_feed(*wdt);
	const uint32_t callbacks = rec.callbacks;
	const uint32_t zero      = rec.status_zero;

	wait_for_offset(offset);
	if (op == 0u) {
		(void)alp_wdt_feed(*wdt);
	} else {
		(void)alp_wdt_disable(*wdt);
	}
	busy_until(DWT->CYCCNT, 1000u); /* let a late NMI arrive */
	irq_unlock(key);

	const bool called     = rec.callbacks != callbacks;
	const bool found_zero = rec.status_zero != zero;

	r->tries++;
	if (called && found_zero) {
		r->both++; /* not this call's doing: the handler ran first */
	} else if (found_zero) {
		if (r->bad == 0u || offset < r->bad_first) r->bad_first = offset;
		if (r->bad == 0u || offset > r->bad_last) r->bad_last = offset;
		r->bad++;
	} else if (called) {
		r->expired++;
	} else {
		r->in_time++;
	}

	if (op == 1u) {
		alp_wdt_close(*wdt);
		*wdt = NULL;
	}
}

static void step_d(void)
{
	alp_wdt_t *wdt = NULL;

	begin(STEP_D);
	for (uint32_t op = 0u; op < 2u; op++) {
		for (uint32_t round = 0u; round < SWEEP_ROUNDS; round++) {
			rec.d_round = round;
			for (int32_t o = SWEEP_FIRST; o <= SWEEP_LAST; o += SWEEP_STEP) {
				one_try(&wdt, op, o);
				rec.heartbeat++;
			}
		}
		printk("[wdt] d %s: tries %u in_time %u expired %u bad %u (offsets %d..%d) both %u "
		       "open_failed %u\n",
		       (op == 0u) ? "feed" : "disable",
		       rec.d[op].tries,
		       rec.d[op].in_time,
		       rec.d[op].expired,
		       rec.d[op].bad,
		       rec.d[op].bad_first,
		       rec.d[op].bad_last,
		       rec.d[op].both,
		       rec.d[op].open_failed);
	}
	/* `bad` is a measurement.  The step itself passes when the sweep covered
	 * both sides of the deadline, the handler never cleared too late, and no
	 * status of 0 came from outside the bad tries. */
	const bool accounted = rec.d[0].both == 0u && rec.d[1].both == 0u &&
	                       rec.status_zero == rec.d[0].bad + rec.d[1].bad;

	verdict(STEP_D,
	        accounted && rec.d[0].in_time != 0u && rec.d[0].expired != 0u &&
	            rec.d[1].in_time != 0u && rec.d[1].expired != 0u && rec.d[0].open_failed == 0u &&
	            rec.d[1].open_failed == 0u);
}

/* ------------------------------------------------------------------ */
/* Step f                                                             */
/* ------------------------------------------------------------------ */

static void step_f(void)
{
	begin(STEP_F);
	alp_wdt_t *wdt = open_wdt(ALP_WDT_INTERRUPT_ONLY, 2000u, on_expire);

	if (wdt == NULL) {
		verdict(STEP_F, false);
		return;
	}

	const int64_t start = k_uptime_get();
	int64_t       last  = start;
	uint32_t      seen  = 0u;

	rec.f_shortest_ms = UINT32_MAX;
	while (k_uptime_get() - start < 60000) {
		pause_ms(5u);
		rec.heartbeat++;
		if (rec.callbacks == seen) continue;

		const int64_t  now    = k_uptime_get();
		const uint32_t period = (uint32_t)(now - last);

		seen              = rec.callbacks;
		last              = now;
		rec.f_shortest_ms = MIN(rec.f_shortest_ms, period);
		rec.f_longest_ms  = MAX(rec.f_longest_ms, period);
		printk("[wdt] f %u at %u ms\n", seen, (uint32_t)(now - start));
	}
	rec.f_callbacks = rec.callbacks;

	/* The reopen disables the running watchdog: keep it off the deadline. */
	alp_wdt_close(wdt);
	const uint32_t entries = rec.nmi_entries;

	(void)run_for(20000u);
	while (sys_read32(WDOGVALUE) < WDT_CLOCK_HZ) { /* less than 1 s left */
		(void)run_for(10u);
	}
	rec.f_closed_entries = rec.nmi_entries - entries;
	rec.f_frozen         = (rec.callbacks == rec.f_callbacks) ? 1u : 0u;

	wdt = open_wdt(ALP_WDT_INTERRUPT_ONLY, 2000u, on_expire);
	if (wdt == NULL) {
		verdict(STEP_F, false);
		return;
	}
	(void)run_for(5000u);
	rec.f_reopened          = rec.callbacks - rec.f_callbacks;
	const alp_status_t stop = alp_wdt_disable(wdt);
	const uint32_t     then = rec.callbacks;

	(void)run_for(5000u);
	rec.f_after_disable = rec.callbacks - then;
	alp_wdt_close(wdt);
	verdict(STEP_F,
	        IN_RANGE(rec.f_callbacks, 29u, 30u) && rec.f_closed_entries >= 9u &&
	            rec.f_shortest_ms >= 1970u && rec.f_longest_ms <= 2030u && rec.f_frozen == 1u &&
	            rec.f_reopened == 2u && rec.f_after_disable == 0u && stop == ALP_OK);
}

/* ------------------------------------------------------------------ */
/* Steps g and i, the controls                                        */
/* ------------------------------------------------------------------ */

/* Both use Zephyr's API directly, so the SDK needs no switch for them. */
static void run_control(enum step step, uint32_t period_ms, wdt_callback_t callback)
{
	const struct device         *dev = DEVICE_DT_GET(WDT_NODE);
	const struct wdt_timeout_cfg cfg = {
		.window   = { .max = period_ms },
		.callback = callback,
		.flags    = WDT_FLAG_RESET_NONE,
	};

	begin(step);
	if (wdt_install_timeout(dev, &cfg) < 0 || wdt_setup(dev, 0) != 0) {
		verdict(step, false);
		return;
	}
	printk("[wdt] the core should hang within 1 s\n");
	(void)run_for(5000u);

	(void)wdt_disable(dev);
	printk("[wdt] still running, so the control is not valid\n");
	verdict(step, false);
}

/* What the SDK did before #3273: a callback that does not clear the interrupt. */
static void raw_callback(const struct device *dev, int channel_id)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(channel_id);
	rec.callbacks++;
}

/* Clears its own expiry, stays past the next one, and clears that too.  The
 * core has latched the second NMI by then, and it finds a status of 0. */
static void raw_late_callback(const struct device *dev, int channel_id)
{
	rec.callbacks++;
	(void)wdt_feed(dev, channel_id);
	if (!wait_for_status(false) || !wait_for_status(true)) return;
	(void)wdt_feed(dev, channel_id);
	(void)wait_for_status(false);
}

int main(void)
{
	const uint32_t boots =
	    (rec.magic == RECORD_MAGIC && rec.size == sizeof(rec)) ? rec.boots + 1u : 1u;

	/* Word by word: the record is volatile. */
	for (size_t i = 0; i < sizeof(rec) / sizeof(uint32_t); i++) {
		((volatile uint32_t *)&rec)[i] = 0u;
	}
	rec.version = RECORD_VERSION;
	rec.size    = sizeof(rec);
	rec.boots   = boots;
	rec.magic   = RECORD_MAGIC;
	printk("[wdt] boot %u, record at %p, %u bytes, clock %u Hz\n",
	       boots,
	       (void *)&rec,
	       (unsigned int)sizeof(rec),
	       (unsigned int)WDT_CLOCK_HZ);

	if (IS_ENABLED(CONFIG_WDT_BENCH_FAST)) {
		step_e();
		steps_a_b_c();
		step_h();
	} else if (IS_ENABLED(CONFIG_WDT_BENCH_RACE)) {
		step_d();
	} else if (IS_ENABLED(CONFIG_WDT_BENCH_SLOW)) {
		step_f();
	} else if (IS_ENABLED(CONFIG_WDT_BENCH_CONTROL)) {
		run_control(STEP_G, 1000u, raw_callback);
	} else {
		run_control(STEP_I, 100u, raw_late_callback);
	}

	rec.done = 1u;
	printk("[wdt] done: passed 0x%02x failed 0x%02x status_zero %u reboots %u\n",
	       rec.passed,
	       rec.failed,
	       rec.status_zero,
	       rec.reboots);

	for (;;) { /* never return from main (#3201) */
		pause_ms(100u);
		rec.heartbeat++;
	}
	return 0;
}
