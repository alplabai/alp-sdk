/*
 * Copyright (c) 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Board test on an E1M-AEN803, M55-HE (#3247):
 *   - an empty I2C transfer puts nothing on the bus and writes nothing behind
 *     the caller's buffer;
 *   - two threads can use one SPI controller at the same time.
 *
 * I2C: the TMP112 on BRD_I2C (SoC I2C0), at the address in the devicetree of
 * the board (0x40 on an E1M-AEN803).  No register of it is written.  Its
 * pointer byte tells if a stray byte arrived: after the pointer was set to the
 * configuration, a plain read returns the configuration.  A stray 0x00 sets the
 * pointer to the temperature.
 *
 * SPI: SPI0 in internal loopback, without pads.
 *
 * Steps and expected output: docs/bench/aen-i2c-spi-safety.md.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/util.h>

#include <alp/peripheral.h>

#define I2C_BUS_ID 2u /* alias alp-i2c2 */
#define SPI_NODE   DT_NODELABEL(spi0)

/* The conditions that make this program safe on a board. */
BUILD_ASSERT(DT_SAME_NODE(DT_ALIAS(alp_i2c2), DT_NODELABEL(i2c0)), "must be BRD_I2C");
BUILD_ASSERT(DT_SAME_NODE(DT_BUS(DT_NODELABEL(tmp112)), DT_NODELABEL(i2c0)), "wrong bus");
BUILD_ASSERT(DT_NUM_INST_STATUS_OKAY(snps_designware_i2c) == 1, "the EEPROM's bus is not ours");
BUILD_ASSERT(DT_NUM_INST_STATUS_OKAY(alif_dwc_ssi_spi) == 1, "SPI1 is the CC3501E's");
BUILD_ASSERT(!DT_NODE_HAS_PROP(SPI_NODE, pinctrl_0), "SPI0 must not get pads");
BUILD_ASSERT(!DT_NODE_HAS_STATUS(DT_NODELABEL(uart5), okay), "its driver would set up UART5");
BUILD_ASSERT(DT_SAME_NODE(DT_CHOSEN(zephyr_flash), DT_NODELABEL(itcm)), "code must be in ITCM");
BUILD_ASSERT(DT_SAME_NODE(DT_CHOSEN(zephyr_sram), DT_NODELABEL(dtcm)), "data must be in DTCM");
BUILD_ASSERT(!IS_ENABLED(CONFIG_ALP_SDK_SOM_POWER), "the SoM power layer sets pads at boot");
BUILD_ASSERT(!IS_ENABLED(CONFIG_FLASH), "no flash driver in this program");

#define TMP112      DT_REG_ADDR(DT_NODELABEL(tmp112))
#define TMP112_TEMP 0x00u
#define TMP112_CONF 0x01u
#define GUARD       0xA5u

/* One byte with its address takes 180 us at 100 kHz.  A refusal takes a few. */
#define NO_TRANSFER_US 50u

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

static uint32_t us_since(uint32_t t0)
{
	return k_cyc_to_us_floor32(k_cycle_get_32() - t0);
}

/* ---- I2C ---- */

static alp_i2c_t *bus;
static uint8_t    conf[2]; /* the configuration, read at the start */

/* Reads a register and leaves the pointer on it. */
static alp_status_t read_reg(uint8_t reg, uint8_t out[2])
{
	return alp_i2c_write_read(bus, TMP112, &reg, 1u, out, 2u);
}

/* Reads from wherever the pointer is. */
static bool pointer_is_on_conf(void)
{
	uint8_t            now[2] = { 0 };
	const alp_status_t rc     = alp_i2c_read(bus, TMP112, now, 2u);

	printk("  read without a pointer: %s, 0x%02x%02x\n", alp_status_name(rc), now[0], now[1]);
	return rc == ALP_OK && memcmp(now, conf, 2u) == 0;
}

static bool tmp112_is_there(void)
{
	uint8_t            temp[2] = { 0 };
	const alp_status_t rc1     = read_reg(TMP112_TEMP, temp);
	const alp_status_t rc2     = read_reg(TMP112_CONF, conf);

	printk("TMP112 at 0x%02x: temperature %s 0x%02x%02x, configuration %s 0x%02x%02x\n",
	       (unsigned int)TMP112,
	       alp_status_name(rc1),
	       temp[0],
	       temp[1],
	       alp_status_name(rc2),
	       conf[0],
	       conf[1]);
	/* R1 and R0 always read 1, the low four bits always 0.  The two registers
	 * must differ, or the pointer could not be told from them. */
	return rc1 == ALP_OK && rc2 == ALP_OK && (conf[0] & 0x60u) == 0x60u &&
	       (conf[1] & 0x0Fu) == 0u && memcmp(temp, conf, 2u) != 0;
}

static void report(const char *call, alp_status_t rc, uint32_t us)
{
	printk("  %s: %s, %u us\n", call, alp_status_name(rc), us);
	check(rc == ALP_ERR_NOSUPPORT, "ALP_ERR_NOSUPPORT");
	check(us < NO_TRANSFER_US, "too fast for a transfer");
}

static void case_empty_read(void)
{
	uint8_t buf[3] = { GUARD, GUARD, GUARD };

	begin("I2C read with length 0");
	const uint32_t     t0 = k_cycle_get_32();
	const alp_status_t rc = alp_i2c_read(bus, TMP112, &buf[1], 0u);

	report("read(buf, 0)", rc, us_since(t0));
	printk("  guard bytes 0x%02x 0x%02x 0x%02x\n", buf[0], buf[1], buf[2]);
	check(buf[0] == GUARD && buf[1] == GUARD && buf[2] == GUARD, "guard bytes untouched");
	end();
}

static void case_empty_write(void)
{
	/* If this byte is sent, it only moves the pointer to the temperature. */
	const uint8_t stray = TMP112_TEMP;
	uint8_t       now[2];

	begin("I2C write with length 0");
	check(read_reg(TMP112_CONF, now) == ALP_OK, "pointer on the configuration");
	const uint32_t     t0 = k_cycle_get_32();
	const alp_status_t rc = alp_i2c_write(bus, TMP112, &stray, 0u);

	report("write(buf, 0)", rc, us_since(t0));
	check(pointer_is_on_conf(), "no byte reached the TMP112");
	end();
}

static void case_half_empty(void)
{
	const uint8_t to_conf = TMP112_CONF;
	const uint8_t stray   = TMP112_TEMP;
	uint8_t       guard   = GUARD;
	uint8_t       in[3]   = { 0u, 0u, GUARD };
	uint8_t       now[2];

	begin("I2C write_read with one empty half");
	check(read_reg(TMP112_TEMP, now) == ALP_OK, "pointer on the temperature");
	check(alp_i2c_write_read(bus, TMP112, &to_conf, 1u, &guard, 0u) == ALP_OK, "write half only");
	check(guard == GUARD, "guard byte untouched");
	check(pointer_is_on_conf(), "the pointer byte arrived");
	check(alp_i2c_write_read(bus, TMP112, &stray, 0u, in, 2u) == ALP_OK, "read half only");
	check(memcmp(in, conf, 2u) == 0, "the read came without a pointer byte");
	check(in[2] == GUARD, "guard byte untouched");
	end();
}

static void case_null(void)
{
	uint8_t now[2] = { 0 };

	begin("I2C calls with NULL and length 0");
	uint32_t     t0 = k_cycle_get_32();
	alp_status_t rc = alp_i2c_read(bus, TMP112, NULL, 0u);

	report("read(NULL, 0)", rc, us_since(t0));
	t0 = k_cycle_get_32();
	rc = alp_i2c_write(bus, TMP112, NULL, 0u);
	report("write(NULL, 0)", rc, us_since(t0));
	t0 = k_cycle_get_32();
	rc = alp_i2c_write_read(bus, TMP112, NULL, 0u, NULL, 0u);
	report("write_read(NULL, 0, NULL, 0)", rc, us_since(t0));
	check(read_reg(TMP112_CONF, now) == ALP_OK && memcmp(now, conf, 2u) == 0,
	      "the bus still works, the configuration is unchanged");
	end();
}

static void run_i2c(void)
{
	bus = alp_i2c_open(&(alp_i2c_config_t){ .bus_id = I2C_BUS_ID, .bitrate_hz = 100000u });
	if (bus == NULL) {
		printk("I2C open failed: %s\n", alp_status_name(alp_last_error()));
		n_fail++;
		return;
	}
	if (tmp112_is_there()) {
		case_empty_read();
		case_empty_write();
		case_half_empty();
		case_null();
	} else {
		not_tested("nothing at this address answered like a TMP112");
	}
	alp_i2c_close(bus);
}

/* ---- SPI ---- */

#define LONG_LEN  512u
#define SHORT_LEN 32u
#define N_LONG    500u

static const struct device *const spi = DEVICE_DT_GET(SPI_NODE);

#define SPI_OPERATION (SPI_OP_MODE_CONTROLLER | SPI_TRANSFER_MSB | SPI_WORD_SET(8) | SPI_MODE_LOOP)

/* Two configurations, so each thread's transfer programs the controller. */
static const struct spi_config cfg_long  = { .frequency = 4000000u, .operation = SPI_OPERATION };
static const struct spi_config cfg_short = { .frequency = 8000000u, .operation = SPI_OPERATION };

struct side {
	const struct spi_config *cfg;
	uint8_t                 *tx;
	uint8_t                 *rx;
	size_t                   len;
	uint32_t                 seed;
	uint32_t                 done;
	uint32_t                 wrong;
	int                      rc;
	uint32_t                 worst_us;
};

static uint8_t long_tx[LONG_LEN];
static uint8_t long_rx[LONG_LEN];
static uint8_t short_tx[SHORT_LEN];
static uint8_t short_rx[SHORT_LEN];

static struct side a;
static struct side b;

static volatile bool a_active; /* a long transfer is under way */
static volatile bool a_ended;
static uint32_t      overlaps; /* short transfers that began meanwhile */

/* One transfer with new data.  False: stop. */
static bool transfer(struct side *s)
{
	const struct spi_buf     t  = { .buf = s->tx, .len = s->len };
	const struct spi_buf     r  = { .buf = s->rx, .len = s->len };
	const struct spi_buf_set ts = { .buffers = &t, .count = 1u };
	const struct spi_buf_set rs = { .buffers = &r, .count = 1u };

	for (size_t i = 0; i < s->len; i++) {
		s->tx[i] = (uint8_t)(s->seed + s->done * 3u + i * 7u + (i >> 8));
		s->rx[i] = (uint8_t)~s->tx[i];
	}
	const uint32_t t0 = k_cycle_get_32();

	if (s == &a) a_active = true;
	s->rc = spi_transceive(spi, s->cfg, &ts, &rs);
	if (s == &a) a_active = false;
	s->worst_us = MAX(s->worst_us, us_since(t0));
	if (s->rc != 0) return false;
	s->done++;
	if (memcmp(s->tx, s->rx, s->len) != 0) {
		s->wrong++;
		return false;
	}
	return true;
}

static void reset_sides(void)
{
	a = (struct side){
		.cfg = &cfg_long, .tx = long_tx, .rx = long_rx, .len = LONG_LEN, .seed = 0x11u
	};
	b = (struct side){
		.cfg = &cfg_short, .tx = short_tx, .rx = short_rx, .len = SHORT_LEN, .seed = 0x82u
	};
}

static void print_side(const char *name, const struct side *s)
{
	printk("  %s: %u transfers, %u with wrong data, last rc %d, longest %u us\n",
	       name,
	       s->done,
	       s->wrong,
	       s->rc,
	       s->worst_us);
}

/* Low priority, long transfers: these get interrupted. */
static void long_thread(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	while (a.done < N_LONG && transfer(&a)) {
	}
	a_ended = true;
}

/* High priority, short transfers, at a changing distance. */
static void short_thread(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	while (!a_ended) {
		k_usleep(300u + (b.done % 7u) * 100u);
		if (a_active) overlaps++;
		if (!transfer(&b)) break;
	}
}

static K_THREAD_STACK_DEFINE(long_stack, 2048);
static K_THREAD_STACK_DEFINE(short_stack, 2048);
static struct k_thread long_data;
static struct k_thread short_data;

static void run_spi(void)
{
	if (!device_is_ready(spi)) {
		printk("SPI0 is not ready\n");
		n_fail++;
		return;
	}

	/* Each side alone first, or a failure below would prove nothing. */
	bool alone = true;

	reset_sides();
	for (int i = 0; i < 10 && alone; i++) {
		alone = transfer(&a) && transfer(&b);
	}
	printk("SPI0 loopback, one thread:\n");
	print_side("long ", &a);
	print_side("short", &b);
	if (!alone) {
		not_tested("the internal loopback does not work with one thread");
		return;
	}

	begin("two threads on SPI0");
	reset_sides();
	overlaps = 0u;
	a_ended  = false;
	k_thread_create(&long_data,
	                long_stack,
	                K_THREAD_STACK_SIZEOF(long_stack),
	                long_thread,
	                NULL,
	                NULL,
	                NULL,
	                K_PRIO_PREEMPT(5),
	                0,
	                K_NO_WAIT);
	k_thread_create(&short_data,
	                short_stack,
	                K_THREAD_STACK_SIZEOF(short_stack),
	                short_thread,
	                NULL,
	                NULL,
	                NULL,
	                K_PRIO_PREEMPT(3),
	                0,
	                K_NO_WAIT);
	const bool ended = k_thread_join(&long_data, K_SECONDS(60)) == 0 &&
	                   k_thread_join(&short_data, K_SECONDS(5)) == 0;

	print_side("long ", &a);
	print_side("short", &b);
	printk("  %u short transfers began during a long one\n", overlaps);
	check(ended, "both threads ended");
	check(a.rc == 0 && b.rc == 0, "no transfer failed");
	check(a.wrong == 0u && b.wrong == 0u, "no wrong data");
	if (case_ok && (a.done != N_LONG || overlaps < 100u)) {
		not_tested("the two threads did not meet often enough");
		return;
	}
	end();
}

/* ---- */

int main(void)
{
	printk("aen_i2c_spi_safety (#3247)\n");
	run_i2c();
	run_spi();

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
