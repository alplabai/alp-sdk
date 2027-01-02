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
#define WDOGLOAD     (WDT_BASE + 0x00u)
#define WDOGCTRL     (WDT_BASE + 0x08u) /* bit 0 = counter and interrupt, bit 1 = reset */
#define WDOGINTCLR   (WDT_BASE + 0x0cu)
#define RAWINTSTAT   (WDT_BASE + 0x10u)
#define WDOGLOCK     (WDT_BASE + 0xc00u)
#define WDT_CLOCK_HZ DT_PROP_BY_PHANDLE(WDT_NODE, clocks, clock_frequency)

/* Written out, not computed: this is what the SDK's formula is checked against. */
#define LONGEST_MS ((WDT_CLOCK_HZ == 400000000u) ? 10737u : 26843u)

#define RECORD_MAGIC   0x57445431u /* "WDT1" */
#define RECORD_VERSION 9u

/* Bits of `passed` and `failed`. */
enum step {
	STEP_A = 0, /* INTERRUPT_ONLY, 5 ms, never fed */
	STEP_B,     /* the same after close without disable */
	STEP_C,     /* reopen: INTERRUPT_ONLY, then RESET_SOC with feeding */
	STEP_D,     /* feed and disable around the deadline */
	STEP_E,     /* refusals */
	STEP_F,     /* 2000 ms period */
	STEP_G,     /* control: nobody clears the interrupt */
	STEP_H,     /* callback longer than the period that feeds, then one that disables */
	STEP_I,     /* second control: a late callback that feeds the driver itself */
	STEP_J,     /* a very long callback, also after a reopen */
	STEP_K,     /* the same with the driver alone: the watchdog stops */
	STEP_L,     /* step d with ALP_WDT_RESET_SOC */
	STEP_M,     /* the callback closes the handle, also during a call on it */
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

/* Where a sweep switches from "in time" to "expired". */
struct sweep_edge {
	int32_t last_in_time;  /* highest offset that was in time */
	int32_t first_expired; /* lowest offset that was not */
};

/* One try in detail. */
struct try_detail {
	uint32_t op; /* enum sweep; + CHECK_AFTER_BAD for the check after a bad try */
	uint32_t round;
	int32_t  offset;    /* asked for */
	int32_t  ended;     /* reached */
	uint32_t before;    /* CYCCNT just before the feed or disable, */
	uint32_t after;     /* and just after it */
	uint32_t callbacks; /* during the try: about its length in ms */
	uint32_t counter;   /* at its end: bit 0 = DEMCR.TRCENA, bit 1 = DWT CYCCNTENA; */
	                    /* bit 2 is always 1: this entry was filled in */
	uint32_t nmi;       /* CYCCNT at the first NMI of the try, 0 = none.  Earlier than */
	                    /* `before`: the test was late.  Later than `after`: the feed */
	                    /* or disable was lost. */
};

/* Step m, one for feed and one for disable. */
struct close_result {
	uint32_t rounds;
	uint32_t callbacks;
	uint32_t deferred;   /* the callback could not reopen: the interrupted call held the slot */
	uint32_t at_once;    /* it could: no call was in progress */
	uint32_t faults;     /* rounds and calls that went wrong */
	uint32_t fault_bits; /* what went wrong, enum close_fault */
	uint32_t refused;    /* calls that began after the reopen in the callback, and were refused */
};

enum close_fault {
	CLOSE_OPEN     = BIT(0), /* the open of a round failed: the slot was not freed */
	CLOSE_DISABLE  = BIT(1), /* alp_wdt_disable() failed in the callback */
	CLOSE_USABLE   = BIT(2), /* the handle still worked after the close */
	CLOSE_REOPEN   = BIT(3), /* the reopen failed without a call in progress, or oddly */
	CLOSE_CALL     = BIT(4), /* the interrupted call returned an unexpected code */
	CLOSE_CALLBACK = BIT(5), /* not exactly one callback (disable: more than one) */
	CLOSE_RUNNING  = BIT(6), /* the watchdog ran on after the callback had stopped it */
	CLOSE_OLD_CALL = BIT(7), /* a call with the old pointer stopped the reopened watchdog */
};

#define CHECK_AFTER_BAD 4u
#define DETAIL_FILLED   BIT(2)

struct wdt_regs {
	uint32_t load;
	uint32_t value;
	uint32_t value_later; /* 1000 cycles later; the same = the counter stands still */
	uint32_t ctrl;
	uint32_t rawintstat;
	uint32_t maskintstat;
	uint32_t lock;
	uint32_t icsr; /* of the core: bit 31 = NMI pending, bits 0..8 = active exception */
};

/* Index of regs[]. */
enum snapshot {
	SNAP_J_CALL = 0,     /* step j: at the end of the long call */
	SNAP_J_AFTER,        /* ... and 1000 ms after it */
	SNAP_J_REOPEN_CALL,  /* the same two after the reopen */
	SNAP_J_REOPEN_AFTER, /* ... */
	SNAP_K_BEFORE,       /* step k: before the long call */
	SNAP_K_CALL,         /* ... at its end */
	SNAP_K_AFTER,        /* ... and 1000 ms after it */
	SNAP_K_REVIVE,       /* after each of the attempts to start it again */
};

#define J_OPENS         2u
#define REVIVE_ATTEMPTS 4u
#define SNAPSHOTS       (SNAP_K_REVIVE + REVIVE_ATTEMPTS)
#define NOT_TRIED       UINT32_MAX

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
	uint32_t h_callbacks, h_late, h_feed_failed;
	uint32_t h_off; /* rounds in which a late callback switched the watchdog off */
	uint32_t h_long, h_after_long;

	uint32_t            d_op; /* enum sweep; written before each try */
	uint32_t            d_round;
	int32_t             d_offset;
	struct sweep_result d[4]; /* by enum sweep */
	struct sweep_edge   d_edge[4];
	uint32_t            d_fine_offsets[2];  /* offsets asked for */
	uint32_t            d_fine_distinct[2]; /* different ones measured */

	uint32_t        jk_long;                   /* steps j and k: long calls that ended */
	uint32_t        j_after[J_OPENS];          /* callbacks in the 1000 ms after the long call */
	uint32_t        k_after;                   /* the same in step k */
	uint32_t        k_revive[REVIVE_ATTEMPTS]; /* callbacks in the 200 ms after an attempt */
	uint32_t        k_revived_by;              /* 1.. = the attempt that worked, 0 = none */
	uint32_t        k_after_revive;            /* callbacks in the 1000 ms after that */
	struct wdt_regs regs[SNAPSHOTS];

	uint32_t d_fine_gaps[2]; /* cycles left out between the first and the last one reached */
	uint32_t d_next_ok[4];   /* bad tries after which the next expiry worked */

	uint32_t          d_stalls;      /* tries repeated because the cycle counter stood still */
	uint32_t          d_outliers[4]; /* tries on the wrong side of the edge, far from it */
	struct try_detail d_stall;       /* the first stalled try */
	struct try_detail d_outlier;     /* an outlier of the first sweep that has one */

	/* Step l: NMIs that found the status set and read it EXTRA_READS times more. */
	uint32_t s_stayed;        /* it was set in all of them */
	uint32_t s_stayed_cycles; /* the longest time those reads took */
	uint32_t s_fell;          /* it fell to 0 by itself */
	uint32_t s_fell_read;     /* the highest number of the read that found the 0, 1.. */
	uint32_t s_fell_cycles;   /* the longest time until then */
	uint32_t s_fell_early;    /* it fell although no feed or disable had started */

	struct close_result m[2]; /* step m: feed, disable */
};
/* docs/bench/aen-wdt-expiry.md lists the word numbers. */
BUILD_ASSERT(sizeof(struct wdt_record) == 233u * sizeof(uint32_t));

__noinit volatile struct wdt_record g_wdt_record;

#define rec g_wdt_record

/* ------------------------------------------------------------------ */
/* NMI entry and reboot, both in front of the real ones               */
/* ------------------------------------------------------------------ */

typedef void (*nmi_handler_t)(void);

static nmi_handler_t driver_isr;

static bool wait_for_status(bool set);

/* CYCCNT at the first NMI since somebody wrote 0 here. */
static volatile uint32_t first_nmi;

/* Further reads of a status that was set.  The SDK's handler makes 8 before it
 * restarts the chip (ALP_WDT_MISSED_READS): only a status that falls later than that
 * would restart it although the feed was in time.  On both cores of an E1M-AEN803 a
 * late clear was never seen, so that limit was kept, but not exercised. */
#define SDK_READS   8u
#define EXTRA_READS 1000u

/* Since somebody wrote 0 here: the cycles these reads have taken, and the number
 * of the read that found the status 0. */
static volatile uint32_t extra_read_cycles;
static volatile uint32_t fell_at_read;

/* Nobody clears the status here, so only a clear that is on its way can change it.
 * Returns true if that happened.  Always inline and first in the NMI, so that the
 * reads follow the first one as closely as in the SDK. */
static ALWAYS_INLINE bool status_falls(uint32_t start)
{
	uint32_t n = 1u;

	while (n <= EXTRA_READS && sys_read32(MASKINTSTAT) != 0u) {
		n++;
	}
	const uint32_t cycles = DWT->CYCCNT - start;

	extra_read_cycles += cycles;
	if (n > EXTRA_READS) {
		rec.s_stayed++;
		rec.s_stayed_cycles = MAX(rec.s_stayed_cycles, cycles);
		return false;
	}
	fell_at_read = n;
	rec.s_fell++;
	rec.s_fell_read   = MAX(rec.s_fell_read, n);
	rec.s_fell_cycles = MAX(rec.s_fell_cycles, cycles);
	return true;
}

static void nmi_entry(void)
{
	rec.nmi_entries++;
	/* Read the status first: anything before it would widen the moment in which
	 * a feed can clear it. */
	const uint32_t status = sys_read32(MASKINTSTAT);
	const uint32_t now    = DWT->CYCCNT;
	const bool falls = IS_ENABLED(CONFIG_WDT_BENCH_RACE_SOC) && status != 0u && status_falls(now);

	if (first_nmi == 0u) first_nmi = now;
	if (status == 0u) {
		rec.status_zero++;
		if (IS_ENABLED(CONFIG_WDT_BENCH_SWALLOW)) return;
	} else if (falls) {
		/* The feed was in time after all: the same as a status of 0. */
		rec.status_zero++;
	} else if (IS_ENABLED(CONFIG_WDT_BENCH_RACE_SOC)) {
		/* A deadline that was really missed.  In this mode nobody else clears
		 * it, and the core would never leave the handler. */
		rec.callbacks++;
		sys_write32(1u, WDOGINTCLR);
		(void)wait_for_status(false);
		return;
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
	/* Steps d, h and l expect a status of 0 and account for each one
	 * themselves.  Step m meets it too, as step d does.  In the others it must
	 * never happen. */
	const bool zero_expected =
	    (step == STEP_D || step == STEP_H || step == STEP_L || step == STEP_M);

	if (rec.reboots != 0u || (!zero_expected && rec.status_zero != 0u)) ok = false;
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

/* Bit 0 = DEMCR.TRCENA, bit 1 = DWT CYCCNTENA; the counter needs both. */
static uint32_t cycle_counter_bits(void)
{
	return ((CoreDebug->DEMCR & CoreDebug_DEMCR_TRCENA_Msk) != 0u ? BIT(0) : 0u) |
	       ((DWT->CTRL & DWT_CTRL_CYCCNTENA_Msk) != 0u ? BIT(1) : 0u);
}

/* Returns false if the cycle counter stood still.  A debugger that detaches does
 * that; the bound then ends the wait after about 50 ms, much too late. */
static bool busy_until(uint32_t start, uint32_t cycles)
{
	for (uint32_t n = 0; n < 1000000u; n++) {
		if (DWT->CYCCNT - start >= cycles) return true;
	}
	return false;
}

/* Wait in the NMI handler until the interrupt status is set or clear. */
static bool wait_for_status(bool set)
{
	for (uint32_t n = 0; n < 10000000u; n++) {
		if ((sys_read32(MASKINTSTAT) != 0u) == set) return true;
	}
	return false;
}

/* The SDK switches it off for ALP_WDT_INTERRUPT_ONLY.  With it on, a long call
 * would stop the watchdog, and it might restart the chip, so check first. */
static bool reset_request_is_off(void)
{
	return (sys_read32(WDOGCTRL) & BIT_MASK(2)) == BIT(0);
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

static void wait_periods(uint32_t periods)
{
	start_cycle_counter();
	for (uint32_t ms = 0u; ms < periods * FAST_MS; ms++) {
		busy_until(DWT->CYCCNT, WDT_CLOCK_HZ / 1000u);
	}
}

/* Every second call waits until the next deadline has passed, then feeds, which
 * must do nothing: the missed deadline is still reported by the next call. */
static void late_callback(alp_wdt_t *wdt, void *user)
{
	ARG_UNUSED(user);
	rec.h_callbacks++;
	if (!long_call && (rec.h_callbacks % 2u) == 0u) return;
	if (!wait_for_status(true)) return;
	rec.h_late++;
	if (long_call) {
		long_call = false;
		wait_periods(LONG_PERIODS);
		rec.h_long++;
	}
	if (alp_wdt_feed(wdt) != ALP_OK) rec.h_feed_failed++;
}

#define OFF_ROUNDS 200u

static volatile bool disabled_late;

/* Waits until the next deadline has passed, then switches the watchdog off.
 * The core has latched the second NMI by then. */
static void disable_late_callback(alp_wdt_t *wdt, void *user)
{
	ARG_UNUSED(user);
	rec.callbacks++;
	if (wait_for_status(true)) disabled_late = (alp_wdt_disable(wdt) == ALP_OK);
}

/* True if the late callback has switched the watchdog off for good, and the NMI
 * that was left over found the status 0 and did no harm. */
static bool switch_off_late(void)
{
	const uint32_t callbacks = rec.callbacks;
	const uint32_t zero      = rec.status_zero;

	disabled_late  = false;
	alp_wdt_t *wdt = open_wdt(ALP_WDT_INTERRUPT_ONLY, FAST_MS, disable_late_callback);

	if (wdt == NULL) return false;
	pause_ms(6u * FAST_MS); /* two periods until it is off, and four more */

	const bool off = (sys_read32(WDOGCTRL) & BIT_MASK(2)) == 0u;

	(void)alp_wdt_disable(wdt); /* if it is still on */
	alp_wdt_close(wdt);
	rec.heartbeat++;
	return disabled_late && off && rec.callbacks - callbacks == 1u && rec.status_zero - zero == 1u;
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

	bool ok = reset_request_is_off();

	if (ok) {
		/* One call misses several deadlines.  The watchdog has to go on
		 * calling back afterwards. */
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
	if (rec.status_zero != 0u) ok = false; /* none until here */

	for (uint32_t i = 0u; i < OFF_ROUNDS; i++) {
		if (switch_off_late()) rec.h_off++;
	}
	verdict(STEP_H,
	        ok && rec.h_late >= 200u && rec.h_feed_failed == 0u && rec.h_off == OFF_ROUNDS &&
	            rec.status_zero == OFF_ROUNDS);
}

/* ------------------------------------------------------------------ */
/* Steps j and k                                                      */
/* ------------------------------------------------------------------ */

static void snapshot(enum snapshot index)
{
	volatile struct wdt_regs *r = &rec.regs[index];

	start_cycle_counter();
	r->load  = sys_read32(WDOGLOAD);
	r->value = sys_read32(WDOGVALUE);
	busy_until(DWT->CYCCNT, 1000u);
	r->value_later = sys_read32(WDOGVALUE);
	r->ctrl        = sys_read32(WDOGCTRL);
	r->rawintstat  = sys_read32(RAWINTSTAT);
	r->maskintstat = sys_read32(MASKINTSTAT);
	r->lock        = sys_read32(WDOGLOCK);
	r->icsr        = SCB->ICSR;
}

/* If a long call is due, make it and take the snapshot at its end. */
static void long_call_if_due(enum snapshot index)
{
	rec.callbacks++;
	if (!long_call) return;
	long_call = false;
	wait_periods(LONG_PERIODS + 1u);
	snapshot(index);
	rec.jk_long++;
}

static void very_late_callback(alp_wdt_t *wdt, void *user)
{
	ARG_UNUSED(wdt);
	long_call_if_due((enum snapshot)(uintptr_t)user);
}

static alp_wdt_t *open_very_late(enum snapshot index)
{
	alp_wdt_t *wdt = alp_wdt_open(&(alp_wdt_config_t){
	    .wdt_id     = 0u,
	    .timeout_ms = FAST_MS,
	    .on_timeout = ALP_WDT_INTERRUPT_ONLY,
	    .on_expire  = very_late_callback,
	    .user       = (void *)(uintptr_t)index,
	});

	if (wdt == NULL) rec.open_error = (int32_t)alp_last_error();
	return wdt;
}

static uint32_t callbacks_in(uint32_t ms)
{
	const uint32_t before = rec.callbacks;

	(void)run_for(ms);
	return rec.callbacks - before;
}

/* Make one long call and count the callbacks once it is over. */
static uint32_t callbacks_after_long_call(void)
{
	long_call = true;
	(void)run_for(200u);
	return callbacks_in(1000u);
}

/* The public API alone; this only reads registers. */
static void step_j(void)
{
	bool ok = true;

	begin(STEP_J);
	for (uint32_t i = 0u; ok && i < J_OPENS; i++) { /* the second is a reopen */
		alp_wdt_t *wdt = open_very_late((enum snapshot)(SNAP_J_CALL + 2u * i));

		if (wdt == NULL) {
			ok = false;
			break;
		}
		(void)alp_wdt_feed(wdt);
		ok = reset_request_is_off();
		if (ok) {
			rec.j_after[i] = callbacks_after_long_call();
			snapshot((enum snapshot)(SNAP_J_AFTER + 2u * i));
			ok = IN_RANGE(rec.j_after[i], 150u, 250u) && reset_request_is_off();
		} else {
			printk("[wdt] j: the reset request is on\n");
		}
		(void)alp_wdt_feed(wdt);
		(void)alp_wdt_disable(wdt);
		alp_wdt_close(wdt);
	}
	verdict(STEP_J, ok && rec.jk_long == J_OPENS);
}

/* Step k uses Zephyr's API directly, to show what the driver does alone. */
static void raw_very_late_callback(const struct device *dev, int channel_id)
{
	(void)wdt_feed(dev, channel_id);
	(void)wait_for_status(false);
	long_call_if_due(SNAP_K_CALL);
}

static bool raw_start(const struct device *dev, uint32_t period_ms, wdt_callback_t callback)
{
	const struct wdt_timeout_cfg cfg = {
		.window   = { .max = period_ms },
		.callback = callback,
		.flags    = WDT_FLAG_RESET_NONE,
	};

	return wdt_install_timeout(dev, &cfg) >= 0 && wdt_setup(dev, 0) == 0;
}

/* From the least to the most invasive one.  They run only while the watchdog
 * stands still, so none of them can meet a deadline. */
static bool try_to_revive(const struct device *dev, uint32_t attempt)
{
	const uint32_t ctrl = sys_read32(WDOGCTRL);

	switch (attempt) {
	case 0: /* clear and reload */
		return wdt_feed(dev, 0) == 0;
	case 1: /* the same with the reset request off meanwhile */
		sys_write32(BIT(0), WDOGCTRL);
		(void)wdt_feed(dev, 0);
		sys_write32(ctrl, WDOGCTRL);
		return true;
	case 2: /* the counter off and on */
		sys_write32(0u, WDOGCTRL);
		sys_write32(1u, WDOGINTCLR);
		sys_write32(FAST_MS * (WDT_CLOCK_HZ / 1000u), WDOGLOAD);
		sys_write32(ctrl, WDOGCTRL);
		return true;
	default: /* stop and start through the driver */
		(void)wdt_disable(dev);
		return raw_start(dev, FAST_MS, raw_very_late_callback);
	}
}

static void step_k(void)
{
	const struct device *dev = DEVICE_DT_GET(WDT_NODE);

	begin(STEP_K);
	for (uint32_t i = 0u; i < REVIVE_ATTEMPTS; i++) {
		rec.k_revive[i] = NOT_TRIED;
	}
	bool ok = raw_start(dev, FAST_MS, raw_very_late_callback);

	if (!ok) {
		verdict(STEP_K, false);
		return;
	}
	(void)run_for(100u);
	snapshot(SNAP_K_BEFORE);
	rec.k_after = callbacks_after_long_call();
	snapshot(SNAP_K_AFTER);

	for (uint32_t i = 0u; rec.k_after == 0u && i < REVIVE_ATTEMPTS && ok; i++) {
		ok              = try_to_revive(dev, i);
		rec.k_revive[i] = callbacks_in(200u);
		snapshot((enum snapshot)(SNAP_K_REVIVE + i));
		if (rec.k_revive[i] != 0u) {
			rec.k_revived_by   = i + 1u;
			rec.k_after_revive = callbacks_in(1000u);
			break;
		}
	}
	(void)wdt_feed(dev, 0);
	(void)wdt_disable(dev);
	/* A pass means that the measurement is complete, not that the watchdog
	 * survived: with the driver alone it does not. */
	verdict(STEP_K, ok && rec.jk_long == 1u);
}

/* ------------------------------------------------------------------ */
/* Steps d and l                                                      */
/* ------------------------------------------------------------------ */

enum sweep {
	SWEEP_FEED = 0,
	SWEEP_DISABLE,
	SWEEP_FEED_FINE,
	SWEEP_DISABLE_FINE,
};

/* The offset is where the call starts, counted from the deadline; the write
 * comes some hundred cycles later, so most of the sweep is before it. */
#define SWEEP_FIRST  (-1500)
#define SWEEP_LAST   300
#define SWEEP_STEP   3
#define SWEEP_ROUNDS 30u
#define SWEEP_MS     1u

/* The fine sweep: every cycle around the point where the coarse one switched. */
#define FINE_MARGIN      50
#define FINE_MAX_OFFSETS 400
#define FINE_ROUNDS      100u
#define FINE_SHIFTS      4u

/* Waits 0 to 31 cycles.  A polling loop cannot do that: it ends only at every
 * few cycles.  Each addition needs the result of the one before, so the core
 * cannot run two of them in one cycle. */
#define WAIT_CASE(i, _) \
	case (31 - (i)): \
		__asm__ volatile("adds %0, #1" : "+r"(x) : : "cc"); \
		__fallthrough

static ALWAYS_INLINE void wait_cycles(uint32_t cycles)
{
	uint32_t x = 0u;

	switch (cycles) {
		LISTIFY(31, WAIT_CASE, (;), _);
	default:
		break;
	}
}

/* The time, without the cycles that the extra reads of an NMI have taken since the
 * start of the try.  Without them the offset is right also if the NMI came before
 * the end of the wait. */
static ALWAYS_INLINE uint32_t now_without_reads(void)
{
	uint32_t reads;
	uint32_t now;

	do { /* again if the NMI came in between */
		reads = extra_read_cycles;
		now   = DWT->CYCCNT;
	} while (reads != extra_read_cycles);
	return now - reads;
}

/* Returns the offset at which the wait really ended, in `end` that moment, and in
 * `deadline` the moment at which the watchdog expires if nobody feeds it.
 *
 * Some entries of the chain above cost a cycle more, so it cannot reach every
 * offset.  `shift` spends some cycles before the rest is worked out, and so
 * reaches the same offset through another entry. */
static ALWAYS_INLINE int32_t
wait_for_offset(int32_t offset, bool fine, uint32_t shift, uint32_t *end, uint32_t *deadline)
{
	uint32_t left;

	start_cycle_counter();
	do {
		left = sys_read32(WDOGVALUE);
	} while (left > 4000u);

	const uint32_t start = DWT->CYCCNT;
	const uint32_t wait  = (uint32_t)((int32_t)left + offset);

	if (fine) {
		busy_until(start, wait - 31u);
		wait_cycles(shift);
		const uint32_t passed = DWT->CYCCNT - start;

		wait_cycles((passed < wait) ? wait - passed : 0u);
	} else {
		busy_until(start, wait);
	}
	*end      = now_without_reads();
	*deadline = start + left;
	return (int32_t)(*end - *deadline);
}

/* The results at one offset; the fine sweep counts at the offset reached. */
struct tally {
	uint16_t in_time;
	uint16_t expired;
	uint16_t bad; /* and `both` */
};
static struct tally tallies[2 * FINE_MAX_OFFSETS];
BUILD_ASSERT((SWEEP_LAST - SWEEP_FIRST) / SWEEP_STEP < ARRAY_SIZE(tallies));

/* The tries of the sweep that is running which can turn out to be outliers. */
static int32_t           lowest_late_at;     /* the lowest offset that was not in time */
static int32_t           highest_in_time_at; /* the highest one that was */
static struct try_detail lowest_late;
static struct try_detail highest_in_time;

/* Tries further than this on the wrong side of the edge are outliers. */
#define OUTLIER_MARGIN 10

/* A debugger that detaches costs one try.  With more than this, give up. */
#define MAX_STALLS 20u

/* Opens after which CTRL did not fit the mode; one is enough to fail the step. */
static uint32_t wrong_ctrl;

/* Step d or l.  With ALP_WDT_RESET_SOC there is no on_expire; nmi_entry() counts
 * and clears the expiries in its place. */
static alp_wdt_t *open_for_sweep(void)
{
	const bool soc = IS_ENABLED(CONFIG_WDT_BENCH_RACE_SOC);
	alp_wdt_t *wdt =
	    open_wdt(soc ? ALP_WDT_RESET_SOC : ALP_WDT_INTERRUPT_ONLY, SWEEP_MS, on_expire);
	const uint32_t want = soc ? BIT_MASK(2) : BIT(0); /* the reset request on or off */

	if (wdt != NULL && (sys_read32(WDOGCTRL) & BIT_MASK(2)) != want) wrong_ctrl++;
	return wdt;
}

/* After a bad try: the watchdog, started again if the try has disabled it, has
 * to give exactly one callback in one and a half periods. */
static bool next_expiry_works(alp_wdt_t **wdt)
{
	if (*wdt == NULL) *wdt = open_for_sweep();
	if (*wdt == NULL) return false;

	do {
		const unsigned int key = irq_lock();

		start_cycle_counter();
		const uint32_t before = DWT->CYCCNT;

		(void)alp_wdt_feed(*wdt);
		const uint32_t after     = DWT->CYCCNT;
		const uint32_t callbacks = rec.callbacks;
		const uint32_t zero      = rec.status_zero;

		first_nmi         = 0u;
		fell_at_read      = 0u;
		const bool waited = busy_until(after, SWEEP_MS * (WDT_CLOCK_HZ / 1000u) * 3u / 2u);
		irq_unlock(key);

		const uint32_t counter = cycle_counter_bits();

		if (waited && counter == BIT_MASK(2)) {
			if (fell_at_read != 0u) rec.s_fell_early++; /* nobody has cleared it */
			return rec.callbacks - callbacks == 1u && rec.status_zero == zero;
		}
		if (rec.d_stalls == 0u) {
			rec.d_stall = (struct try_detail){
				.op        = rec.d_op + CHECK_AFTER_BAD,
				.round     = rec.d_round,
				.offset    = rec.d_offset,
				.before    = before,
				.after     = after,
				.callbacks = rec.callbacks - callbacks,
				.counter   = counter | DETAIL_FILLED,
				.nmi       = first_nmi,
			};
		}
	} while (++rec.d_stalls <= MAX_STALLS);
	return false;
}

/* Returns false if the try has to be repeated: the cycle counter stood still, so
 * the call did not come at the offset asked for. */
static bool one_try(alp_wdt_t **wdt, enum sweep op, int32_t offset, int32_t first, int32_t step)
{
	volatile struct sweep_result *r    = &rec.d[op];
	const bool                    fine = op >= SWEEP_FEED_FINE;
	const bool                    feed = (op == SWEEP_FEED || op == SWEEP_FEED_FINE);

	if (*wdt == NULL) *wdt = open_for_sweep();
	if (*wdt == NULL) {
		r->open_failed++;
		return true;
	}

	rec.d_op     = op;
	rec.d_offset = offset;

	const unsigned int key = irq_lock(); /* the NMI still comes through */

	(void)alp_wdt_feed(*wdt);
	const uint32_t callbacks = rec.callbacks;
	const uint32_t zero      = rec.status_zero;

	uint32_t before;
	uint32_t deadline;

	first_nmi         = 0u;
	extra_read_cycles = 0u;
	fell_at_read      = 0u;
	const int32_t ended =
	    wait_for_offset(offset, fine, rec.d_round % FINE_SHIFTS, &before, &deadline);

	if (feed) {
		(void)alp_wdt_feed(*wdt);
	} else {
		(void)alp_wdt_disable(*wdt);
	}
	const uint32_t after = DWT->CYCCNT;
	/* Let a late NMI arrive.  Go on until 1000 cycles after the deadline too: if
	 * an early feed or disable was lost, the watchdog still expires there.  If
	 * the counter stopped anywhere before, this wait notices that as well. */
	const int32_t early  = (int32_t)(deadline - after);
	const bool    waited = busy_until(after, 1000u + (uint32_t)MAX(early, 0));
	irq_unlock(key);

	const bool called     = rec.callbacks != callbacks;
	const bool found_zero = rec.status_zero != zero;
	const bool bad        = found_zero && !called;

	const struct try_detail detail = {
		.op        = op,
		.round     = rec.d_round,
		.offset    = offset,
		.ended     = ended,
		.before    = before,
		.after     = after,
		.callbacks = rec.callbacks - callbacks,
		.counter   = cycle_counter_bits() | DETAIL_FILLED,
		.nmi       = first_nmi,
	};

	if (!waited || detail.counter != (BIT_MASK(2) | DETAIL_FILLED)) {
		if (rec.d_stalls++ == 0u) rec.d_stall = detail;
		if (!feed) {
			alp_wdt_close(*wdt);
			*wdt = NULL;
		}
		return false;
	}

	/* The NMI came before the call, so nothing was on its way to clear the status. */
	if (fell_at_read != 0u && (int32_t)(first_nmi - before) < 0) rec.s_fell_early++;

	/* The fine sweep reaches one offset in several ways: use the measured one. */
	const int32_t at    = fine ? ended : offset;
	const int32_t index = (at - first) / step;

	if (at < first || index >= (int32_t)ARRAY_SIZE(tallies)) {
		if (rec.d_outliers[op]++ == 0u) rec.d_outlier = detail; /* never expected */
	} else if (called || found_zero) {
		if (found_zero) {
			tallies[index].bad++;
		} else {
			tallies[index].expired++;
		}
		if (at < lowest_late_at) {
			lowest_late_at = at;
			lowest_late    = detail;
		}
	} else {
		tallies[index].in_time++;
		if (at > highest_in_time_at) {
			highest_in_time_at = at;
			highest_in_time    = detail;
		}
	}

	r->tries++;
	if (bad) {
		if (r->bad == 0u || at < r->bad_first) r->bad_first = at;
		if (r->bad == 0u || at > r->bad_last) r->bad_last = at;
		r->bad++;
	} else if (found_zero) {
		r->both++; /* not this call's doing: the handler ran first */
	} else if (called) {
		r->expired++;
	} else {
		r->in_time++;
	}

	if (!feed) {
		alp_wdt_close(*wdt);
		*wdt = NULL;
	}
	if (bad && next_expiry_works(wdt)) rec.d_next_ok[op]++;
	return true;
}

/* The index in tallies[] from which on the tries were late: the one that leaves
 * the fewest tries on the wrong side.  So a few outliers cannot move it.  Bad
 * tries lie between the two sides and count as late or as in time. */
static uint32_t find_split(bool bad_is_late)
{
	int32_t  wrong = 0; /* compared with a split at 0 */
	int32_t  least = 0;
	uint32_t split = 0u;

	for (uint32_t i = 0u; i < ARRAY_SIZE(tallies); i++) {
		const int32_t bad = bad_is_late ? tallies[i].bad : -(int32_t)tallies[i].bad;

		wrong += (int32_t)tallies[i].expired - (int32_t)tallies[i].in_time + bad;
		if (wrong < least) {
			least = wrong;
			split = i + 1u;
		}
	}
	return split;
}

/* Works out d_edge and the outliers of the sweep that has ended.  Returns false
 * if the sweep did not see both sides of the deadline. */
static bool find_edge(enum sweep op, int32_t first, int32_t step)
{
	volatile struct sweep_edge *edge    = &rec.d_edge[op];
	bool                        in_time = false;
	bool                        expired = false;

	for (uint32_t i = find_split(true); i-- > 0u && !in_time;) {
		if (tallies[i].in_time == 0u) continue;
		edge->last_in_time = first + (int32_t)i * step;
		in_time            = true;
	}
	for (uint32_t i = find_split(false); i < ARRAY_SIZE(tallies) && !expired; i++) {
		if (tallies[i].expired == 0u) continue;
		edge->first_expired = first + (int32_t)i * step;
		expired             = true;
	}
	if (!in_time || !expired) return false;

	const int32_t too_early = edge->last_in_time - OUTLIER_MARGIN;
	const int32_t too_late  = edge->first_expired + OUTLIER_MARGIN;
	const bool    seen      = rec.d_outlier.counter != 0u; /* never 0 in a real one */
	uint32_t      outliers  = 0u;

	for (uint32_t i = 0u; i < ARRAY_SIZE(tallies); i++) {
		const int32_t at = first + (int32_t)i * step;

		if (at < too_early) outliers += tallies[i].expired + tallies[i].bad;
		if (at > too_late) outliers += tallies[i].in_time + tallies[i].bad;
	}
	rec.d_outliers[op] += outliers;
	if (!seen && lowest_late_at < too_early) {
		rec.d_outlier = lowest_late;
	} else if (!seen && highest_in_time_at > too_late) {
		rec.d_outlier = highest_in_time;
	}
	return true;
}

/* Returns false if the sweep did not see both sides of the deadline, or if it
 * could not be completed. */
static bool
sweep(alp_wdt_t **wdt, enum sweep op, int32_t first, int32_t last, int32_t step, uint32_t rounds)
{
	for (size_t i = 0; i < ARRAY_SIZE(tallies); i++) {
		tallies[i] = (struct tally){ 0 };
	}
	lowest_late_at     = INT32_MAX;
	highest_in_time_at = INT32_MIN;

	for (uint32_t round = 0u; round < rounds; round++) {
		rec.d_round = round;
		for (int32_t o = first; o <= last; o += step) {
			while (!one_try(wdt, op, o, first, step)) {
				if (rec.d_stalls > MAX_STALLS) return false;
			}
			rec.heartbeat++;
		}
	}
	return find_edge(op, first, step) && rec.d[op].open_failed == 0u;
}

/* The fine sweep for `coarse`, around the point where that one switched.
 * Returns false if it did not hit the moment it is looking for. */
static bool fine_sweep(alp_wdt_t **wdt, enum sweep coarse)
{
	const int32_t    in_time = rec.d_edge[coarse].last_in_time;
	const int32_t    expired = rec.d_edge[coarse].first_expired;
	const int32_t    first   = MIN(in_time, expired) - FINE_MARGIN;
	const int32_t    last = MIN(MAX(in_time, expired) + FINE_MARGIN, first + FINE_MAX_OFFSETS - 1);
	const enum sweep op   = (enum sweep)(coarse + SWEEP_FEED_FINE);
	uint32_t         distinct = 0u;
	uint32_t         lowest   = 0u;
	uint32_t         highest  = 0u;

	const bool ok = sweep(wdt, op, first, last, 1, FINE_ROUNDS);

	for (uint32_t i = 0u; i < ARRAY_SIZE(tallies); i++) {
		if (tallies[i].in_time + tallies[i].expired + tallies[i].bad == 0u) continue;
		if (distinct == 0u) lowest = i;
		highest = i;
		distinct++;
	}
	rec.d_fine_offsets[coarse]  = (uint32_t)(last - first + 1);
	rec.d_fine_distinct[coarse] = distinct;
	rec.d_fine_gaps[coarse]     = (distinct == 0u) ? 0u : highest - lowest + 1u - distinct;
	return ok && rec.d[op].bad != 0u;
}

/* Moves the code that comes after it, see the option's help.  Never called with
 * an effect; the call in race() only keeps the linker from dropping it. */
static __noinline void padding(void)
{
	__asm__ volatile(".rept %c0\n\tnop.n\n\t.endr" : : "i"(CONFIG_WDT_BENCH_PADDING));
}

static void race(enum step step)
{
	/* With the option on, the SDK's handler never sees the NMI in question. */
	bool       ok   = !IS_ENABLED(CONFIG_WDT_BENCH_SWALLOW);
	alp_wdt_t *wdt  = NULL;
	uint32_t   bad  = 0u;
	uint32_t   both = 0u;

	padding();
	begin(step);
	for (uint32_t op = SWEEP_FEED; op <= SWEEP_DISABLE; op++) {
		if (!sweep(&wdt, (enum sweep)op, SWEEP_FIRST, SWEEP_LAST, SWEEP_STEP, SWEEP_ROUNDS) ||
		    !fine_sweep(&wdt, (enum sweep)op)) {
			ok = false;
		}
	}
	if (wdt != NULL) {
		/* The last try was a bad one, so the watchdog runs again.  Stop it: after
		 * `done` a debugger may halt the core.  The feed keeps the disable away
		 * from the deadline. */
		(void)alp_wdt_feed(wdt);
		if (alp_wdt_disable(wdt) != ALP_OK) ok = false;
		alp_wdt_close(wdt);
	}
	if (wrong_ctrl != 0u) {
		printk("[wdt] d CTRL was wrong after %u opens\n", wrong_ctrl);
		ok = false;
	}
	for (uint32_t op = 0u; op < ARRAY_SIZE(rec.d); op++) {
		bad += rec.d[op].bad;
		both += rec.d[op].both;
		if (rec.d_next_ok[op] != rec.d[op].bad || rec.d_outliers[op] != 0u) ok = false;
		printk("[wdt] d %s%s: tries %u in_time %u (to %d) expired %u (from %d) bad %u "
		       "(offsets %d..%d) next_ok %u both %u open_failed %u outliers %u\n",
		       ((op % 2u) == 0u) ? "feed" : "disable",
		       (op >= SWEEP_FEED_FINE) ? " fine" : "",
		       rec.d[op].tries,
		       rec.d[op].in_time,
		       rec.d_edge[op].last_in_time,
		       rec.d[op].expired,
		       rec.d_edge[op].first_expired,
		       rec.d[op].bad,
		       rec.d[op].bad_first,
		       rec.d[op].bad_last,
		       rec.d_next_ok[op],
		       rec.d[op].both,
		       rec.d[op].open_failed,
		       rec.d_outliers[op]);
	}
	/* Not a failure while the tries could be repeated: a debugger that detaches
	 * stops the cycle counter, and with it this test's clock, not the watchdog. */
	printk("[wdt] d tries repeated because the cycle counter stood still: %u\n", rec.d_stalls);
	if (rec.d_stalls > MAX_STALLS) ok = false;
	if (step == STEP_L) {
		printk(
		    "[wdt] l status set at the NMI, %u more reads: stayed %u (%u cycles), fell by itself "
		    "%u (at read %u at the latest, %u cycles), without a call %u\n",
		    EXTRA_READS,
		    rec.s_stayed,
		    rec.s_stayed_cycles,
		    rec.s_fell,
		    rec.s_fell_read,
		    rec.s_fell_cycles,
		    rec.s_fell_early);
		if (rec.s_stayed == 0u || rec.s_fell_read > SDK_READS || rec.s_fell_early != 0u) ok = false;
	}
	/* A bad try is wanted here: it is what the SDK has to survive.  The step
	 * passes when each sweep covered both sides of the deadline, both fine ones
	 * had bad tries, the next expiry worked after each of them, the handler
	 * never cleared too late, no status of 0 came from outside the bad tries,
	 * CTRL fitted the mode after every open, and no try far from the edge came
	 * out on the wrong side.  Step l also fails if a status fell later than the
	 * reads of the SDK, or without a call.  A cycle the fine sweep could not reach is reported
	 * in d_fine_gaps and is not a failure. */
	verdict(step, ok && both == 0u && rec.status_zero == bad);
}

/* ------------------------------------------------------------------ */
/* Step m                                                             */
/* ------------------------------------------------------------------ */

#define CLOSE_ROUNDS 10u  /* per offset */
#define CLOSE_MIN    100u /* fewer than this of a kind: not tested */

static volatile bool                 in_call; /* main() is about to make, or makes, the call */
static volatile struct close_result *closing;
static alp_wdt_t *volatile reopened; /* left open by the callback for close_round() */

static void close_fault(enum close_fault fault)
{
	closing->faults++;
	closing->fault_bits |= (uint32_t)fault;
}

/* Not counted: close_round() stops the reopened watchdog long before its deadline. */
static void unused_callback(alp_wdt_t *wdt, void *user)
{
	ARG_UNUSED(wdt);
	ARG_UNUSED(user);
}

/* Runs in the NMI.  Before alp-sdk#3285 the close waited here for the call that
 * the NMI had interrupted, so the core hung. */
static void closing_callback(alp_wdt_t *wdt, void *user)
{
	ARG_UNUSED(user);
	rec.callbacks++;
	closing->callbacks++;
	if (alp_wdt_disable(wdt) != ALP_OK) close_fault(CLOSE_DISABLE);
	alp_wdt_close(wdt);
	if (alp_wdt_feed(wdt) != ALP_ERR_NOT_READY) close_fault(CLOSE_USABLE);

	alp_wdt_t *again = open_wdt(ALP_WDT_INTERRUPT_ONLY, SWEEP_MS, unused_callback);

	if (again != NULL && in_call) {
		closing->at_once++;
		reopened = again;
	} else if (again != NULL) {
		closing->at_once++;
		if (alp_wdt_disable(again) != ALP_OK) close_fault(CLOSE_DISABLE);
		alp_wdt_close(again);
	} else if (alp_last_error() == ALP_ERR_BUSY && in_call) {
		closing->deferred++;
	} else {
		close_fault(CLOSE_REOPEN);
	}
}

static void close_round(enum sweep op, int32_t offset)
{
	const bool feed = (op == SWEEP_FEED);
	alp_wdt_t *wdt  = open_wdt(ALP_WDT_INTERRUPT_ONLY, SWEEP_MS, closing_callback);

	closing->rounds++;
	if (wdt == NULL) {
		close_fault(CLOSE_OPEN);
		return;
	}
	const uint32_t     callbacks = rec.callbacks;
	const unsigned int key       = irq_lock(); /* the NMI still comes through */
	uint32_t           end;
	uint32_t           deadline;

	(void)alp_wdt_feed(wdt);
	(void)wait_for_offset(offset, false, 0u, &end, &deadline);
	in_call               = true;
	const alp_status_t rc = feed ? alp_wdt_feed(wdt) : alp_wdt_disable(wdt);

	in_call = false;
	if (reopened != NULL) {
		/* The NMI came just before the call began, or just after it had ended.
		 * Either way the call must have left the reopened watchdog alone. */
		if (rc == ALP_ERR_NOT_READY) closing->refused++;
		if ((sys_read32(WDOGCTRL) & BIT_MASK(2)) != BIT(0)) close_fault(CLOSE_OLD_CALL);
		if (alp_wdt_disable(reopened) != ALP_OK) close_fault(CLOSE_DISABLE);
		alp_wdt_close(reopened);
		reopened = NULL;
	}
	irq_unlock(key);

	/* NOT_READY: the handle was closed before the call had begun. */
	if (rc != ALP_OK && rc != ALP_ERR_NOT_READY) close_fault(CLOSE_CALL);

	/* A feed in time only puts the callback off; it then finds no call. */
	k_busy_wait(20u);
	for (uint32_t n = 0u; feed && rec.callbacks == callbacks && n < 300u; n++) {
		k_busy_wait(10u);
	}
	const uint32_t came = rec.callbacks - callbacks;

	if (came > 1u || (feed && came == 0u)) close_fault(CLOSE_CALLBACK);
	if (came == 0u) {
		(void)alp_wdt_disable(wdt);
		alp_wdt_close(wdt);
	} else if (alp_wdt_feed(wdt) != ALP_ERR_NOT_READY) {
		close_fault(CLOSE_USABLE);
	}
	/* An interrupted feed must not have started it again. */
	if ((sys_read32(WDOGCTRL) & BIT_MASK(2)) != 0u) close_fault(CLOSE_RUNNING);
}

static void step_m(void)
{
	bool ok = true;

	begin(STEP_M);
	for (uint32_t op = SWEEP_FEED; op <= SWEEP_DISABLE; op++) {
		closing  = &rec.m[op];
		rec.d_op = op;
		for (int32_t offset = SWEEP_FIRST; offset <= SWEEP_LAST; offset += SWEEP_STEP) {
			rec.d_offset = offset;
			for (uint32_t round = 0u; round < CLOSE_ROUNDS; round++) {
				rec.d_round = round;
				close_round((enum sweep)op, offset);
			}
			rec.heartbeat++;
		}
		printk("[wdt] m %s: rounds %u callbacks %u deferred %u at once %u faults %u (0x%02x) "
		       "refused %u\n",
		       (op == SWEEP_FEED) ? "feed" : "disable",
		       closing->rounds,
		       closing->callbacks,
		       closing->deferred,
		       closing->at_once,
		       closing->faults,
		       closing->fault_bits,
		       closing->refused);
		if (closing->faults != 0u || closing->deferred < CLOSE_MIN ||
		    closing->at_once < CLOSE_MIN) {
			ok = false;
		}
	}
	verdict(STEP_M, ok);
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
	const struct device *dev = DEVICE_DT_GET(WDT_NODE);

	begin(step);
	if (!raw_start(dev, period_ms, callback)) {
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
		race(STEP_D);
	} else if (IS_ENABLED(CONFIG_WDT_BENCH_RACE_SOC)) {
		race(STEP_L);
	} else if (IS_ENABLED(CONFIG_WDT_BENCH_CLOSE)) {
		step_m();
	} else if (IS_ENABLED(CONFIG_WDT_BENCH_SLOW)) {
		step_f();
	} else if (IS_ENABLED(CONFIG_WDT_BENCH_STOPPED)) {
		step_j();
	} else if (IS_ENABLED(CONFIG_WDT_BENCH_DRIVER)) {
		step_k();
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
