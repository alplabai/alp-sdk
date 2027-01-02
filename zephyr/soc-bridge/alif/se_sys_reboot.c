/*
 * Copyright (c) 2026 Alp Lab AB
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * ================ ADR 0017 Tier-1.5 (thin glue over hal_alif) ================
 *
 * Alif Ensemble: sys_reboot() restarts the whole chip through the Secure
 * Enclave (SE), alp-sdk#3273. The request itself is in se_soc_reset.c.
 *
 * Tested on both M55 cores of an E1M-AEN803 with the program in RAM: 46 of 46
 * restarts worked (tests/zephyr/aen_se_soc_reset, mode R6). Not tested: a program
 * in MRAM and other modules. docs/aen-se-services.md has the results.
 */
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/watchdog.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log_ctrl.h>
#include <zephyr/sys/printk.h>

#include <cmsis_core.h>

#include "reset_mark.h"
#include "se_soc_reset.h"

/* What an attempt counts for if the cycle counter stands still. */
#define STOPPED_COUNTER_STEP_MS 10U

/* A debugger that detaches can switch the counter off, so it is switched on
 * again before every read. */
static uint32_t cycles_now(void)
{
	DCB->DEMCR |= DCB_DEMCR_TRCENA_Msk;
	DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
	return DWT->CYCCNT;
}

/*
 * Without ALP_SDK_ALIF_SE_SOC_RESET a missed watchdog deadline keeps the core in
 * the watchdog's NMI handler, which would end the attempts below. So stop this
 * core's watchdog; the driver does that with one register write. With the option
 * the handler that alp_wdt_open() installs makes the same request, and the watchdog
 * stays on: it also helps if the core faults in here. A watchdog started in another
 * way has no such handler, and its deadline still ends the attempts.
 */
static void stop_watchdog(void)
{
#if defined(CONFIG_WDOG_CMSDK_APB) && !defined(CONFIG_ALP_SDK_ALIF_SE_SOC_RESET) && \
    DT_NODE_HAS_STATUS(DT_NODELABEL(wdog0), okay)
	(void)wdt_disable(DEVICE_DT_GET(DT_NODELABEL(wdog0)));
#endif
}

/*
 * Replaces Zephyr's weak version, which resets with SYSRESETREQ; that hangs an
 * E1M-AEN core. The type is ignored: the SE has one kind of restart, and it
 * takes down both M55 cores and Linux on the A32.
 *
 * sys_reboot() has locked the interrupts, switched the caches off and stopped
 * SysTick, so nothing here may use a lock, the kernel's time or k_busy_wait().
 *
 * It never returns, also not after a set-up error (for example a call before the
 * mailbox drivers have started). sys_reboot() would go on with k_cpu_idle(),
 * which enables the interrupts: handlers, and threads they wake, would then run
 * on without a kernel tick.
 */
void sys_arch_reboot(int type)
{
	uint64_t waited   = 0U;
	bool     reported = false;
	uint32_t last;

	ARG_UNUSED(type);

	stop_watchdog();
	alp_reset_mark_set(ALP_RESET_MARK_SOFTWARE);
	last = cycles_now();

	for (;;) {
		const int      ret  = alp_se_soc_reset_try();
		const uint32_t now  = cycles_now();
		const uint32_t step = now - last; /* also right when the counter wraps */

		last = now;

		if (ret != 0 && ret != -EAGAIN && ret != -EBUSY) {
			LOG_PANIC(); /* a deferred message would wait for a thread */
			printk("sys_reboot: cannot ask the Secure Enclave for a restart (error %d). "
			       "The core stops; reset or power-cycle the board.\n",
			       ret);
			for (;;) {
				arch_nop();
			}
		}

		if (reported) {
			continue;
		}
		waited += step != 0U ? step : k_ms_to_cyc_ceil32(STOPPED_COUNTER_STEP_MS);
		if (waited >= k_ms_to_cyc_ceil64(ALP_SE_SOC_RESET_REPORT_MS)) {
			reported = true;
			LOG_PANIC();
			printk("sys_reboot: the chip has not restarted (last result %d). "
			       "Still trying; if nothing happens, reset or power-cycle the board.\n",
			       ret);
		}
	}
}
