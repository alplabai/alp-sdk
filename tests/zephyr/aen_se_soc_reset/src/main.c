/*
 * Copyright (c) 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Board program for alp_se_soc_reset_try() (alp-sdk#3273) on the E1M-AEN M55
 * cores. Never run in CI: most modes restart the WHOLE chip, Linux on the A32
 * included. Shut Linux down first.
 *
 *   west build -p -b alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he \
 *     tests/zephyr/aen_se_soc_reset -- -DCONFIG_BENCH_MODE_THREAD=y
 *
 * CONFIG_BENCH_...      letter  what it does                   restart  1st char
 *   MODE_SILENT      (R4)  S  times an attempt, silent SE     no       none
 *   MODE_THREAD      (R1)  T  request from a thread           yes      0 4
 *   MODE_NMI_CONTROL       C  NMI, no request                 NO       none
 *   MODE_NMI_BUSY    (R2a) B  NMI over a busy loop            yes      0 4
 *   MODE_NMI_LOCKED  (R2b) L  NMI over irq_lock()             yes      0 4
 *   MODE_NMI_SE      (R3)     NMI in one state of an SE call:
 *     SE_STATE_UNREAD      a  SE has not read the word        yes, 5 s S W
 *     SE_STATE_NO_ANSWER   b  SE has read it, not answered    yes      2 6
 *     SE_STATE_ANSWER      c  the answer waits                yes      8 : < >
 *     SE_STATE_ACCESS_ONLY d  access requested, not posted    yes      2 6
 *   MODE_EAGAIN      (R5)  G  posts and does not wait         in ph. 5 @ D
 *   MODE_SYS_REBOOT  (R6)  R  sys_reboot(), sys_arch_reboot() yes      0 4
 *
 * PASS for "yes": the WHOLE chip restarts. The other M55 AND the A32 boot again;
 * a restart of this core alone is a fail. Control: watch it for 60 s; nothing
 * may restart.
 *
 * R5 passes only with a restart in phase 5, before "SE3273 G6" is printed. After
 * G6 it is not a pass: the request was down, or the SE took longer than
 * CONFIG_BENCH_RETRY_WAIT_MS; repeat with a longer wait. After G4 it is a fail.
 *
 * Load every run into RAM with debug switched off again, which has to happen
 * within CONFIG_BENCH_START_DELAY_MS:
 *   scripts/bench/aen/openocd-ram-run.sh --debug-off <build-dir> he|hp
 * Without --debug-off OpenOCD leaves debug on, and no marker can show d0.
 *
 * Output on UART5, 115200 8N1:
 *  - "SE3273 <letter><phase> d<0|1>" before each phase, the last one just before
 *    the first attempt. The time from there to the boot messages tells which
 *    phase caused the restart. d is bit 0 of DHCSR: d1 means that a debugger is
 *    still attached, or has left without switching debug off. A pass needs d0
 *    in the last marker.
 *  - R3: '?' when it finds its state, '-' when the state was gone again.
 *  - One character per attempt, directly after the post: '0' + a number.
 *      bit 0  send CH_ST was not 0 (a word was unread)  } read directly
 *      bit 1  ACCESS_REQUEST was up                     } before the post
 *      bit 2  ACCESS_READY was up                       }
 *      bit 3  receive CH_ST was not 0 (an answer waits) }
 *      bits 5:4  what the post returned: 0 is 0, 1 -EAGAIN, 2 -EBUSY, 3 other
 *
 * A run counts only if the first character is there and is one of those in the
 * table. The table is for a post that returns 0. With -EAGAIN (the SE needs
 * longer than the ack wait) the state is the same and the character is 0x10
 * higher; that counts too: '@' 'D' for '0' '4', 'B' 'F' for '2' '6', 'H' 'J' 'L'
 * 'N' for '8' ':' '<' '>'. Not in R5: a '0' or '4' there means that the SE was
 * quicker than the program, so the run tested nothing.
 *
 * R3a: the first attempt must return -EBUSY, so the restart comes with the
 * second one, about CONFIG_BENCH_RETRY_WAIT_MS after the '?'.
 *
 * If the chip restarts but the first character is missing in R1 as well, the SE
 * is quicker than the UART (87 us per character). Report that; do not count it.
 *
 * Without UART5 the runs of R3 and R5 prove nothing. So first run SILENT and
 * see "SE3273 S1" arrive. If it does not, look over SWD: bench_rec.magic wrong
 * means that this image does not run (stack pointer not set from the vector
 * table, or the program in flash took the core back); magic right means that
 * the wiring or the port is wrong.
 *
 * Output over SWD, only if the chip did not restart:
 *  - ram_console_buf: the text.
 *  - bench_rec: struct bench_record below. The first word is BENCH_MAGIC.
 *    R3: misses equal to CONFIG_BENCH_MAX_MISSES (20000) means that the state
 *    was never met: "not tested", neither pass nor fail.
 *
 * CONFIG_BENCH_DIRECT=y calls alp_se_soc_reset_try() itself, with the mailboxes
 * from the devicetree and without the characters. One THREAD run per core with
 * it covers that lookup.
 *
 * Recovery: nothing here writes to flash, so a restart or a power cycle brings
 * the board back to its programs in flash. Every path ends in a busy loop, in
 * the NMI for the NMI modes, so the debug port stays reachable. A core in the
 * NMI refuses a new RAM load: pulse nRESET (it restarts the whole chip) or
 * power-cycle first.
 */
#include <errno.h>

#include <zephyr/device.h>
#include <zephyr/drivers/ipm.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/drivers/watchdog.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/reboot.h>

#include <cmsis_core.h>

#include <ipm_arm_mhuv2.h>
#include <se_service.h>
#include <se_soc_reset.h>
#include <services_lib_protocol.h>
#include <soc_memory_map.h>

#define CYCLES_PER_MS (CONFIG_SYS_CLOCK_HW_CYCLES_PER_SEC / 1000)
#define CYCLES_PER_US (CONFIG_SYS_CLOCK_HW_CYCLES_PER_SEC / 1000000)

#define TX_NODE DT_NODELABEL(seservice0s)
#define RX_NODE DT_NODELABEL(seservice0r)

/* Read-only looks at the mailbox state; only R3d and R5 write ACCESS_REQUEST. */
#define TX_REGS ((struct MHUV2_SND *)DT_REG_ADDR(TX_NODE))
#define RX_REGS ((struct MHUV2_REC *)DT_REG_ADDR(RX_NODE))

#define MAX_ATTEMPTS 5
#define BENCH_MAGIC  0x33323733U /* "3273" */

enum bench_phase {
	PHASE_WAIT          = 1,  /* start delay */
	PHASE_ARMED         = 2,  /* watchdog runs, thread does its part */
	PHASE_NMI           = 3,  /* in the NMI, no request made yet */
	PHASE_REQUEST       = 4,  /* normal attempts */
	PHASE_POSTED        = 5,  /* R5: posted without a wait */
	PHASE_ACCESS_RAISED = 6,  /* R5: access request raised by hand */
	PHASE_SYS_REBOOT    = 7,  /* R6: about to call sys_reboot() */
	PHASE_END           = 8,  /* ran to the end without a restart */
	PHASE_ERROR         = 9,  /* set-up error, see last_ret */
	PHASE_STRAY_REBOOT  = 10, /* sys_reboot() was called by something else */
};

/* All fields are 32-bit words, in this order. */
struct bench_record {
	uint32_t magic;
	uint32_t mode; /* the UART letter */
	uint32_t phase;
	uint32_t dhcsr; /* before the first attempt; bit 0: debugger attached */
	uint32_t alive; /* counts in the final busy loop */
	/* Attempts, by return value. */
	uint32_t attempts;
	uint32_t ret_ok;
	uint32_t ret_eagain;
	uint32_t ret_ebusy;
	uint32_t ret_other;
	int32_t  first_ret;
	int32_t  last_ret;
	uint32_t last_attempt_cycles;
	/* What the SE sent back. */
	uint32_t answers; /* words found by the answer wait */
	uint32_t answer_word;
	uint32_t hdr_error_code;
	/* Mailbox state just before the first post, and after the last attempt. */
	uint32_t before_tx_ch_st;
	uint32_t before_access_request;
	uint32_t before_access_ready;
	uint32_t before_rx_ch_st;
	uint32_t after_tx_ch_st;
	/* NMI modes. */
	uint32_t nmi_entries;
	uint32_t misses;
	uint32_t se_calls;
	int32_t  se_last_ret;
};

volatile struct bench_record bench_rec;

/* ---- Time, without the kernel ---- */

/* A debugger that detaches can switch the cycle counter off, so it is switched
 * on again before each measurement. */
static uint32_t cycles_start(void)
{
	DCB->DEMCR |= DCB_DEMCR_TRCENA_Msk;
	DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
	return DWT->CYCCNT;
}

/* The loop count is a second limit, for the case that the counter stops. */
static void spin_us(uint32_t us)
{
	while (us > 0U) {
		uint32_t step  = MIN(us, 1000U);
		uint32_t start = cycles_start();

		for (uint32_t i = 0; i < step * CYCLES_PER_US; i++) {
			if (DWT->CYCCNT - start >= step * CYCLES_PER_US) {
				break;
			}
		}
		us -= step;
	}
}

static FUNC_NORETURN void finish(enum bench_phase phase)
{
	bench_rec.after_tx_ch_st = TX_REGS->CHANNEL[0].CH_ST;
	bench_rec.phase          = phase;
	for (;;) {
		bench_rec.alive++;
	}
}

/* ---- UART markers ---- */

static void put_char(char c)
{
	uart_poll_out(DEVICE_DT_GET(DT_NODELABEL(uart5)), c);
}

static void marker(enum bench_phase phase)
{
	static const char prefix[] = "\r\nSE3273 ";

	bench_rec.phase = phase;
	for (const char *p = prefix; *p != '\0'; p++) {
		put_char(*p);
	}
	put_char((char)bench_rec.mode);
	put_char((char)('0' + phase));
	put_char(' ');
	put_char('d');
	put_char((DCB->DHCSR & DCB_DHCSR_C_DEBUGEN_Msk) != 0U ? '1' : '0');
	put_char('\r');
	put_char('\n');
	spin_us(2000); /* let the last characters leave the UART */
}

/* ---- The request, through devices that record what passes ---- */

static bool                       no_ack_wait;
static volatile service_header_t *message;

/* The character of the file header. */
static char attempt_char(uint32_t tx, uint32_t request, uint32_t ready, uint32_t rx, int ret)
{
	uint32_t bits = (tx != 0U ? BIT(0) : 0U) | ((request & MHU_ACC_REQ) != 0U ? BIT(1) : 0U) |
	                ((ready & MHU_ACC_RDY) != 0U ? BIT(2) : 0U) | (rx != 0U ? BIT(3) : 0U);
	uint32_t code = ret == 0 ? 0U : ret == -EAGAIN ? 1U : ret == -EBUSY ? 2U : 3U;

	return (char)('0' + (code << 4 | bits));
}

static int
rec_poll_out(const struct device *dev, uint32_t id, const void *data, int size, k_timeout_t timeout)
{
	uint32_t tx;
	uint32_t request;
	uint32_t ready;
	uint32_t rx;
	int      ret;

	ARG_UNUSED(dev);
	message = (volatile service_header_t *)global_to_local((void *)*(const uint32_t *)data);
	if (no_ack_wait) {
		timeout = K_NO_WAIT;
	}

	/* Nothing between these reads and the post: the SE goes on meanwhile. */
	tx      = TX_REGS->CHANNEL[0].CH_ST;
	request = TX_REGS->ACCESS_REQUEST;
	ready   = TX_REGS->ACCESS_READY;
	rx      = RX_REGS->CHANNEL[0].CH_ST;
	ret     = ipm_poll_out(DEVICE_DT_GET(TX_NODE), id, data, size, timeout);
	put_char(attempt_char(tx, request, ready, rx, ret));

	if (bench_rec.attempts == 0U) {
		bench_rec.before_tx_ch_st       = tx;
		bench_rec.before_access_request = request;
		bench_rec.before_access_ready   = ready;
		bench_rec.before_rx_ch_st       = rx;
	}
	return ret;
}

static int
rec_poll_in(const struct device *dev, uint32_t id, const void *data, int size, k_timeout_t timeout)
{
	int ret = ipm_poll_in(DEVICE_DT_GET(RX_NODE), id, data, size, timeout);

	ARG_UNUSED(dev);
	if (ret == 0) {
		bench_rec.answers++;
		bench_rec.answer_word = *(const uint32_t *)data;
	}
	return ret;
}

static DEVICE_API(ipm, rec_api) = {
	.poll_out = rec_poll_out,
	.poll_in  = rec_poll_in,
};
static struct device_state ready_state = { .initialized = true };
static const struct device rec_dev     = {
	.name  = "recorder",
	.api   = &rec_api,
	.state = &ready_state,
};

static int attempt(void)
{
	uint32_t start;
	int      ret;

	if (bench_rec.attempts == 0U) {
		bench_rec.dhcsr = DCB->DHCSR;
	}

	start = cycles_start();
	if (IS_ENABLED(CONFIG_BENCH_DIRECT)) {
		ret = alp_se_soc_reset_try();
	} else {
		ret = alp_se_soc_reset_try_on(&rec_dev, &rec_dev);
	}
	bench_rec.last_attempt_cycles = DWT->CYCCNT - start;

	if (bench_rec.attempts++ == 0U) {
		bench_rec.first_ret = ret;
	}
	bench_rec.last_ret = ret;
	if (ret == 0) {
		bench_rec.ret_ok++;
	} else if (ret == -EAGAIN) {
		bench_rec.ret_eagain++;
	} else if (ret == -EBUSY) {
		bench_rec.ret_ebusy++;
	} else {
		bench_rec.ret_other++;
	}
	if (message != NULL) {
		bench_rec.hdr_error_code = message->hdr_error_code;
	}
	return ret;
}

static FUNC_NORETURN void request_until_restart(void)
{
	bench_rec.phase = PHASE_REQUEST;
	for (int i = 0; i < MAX_ATTEMPTS; i++) {
		(void)attempt();
		spin_us(CONFIG_BENCH_RETRY_WAIT_MS * 1000U);
	}
	finish(PHASE_END);
}

/* ---- Watchdog NMI: control, R2, R3 ---- */

static void on_wdt_nmi(const struct device *dev, int channel_id);

/* Only register writes, so the NMI can arm the watchdog again. */
static int arm_watchdog(uint32_t timeout_ms)
{
	const struct device         *wdt = DEVICE_DT_GET(DT_NODELABEL(wdog0));
	const struct wdt_timeout_cfg cfg = {
		.window.max = timeout_ms,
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

/*
 * Is the mailbox in the wanted state right now? `seen_unread` says that this
 * NMI has already seen the word unread. Without it an empty channel could also
 * mean that the interrupted call has not posted yet.
 */
static bool state_is_there(bool seen_unread)
{
	bool unread   = TX_REGS->CHANNEL[0].CH_ST != 0U;
	bool access   = (TX_REGS->ACCESS_REQUEST & MHU_ACC_REQ) != 0U;
	bool answered = RX_REGS->CHANNEL[0].CH_ST != 0U;

	if (IS_ENABLED(CONFIG_BENCH_SE_STATE_UNREAD)) {
		return unread;
	}
	if (IS_ENABLED(CONFIG_BENCH_SE_STATE_NO_ANSWER)) {
		return seen_unread && !unread && !answered;
	}
	if (IS_ENABLED(CONFIG_BENCH_SE_STATE_ANSWER)) {
		return !unread && answered;
	}
	return access && !unread && !answered;
}

/* Wait a little for the state: the SE goes on while this core is in the NMI. */
static bool find_state(void)
{
	bool seen_unread = false;

	for (int i = 0; i < 2000; i++) {
		seen_unread = seen_unread || TX_REGS->CHANNEL[0].CH_ST != 0U;
		if (state_is_there(seen_unread)) {
			/* The UART is idle, so this only fills its register. Look
			 * again after it: the state may be gone. */
			put_char('?');
			if (state_is_there(seen_unread)) {
				return true;
			}
			put_char('-');
		}
	}
	return false;
}

static void on_wdt_nmi(const struct device *dev, int channel_id)
{
	int ret;

	ARG_UNUSED(channel_id);

	/* First: a second expiry must not restart the chip in our place. */
	(void)wdt_disable(dev);
	bench_rec.nmi_entries++;

	if (IS_ENABLED(CONFIG_BENCH_MODE_NMI_CONTROL)) {
		marker(PHASE_NMI);
		finish(PHASE_END);
	}
	if (!IS_ENABLED(CONFIG_BENCH_MODE_NMI_SE)) {
		marker(PHASE_REQUEST);
		request_until_restart();
	}

	if (find_state()) {
		request_until_restart();
	}

	/* Missed. Let the thread go on and come back at another point. */
	bench_rec.misses++;
	if (bench_rec.misses >= CONFIG_BENCH_MAX_MISSES) {
		finish(PHASE_END);
	}
	spin_us((bench_rec.misses * 37U) % 1000U);
	ret = arm_watchdog(3U + bench_rec.misses % 5U);
	if (ret != 0) {
		bench_rec.last_ret = ret;
		finish(PHASE_ERROR);
	}
}

static FUNC_NORETURN void run_nmi(void)
{
	static uint8_t rnd[256];
	int            ret;

	if (IS_ENABLED(CONFIG_BENCH_MODE_NMI_SE)) {
		/* Synchronise with the SE before the watchdog runs. */
		bench_rec.se_last_ret = se_service_heartbeat();
	}
	if (IS_ENABLED(CONFIG_BENCH_SE_STATE_ACCESS_ONLY)) {
		/* As if a call was interrupted between the driver's access
		 * request and its write to the channel. */
		TX_REGS->ACCESS_REQUEST = MHU_ACC_REQ;
	}

	printk("arming the watchdog; the NMI does not print\n");
	marker(PHASE_ARMED);
	ret = arm_watchdog(CONFIG_BENCH_WDT_TIMEOUT_MS);
	if (ret != 0) {
		printk("FAIL: the watchdog did not start: %d\n", ret);
		bench_rec.last_ret = ret;
		finish(PHASE_ERROR);
	}

	if (IS_ENABLED(CONFIG_BENCH_MODE_NMI_LOCKED)) {
		(void)irq_lock();
	}
	if (IS_ENABLED(CONFIG_BENCH_MODE_NMI_SE) && !IS_ENABLED(CONFIG_BENCH_SE_STATE_ACCESS_ONLY)) {
		for (;;) {
			bench_rec.se_last_ret = se_service_get_rnd_num(rnd, sizeof(rnd));
			bench_rec.se_calls++;
		}
	}
	for (;;) {
		/* busy loop, never feeds */
	}
}

/* Keeps the core out of WFI while an SE call waits: an idle core can lose the
 * debug port. */
static void spinner(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	for (;;) {
	}
}
K_THREAD_DEFINE(spinner_tid,
                512,
                spinner,
                NULL,
                NULL,
                NULL,
                K_LOWEST_APPLICATION_THREAD_PRIO,
                0,
                0);

/* ---- R5 ---- */

/*
 * Regression check for the driver: on an ack timeout it has to leave
 * ACCESS_REQUEST raised, so that the SE still reads the word. With no wait at
 * all the timeout comes directly after the post. The phase in which the chip
 * restarts gives the result:
 *   5  pass: the SE read the word that was posted once
 *   6  not a pass: the request was down, or the SE took longer than
 *      CONFIG_BENCH_RETRY_WAIT_MS; repeat with a longer wait
 *   4  fail: it took normal attempts
 * A run counts only with '@' or 'D' as its first character: the driver returned
 * -EAGAIN. If it returned 0, the SE had read the word before the driver looked.
 */
static FUNC_NORETURN void run_eagain(void)
{
	marker(PHASE_POSTED);
	no_ack_wait = true;
	(void)attempt();
	no_ack_wait = false;
	printk("R5: ret %d (want %d), CH_ST 0x%08x, ACCESS_REQUEST %u (want 1 while CH_ST is not 0)\n",
	       bench_rec.last_ret,
	       -EAGAIN,
	       TX_REGS->CHANNEL[0].CH_ST,
	       TX_REGS->ACCESS_REQUEST);
	spin_us(CONFIG_BENCH_RETRY_WAIT_MS * 1000U);
	printk("R5: no restart, CH_ST 0x%08x, ACCESS_REQUEST %u\n",
	       TX_REGS->CHANNEL[0].CH_ST,
	       TX_REGS->ACCESS_REQUEST);

	marker(PHASE_ACCESS_RAISED);
	TX_REGS->ACCESS_REQUEST = MHU_ACC_REQ;
	spin_us(CONFIG_BENCH_RETRY_WAIT_MS * 1000U);
	printk("R5: no restart with access raised, CH_ST 0x%08x\n", TX_REGS->CHANNEL[0].CH_ST);

	marker(PHASE_REQUEST);
	request_until_restart();
}

/* ---- R6 ---- */

/*
 * Replaces Zephyr's weak version. sys_reboot() calls it with interrupts locked,
 * both caches off and SysTick stopped. The watchdog driver also calls
 * sys_reboot() for an NMI that is not its own; that must not count as a pass.
 */
void sys_arch_reboot(int type)
{
	ARG_UNUSED(type);
	if (!IS_ENABLED(CONFIG_BENCH_MODE_SYS_REBOOT)) {
		finish(PHASE_STRAY_REBOOT);
	}
	marker(PHASE_REQUEST);
	request_until_restart();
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
	DEVICE_MMIO_ROM_INIT(RX_NODE),
	.irq_num  = DT_IRQN(TX_NODE),
	.irq_type = true,
};
static struct mhuv2_device_data silent_data = { .max_ch = 1 };

static uint32_t reads_for(uint32_t wait_us)
{
	return (uint32_t)(k_ticks_to_us_near64(K_USEC(wait_us).ticks) * CYCLES_PER_US);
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

static FUNC_NORETURN void run_silent(void)
{
	const struct device *rx     = DEVICE_DT_GET(RX_NODE);
	const struct device  silent = {
		.name   = "silent",
		.config = &silent_cfg,
		.api    = DEVICE_DT_GET(TX_NODE)->api,
		.state  = &ready_state,
		.data   = &silent_data,
	};

	marker(PHASE_REQUEST);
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
		bench_rec.attempts++;
		bench_rec.last_ret            = ret;
		bench_rec.last_attempt_cycles = cycles;
		if (ret == -EBUSY) {
			bench_rec.ret_ebusy++;
		} else {
			bench_rec.ret_other++;
			printk("R4: FAIL, expected ret %d\n", -EBUSY);
		}
	}
	bench_rec.se_last_ret = se_service_heartbeat();
	printk("R4: the real SE still answers: ret %d (0 = yes)\n", bench_rec.se_last_ret);
	marker(PHASE_END);
	finish(PHASE_END);
}

/* ---- */

static char mode_letter(void)
{
	return IS_ENABLED(CONFIG_BENCH_MODE_THREAD)            ? 'T'
	       : IS_ENABLED(CONFIG_BENCH_MODE_NMI_CONTROL)     ? 'C'
	       : IS_ENABLED(CONFIG_BENCH_MODE_NMI_BUSY)        ? 'B'
	       : IS_ENABLED(CONFIG_BENCH_MODE_NMI_LOCKED)      ? 'L'
	       : IS_ENABLED(CONFIG_BENCH_SE_STATE_UNREAD)      ? 'a'
	       : IS_ENABLED(CONFIG_BENCH_SE_STATE_NO_ANSWER)   ? 'b'
	       : IS_ENABLED(CONFIG_BENCH_SE_STATE_ANSWER)      ? 'c'
	       : IS_ENABLED(CONFIG_BENCH_SE_STATE_ACCESS_ONLY) ? 'd'
	       : IS_ENABLED(CONFIG_BENCH_MODE_EAGAIN)          ? 'G'
	       : IS_ENABLED(CONFIG_BENCH_MODE_SYS_REBOOT)      ? 'R'
	                                                       : 'S';
}

int main(void)
{
	bench_rec.magic = BENCH_MAGIC;
	bench_rec.mode  = (uint32_t)mode_letter();
	bench_rec.dhcsr = DCB->DHCSR;
	printk("aen_se_soc_reset on %s, mode %c, bench_rec at %p\n",
	       CONFIG_BOARD_TARGET,
	       mode_letter(),
	       (void *)&bench_rec);
	marker(PHASE_WAIT);
	spin_us(CONFIG_BENCH_START_DELAY_MS * 1000U);

	if (IS_ENABLED(CONFIG_BENCH_MODE_SILENT)) {
		run_silent();
	} else if (IS_ENABLED(CONFIG_BENCH_MODE_THREAD)) {
		/* No SE call was made before, so this also shows whether the
		 * request needs hal_alif's synchronisation with the SE first. */
		marker(PHASE_REQUEST);
		request_until_restart();
	} else if (IS_ENABLED(CONFIG_BENCH_MODE_EAGAIN)) {
		run_eagain();
	} else if (IS_ENABLED(CONFIG_BENCH_MODE_SYS_REBOOT)) {
		marker(PHASE_SYS_REBOOT);
		sys_reboot(SYS_REBOOT_COLD);
	} else {
		run_nmi();
	}
	return 0;
}
