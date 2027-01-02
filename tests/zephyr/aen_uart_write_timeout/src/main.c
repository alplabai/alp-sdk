/*
 * Copyright (c) 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Board test of alp_uart_write_timeout() on an E1M-AEN803, M55-HE (#3247).
 *
 * The transmitter has to get stuck, without a wire: UART3 runs with RTS/CTS,
 * and the CTS pad (P5_4, E1M AB2) follows its own pull resistor.  Pull-up =
 * CTS high = the UART must not send; pull-down = CTS low = it may.
 *
 * alp_uart_write() is not used anywhere here: on a stuck line it never
 * returns and keeps interrupts locked.
 *
 * Steps and expected output: docs/bench/aen-uart-write-timeout.md.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/devicetree.h>
#include <zephyr/drivers/pinctrl.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/sys_io.h>
#include <zephyr/sys/util.h>

#include <alp/e1m_pinout.h>
#include <alp/peripheral.h>

#define UART_NODE DT_ALIAS(alp_uart1)

/* The conditions that make this program safe on a board. */
BUILD_ASSERT(DT_SAME_NODE(UART_NODE, DT_NODELABEL(uart3)), "UART5 is not ours");
BUILD_ASSERT(!DT_NODE_HAS_STATUS(DT_NODELABEL(uart5), okay), "its driver would set up UART5");
BUILD_ASSERT(DT_NUM_INST_STATUS_OKAY(ns16550) == 1, "UART3 must be the only UART");
BUILD_ASSERT(!DT_NODE_HAS_PROP(UART_NODE, pinctrl_0), "RTS would go to CAN_STBY");
BUILD_ASSERT(DT_SAME_NODE(DT_CHOSEN(zephyr_flash), DT_NODELABEL(itcm)), "code must be in ITCM");
BUILD_ASSERT(DT_SAME_NODE(DT_CHOSEN(zephyr_sram), DT_NODELABEL(dtcm)), "data must be in DTCM");
BUILD_ASSERT(!IS_ENABLED(CONFIG_ALP_SDK_SOM_POWER), "the SoM power layer sets pads at boot");
BUILD_ASSERT(!IS_ENABLED(CONFIG_UART_CONSOLE), "UART5 is not ours");

/* UART3 registers (reg-shift 2). */
#define UART_MCR (DT_REG_ADDR(UART_NODE) + 0x10u)
#define UART_MSR (DT_REG_ADDR(UART_NODE) + 0x18u)
#define UART_TFL (DT_REG_ADDR(UART_NODE) + 0x80u) /* bytes in the TX FIFO */
#define MCR_RTS  0x02u
#define MCR_LOOP 0x10u
#define MCR_AFCE 0x20u
#define MSR_CTS  0x10u /* 1 = CTS low = may send */

/* One register per pad, as in Zephyr's pinctrl_alif.c; bits 0..2 = function, 0 = GPIO. */
#define CTS_PORT 5u
#define CTS_PIN  4u
#define CTS_PAD_REG \
	(DT_REG_ADDR_BY_NAME(DT_NODELABEL(pinctrl), pinctrl) + CTS_PORT * 32u + CTS_PIN * 4u)
#define CTS_GPIO_DDR (DT_REG_ADDR(DT_NODELABEL(gpio5)) + 0x04u) /* 1 = output */

#define FIFO_DEPTH 32u
#define BIG_LEN    4096u

PINCTRL_DT_STATE_PINS_DEFINE(DT_PATH(zephyr_user), cts_block);
PINCTRL_DT_STATE_PINS_DEFINE(DT_PATH(zephyr_user), cts_release);

static uint8_t tx[BIG_LEN];

/* ---- Results ---- */

static unsigned int n_pass;
static unsigned int n_fail;
static unsigned int n_not_tested;
static bool         case_ok;

static void check(bool good, const char *what)
{
	printk("  %s: %s\n", good ? "ok  " : "FAIL", what);
	if (!good) case_ok = false;
}

static void begin(const char *name)
{
	printk("CASE %s\n", name);
	case_ok = true;
}

static void end(void)
{
	printk("%s\n", case_ok ? "PASS" : "FAIL");
	if (case_ok) {
		n_pass++;
	} else {
		n_fail++;
	}
}

static void not_tested(const char *why)
{
	printk("NOT TESTED: %s\n", why);
	n_not_tested++;
}

/* ---- Helpers ---- */

static void cts(bool may_send)
{
	if (may_send) {
		(void)pinctrl_configure_pins(cts_release_pins, ARRAY_SIZE(cts_release_pins), 0u);
	} else {
		(void)pinctrl_configure_pins(cts_block_pins, ARRAY_SIZE(cts_block_pins), 0u);
	}
	k_msleep(2);
}

static bool cts_seen(void)
{
	return (sys_read32(UART_MSR) & MSR_CTS) != 0u;
}

static uint32_t tfl(void)
{
	return sys_read32(UART_TFL) & 0x3Fu;
}

static bool fifo_drains(void)
{
	for (int i = 0; i < 50 && tfl() != 0u; i++) {
		k_msleep(1);
	}
	return tfl() == 0u;
}

static alp_uart_t *open_uart(uint32_t baud)
{
	alp_uart_config_t cfg = ALP_UART_CONFIG_DEFAULT(ALP_E1M_UART1);

	cfg.baudrate     = baud;
	cfg.flow_control = ALP_UART_FLOW_RTS_CTS;

	alp_uart_t *port = alp_uart_open(&cfg);

	if (port == NULL) printk("  open failed: %s\n", alp_status_name(alp_last_error()));
	return port;
}

struct write_result {
	alp_status_t rc;
	size_t       written;
	uint32_t     us;
};

static struct write_result timed_write(alp_uart_t *port, const uint8_t *d, size_t len, uint32_t ms)
{
	struct write_result r;
	const uint32_t      t0 = k_cycle_get_32();

	r.rc = alp_uart_write_timeout(port, d, len, &r.written, ms);
	r.us = k_cyc_to_us_floor32(k_cycle_get_32() - t0);
	printk("  write_timeout(%u bytes, %u ms): %s, written %u, %u us\n",
	       (unsigned int)len,
	       ms,
	       alp_status_name(r.rc),
	       (unsigned int)r.written,
	       r.us);
	return r;
}

/* Counts while the writer sleeps; it cannot if interrupts are locked. */
static volatile uint32_t timer_ticks;

static void on_timer(struct k_timer *t)
{
	ARG_UNUSED(t);
	timer_ticks++;
}

static K_TIMER_DEFINE(ms_timer, on_timer, NULL);

/* Lowest priority: gets the CPU time that nobody else needs. */
static volatile uint32_t spins;

static void spinner(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	for (;;) {
		spins++;
	}
}

K_THREAD_DEFINE(spinner_thread,
                512,
                spinner,
                NULL,
                NULL,
                NULL,
                K_LOWEST_APPLICATION_THREAD_PRIO,
                0,
                0);

/* ---- Cases; each one gets an open port and leaves it open, CTS released ---- */

static void case_timeout_and_resume(alp_uart_t *port)
{
	const size_t len = 256u;

	begin("timeout on a stuck line, then resume");
	cts(false);

	const uint32_t      ticks0 = timer_ticks;
	struct write_result r      = timed_write(port, tx, len, 100u);
	const uint32_t      ticks  = timer_ticks - ticks0;
	const size_t        first  = r.written;

	printk("  TFL %u, the 1 ms timer ran %u times\n", tfl(), ticks);
	check(r.rc == ALP_ERR_TIMEOUT, "ALP_ERR_TIMEOUT");
	check(r.us >= 100000u && r.us <= 105000u, "after 100 ms");
	check(first == FIFO_DEPTH, "32 bytes accepted");
	check(tfl() == FIFO_DEPTH, "all of them still in the FIFO");
	check(ticks >= 95u && ticks <= 106u, "interrupts ran during the wait");

	r = timed_write(port, tx + first, len - first, 0u);
	check(r.rc == ALP_ERR_TIMEOUT && r.written == 0u, "timeout 0 on a full FIFO: nothing accepted");
	check(r.us < 1000u, "and no wait");

	cts(true);
	check(fifo_drains(), "TFL is 0 after the release");
	r = timed_write(port, tx + first, len - first, 1000u);
	check(r.rc == ALP_OK && r.written == len - first, "the rest is accepted");
	check(fifo_drains(), "TFL is 0 at the end");
	end();
}

/* Empties the receiver, line errors included. */
static bool rx_drain(alp_uart_t *port)
{
	for (int i = 0; i < 200; i++) {
		uint8_t b;

		if (alp_uart_read(port, &b, 1u, 0u) == ALP_ERR_TIMEOUT) return true;
	}
	return false;
}

/*
 * Do the bytes arrive once and in order across a timeout?  With MCR.LOOP the
 * UART receives what it sends, and its CTS is then MCR.RTS instead of the pad.
 */
static void case_data(alp_uart_t *port)
{
	enum { LEN = FIFO_DEPTH + 8 };
	static uint8_t rx[LEN];
	const uint32_t mcr = sys_read32(UART_MCR);

	begin("data across a timeout (internal loopback)");
	sys_write32((mcr & ~MCR_RTS) | MCR_LOOP, UART_MCR);
	k_msleep(1);
	const bool          drained = rx_drain(port);
	const bool          held    = !cts_seen();
	struct write_result r       = timed_write(port, tx, LEN, 20u);

	if (!drained || !held || r.rc == ALP_OK) {
		sys_write32(mcr, UART_MCR);
		(void)fifo_drains();
		not_tested("MCR.RTS does not hold the transmitter in loopback");
		return;
	}
	check(r.rc == ALP_ERR_TIMEOUT && r.written == FIFO_DEPTH, "32 of 40 accepted");
	sys_write32(mcr | MCR_LOOP | MCR_RTS, UART_MCR);
	alp_status_t rc = alp_uart_read(port, rx, r.written, 100u);
	check(rc == ALP_OK, "the first 32 come back");

	const size_t rest = LEN - r.written;

	rc = timed_write(port, tx + r.written, rest, 100u).rc;
	check(rc == ALP_OK, "the rest is accepted");
	rc = alp_uart_read(port, rx + r.written, rest, 100u);
	check(rc == ALP_OK, "the rest comes back");
	check(memcmp(rx, tx, LEN) == 0, "no byte lost, repeated or out of order");
	check(rx_drain(port), "and none left over");
	sys_write32(mcr, UART_MCR);
	end();
}

static K_THREAD_STACK_DEFINE(writer_stack, 2048);
static K_THREAD_STACK_DEFINE(closer_stack, 2048);
static struct k_thread     writer_thread;
static struct k_thread     closer_thread;
static struct write_result writer_result;
static volatile uint32_t   close_us;

static void writer(void *port, void *b, void *c)
{
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	/* No printk here: it would mix with the lines of main. */
	writer_result.rc = alp_uart_write_timeout(port, tx, 256u, &writer_result.written, UINT32_MAX);
}

static void closer(void *port, void *b, void *c)
{
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	const uint32_t t0 = k_cycle_get_32();

	alp_uart_close(port);
	close_us = k_cyc_to_us_floor32(k_cycle_get_32() - t0);
}

/* Closes the port; returns the one opened after it (NULL: stop). */
static alp_uart_t *case_close(alp_uart_t *port, uint32_t baud)
{
	begin("close during an endless write, then reopen");
	cts(false);
	writer_result = (struct write_result){ .rc = ALP_OK, .written = SIZE_MAX };
	k_thread_create(&writer_thread,
	                writer_stack,
	                K_THREAD_STACK_SIZEOF(writer_stack),
	                writer,
	                port,
	                NULL,
	                NULL,
	                K_PRIO_PREEMPT(1),
	                0,
	                K_NO_WAIT);
	k_msleep(200);
	check(k_thread_join(&writer_thread, K_NO_WAIT) == -EBUSY, "still waiting after 200 ms");

	k_thread_create(&closer_thread,
	                closer_stack,
	                K_THREAD_STACK_SIZEOF(closer_stack),
	                closer,
	                port,
	                NULL,
	                NULL,
	                K_PRIO_PREEMPT(1),
	                0,
	                K_NO_WAIT);
	if (k_thread_join(&closer_thread, K_SECONDS(2)) != 0) {
		check(false, "close() returns");
		cts(true); /* lets the writer finish, and with it the close */
		if (k_thread_join(&closer_thread, K_SECONDS(2)) != 0) {
			end();
			return NULL;
		}
	}
	check(k_thread_join(&writer_thread, K_SECONDS(2)) == 0, "the write returns");
	printk("  close took %u us; the write: %s, written %u\n",
	       close_us,
	       alp_status_name(writer_result.rc),
	       (unsigned int)writer_result.written);
	check(close_us < 10000u, "close within 10 ms");
	check(writer_result.rc == ALP_ERR_NOT_READY, "the write says ALP_ERR_NOT_READY");
	check(writer_result.written == FIFO_DEPTH, "with the right count");

	/* CTS is still high, and the 32 bytes were still in the FIFO. */
	port = open_uart(baud);
	check(port != NULL, "the port opens again");
	if (port != NULL) {
		check(tfl() == 0u, "with an empty FIFO");
		cts(true);
		check(timed_write(port, tx, 64u, 100u).rc == ALP_OK, "and sends");
		check(fifo_drains(), "TFL is 0 at the end");
	}
	end();
	return port;
}

/* 4 KiB on a free line.  Without `judge` the figures are only printed. */
static void case_throughput(alp_uart_t *port, uint32_t baud, bool judge)
{
	/* 8N1: 10 bits per byte. */
	const uint32_t wire_us = (uint32_t)((uint64_t)BIG_LEN * 10u * 1000000u / baud);

	if (judge) {
		begin("4 KiB on a free line");
	} else {
		printk("INFO 4 KiB at %u baud, not judged\n", baud);
	}

	/* How fast the spinner counts with the whole CPU. */
	uint32_t s0 = spins;
	uint32_t c0 = k_cycle_get_32();

	k_msleep(200);
	const uint32_t idle_spins  = spins - s0;
	const uint32_t idle_cycles = k_cycle_get_32() - c0;

	s0                              = spins;
	c0                              = k_cycle_get_32();
	size_t             written      = 0;
	const alp_status_t rc           = alp_uart_write_timeout(port, tx, BIG_LEN, &written, 2000u);
	const uint32_t     cycles       = k_cycle_get_32() - c0;
	const uint32_t     busy_spins   = spins - s0;
	const uint32_t     us           = k_cyc_to_us_floor32(cycles);
	uint32_t           free_permill = 0u;

	if (idle_spins != 0u && cycles != 0u) {
		free_permill = (uint32_t)((uint64_t)busy_spins * idle_cycles / idle_spins * 1000u / cycles);
	}
	printk("  %u baud: %s, written %u, %u us (wire time %u us), free CPU %u of 1000\n",
	       baud,
	       alp_status_name(rc),
	       (unsigned int)written,
	       us,
	       wire_us,
	       free_permill);
	(void)fifo_drains();
	if (judge) {
		check(rc == ALP_OK && written == BIG_LEN, "all bytes accepted");
		/* The last FIFO content is still on its way when the call returns. */
		check(us > wire_us * 97u / 100u && us < wire_us * 105u / 100u, "at line rate");
		check(free_permill >= 500u, "at least half of the CPU is free");
		end();
	}
}

/* ---- */

static bool pad_is_free(uint32_t *saved)
{
	const bool out = (sys_read32(CTS_GPIO_DDR) & BIT(CTS_PIN)) != 0u;

	*saved = sys_read32(CTS_PAD_REG);
	printk("P5_4: pad register 0x%08x, %s\n", *saved, out ? "output" : "input");
	return (*saved & 0x7u) == 0u && !out;
}

static void run(void)
{
	alp_uart_t *port = open_uart(115200u);

	if (port == NULL) {
		n_fail++;
		return;
	}
	cts(false);
	const bool blocked = !cts_seen();
	printk("pull-up:   MSR.CTS %u, TFL %u\n", !blocked, tfl());
	cts(true);
	const bool released = cts_seen();
	printk("pull-down: MSR.CTS %u, TFL %u, MCR 0x%02x\n", released, tfl(), sys_read32(UART_MCR));
	if (!blocked || !released) {
		not_tested("CTS does not follow the pull, so something else holds the pad");
		alp_uart_close(port);
		return;
	}

	begin("the port reports the capability");
	const alp_capabilities_t *caps = alp_uart_capabilities(port);
	check((caps->flags & ALP_INSTANCE_CAP_REPORTED) != 0u &&
	          (caps->class_flags & ALP_UART_CAP_WRITE_TIMEOUT) != 0u,
	      "ALP_UART_CAP_WRITE_TIMEOUT");
	check((sys_read32(UART_MCR) & MCR_AFCE) != 0u, "MCR.AFCE is on");
	end();

	case_timeout_and_resume(port);
	case_data(port);
	port = case_close(port, 115200u);
	if (port == NULL) return;
	case_throughput(port, 115200u, true);
	alp_uart_close(port);

	port = open_uart(921600u);
	if (port == NULL) {
		n_fail++;
		return;
	}
	case_throughput(port, 921600u, false);
	alp_uart_close(port);
}

int main(void)
{
	uint32_t saved_pad;

	printk("aen_uart_write_timeout (#3247), %u ticks per second\n", CONFIG_SYS_CLOCK_TICKS_PER_SEC);
	for (size_t i = 0; i < sizeof(tx); i++) {
		tx[i] = (uint8_t)(i * 7u + (i >> 8) + 1u);
	}
	k_timer_start(&ms_timer, K_MSEC(1), K_MSEC(1));

	if (pad_is_free(&saved_pad)) {
		run();
		sys_write32(saved_pad, CTS_PAD_REG);
	} else {
		not_tested("P5_4 is in use");
	}

	/* Every start must end in this one line. */
	printk("RESULT %s: %u passed, %u failed, %u not tested\n",
	       n_fail != 0u                           ? "FAIL"
	       : (n_not_tested != 0u || n_pass == 0u) ? "NOT TESTED"
	                                              : "PASS",
	       n_pass,
	       n_fail,
	       n_not_tested);

	/* Stay busy: an idle M55 lets the Secure Enclave power down the debug
	 * port, and the RAM console could then not be read over SWD
	 * (docs/debugging-aen.md section 4). */
	for (;;) {
		k_busy_wait(1000);
	}
	return 0;
}
