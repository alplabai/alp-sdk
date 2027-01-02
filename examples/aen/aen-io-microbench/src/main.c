/*
 * Copyright (c) 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * aen-io-microbench -- how long do 4 KiB of UART, SPI and I2C traffic take on
 * the E1M-AEN803 (Alif Ensemble E8) M55-HE, and how much CPU is left over?
 * Part of the #3205 benchmark suite.
 *
 * WHAT IT DOES
 *   uart_tx_4k   alp_uart_write() of 4 KiB on uart3, internal loopback
 *   spi_xfer_4k  a 4 KiB full-duplex transfer on spi0, internal loopback
 *   i2c_read_4k  a 4 KiB READ of the on-module 24C128 EEPROM on i2c2
 *
 * THE EEPROM IS NEVER WRITTEN.  It holds the module manifest.  The only bytes
 * this app sends to it are the two-byte read address, followed by a repeated
 * START and the read.
 *
 * NO EXTERNAL WIRE, NO PAD.  UART and SPI loop back inside the controller and
 * the overlay muxes no pad to either of them.
 *
 * HOW "CPU LEFT OVER" IS MEASURED
 *   A counter thread at the lowest application priority increments a variable
 *   as fast as it can.  It runs only while the main thread is blocked.  First
 *   its rate is calibrated while main sleeps (the whole CPU is free); then,
 *   during each transfer, the count it reached is compared with that rate:
 *
 *       free = counts during the transfer / (idle rate * transfer time)
 *
 *   A driver that polls a status flag leaves about 0; a driver that sleeps
 *   until an interrupt leaves nearly everything.  The figure is in permille
 *   (1000 = all of the CPU) and includes the cost of the interrupts and
 *   context switches the transfer causes.  The `cpu_control` line runs the
 *   same method over a plain sleep, so you can see it read about 1000.
 *
 * OUTPUT, one line per result (RAM console):
 *
 *   BENCH name=<id> n=<bytes> min=<cyc> med=<cyc> us=<min, microseconds>
 *         Bps=<bytes per second at min> cpu_free_pm=<permille>
 *         sum=0x<8 hex> ok=<0|1> tok=<0|1>
 *
 *   ok  -- the data is right (every call succeeded and the bytes match)
 *   tok -- the time is plausible for the bus clock stated in BENCH-CFG
 *
 * The run ends with one `RESULT PASS` or `RESULT FAIL` line.  PASS needs
 * ok=1 and tok=1 on every line: a time that contradicts the stated bus clock
 * means the number does not describe what its label says.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>

#include <alp/e1m_pinout.h>
#include <alp/peripheral.h>

#define XFER_LEN 4096u
#define RUNS     5 /* timed runs per transfer; odd, so the median is a sample */

#define UART_BAUD 115200u
/* 8N1 is 10 bits on the wire per byte. */
#define UART_WIRE_US ((uint32_t)((uint64_t)XFER_LEN * 10u * 1000000u / UART_BAUD))
/* Bytes the check pass sends before it reads them back.  It must fit in the
 * RX FIFO, whose depth this app does not rely on beyond a 16550's 16. */
#define UART_CHUNK 8u

#define SPI_NODE DT_NODELABEL(spi0)
#define SPI_HZ   10000000u
/* DWC_ssi baud-rate divider register: SCLK = input clock / BAUDR. */
#define SPI_BAUDR_OFF 0x14u

#define EEPROM_ADDR 0x50u
#define I2C_HZ      100000u
/* 9 clocks per byte on the wire (8 data bits and the ACK). */
#define I2C_WIRE_BPS (I2C_HZ / 9u)

static uint8_t tx_buf[XFER_LEN];
static uint8_t rx_buf[XFER_LEN];

static unsigned int n_results;
static unsigned int n_fails; /* lines with ok=0 or tok=0, and setup failures */

/* ------------------------------------------------------------------------ */
/* CPU-left-over measurement                                                */
/* ------------------------------------------------------------------------ */

static volatile uint32_t spin_count;

static void spin_entry(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	for (;;) {
		spin_count++;
	}
}

K_THREAD_DEFINE(spinner, 512, spin_entry, NULL, NULL, NULL, K_LOWEST_APPLICATION_THREAD_PRIO, 0, 0);

/* The idle-CPU calibration: `cal_count` counts in `cal_cycles` cycles. */
static uint32_t cal_count;
static uint32_t cal_cycles;

static void calibrate(void)
{
	const uint32_t c0 = spin_count;
	const uint32_t t0 = k_cycle_get_32();

	k_msleep(200);
	cal_cycles = k_cycle_get_32() - t0;
	cal_count  = spin_count - c0;
}

static uint32_t free_permille(uint64_t counts, uint64_t cycles)
{
	if (cal_count == 0u || cycles == 0u) {
		return 0u;
	}
	return (uint32_t)(counts * cal_cycles * 1000u / (cycles * cal_count));
}

/* ------------------------------------------------------------------------ */
/* Timing and reporting                                                     */
/* ------------------------------------------------------------------------ */

/* Cycle and spinner counts of the timed runs of one transfer.  The kernel
 * cycle counter is used, not the DWT: it needs no debug-block enable, which a
 * debugger detach can clear.  It wraps after 2^32 cycles (26 s at 160 MHz),
 * far longer than any run here. */
struct timing {
	uint32_t cyc[RUNS];
	uint64_t counts;
	uint64_t cycles;
	uint32_t t0;
	uint32_t c0;
};

static void timing_start(struct timing *t)
{
	t->c0 = spin_count;
	t->t0 = k_cycle_get_32();
}

static void timing_stop(struct timing *t, int run)
{
	const uint32_t dt = k_cycle_get_32() - t->t0;

	t->counts += spin_count - t->c0;
	t->cycles += dt;

	/* Insert into the sorted array, so cyc[0] is the minimum. */
	int i = run;

	while (i > 0 && t->cyc[i - 1] > dt) {
		t->cyc[i] = t->cyc[i - 1];
		i--;
	}
	t->cyc[i] = dt;
}

static uint32_t min_us(const struct timing *t)
{
	return (uint32_t)((uint64_t)t->cyc[0] * 1000000u / sys_clock_hw_cycles_per_sec());
}

static uint32_t bytes_per_s(const struct timing *t)
{
	if (t->cyc[0] == 0u) {
		return 0u;
	}
	return (uint32_t)((uint64_t)XFER_LEN * sys_clock_hw_cycles_per_sec() / t->cyc[0]);
}

static void report(const char *name, const struct timing *t, const uint8_t *data, bool ok, bool tok)
{
	/* FNV-1a, to compare the received data between builds and runs. */
	uint32_t sum = 0x811C9DC5u;

	for (size_t i = 0; i < XFER_LEN; i++) {
		sum = (sum ^ data[i]) * 0x01000193u;
	}

	printk("BENCH name=%s n=%u min=%u med=%u us=%u Bps=%u cpu_free_pm=%u sum=0x%08x "
	       "ok=%d tok=%d\n",
	       name,
	       XFER_LEN,
	       t->cyc[0],
	       t->cyc[RUNS / 2],
	       min_us(t),
	       bytes_per_s(t),
	       free_permille(t->counts, t->cycles),
	       sum,
	       ok ? 1 : 0,
	       tok ? 1 : 0);

	n_results++;
	if (!ok || !tok) {
		n_fails++;
	}
}

static void setup_fail(const char *what, int code)
{
	printk("BENCH-ERR %s code=%d\n", what, code);
	n_fails++;
}

/* The same bytes in every build: a xorshift32 stream with a fixed seed. */
static void fill_tx(void)
{
	uint32_t x = 0x12345678u;

	for (size_t i = 0; i < XFER_LEN; i++) {
		x ^= x << 13;
		x ^= x >> 17;
		x ^= x << 5;
		tx_buf[i] = (uint8_t)x;
	}
}

/* Put something in rx_buf that cannot match `expect`, so a transfer that
 * stores nothing fails the comparison. */
static void poison_rx(const uint8_t *expect)
{
	for (size_t i = 0; i < XFER_LEN; i++) {
		rx_buf[i] = (uint8_t)~expect[i];
	}
}

/* ------------------------------------------------------------------------ */
/* UART                                                                     */
/* ------------------------------------------------------------------------ */

/* Empty the RX path: the FIFO contents and a latched overrun.  Returns true
 * once a non-blocking read finds nothing. */
static bool uart_drain(alp_uart_t *port)
{
	/* Let the bytes still on the wire arrive first. */
	k_msleep(5);

	for (int i = 0; i < 1000; i++) {
		uint8_t byte;

		if (alp_uart_read(port, &byte, 1u, 0u) == ALP_ERR_TIMEOUT) {
			return true;
		}
	}
	return false;
}

/*
 * The data check, untimed: send a few bytes, read them back, repeat.  It is
 * separate from the timed pass because alp_uart_write() does not read, so a
 * 4 KiB burst overruns the RX FIFO, and a reader thread or RX interrupt that
 * kept up would take CPU time away from the figure being measured.
 */
static bool uart_check_data(alp_uart_t *port)
{
	poison_rx(tx_buf);
	if (!uart_drain(port)) {
		return false;
	}

	for (size_t off = 0; off < XFER_LEN; off += UART_CHUNK) {
		if (alp_uart_write(port, &tx_buf[off], UART_CHUNK) != ALP_OK) {
			return false;
		}

		alp_status_t rc = alp_uart_read(port, &rx_buf[off], UART_CHUNK, 100u);

		if (rc != ALP_OK) {
			setup_fail("uart-read", (int)rc);
			return false;
		}
	}
	return memcmp(rx_buf, tx_buf, XFER_LEN) == 0;
}

static void bench_uart(void)
{
	alp_uart_config_t cfg = ALP_UART_CONFIG_DEFAULT(ALP_E1M_UART1);

	cfg.baudrate = UART_BAUD;

	alp_uart_t *port = alp_uart_open(&cfg);

	if (port == NULL) {
		setup_fail("uart-open", (int)alp_last_error());
		return;
	}

	bool          ok = uart_check_data(port);
	struct timing t  = { 0 };

	for (int r = 0; r < RUNS; r++) {
		ok = uart_drain(port) && ok;

		timing_start(&t);
		alp_status_t rc = alp_uart_write(port, tx_buf, XFER_LEN);
		timing_stop(&t, r);

		ok = ok && (rc == ALP_OK);
	}
	(void)uart_drain(port);

	/* The write returns with up to a byte or two still on the wire, so the
	 * window is a little wider below than the wire time. */
	const uint32_t us  = min_us(&t);
	const bool     tok = us > UART_WIRE_US * 95u / 100u && us < UART_WIRE_US * 110u / 100u;

	/* sum= is over the bytes the check pass received. */
	report("uart_tx_4k", &t, rx_buf, ok, tok);
	alp_uart_close(port);
}

/* ------------------------------------------------------------------------ */
/* SPI                                                                      */
/* ------------------------------------------------------------------------ */

/*
 * The Zephyr SPI API rather than <alp/peripheral.h>: the portable API has no
 * way to ask for the controller's internal loopback (SPI_MODE_LOOP).
 */
static void bench_spi(void)
{
	const struct device *spi = DEVICE_DT_GET(SPI_NODE);

	if (!device_is_ready(spi)) {
		setup_fail("spi-not-ready", 0);
		return;
	}

	const struct spi_config cfg = {
		.frequency = SPI_HZ,
		.operation = SPI_OP_MODE_CONTROLLER | SPI_TRANSFER_MSB | SPI_WORD_SET(8) | SPI_MODE_LOOP,
	};
	const struct spi_buf     txb    = { .buf = tx_buf, .len = XFER_LEN };
	const struct spi_buf     rxb    = { .buf = rx_buf, .len = XFER_LEN };
	const struct spi_buf_set tx_set = { .buffers = &txb, .count = 1 };
	const struct spi_buf_set rx_set = { .buffers = &rxb, .count = 1 };

	struct timing t  = { 0 };
	bool          ok = true;

	for (int r = 0; r < RUNS; r++) {
		poison_rx(tx_buf);

		timing_start(&t);
		int rc = spi_transceive(spi, &cfg, &tx_set, &rx_set);
		timing_stop(&t, r);

		if (rc != 0) {
			setup_fail("spi-transceive", rc);
		}
		ok = ok && rc == 0 && memcmp(rx_buf, tx_buf, XFER_LEN) == 0;
	}

	const uint32_t baudr = *(volatile uint32_t *)(DT_REG_ADDR(SPI_NODE) + SPI_BAUDR_OFF);
	const uint32_t sclk  = baudr ? DT_PROP(SPI_NODE, clock_frequency) / baudr : 0u;

	printk("BENCH-CFG spi clk_assumed_hz=%u baudr=%u sclk_hz=%u\n",
	       (uint32_t)DT_PROP(SPI_NODE, clock_frequency),
	       baudr,
	       sclk);

	/* The data cannot arrive faster than the clock shifts it.  More than
	 * that means the assumed input clock is wrong.  Under half of it is
	 * also flagged: the clock may be slower than assumed, or the CPU did
	 * not keep the FIFO filled. */
	const uint32_t bps = bytes_per_s(&t);
	const bool     tok = sclk != 0u && bps <= sclk / 8u * 102u / 100u && bps >= sclk / 16u;

	report("spi_xfer_4k", &t, rx_buf, ok, tok);
}

/* ------------------------------------------------------------------------ */
/* I2C (read only)                                                          */
/* ------------------------------------------------------------------------ */

static alp_status_t eeprom_read(alp_i2c_t *bus, uint8_t *out)
{
	/* 16-bit big-endian read address 0x0000.  Exactly two bytes: a third
	 * would be written into the EEPROM. */
	static const uint8_t addr[2] = { 0x00u, 0x00u };

	return alp_i2c_write_read(bus, EEPROM_ADDR, addr, sizeof(addr), out, XFER_LEN);
}

static void bench_i2c(void)
{
	alp_i2c_config_t cfg = ALP_I2C_CONFIG_DEFAULT(ALP_E1M_I2C0);

	cfg.bitrate_hz = I2C_HZ;

	alp_i2c_t *bus = alp_i2c_open(&cfg);

	if (bus == NULL) {
		setup_fail("i2c-open", (int)alp_last_error());
		return;
	}

	/* The reference copy.  It reuses tx_buf: UART and SPI are done. */
	memset(tx_buf, 0, XFER_LEN);

	alp_status_t rc = eeprom_read(bus, tx_buf);

	if (rc != ALP_OK) {
		setup_fail("i2c-read", (int)rc);
		alp_i2c_close(bus);
		return;
	}

	struct timing t  = { 0 };
	bool          ok = true;

	for (int r = 0; r < RUNS; r++) {
		poison_rx(tx_buf);

		timing_start(&t);
		rc = eeprom_read(bus, rx_buf);
		timing_stop(&t, r);

		ok = ok && rc == ALP_OK && memcmp(rx_buf, tx_buf, XFER_LEN) == 0;
	}

	const uint32_t bps = bytes_per_s(&t);
	const bool     tok = bps <= I2C_WIRE_BPS * 105u / 100u && bps >= I2C_WIRE_BPS / 2u;

	report("i2c_read_4k", &t, rx_buf, ok, tok);
	alp_i2c_close(bus);
}

/* ------------------------------------------------------------------------ */

int main(void)
{
	printk("BENCH-CFG fmt=1 app=aen-io-microbench runs=%d cycles_per_sec=%u speed_opt=%d "
	       "uart_baud=%u i2c_hz=%u spi_req_hz=%u\n",
	       RUNS,
	       sys_clock_hw_cycles_per_sec(),
	       IS_ENABLED(CONFIG_SPEED_OPTIMIZATIONS),
	       UART_BAUD,
	       I2C_HZ,
	       SPI_HZ);

	fill_tx();
	calibrate();

	/* Positive control for the CPU figure: a plain sleep frees the CPU. */
	const uint32_t c0 = spin_count;
	const uint32_t t0 = k_cycle_get_32();

	k_msleep(100);

	const uint32_t cycles  = k_cycle_get_32() - t0;
	const uint32_t control = free_permille(spin_count - c0, cycles);

	printk("BENCH name=cpu_control cpu_free_pm=%u\n", control);
	if (control < 900u || control > 1100u) {
		setup_fail("cpu-control", (int)control);
	}

	bench_uart();
	bench_spi();
	bench_i2c();

	if (n_fails == 0u && n_results == 3u) {
		printk("RESULT PASS: aen-io-microbench %u results\n", n_results);
	} else {
		printk("RESULT FAIL: aen-io-microbench %u results, %u failure(s)\n", n_results, n_fails);
	}

	/* Stay busy: an idle M55 lets the Secure Enclave power down the debug
	 * port, and the RAM console could then not be read over SWD
	 * (docs/debugging-aen.md section 4). */
	for (;;) {
		k_busy_wait(1000);
	}
	return 0;
}
