/*
 * Copyright (c) 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * alp-sdk#3273: the loop behind sys_reboot() on E1M-AEN
 * (zephyr/soc-bridge/alif/se_sys_reboot.c) over a fake request.
 *
 * The loop never returns. It stops making attempts only after a set-up error, so
 * every test ends with one and leaves the halt loop behind it with longjmp().
 * NOT covered here: that the chip restarts (tests/zephyr/aen_se_soc_reset), and
 * that the SDK's sys_arch_reboot() is the one in an image (any AEN build with
 * CONFIG_REBOOT=y; a second strong one fails the link).
 */
#include <errno.h>
#include <setjmp.h>
#include <stdarg.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/watchdog.h>
#include <zephyr/logging/log_ctrl.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/ztest.h>

#include "reset_mark.h"

/* The real TU, with its output caught. */
static void fake_log_panic(void);
static void fake_printk(const char *fmt, ...);
static void fake_nop(void);
#undef LOG_PANIC
#define LOG_PANIC() fake_log_panic()
#define printk      fake_printk
#define arch_nop    fake_nop
#include "../../../../zephyr/soc-bridge/alif/se_sys_reboot.c"
#undef printk
#undef arch_nop

#define CYC_PER_MS  (CONFIG_SYS_CLOCK_HW_CYCLES_PER_SEC / 1000)
#define NO_RESTART  "has not restarted"
#define NO_REQUEST  "cannot ask"
#define HALT_ROUNDS 1000

struct fake_dcb fake_dcb;
struct fake_dwt fake_dwt;

/* What the fake request does, and what it has seen. */
static struct {
	/* set by the test */
	int      ret[3];   /* returned in turn */
	int      attempts; /* then end_ret */
	int      end_ret;
	uint32_t step_ms;  /* length of an attempt */
	bool     stopped;  /* the counter never moves */
	bool     debugger; /* switches the counter off in every attempt */
	/* seen */
	int      calls;
	int      printed_at; /* attempts made when the message was there */
	int      panics;
	bool     early_text; /* text before a LOG_PANIC() */
	int      halt_rounds;
	int      wdt_disables;
	bool     wdt_late; /* stopped after the first attempt */
	int      marks;
	bool     mark_late; /* set after the first attempt */
	uint32_t mark;
	char     text[2048];
	size_t   len;
} f;

static jmp_buf halted;

static void fake_log_panic(void)
{
	f.panics++;
}

static void fake_printk(const char *fmt, ...)
{
	va_list ap;

	f.early_text = f.early_text || f.panics == 0;
	va_start(ap, fmt);
	vsnprintk(&f.text[f.len], sizeof(f.text) - f.len, fmt, ap);
	va_end(ap);
	f.len = strlen(f.text);
}

static void fake_nop(void)
{
	if (++f.halt_rounds == HALT_ROUNDS) {
		longjmp(halted, 1);
	}
}

static int fake_wdt_disable(const struct device *dev)
{
	ARG_UNUSED(dev);
	f.wdt_disables++;
	f.wdt_late = f.wdt_late || f.calls > 0;
	return 0;
}

static DEVICE_API(wdt, fake_wdt_api) = {
	.disable = fake_wdt_disable,
};

DEVICE_DT_DEFINE(DT_NODELABEL(wdog0),
                 NULL,
                 NULL,
                 NULL,
                 NULL,
                 POST_KERNEL,
                 CONFIG_KERNEL_INIT_PRIORITY_DEVICE,
                 &fake_wdt_api);

int alp_se_soc_reset_try(void)
{
	const bool counts = (fake_dcb.DEMCR & DCB_DEMCR_TRCENA_Msk) != 0U &&
	                    (fake_dwt.CTRL & DWT_CTRL_CYCCNTENA_Msk) != 0U;

	if (f.printed_at < 0 && strstr(f.text, NO_RESTART) != NULL) {
		f.printed_at = f.calls;
	}
	if (counts && !f.stopped) {
		fake_dwt.CYCCNT += f.step_ms * CYC_PER_MS;
	}
	if (f.debugger) {
		fake_dcb.DEMCR = 0U;
		fake_dwt.CTRL  = 0U;
	}
	f.calls++;
	return f.calls > f.attempts ? f.end_ret : f.ret[(f.calls - 1) % (int)ARRAY_SIZE(f.ret)];
}

void alp_reset_mark_set(uint32_t mark)
{
	f.marks++;
	f.mark      = mark;
	f.mark_late = f.mark_late || f.calls > 0;
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	memset(&f, 0, sizeof(f));
	f.ret[0]     = -EAGAIN;
	f.ret[1]     = -EAGAIN;
	f.ret[2]     = -EAGAIN;
	f.end_ret    = -ENODEV;
	f.step_ms    = 1000U;
	f.printed_at = -1;
	memset(&fake_dcb, 0, sizeof(fake_dcb));
	memset(&fake_dwt, 0, sizeof(fake_dwt));
}

ZTEST_SUITE(alif_se_sys_reboot, NULL, NULL, before, NULL, NULL);

/* sys_reboot() is not in this image; it calls exactly this. */
static void reboot(int type)
{
	if (setjmp(halted) == 0) {
		sys_arch_reboot(type);
		zassert_unreachable("sys_arch_reboot() returned");
	}
	zassert_equal(f.halt_rounds, HALT_ROUNDS);
	zassert_false(f.early_text, "printed before LOG_PANIC()");
}

static int count(const char *what)
{
	int n = 0;

	for (const char *p = strstr(f.text, what); p != NULL; p = strstr(p + 1, what)) {
		n++;
	}
	return n;
}

ZTEST(alif_se_sys_reboot, test_setup_error_halts_after_one_attempt)
{
	static const int errors[] = { -ENODEV, -EINVAL, -ENOTSUP, -ENOSYS };

	for (size_t i = 0; i < ARRAY_SIZE(errors); i++) {
		char code[16];

		before(NULL);
		f.end_ret = errors[i];
		reboot(SYS_REBOOT_WARM);
		zassert_equal(f.calls, 1);
		zassert_equal(count(NO_REQUEST), 1);
		zassert_equal(count(NO_RESTART), 0);
		snprintk(code, sizeof(code), "(error %d)", errors[i]);
		zassert_equal(count(code), 1, "the code is missing: %s", f.text);
	}
}

ZTEST(alif_se_sys_reboot, test_the_other_results_repeat_in_silence)
{
	f.ret[0]   = 0;
	f.ret[1]   = -EAGAIN;
	f.ret[2]   = -EBUSY;
	f.attempts = 14; /* 14 s */
	reboot(SYS_REBOOT_WARM);
	zassert_equal(f.calls, 15);
	zassert_equal(count(NO_RESTART), 0);
}

/* The message comes with the attempt that completes the 15 s, once, and the
 * attempts go on. */
ZTEST(alif_se_sys_reboot, test_one_message_after_15_s_and_it_goes_on)
{
	f.attempts = 200;
	reboot(SYS_REBOOT_WARM);
	zassert_equal(f.printed_at, 15, "printed after %d s", f.printed_at);
	zassert_equal(count(NO_RESTART), 1);
	zassert_equal(f.calls, 201);
}

/* Without ALP_SDK_ALIF_SE_SOC_RESET a missed deadline would end the attempts, so
 * the watchdog is stopped before the first one. With it, it stays on. */
ZTEST(alif_se_sys_reboot, test_watchdog)
{
	f.attempts = 20;
	reboot(SYS_REBOOT_WARM);
	zassert_equal(f.wdt_disables, IS_ENABLED(CONFIG_ALP_SDK_ALIF_SE_SOC_RESET) ? 0 : 1);
	zassert_false(f.wdt_late, "stopped after the first attempt");
}

/* The reason that hwinfo_get_reset_cause() reports after the restart. */
ZTEST(alif_se_sys_reboot, test_mark_before_the_first_attempt)
{
	f.attempts = 20;
	reboot(SYS_REBOOT_WARM);
	zassert_equal(f.marks, 1);
	zassert_equal(f.mark, ALP_RESET_MARK_SOFTWARE);
	zassert_false(f.mark_late, "the chip may restart before the mark is there");
}

/* 20 attempts of 1 s would wrap a 32-bit counter only on a faster core, so start
 * just before the wrap. */
ZTEST(alif_se_sys_reboot, test_counter_wraps)
{
	fake_dwt.CYCCNT = UINT32_MAX - 2500U * CYC_PER_MS;
	f.attempts      = 20;
	reboot(SYS_REBOOT_WARM);
	zassert_true(fake_dwt.CYCCNT < UINT32_MAX / 2U, "the counter did not wrap");
	zassert_equal(f.printed_at, 15, "printed after %d s", f.printed_at);
}

/* A counter that never moves: 10 ms for each attempt. */
ZTEST(alif_se_sys_reboot, test_stopped_counter)
{
	f.stopped  = true;
	f.attempts = 2000;
	reboot(SYS_REBOOT_WARM);
	zassert_equal(f.printed_at, 1500, "printed after %d attempts", f.printed_at);
	zassert_equal(count(NO_RESTART), 1);
}

/* A counter that is switched off again and again is switched on again. */
ZTEST(alif_se_sys_reboot, test_debugger_switches_the_counter_off)
{
	f.debugger = true;
	f.attempts = 20;
	reboot(SYS_REBOOT_WARM);
	zassert_equal(f.printed_at, 15, "printed after %d s", f.printed_at);
}

ZTEST(alif_se_sys_reboot, test_warm_and_cold_do_the_same)
{
	static char warm[sizeof(f.text)];
	static int  calls;

	f.attempts = 20;
	reboot(SYS_REBOOT_WARM);
	calls = f.calls;
	memcpy(warm, f.text, sizeof(warm));

	before(NULL);
	f.attempts = 20;
	reboot(SYS_REBOOT_COLD);
	zassert_equal(f.calls, calls);
	zassert_str_equal(f.text, warm);
}
