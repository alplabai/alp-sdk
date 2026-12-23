/*
 * Copyright (c) 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Board program for alp_se_soc_reset_try() (alp-sdk#3273) on the E1M-AEN M55
 * cores. Never run in CI: every mode but SILENT restarts the WHOLE chip,
 * Linux on the A32 included. Shut Linux down first.
 *
 * Build one mode, for example R2b:
 *
 *   west build -p -b alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he \
 *     tests/zephyr/aen_se_soc_reset -- -DCONFIG_BENCH_MODE_NMI_LOCKED=y
 *
 *   R1  CONFIG_BENCH_MODE_THREAD          request from a thread
 *   R2a CONFIG_BENCH_MODE_NMI_BUSY        from the NMI, thread in a busy loop
 *   R2b CONFIG_BENCH_MODE_NMI_LOCKED      from the NMI, thread holds irq_lock()
 *   R3  CONFIG_BENCH_MODE_NMI_SE_TRAFFIC  from the NMI, during SE calls; vary
 *                                         CONFIG_BENCH_DELAY_US
 *   R4  CONFIG_BENCH_MODE_SILENT          time one attempt, no restart
 *
 * Load it into RAM and detach the debugger within CONFIG_BENCH_START_DELAY_MS.
 *
 * R1 to R3 pass when the chip restarts: all cores run their programs from
 * flash again. If it does not, read two symbols over SWD: ram_console_buf, and
 * bench_rec, which the NMI fills in because it must not print.
 */
#include <errno.h>

#include <zephyr/device.h>
#include <zephyr/drivers/ipm.h>
#include <zephyr/drivers/watchdog.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>

#include <cmsis_core.h>

#include <ipm_arm_mhuv2.h>
#include <se_service.h>
#include <se_soc_reset.h>

#define CYCLES_PER_MS (CONFIG_SYS_CLOCK_HW_CYCLES_PER_SEC / 1000)

/* State of the last attempts, readable over SWD while the core is in the NMI. */
struct bench_record {
	uint32_t nmi_entries;
	uint32_t attempts;
	int32_t  first_ret;
	int32_t  last_ret;
	uint32_t last_attempt_cycles;
	/* R3: where the NMI hit the SE traffic. */
	uint32_t se_calls;
	int32_t  se_last_ret;
	uint32_t se_in_call;
	uint32_t se_call_age_cycles;
};

volatile struct bench_record bench_rec;

static volatile uint32_t se_call_start;

/* A debugger that detaches can switch the cycle counter off, so it is switched
 * on again before each measurement. */
static uint32_t cycles_start(void)
{
	DCB->DEMCR |= DCB_DEMCR_TRCENA_Msk;
	DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
	return DWT->CYCCNT;
}

static int attempt(void)
{
	uint32_t start = cycles_start();
	int      ret   = alp_se_soc_reset_try();

	bench_rec.last_attempt_cycles = DWT->CYCCNT - start;
	bench_rec.last_ret            = ret;
	if (bench_rec.attempts++ == 0U) {
		bench_rec.first_ret = ret;
	}
	return ret;
}

/* ---- R1 ---- */

static void run_thread(void)
{
	/* No SE call was made before, so this also shows whether the request
	 * needs hal_alif's synchronisation with the SE first. */
	for (int i = 1; i <= 10; i++) {
		int ret = attempt();

		printk("R1: attempt %d: ret %d, %u cycles, still running\n",
		       i,
		       ret,
		       bench_rec.last_attempt_cycles);
	}
	k_msleep(1000);
	printk("R1: FAIL, the chip was not restarted\n");
}

/* ---- R2, R3 ---- */

static void on_wdt_nmi(const struct device *dev, int channel_id)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(channel_id);

	bench_rec.nmi_entries++;
	bench_rec.se_call_age_cycles = DWT->CYCCNT - se_call_start;
	for (;;) {
		(void)attempt();
	}
}

static int arm_watchdog(void)
{
	const struct device         *wdt = DEVICE_DT_GET(DT_NODELABEL(wdog0));
	const struct wdt_timeout_cfg cfg = {
		.window.max = COND_CODE_1(CONFIG_BENCH_NMI, (CONFIG_BENCH_WDT_TIMEOUT_MS), (0)),
		.callback   = on_wdt_nmi,
		.flags      = WDT_FLAG_RESET_SOC,
	};
	int ret;

	if (!device_is_ready(wdt)) {
		return -ENODEV;
	}
	ret = wdt_install_timeout(wdt, &cfg);
	if (ret < 0) {
		return ret;
	}
	return wdt_setup(wdt, 0);
}

static void run_nmi(void)
{
	static uint8_t rnd[256];
	int            ret;

	printk("NMI: arming the watchdog, no more output from here if it works\n");
	(void)cycles_start();
	ret = arm_watchdog();
	if (ret != 0) {
		printk("NMI: FAIL, the watchdog did not start: %d\n", ret);
		return;
	}

	if (IS_ENABLED(CONFIG_BENCH_MODE_NMI_LOCKED)) {
		(void)irq_lock();
	}
	if (IS_ENABLED(CONFIG_BENCH_MODE_NMI_SE_TRAFFIC)) {
		k_busy_wait(COND_CODE_1(CONFIG_BENCH_MODE_NMI_SE_TRAFFIC, (CONFIG_BENCH_DELAY_US), (0)));
		for (;;) {
			se_call_start         = DWT->CYCCNT;
			bench_rec.se_in_call  = 1U;
			bench_rec.se_last_ret = se_service_get_rnd_num(rnd, sizeof(rnd));
			bench_rec.se_in_call  = 0U;
			bench_rec.se_calls++;
		}
	}
	for (;;) {
		/* busy loop, never feeds */
	}
}

/* ---- R4 ---- */

/*
 * A sender that never gets access, without touching the real one: the real
 * MHUv2 driver code on a device whose registers are those of the RECEIVE
 * mailbox. There the access-request word (0xF88) and the access-ready word
 * (0xF8C) are reserved, so the write has no effect and the read stays 0. The
 * driver runs its access loop to the end, with real register read times, and
 * gives up before it writes anything else. Nothing is posted to the SE.
 */
static const struct mhuv2_device_config silent_cfg = {
	DEVICE_MMIO_ROM_INIT(DT_NODELABEL(seservice0r)),
	.irq_num  = DT_IRQN(DT_NODELABEL(seservice0s)),
	.irq_type = true,
};
static struct mhuv2_device_data silent_data  = { .max_ch = 1 };
static struct device_state      silent_state = { .initialized = true };

static uint32_t reads_for(uint32_t wait_us)
{
	return (uint32_t)(k_ticks_to_us_near64(K_USEC(wait_us).ticks) *
	                  (CONFIG_SYS_CLOCK_HW_CYCLES_PER_SEC / 1000000));
}

static void print_part(const char *name, uint32_t reads, uint32_t cycles, int ret)
{
	printk("R4: %-14s %8u reads %10u cycles %5u ms %3u cycles/read ret %d\n",
	       name,
	       reads,
	       cycles,
	       cycles / CYCLES_PER_MS,
	       cycles / reads,
	       ret);
}

static void time_empty_wait(const char *name, const struct device *rx, uint32_t wait_us)
{
	uint32_t word;
	uint32_t start  = cycles_start();
	int      ret    = ipm_poll_in(rx, 0, &word, sizeof(word), K_USEC(wait_us));
	uint32_t cycles = DWT->CYCCNT - start;

	print_part(name, reads_for(wait_us), cycles, ret);
}

static void run_silent(void)
{
	const struct device *tx     = DEVICE_DT_GET(DT_NODELABEL(seservice0s));
	const struct device *rx     = DEVICE_DT_GET(DT_NODELABEL(seservice0r));
	const struct device  silent = {
		.name   = "silent",
		.config = &silent_cfg,
		.api    = tx->api,
		.state  = &silent_state,
		.data   = &silent_data,
	};

	for (int i = 0; i < 3; i++) {
		uint32_t start;
		uint32_t cycles;
		int      ret;

		time_empty_wait("ack wait", rx, ALP_SE_SOC_RESET_ACK_WAIT_US);
		time_empty_wait("answer wait", rx, ALP_SE_SOC_RESET_ANSWER_WAIT_US);

		start  = cycles_start();
		ret    = alp_se_soc_reset_try_on(&silent, rx);
		cycles = DWT->CYCCNT - start;
		/* 0xFFFF00: TIMEOUT_TICKS in ipm_arm_mhuv2.c. */
		print_part(
		    "whole attempt", 0xFFFF00U + reads_for(ALP_SE_SOC_RESET_ANSWER_WAIT_US), cycles, ret);
		if (ret != -EBUSY) {
			printk("R4: FAIL, expected ret %d\n", -EBUSY);
		}
	}
	printk("R4: the real SE still answers: ret %d (0 = yes)\n", se_service_heartbeat());
	printk("R4: done\n");
}

int main(void)
{
	printk("aen_se_soc_reset on %s, bench_rec at %p\n", CONFIG_BOARD_TARGET, (void *)&bench_rec);
	k_msleep(CONFIG_BENCH_START_DELAY_MS);

	if (IS_ENABLED(CONFIG_BENCH_MODE_THREAD)) {
		run_thread();
	} else if (IS_ENABLED(CONFIG_BENCH_NMI)) {
		run_nmi();
	} else {
		run_silent();
	}
	return 0;
}
