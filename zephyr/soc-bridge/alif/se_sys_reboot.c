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
 * Not tested on a board yet. tests/zephyr/aen_se_soc_reset (mode R6) is the
 * board program.
 */
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log_ctrl.h>
#include <zephyr/sys/printk.h>

#include <cmsis_core.h>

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
 * Replaces Zephyr's weak version, which resets with SYSRESETREQ; that hangs an
 * E1M-AEN core. The type is ignored: the SE has one kind of restart, and it
 * takes down both M55 cores and Linux on the A32.
 *
 * sys_reboot() has locked the interrupts, switched the caches off and stopped
 * SysTick, so nothing here may use a lock, the kernel's time or k_busy_wait().
 *
 * It returns only after a set-up error, for example a call before the mailbox
 * drivers have started. sys_reboot() then prints its own message and idles.
 */
void sys_arch_reboot(int type)
{
	uint64_t waited   = 0U;
	uint32_t last     = cycles_now();
	bool     reported = false;

	ARG_UNUSED(type);

	for (;;) {
		const int      ret  = alp_se_soc_reset_try();
		const uint32_t now  = cycles_now();
		const uint32_t step = now - last; /* also right when the counter wraps */

		last = now;

		if (ret != 0 && ret != -EAGAIN && ret != -EBUSY) {
			LOG_PANIC(); /* a deferred message would wait for a thread */
			printk("sys_reboot: cannot ask the Secure Enclave for a restart (error %d)\n", ret);
			return;
		}

		if (reported) {
			continue;
		}
		waited += step != 0U ? step : k_ms_to_cyc_ceil32(STOPPED_COUNTER_STEP_MS);
		if (waited >= k_ms_to_cyc_ceil64(ALP_SE_SOC_RESET_REPORT_MS)) {
			reported = true;
			LOG_PANIC();
			printk("sys_reboot: the Secure Enclave does not answer (last result %d). "
			       "Still trying; if nothing happens, reset or power-cycle the board.\n",
			       ret);
		}
	}
}
