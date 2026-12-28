/*
 * Copyright (c) 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Board program for alp_se_soc_reset_try() (alp-sdk#3273) on the E1M-AEN M55
 * cores. Never run in CI: most modes restart the WHOLE chip, Linux on the A32
 * included. Shut Linux down first.
 *
 *   tan build --sdk-root <alp-sdk> --project <alp-sdk>/tests/zephyr/aen_se_soc_reset \
 *     --board alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he -D CONFIG_BENCH_MODE_THREAD=y
 *
 * CONFIG_BENCH_...      letter  what it does                   restart  1st char
 *   MODE_SILENT      (R4)  S  times an attempt, silent SE     no       none
 *   MODE_THREAD      (R1)  T  request from a thread           yes      0 4
 *   MODE_NMI_CONTROL       C  NMI, no request                 NO       none
 *   MODE_NMI_BUSY    (R2a) B  NMI over a busy loop            yes      0 4
 *   MODE_NMI_LOCKED  (R2b) L  NMI over irq_lock()             yes      0 4
 *   MODE_NMI_SE      (R3)     NMI in one state of an SE call:
 *     SE_STATE_UNREAD      a  SE has not read the word        yes, 5 s S W
 *     SE_STATE_NO_ANSWER   b  SE has read it, not answered    yes      0 2 4 6
 *     SE_STATE_ANSWER      c  the answer waits                yes      8 : < >
 *     SE_STATE_ACCESS_ONLY d  access requested, not posted    yes      2 6
 *   MODE_EAGAIN      (R5)  G  posts and does not wait         in ph. 5 @ D
 *   MODE_SYS_REBOOT  (R6)     sys_reboot(), the SDK's sys_arch_reboot():
 *     REBOOT_CASE_COLD     R  a thread, SYS_REBOOT_COLD       yes      !
 *     REBOOT_CASE_WARM     m  a thread, SYS_REBOOT_WARM       yes      !
 *     REBOOT_CASE_SE_CALL  e  with another thread's SE call   yes      !
 *     REBOOT_CASE_FAULT    F  Zephyr's fault handler          yes      !
 *     REBOOT_CASE_SHELL    A  the command alp reboot          yes      !
 *     REBOOT_CASE_SILENT   Q  the SE seems not to answer      no       !
 *     REBOOT_CASE_WDT      D  Q with a watchdog running       no       !
 *     REBOOT_CASE_CONTROL  K  Zephyr's sys_arch_reboot()      NO       none
 *   MODE_ALP_WDT     (R7)     alp_wdt_open(), ALP_WDT_RESET_SOC, feeds stop:
 *     WDT_CASE_LOOP        l  endless loop                    yes      !
 *     WDT_CASE_LOCKED      i  the same over irq_lock()        yes      !
 *     WDT_CASE_PRIORITY    p  thread with higher priority     yes      !
 *     WDT_CASE_SE_CALL     s  another thread makes SE calls   yes      !
 *     WDT_CASE_FAULT       f  core in the fault handler       yes      !
 *     WDT_CASE_NESTED_FAULT h core locked up in HardFault     yes      !
 *     WDT_CASE_STACK       o  interrupt stack overflow        see R7   !
 *     WDT_CASE_IDLE        w  all threads blocked, WFI        yes      !
 *     WDT_CASE_NEAR        r  feeds just before the deadline  see R7   none
 *   MODE_PARTNER           X  for the other M55: SE calls     no       none
 *
 * R6 prints "SE3273 <letter>7 d0" and calls sys_reboot(). '!' is printed as the
 * SDK's sys_arch_reboot() starts its first attempt. PASS (R m e F A): the line,
 * with d0; exactly one '!'; the first boot message less than 1 s after it; the
 * whole chip has restarted; then 30 s without another restart. FAIL: no '!', a
 * second '!', or no restart.
 * A: build with -D EXTRA_CONF_FILE=shell.conf. The program runs the command on
 * the UART shell itself; "rebooting..." may be cut off, that is no fault.
 * e: attempt[0].state in the kept record has to have KEPT_WAITING (bit 4), or the
 * run is no test of it. "SE3273 eN": the call was never met, not tested.
 * Q: build with -D EXTRA_CONF_FILE=deferred_log.conf. No request is made. PASS:
 * no restart in 60 s, and the line "sys_reboot: the chip has not restarted"
 * exactly once, 15 to 20 s after the '!'. The text that was held back in the log
 * until then comes just before it. bench_rec.attempts goes on rising.
 * D: build as Q and with -D CONFIG_ALP_SDK_ALIF_SE_SOC_RESET=n. The deadline of
 * the open watchdog (2 s) is shorter than the 15 s. PASS: as Q, and bits 0 and 1
 * of the watchdog's CTRL (0x40100008) are 0. A second '!' is the watchdog's NMI:
 * sys_reboot() has not stopped it. FAIL.
 * K: the core hangs after the line; no '!' and no restart in 60 s.
 *
 * R7 is the whole path of a product: only the public API, and the SDK's own NMI
 * handler makes the request. It feeds for CONFIG_BENCH_FEED_PERIODS periods, then
 * prints "SE3273 <letter>2 d0" and stops. '!' is printed as the NMI starts.
 *
 * R7 PASS (not r and not halt), all of it:
 *  - the line, with d0;
 *  - exactly one '!', 1900 to 2100 ms after the line (timeout 2000 ms);
 *  - the first boot message on the UART less than 1 s after the '!';
 *  - the whole chip has restarted: the tested M55, the other M55 and Linux;
 *  - then 30 s without another restart, and without a debugger;
 *  - after them the tested core lives: the boot message of its program in flash
 *    was there and that program still runs. If it prints nothing, the reads
 *    below are the only proof, and the run does not count without them;
 *  - the reads, through each core's own memory port, without a halt: CTRL
 *    0x40100008 is 0, and LOAD 0x40100000 is neither 0 nor the value of this
 *    program (2000 ms: 0x1312D000 on the M55-HE, 0x2FAF0800 on the M55-HP;
 *    10 ms, case r: 0x00186A00, 0x003D0900). Write "not readable" down as that,
 *    not as 0. If the program in flash uses the watchdog itself, its values
 *    count instead.
 * Control for these reads, once per core, while l or halt feeds: CTRL is 3 and
 * VALUE 0x40100004 changes. That run is no pass of l.
 * R7 FAIL: a restart without a '!'; a second '!'; no restart; "SE3273
 * <letter>9", the open failed (code in bench_rec.last_ret).
 * Record and investigate, neither pass nor fail: a restart 1 s or more after the
 * '!'. An attempt without access to the Secure Enclave takes 1164 ms on the
 * M55-HE, so the second one may have worked. Around 2000 ms it can also be the
 * watchdog's own reset request.
 *
 * r: a test for a lost or slow feed. The SDK's handler gets every NMI itself, so
 * there is no '!'. After the line with '2' the program feeds 6000 times, each
 * time 5 to 50 us before the deadline (10 ms), and then prints "SE3273 rE d0"
 * and stops. PASS: about 60 s without a restart between the two lines, then a
 * restart less than 1 s after the second one, and the points above from "the
 * whole chip" on. A restart before the second line is a FAIL; the kept record
 * then has in gone the distance in cycles that was asked for in the last feed,
 * and in misses the number of feeds. These feeds are too early for the moment in
 * which the status can still change in the NMI; tests/zephyr/wdt_aen_expiry
 * (race_soc_restart) measures that.
 * h: misses in the kept record counts the entries of k_sys_fatal_error_handler().
 * It has to be 2, or the core did not get to the lockup and the run is not a test
 * of it.
 * o: the NMI uses the same stack, so it may not get to the request. No restart
 * is a limit to write down, not a fail of the program; the same for no '!'.
 * s: attempt[0].state in the kept record is the state of the mailboxes when the
 * NMI came. KEPT_WAITING (bit 4) or one of the bits 0, 1 and 3 set: an SE call
 * was open. Repeat until at least three passed runs show that.
 * w: an idle core can lose the debug port, so judge it by the UART alone until
 * the restart. The tick is off, so it cannot wake the core. This does not cover a
 * chip on which every core is idle, nor a boot from flash without a probe.
 * halt: build l with CONFIG_BENCH_FEED_PERIODS=30. While it feeds, halt the core
 * for 5 s through DHCSR, go on and switch debug off. The watchdog stands still in
 * such a halt (6 of 6, see docs/bench/aen-wdt-expiry.md). PASS: VALUE is the same
 * at both ends of the halt; no '!' and no restart in the halt or as the core goes
 * on; the line with '2' comes later by the length of the halt; then as for l.
 * Partner: start X on the other M55 first and read bench_rec there twice without
 * a halt: se_calls has to rise and se_last_ret has to be 0 both times. Then run l
 * on this core.
 *
 * The kept record has phase 3 after a '!' and no attempts: the SDK's handler does
 * not go through the recording mailboxes.
 *
 * PASS for "yes": the WHOLE chip restarts. The other M55 AND the A32 boot again;
 * a restart of this core alone is a fail. Control: watch it for 60 s; nothing
 * may restart.
 *
 * R5 passes only with a restart in phase 5, before "SE3273 G6" is printed. After
 * G6 it is not a pass: the request was down, or the SE took longer than
 * CONFIG_BENCH_RETRY_WAIT_MS; repeat with a longer wait. After G4 it is a fail.
 *
 * Cause of the last restart (zephyr/drivers/hwinfo/hwinfo_alif_ensemble.c). Not run
 * on a board yet. The program prints it at every start, before the first marker:
 *   "SE3273 cause 0x<cause> of 0x<supported> cleared 0x<cause after a clear>"
 * and keeps the three words at the end of bench_rec, also in X, which has no UART.
 * The restart starts the programs in flash. If they are built without this driver,
 * they leave the mark alone: so load any mode of this program again on the same
 * core, and the line tells about the run before. "cleared" always has to be 0.
 *   last run on this core                        cause
 *   R m e F A, chip restarted                    0x00000002 (RESET_SOFTWARE)
 *   R7, chip restarted                           0x00000010 (RESET_WATCHDOG)
 *   T B L a b c d G: the test makes the request
 *     itself, without a mark                     0
 *   K, then a reset of the board                 0
 *   X, while the other core restarts the chip    0
 *   none: power cycle, reset button, or this
 *     program loaded twice without a restart     0
 *   Q or D, then nRESET without a power cycle    0x00000002 if the backup RAM keeps
 *     it: a request that the SE never acted on. Write down what comes.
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
 *  - R3: "SE3273 <letter>N" when it gives up without having met its state: "not
 *    tested", neither pass nor fail.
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
 * R3 looks at the state directly before the first post and posts only if it is
 * the wanted one. Otherwise the watchdog runs again, and the next SE call starts
 * after a random delay of up to 1 ms, so that the deadline falls at another
 * point of a call each time. So a first character means that the state was met.
 * R3a: the first attempt must return -EBUSY, so the restart comes with the
 * second one, about CONFIG_BENCH_RETRY_WAIT_MS after the first character. A
 * first character of '3', '7', 'C' or 'G' in R3a means that the SE read the word
 * in the last instructions before the post; it does not count.
 *
 * The same in memory that a restart should keep: struct kept_record, 19 words at
 * 0x4902CE00 in the backup RAM (BKRAM). Read it after the restart, before the
 * next image is loaded, through the memory port of either M55, without a halt.
 * Its clock is off after the restart and the words read as 0 then: first set
 * bit 4 of 0x4902F000.
 * An attempt is written after its post, and gone and misses when a try is
 * missed, so neither moves the tested moment. In a power cycle its contents are
 * lost. It survived this kind of restart in all 26 runs in which it was read
 * with its clock on, and agreed with the character on the UART.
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
 *    R3 "not tested": misses is CONFIG_BENCH_MAX_MISSES (20000). gone counts
 *    the misses in which the NMI did find the state, but it had passed before
 *    the post. gone 0: the deadline never fell into the state. gone above 0: it
 *    did, but the state is shorter than the way from the NMI to the post. Both
 *    counts are in the kept record too, for a run that did restart the chip.
 *    gone above 0 in R3c is a finding of its own: a waiting answer should not
 *    go away while this core is in the NMI.
 *
 * Results so far, E1M-AEN803, both cores, 2026-12-23, with the version of this
 * program before the random delay: R1, R2a, R2b, R5 and R6 passed in every run
 * (22 per core), R4 and the control did not restart the chip. One mailbox read
 * takes 11 cycles; a whole attempt with a silent SE 1164 ms on the M55-HE and
 * 472 ms on the M55-HP. 2026-12-24, with the random delay: all four states of R3
 * passed 3 of 3 runs on each core. R6 was another program then: its own
 * sys_arch_reboot(), with the recording mailboxes. The R6 cases of today gave
 * the expected result in 56 of 56 runs. The characters were 'W' then '6' (R3a), '4'
 * (R3b), '<' (R3c) and '6' (R3d). R7, 2026-12-24: all 68 runs with a missed
 * deadline restarted the chip, 34 per core, every case included, o too; with
 * CONFIG_BENCH_RETRY_WAIT_MS=0 R3a and R3c passed 3 of 3 runs on each core.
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
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/drivers/ipm.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/drivers/watchdog.h>
#include <zephyr/kernel.h>
#include <zephyr/shell/shell_uart.h>
#include <zephyr/sys/barrier.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/sys/sys_io.h>

#include <cmsis_core.h>

#include <alp/peripheral.h>
#include <alp/wdt.h>

#include <bkram_layout.h>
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
	PHASE_SYS_REBOOT    = 7,  /* R6: sys_reboot() is called next */
	PHASE_END           = 8,  /* ran to the end without a restart */
	PHASE_ERROR         = 9,  /* set-up error, see last_ret */
	PHASE_STRAY_REBOOT  = 10, /* sys_reboot() was called by something else */
	PHASE_FEEDS_END     = 21, /* R7 r: the last feed. '0' + 21 is 'E' */
	PHASE_NOT_TESTED    = 30, /* R3: state never met. '0' + 30 is 'N' */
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
	uint32_t gone; /* R3: state found, but gone before the post */
	/* hwinfo, at the start; UINT32_MAX: the call failed. */
	uint32_t cause;
	uint32_t cause_supported;
	uint32_t cause_cleared; /* read again after hwinfo_clear_reset_cause() */
};

volatile struct bench_record bench_rec;

/*
 * The part that should survive the restart, in the 4 KB backup RAM. The SDK
 * has other places in it (bkram_layout.h), and nothing in the SDK clears this one.
 * All fields are 32-bit words, in this order.
 */
#define KEPT_MAGIC   0x4B455054U /* "KEPT" */
#define MAX_KEPT     5
#define KEPT_WAITING BIT(4) /* state: the thread waits for the SE inside a call */

struct kept_record {
	uint32_t magic;
	uint32_t run;      /* one more at each start of this program */
	uint32_t mode;     /* the UART letter */
	uint32_t core_mhz; /* 160: M55-HE, 400: M55-HP */
	uint32_t phase;    /* of the last marker */
	uint32_t dhcsr;    /* at the last marker; bit 0: debug on */
	uint32_t attempts; /* posts that returned */
	struct {
		uint32_t state; /* bits 3:0 as in the UART character, KEPT_WAITING */
		int32_t  ret;
	} attempt[MAX_KEPT];
	uint32_t gone;   /* R3, as in struct bench_record; R7 r and h: see the file header */
	uint32_t misses; /* the same */
};

#define KEPT \
	((volatile struct kept_record *)(DT_REG_ADDR(DT_NODELABEL(bkram)) + ALP_BKRAM_TEST_RECORD_OFF))
BUILD_ASSERT(sizeof(struct kept_record) == 76, "the file header says 19 words");
BUILD_ASSERT(sizeof(struct kept_record) <= ALP_BKRAM_TEST_RECORD_END - ALP_BKRAM_TEST_RECORD_OFF,
             "the kept record must not reach the restart marks");

/* BKRAM_CKEN, the clock gate of the backup RAM; see som_power_record.c. */
#define BKRAM_CLOCK_REG 0x4902F000U
#define BKRAM_CLOCK_BIT 4

static void kept_start(void)
{
	uint32_t run;

	sys_set_bit(BKRAM_CLOCK_REG, BKRAM_CLOCK_BIT);
	/* The clock is off after a chip restart. Wait until the write has arrived,
	 * or the first read of the memory can be too early. */
	(void)sys_read32(BKRAM_CLOCK_REG);
	barrier_dsync_fence_full();
	run = KEPT->magic == KEPT_MAGIC ? KEPT->run + 1U : 1U;
	for (uint32_t i = 0; i < sizeof(*KEPT) / sizeof(uint32_t); i++) {
		((volatile uint32_t *)KEPT)[i] = 0U;
	}
	KEPT->run      = run;
	KEPT->mode     = bench_rec.mode;
	KEPT->core_mhz = CYCLES_PER_US;
	KEPT->magic    = KEPT_MAGIC;
	barrier_dsync_fence_full();
}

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
static void spin_cycles(uint32_t cycles)
{
	uint32_t start = cycles_start();

	for (uint32_t i = 0; i < cycles; i++) {
		if (DWT->CYCCNT - start >= cycles) {
			break;
		}
	}
}

static void spin_us(uint32_t us)
{
	while (us > 0U) {
		uint32_t step = MIN(us, 1000U);

		spin_cycles(step * CYCLES_PER_US);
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

static void put_text(const char *text)
{
	for (; *text != '\0'; text++) {
		put_char(*text);
	}
}

/* ---- The cause of the last restart ---- */

static void read_cause(void)
{
	uint32_t cause     = UINT32_MAX;
	uint32_t supported = UINT32_MAX;
	uint32_t cleared   = UINT32_MAX;

	(void)hwinfo_get_reset_cause(&cause);
	(void)hwinfo_get_supported_reset_cause(&supported);
	(void)hwinfo_clear_reset_cause();
	(void)hwinfo_get_reset_cause(&cleared);
	bench_rec.cause           = cause;
	bench_rec.cause_supported = supported;
	bench_rec.cause_cleared   = cleared;
}

static void print_cause(void)
{
	char line[80];

	snprintk(line,
	         sizeof(line),
	         "SE3273 cause 0x%08x of 0x%08x cleared 0x%08x\r\n",
	         bench_rec.cause,
	         bench_rec.cause_supported,
	         bench_rec.cause_cleared);
	put_text("\r\n");
	put_text(line);
	printk("%s", line);
}

static void marker(enum bench_phase phase)
{
	bench_rec.phase = phase;
	KEPT->phase     = phase;
	KEPT->dhcsr     = DCB->DHCSR;
	put_text("\r\nSE3273 ");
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

/* One look at the mailboxes. */
struct look {
	uint32_t tx;
	uint32_t request;
	uint32_t ready;
	uint32_t rx;
};

static ALWAYS_INLINE struct look look_now(void)
{
	struct look l;

	l.tx      = TX_REGS->CHANNEL[0].CH_ST;
	l.request = TX_REGS->ACCESS_REQUEST;
	l.ready   = TX_REGS->ACCESS_READY;
	l.rx      = RX_REGS->CHANNEL[0].CH_ST;
	return l;
}

/* R3. */
static k_tid_t caller;      /* the thread that makes the SE calls */
static bool    seen_unread; /* this NMI has seen the word unread */
static bool    state_gone;  /* the last attempt posted nothing for that reason */

/* The thread makes no other wait than the two in an SE call after the post: for
 * the send interrupt and for the answer. The receive interrupt ends the second
 * one before it empties the mailbox. */
static ALWAYS_INLINE bool caller_waits(void)
{
	return caller != NULL && (caller->base.thread_state & _THREAD_PENDING) != 0U;
}

/* Is this the wanted state? In state b an empty channel alone could also mean
 * that the interrupted call has not posted yet. */
static ALWAYS_INLINE bool wanted(const struct look *l)
{
	bool unread   = l->tx != 0U;
	bool answered = l->rx != 0U;

	if (IS_ENABLED(CONFIG_BENCH_SE_STATE_UNREAD)) {
		return unread;
	}
	if (IS_ENABLED(CONFIG_BENCH_SE_STATE_NO_ANSWER)) {
		return !unread && !answered && (seen_unread || caller_waits());
	}
	if (IS_ENABLED(CONFIG_BENCH_SE_STATE_ANSWER)) {
		return !unread && answered;
	}
	return (l->request & MHU_ACC_REQ) != 0U && !unread && !answered;
}

/* Bits 3:0 of the character in the file header. */
static uint32_t state_bits(const struct look *l)
{
	return (l->tx != 0U ? BIT(0) : 0U) | ((l->request & MHU_ACC_REQ) != 0U ? BIT(1) : 0U) |
	       ((l->ready & MHU_ACC_RDY) != 0U ? BIT(2) : 0U) | (l->rx != 0U ? BIT(3) : 0U);
}

static char attempt_char(uint32_t bits, int ret)
{
	uint32_t code = ret == 0 ? 0U : ret == -EAGAIN ? 1U : ret == -EBUSY ? 2U : 3U;

	return (char)('0' + (code << 4 | bits));
}

static int
rec_poll_out(const struct device *dev, uint32_t id, const void *data, int size, k_timeout_t timeout)
{
	struct look l;
	uint32_t    n = bench_rec.attempts;
	int         ret;

	ARG_UNUSED(dev);
	message = (volatile service_header_t *)global_to_local((void *)*(const uint32_t *)data);
	if (no_ack_wait) {
		timeout = K_NO_WAIT;
	}

	/* Nothing slow between these reads and the post, no UART and no backup
	 * RAM: the SE goes on meanwhile. */
	l = look_now();
	if (IS_ENABLED(CONFIG_BENCH_MODE_NMI_SE) && n == 0U && !wanted(&l)) {
		state_gone = true;
		return -ECANCELED;
	}
	ret = ipm_poll_out(DEVICE_DT_GET(TX_NODE), id, data, size, timeout);

	/* The SE restarts the chip soon after it has read the word. */
	if (n < MAX_KEPT) {
		KEPT->attempt[n].state = state_bits(&l) | (caller_waits() ? KEPT_WAITING : 0U);
		KEPT->attempt[n].ret   = ret;
		KEPT->attempts         = n + 1U;
		barrier_dsync_fence_full();
	}
	/* The UART is idle, so the character goes out at once. */
	put_char(attempt_char(state_bits(&l), ret));

	if (n == 0U) {
		bench_rec.before_tx_ch_st       = l.tx;
		bench_rec.before_access_request = l.request;
		bench_rec.before_access_ready   = l.ready;
		bench_rec.before_rx_ch_st       = l.rx;
	}
	return ret;
}

static int
rec_poll_in(const struct device *dev, uint32_t id, const void *data, int size, k_timeout_t timeout)
{
	int ret;

	ARG_UNUSED(dev);
	if (state_gone) {
		/* Nothing was posted. The interrupted call goes on and needs its
		 * answer. */
		return -ECANCELED;
	}
	ret = ipm_poll_in(DEVICE_DT_GET(RX_NODE), id, data, size, timeout);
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
	if (state_gone) {
		return ret; /* R3 only: not an attempt */
	}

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
	for (int i = 0; CONFIG_BENCH_RETRY_WAIT_MS == 0 || i < MAX_ATTEMPTS; i++) {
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

/* How long the thread waits before its next SE call, set by the NMI. */
static volatile uint32_t call_delay_cycles;

/* Is the state there, or does it come while this core is in the NMI? */
static bool find_state(void)
{
	if (IS_ENABLED(CONFIG_BENCH_SE_STATE_UNREAD)) {
		/* It cannot come later: the thread that posts stands still. */
		return seen_unread;
	}
	for (int i = 0; i < 2000; i++) {
		struct look l = look_now();

		seen_unread = seen_unread || l.tx != 0U;
		if (wanted(&l)) {
			return true;
		}
	}
	return false;
}

/*
 * After an NMI the interrupted call ends first, and the calls that follow take
 * nearly the same time each. So with fixed delays the next deadline falls at the
 * same few points of a call for ever, which may miss a short state each time. A
 * random delay moves it. 1 ms is longer than one call (0.43 ms on the M55-HE,
 * from se_calls and misses of an earlier run).
 */
static uint32_t random_cycles(void)
{
	static uint32_t x = 0x32733273U;

	x ^= x << 13; /* xorshift32 */
	x ^= x >> 17;
	x ^= x << 5;
	return x % (1000U * CYCLES_PER_US);
}

static void on_wdt_nmi(const struct device *dev, int channel_id)
{
	int ret;

	ARG_UNUSED(channel_id);

	/* First: a second expiry must not restart the chip in our place. */
	(void)wdt_disable(dev);
	seen_unread = TX_REGS->CHANNEL[0].CH_ST != 0U;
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
		state_gone = false;
		(void)attempt();
		if (!state_gone) {
			spin_us(CONFIG_BENCH_RETRY_WAIT_MS * 1000U);
			request_until_restart();
		}
		bench_rec.gone++;
	}

	/* Missed. Let the thread go on and come back at another point. */
	bench_rec.misses++;
	KEPT->gone   = bench_rec.gone;
	KEPT->misses = bench_rec.misses;
	if (bench_rec.misses >= CONFIG_BENCH_MAX_MISSES) {
		marker(PHASE_NOT_TESTED);
		finish(PHASE_NOT_TESTED);
	}
	call_delay_cycles = random_cycles();
	ret               = arm_watchdog(3U);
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
		caller                = k_current_get();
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
			uint32_t delay = call_delay_cycles;

			call_delay_cycles = 0U;
			spin_cycles(delay);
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
	if (IS_ENABLED(CONFIG_BENCH_WDT_CASE_IDLE) || IS_ENABLED(CONFIG_BENCH_REBOOT_CASE_SHELL)) {
		return; /* one is about the WFI, the other needs time for the shell thread */
	}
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

#if !defined(CONFIG_BENCH_MODE_SYS_REBOOT)
/* The watchdog driver calls sys_reboot() for an NMI that is not its own. In the
 * other modes that must not look like a restart by the tested request. */
void sys_arch_reboot(int type)
{
	ARG_UNUSED(type);
	finish(PHASE_STRAY_REBOOT);
}
#endif

int __real_alp_se_soc_reset_try(void);
int __wrap_alp_se_soc_reset_try(void);

/* In R6 every call comes from the SDK's sys_arch_reboot(). It marks the first
 * attempt and, in cases Q and D, takes the place of all of them. In the other
 * modes it changes nothing. */
int __wrap_alp_se_soc_reset_try(void)
{
	int ret;

	if (!IS_ENABLED(CONFIG_BENCH_MODE_SYS_REBOOT)) {
		return __real_alp_se_soc_reset_try();
	}
	if (bench_rec.attempts++ == 0U) {
		const struct look l = look_now();

		KEPT->attempt[0].state = state_bits(&l) | (caller_waits() ? KEPT_WAITING : 0U);
		KEPT->attempts         = 1U;
		barrier_dsync_fence_full();
		put_char('!');
	}
	if (IS_ENABLED(CONFIG_BENCH_REBOOT_CASE_SILENT) || IS_ENABLED(CONFIG_BENCH_REBOOT_CASE_WDT)) {
		spin_us(10000); /* about as long as the answer wait of an attempt */
		return -EAGAIN;
	}
	ret                = __real_alp_se_soc_reset_try();
	bench_rec.last_ret = ret;
	return ret;
}

/* ---- R7: the public watchdog API ---- */

/* Set by open_alp_wdt(): mark the missed deadline before the SDK handles it. */
static bool alp_wdt_opened;

static alp_wdt_t *open_alp_wdt(void)
{
	alp_wdt_t *wdt = alp_wdt_open(&(alp_wdt_config_t){
	    .wdt_id     = 0U,
	    .timeout_ms = CONFIG_BENCH_WDT_TIMEOUT_MS,
	    .on_timeout = ALP_WDT_RESET_SOC,
	});

	if (wdt == NULL) {
		bench_rec.last_ret = (int32_t)alp_last_error();
		printk("FAIL, alp_wdt_open() failed: %d\n", bench_rec.last_ret);
		marker(PHASE_ERROR);
		finish(PHASE_ERROR);
	}
	alp_wdt_opened = true;
	return wdt;
}

static void (*sdk_nmi_handler)(void);

static void nmi_entry(void)
{
	/* The status register wdt_cmsdk_apb checks; 0 is not a missed deadline. */
	if (alp_wdt_opened && sys_read32(DT_REG_ADDR(DT_NODELABEL(wdog0)) + 0x14U) != 0U) {
		const struct look l = look_now();

		KEPT->phase            = PHASE_NMI;
		KEPT->attempt[0].state = state_bits(&l) | (caller_waits() ? KEPT_WAITING : 0U);
		barrier_dsync_fence_full();
		put_char('!');
	}
	sdk_nmi_handler();
}

void __real_z_arm_nmi_set_handler(void (*handler)(void));
void __wrap_z_arm_nmi_set_handler(void (*handler)(void));

void __wrap_z_arm_nmi_set_handler(void (*handler)(void))
{
	sdk_nmi_handler = handler;
	/* Case r is about the SDK's handler, so nothing stands in front of it. */
	__real_z_arm_nmi_set_handler(IS_ENABLED(CONFIG_BENCH_WDT_CASE_NEAR) ? handler : nmi_entry);
}

/* Cases f and o: stay in the fault handler, as a product without its own handler
 * does. Case h: the first fault is a UsageFault; the one here becomes a HardFault,
 * and the next one, in the HardFault handler, locks the core up.
 * R6 case F uses Zephyr's own handler. */
#if !defined(CONFIG_BENCH_REBOOT_CASE_FAULT)
void k_sys_fatal_error_handler(unsigned int reason, const struct arch_esf *esf)
{
	ARG_UNUSED(reason);
	ARG_UNUSED(esf);
	if (IS_ENABLED(CONFIG_BENCH_WDT_CASE_NESTED_FAULT)) {
		KEPT->misses++; /* 2 in the end: UsageFault, HardFault */
		barrier_dsync_fence_full();
		__builtin_trap();
	}
	for (;;) {
	}
}
#endif

/* Case o. A timer function runs on the interrupt stack. */
static __noinline uint32_t eat_stack(uint32_t depth)
{
	volatile uint32_t block[64];

	block[0] = depth;
	if (depth == UINT32_MAX) {
		return 0U;
	}
	return eat_stack(depth + 1U) + block[0];
}

static void overflow(struct k_timer *timer)
{
	ARG_UNUSED(timer);
	bench_rec.alive = eat_stack(0U);
}
static K_TIMER_DEFINE(overflow_timer, overflow, NULL);

static void hog(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	marker(PHASE_ARMED);
	for (;;) {
	}
}

static void se_caller(void *a, void *b, void *c)
{
	static uint8_t rnd[256];

	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	for (;;) {
		bench_rec.se_last_ret = se_service_get_rnd_num(rnd, sizeof(rnd));
		bench_rec.se_calls++;
	}
}

static K_THREAD_STACK_DEFINE(other_stack, 2048);
static struct k_thread other_thread;

static void start_other(k_thread_entry_t entry, int prio)
{
	(void)k_thread_create(&other_thread,
	                      other_stack,
	                      K_THREAD_STACK_SIZEOF(other_stack),
	                      entry,
	                      NULL,
	                      NULL,
	                      NULL,
	                      prio,
	                      0,
	                      K_NO_WAIT);
}

/* ---- R6: who calls sys_reboot() ---- */

/* Not in Kconfig: a dependency of a choice entry on these makes a loop there. */
BUILD_ASSERT(!IS_ENABLED(CONFIG_BENCH_REBOOT_CASE_SHELL) ||
                 (IS_ENABLED(CONFIG_ALP_SDK_CONSOLE_UNSAFE) &&
                  IS_ENABLED(CONFIG_SHELL_BACKEND_SERIAL)),
             "R6 case A: add -D EXTRA_CONF_FILE=shell.conf");
BUILD_ASSERT(!(IS_ENABLED(CONFIG_BENCH_REBOOT_CASE_SILENT) ||
               IS_ENABLED(CONFIG_BENCH_REBOOT_CASE_WDT)) ||
                 (IS_ENABLED(CONFIG_LOG_MODE_DEFERRED) && IS_ENABLED(CONFIG_LOG_BACKEND_UART)),
             "R6 cases Q and D: add -D EXTRA_CONF_FILE=deferred_log.conf");
BUILD_ASSERT(!IS_ENABLED(CONFIG_BENCH_REBOOT_CASE_WDT) ||
                 !IS_ENABLED(CONFIG_ALP_SDK_ALIF_SE_SOC_RESET),
             "R6 case D: add -D CONFIG_ALP_SDK_ALIF_SE_SOC_RESET=n");

/* Case e. This thread has the higher priority, so the caller stands still while it
 * looks. The random pause makes it look at another point of a call each time. */
static void reboot_during_se_call(void)
{
	caller = &other_thread;
	start_other(se_caller, K_LOWEST_APPLICATION_THREAD_PRIO - 1);
	while (bench_rec.misses < CONFIG_BENCH_MAX_MISSES) {
		unsigned int key;

		k_usleep(100 + (int32_t)(random_cycles() / CYCLES_PER_US));
		key = irq_lock();
		/* The first call only synchronises with the SE. */
		if (bench_rec.se_calls > 0U && caller_waits()) {
			sys_reboot(SYS_REBOOT_WARM);
		}
		irq_unlock(key);
		KEPT->misses = ++bench_rec.misses;
	}
	marker(PHASE_NOT_TESTED);
	finish(PHASE_NOT_TESTED);
}

static FUNC_NORETURN void run_sys_reboot(void)
{
	if (IS_ENABLED(CONFIG_BENCH_REBOOT_CASE_SHELL)) {
		k_msleep(100); /* the shell thread starts and prints its prompt */
		marker(PHASE_SYS_REBOOT);
		bench_rec.last_ret = shell_execute_cmd(shell_backend_uart_get_ptr(), "alp reboot");
		marker(PHASE_ERROR);
		finish(PHASE_ERROR);
	}
	if (IS_ENABLED(CONFIG_BENCH_REBOOT_CASE_WDT)) {
		(void)open_alp_wdt();
	}
	marker(PHASE_SYS_REBOOT);
	if (IS_ENABLED(CONFIG_BENCH_REBOOT_CASE_FAULT)) {
		__builtin_trap();
	}
	if (IS_ENABLED(CONFIG_BENCH_REBOOT_CASE_SE_CALL)) {
		reboot_during_se_call();
	}
	sys_reboot(IS_ENABLED(CONFIG_BENCH_REBOOT_CASE_COLD) ? SYS_REBOOT_COLD : SYS_REBOOT_WARM);
}

/* Case r. On the M55-HE a feed that starts up to 88 cycles before the deadline can
 * come too late, on the M55-HP up to 84 (docs/bench/aen-wdt-expiry.md). 5 us is
 * 800 cycles on the M55-HE and 2000 on the M55-HP. */
#define NEAR_FEEDS  6000U
#define NEAR_MIN_US 5U
#define NEAR_MAX_US 50U

static void feed_near_the_deadline(alp_wdt_t *wdt)
{
	const uintptr_t value = DT_REG_ADDR(DT_NODELABEL(wdog0)) + 0x04U;

	for (uint32_t i = 0; i < NEAR_FEEDS; i++) {
		const uint32_t     left = NEAR_MIN_US * CYCLES_PER_US +
		                          random_cycles() % ((NEAR_MAX_US - NEAR_MIN_US) * CYCLES_PER_US);
		const unsigned int key  = irq_lock(); /* no other interrupt before the feed */

		KEPT->gone   = left;
		KEPT->misses = i + 1U;
		barrier_dsync_fence_full();
		while (sys_read32(value) > left) {
		}
		(void)alp_wdt_feed(wdt);
		irq_unlock(key);
	}
}

static FUNC_NORETURN void run_alp_wdt(void)
{
	const uint32_t pause_ms = CONFIG_BENCH_WDT_TIMEOUT_MS / 4;
	alp_wdt_t     *wdt      = open_alp_wdt();

	/* Some periods with feeds: no restart. */
	for (int i = 0; i < 4 * CONFIG_BENCH_FEED_PERIODS; i++) {
		(void)alp_wdt_feed(wdt);
		k_msleep(pause_ms);
	}

	if (IS_ENABLED(CONFIG_BENCH_WDT_CASE_PRIORITY)) {
		/* Preempts this thread at once. */
		(void)alp_wdt_feed(wdt);
		start_other(hog, K_HIGHEST_APPLICATION_THREAD_PRIO);
		for (;;) {
			(void)alp_wdt_feed(wdt);
			k_msleep(pause_ms);
		}
	}

	marker(PHASE_ARMED);
	(void)alp_wdt_feed(wdt); /* the last one, but not in case r */
	if (IS_ENABLED(CONFIG_BENCH_WDT_CASE_NEAR)) {
		feed_near_the_deadline(wdt);
		marker(PHASE_FEEDS_END);
		(void)alp_wdt_feed(wdt);
	}
	if (IS_ENABLED(CONFIG_BENCH_WDT_CASE_SE_CALL)) {
		caller = &other_thread;
		start_other(se_caller, K_LOWEST_APPLICATION_THREAD_PRIO - 1);
		k_sleep(K_FOREVER);
	}
	if (IS_ENABLED(CONFIG_BENCH_WDT_CASE_IDLE)) {
		SysTick->CTRL = 0U; /* the tick could wake the core */
		k_sleep(K_FOREVER); /* no thread is left */
	}
	if (IS_ENABLED(CONFIG_BENCH_WDT_CASE_STACK)) {
		k_timer_start(&overflow_timer, K_MSEC(10), K_NO_WAIT);
	}
	if (IS_ENABLED(CONFIG_BENCH_WDT_CASE_FAULT) || IS_ENABLED(CONFIG_BENCH_WDT_CASE_NESTED_FAULT)) {
		__builtin_trap();
	}
	if (IS_ENABLED(CONFIG_BENCH_WDT_CASE_LOCKED)) {
		(void)irq_lock();
	}
	for (;;) {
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
	return IS_ENABLED(CONFIG_BENCH_MODE_THREAD)             ? 'T'
	       : IS_ENABLED(CONFIG_BENCH_MODE_NMI_CONTROL)      ? 'C'
	       : IS_ENABLED(CONFIG_BENCH_MODE_NMI_BUSY)         ? 'B'
	       : IS_ENABLED(CONFIG_BENCH_MODE_NMI_LOCKED)       ? 'L'
	       : IS_ENABLED(CONFIG_BENCH_SE_STATE_UNREAD)       ? 'a'
	       : IS_ENABLED(CONFIG_BENCH_SE_STATE_NO_ANSWER)    ? 'b'
	       : IS_ENABLED(CONFIG_BENCH_SE_STATE_ANSWER)       ? 'c'
	       : IS_ENABLED(CONFIG_BENCH_SE_STATE_ACCESS_ONLY)  ? 'd'
	       : IS_ENABLED(CONFIG_BENCH_MODE_EAGAIN)           ? 'G'
	       : IS_ENABLED(CONFIG_BENCH_REBOOT_CASE_COLD)      ? 'R'
	       : IS_ENABLED(CONFIG_BENCH_REBOOT_CASE_WARM)      ? 'm'
	       : IS_ENABLED(CONFIG_BENCH_REBOOT_CASE_SE_CALL)   ? 'e'
	       : IS_ENABLED(CONFIG_BENCH_REBOOT_CASE_FAULT)     ? 'F'
	       : IS_ENABLED(CONFIG_BENCH_REBOOT_CASE_SHELL)     ? 'A'
	       : IS_ENABLED(CONFIG_BENCH_REBOOT_CASE_SILENT)    ? 'Q'
	       : IS_ENABLED(CONFIG_BENCH_REBOOT_CASE_WDT)       ? 'D'
	       : IS_ENABLED(CONFIG_BENCH_REBOOT_CASE_CONTROL)   ? 'K'
	       : IS_ENABLED(CONFIG_BENCH_WDT_CASE_LOOP)         ? 'l'
	       : IS_ENABLED(CONFIG_BENCH_WDT_CASE_LOCKED)       ? 'i'
	       : IS_ENABLED(CONFIG_BENCH_WDT_CASE_PRIORITY)     ? 'p'
	       : IS_ENABLED(CONFIG_BENCH_WDT_CASE_SE_CALL)      ? 's'
	       : IS_ENABLED(CONFIG_BENCH_WDT_CASE_FAULT)        ? 'f'
	       : IS_ENABLED(CONFIG_BENCH_WDT_CASE_NESTED_FAULT) ? 'h'
	       : IS_ENABLED(CONFIG_BENCH_WDT_CASE_STACK)        ? 'o'
	       : IS_ENABLED(CONFIG_BENCH_WDT_CASE_IDLE)         ? 'w'
	       : IS_ENABLED(CONFIG_BENCH_WDT_CASE_NEAR)         ? 'r'
	       : IS_ENABLED(CONFIG_BENCH_MODE_PARTNER)          ? 'X'
	                                                        : 'S';
}

int main(void)
{
	bench_rec.magic = BENCH_MAGIC;
	bench_rec.mode  = (uint32_t)mode_letter();
	bench_rec.dhcsr = DCB->DHCSR;
	read_cause();
	if (IS_ENABLED(CONFIG_BENCH_MODE_PARTNER)) {
		/* The UART and the kept record belong to the other core. */
		se_caller(NULL, NULL, NULL);
	}
	kept_start();
	printk("aen_se_soc_reset on %s, mode %c, bench_rec at %p\n",
	       CONFIG_BOARD_TARGET,
	       mode_letter(),
	       (void *)&bench_rec);
	print_cause();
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
		run_sys_reboot();
	} else if (IS_ENABLED(CONFIG_BENCH_MODE_ALP_WDT)) {
		run_alp_wdt();
	} else {
		run_nmi();
	}
	return 0;
}
