/*
 * Copyright (c) 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Board test of the time limit in the Alif ADC driver, on an E1M-AEN803,
 * M55-HE (#3247).
 *
 * A read hangs when its DONE1 interrupt does not come.  To get there without a
 * wire, the program switches the DONE1 interrupt of adc12_0 off in the
 * interrupt controller of the core.  Switching it on again lets a hanging read
 * of the old driver finish, so the program also runs to its end with that one.
 *
 * Every read that can hang runs in its own thread, and main() prints HANG when
 * it takes too long.  The measured values are printed but not judged.
 *
 * Steps and expected output: docs/bench/aen-adc-limit.md.
 */

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/adc.h>
#include <zephyr/irq.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/util.h>

#include <alp/adc.h>
#include <alp/peripheral.h>

#define ADC12_NODE DT_NODELABEL(adc12_0)
#define ADC24_NODE DT_NODELABEL(adc24_0)
#define DONE1_IRQ  DT_IRQ_BY_NAME(ADC12_NODE, done1, irq)

/* The conditions that make this program safe on a board. */
BUILD_ASSERT(DT_NUM_INST_STATUS_OKAY(ns16550) == 0, "a UART driver would set up UART5");
BUILD_ASSERT(DT_SAME_NODE(DT_CHOSEN(zephyr_flash), DT_NODELABEL(itcm)), "code must be in ITCM");
BUILD_ASSERT(DT_SAME_NODE(DT_CHOSEN(zephyr_sram), DT_NODELABEL(dtcm)), "data must be in DTCM");
BUILD_ASSERT(!IS_ENABLED(CONFIG_ALP_SDK_SOM_POWER), "the SoM power layer sets pads at boot");
BUILD_ASSERT(!IS_ENABLED(CONFIG_WATCHDOG), "a reset would end the test");

#define GUARD         0xA5A5A5A5u
#define LIMIT_MIN_US  10000u /* the floor in adc_alif.c */
#define LIMIT_MAX_US  15000u
#define HANG_ADC12_MS 200
#define HANG_ADC24_MS 3000 /* the driver's limit is about 0.5 s */

static const struct device *const adc12 = DEVICE_DT_GET(ADC12_NODE);
static const struct device *const adc24 = DEVICE_DT_GET(ADC24_NODE);

/* ---- Results ---- */

static unsigned int n_pass;
static unsigned int n_fail;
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

static void finish(void)
{
	printk("RESULT %s: %u passed, %u failed\n",
	       (n_fail == 0u && n_pass != 0u) ? "PASS" : "FAIL",
	       n_pass,
	       n_fail);

	/* Stay busy: an idle M55 lets the Secure Enclave power down the debug
	 * port, and the RAM console could then not be read over SWD
	 * (docs/debugging-aen.md section 4). */
	for (;;) {
		k_busy_wait(1000);
	}
}

/* ---- Calls in their own thread ---- */

struct job {
	const char *name;
	void (*fn)(struct job *job);
	alp_adc_t                 *adc;
	const struct device       *dev;
	const struct adc_sequence *seq;
	int                        rc;
	int32_t                    raw;
	uint32_t                   us;
	struct k_sem               done;
	struct k_thread            thread;
};

static struct job jobs[3];
K_THREAD_STACK_ARRAY_DEFINE(stacks, ARRAY_SIZE(jobs), 2048);

static void job_adc_read(struct job *job)
{
	job->rc = adc_read(job->dev, job->seq);
}

static void job_alp_read(struct job *job)
{
	job->rc = (int)alp_adc_read_raw(job->adc, &job->raw);
}

static void job_close(struct job *job)
{
	alp_adc_close(job->adc);
	job->rc = 0;
}

static void job_entry(void *a, void *b, void *c)
{
	struct job    *job = a;
	const uint32_t t0  = k_cycle_get_32();

	ARG_UNUSED(b);
	ARG_UNUSED(c);
	job->fn(job);
	job->us = k_cyc_to_us_floor32(k_cycle_get_32() - t0);
	k_sem_give(&job->done);
}

static void start(struct job *job, const char *name, void (*fn)(struct job *job))
{
	const size_t i = (size_t)(job - jobs);

	job->name = name;
	job->fn   = fn;
	job->rc   = 1;
	k_sem_init(&job->done, 0, 1);
	k_thread_create(&job->thread,
	                stacks[i],
	                K_THREAD_STACK_SIZEOF(stacks[i]),
	                job_entry,
	                job,
	                NULL,
	                NULL,
	                K_PRIO_PREEMPT(5),
	                0,
	                K_NO_WAIT);
}

/* True if the call came back by itself. */
static bool wait_for(struct job *job, int32_t ms)
{
	const bool in_time = k_sem_take(&job->done, K_MSEC(ms)) == 0;

	if (!in_time) {
		printk("  HANG: %s did not return within %d ms\n", job->name, ms);
		irq_enable(DONE1_IRQ); /* helps the old driver out */
		if (k_sem_take(&job->done, K_MSEC(1000)) != 0) {
			printk("  HANG: %s cannot be ended, stopping here\n", job->name);
			n_fail++;
			finish();
		}
	}
	(void)k_thread_join(&job->thread, K_FOREVER);
	printk("  %s: %d after %u us%s\n", job->name, job->rc, job->us, in_time ? "" : " (freed)");
	return in_time;
}

/* ---- Cases ---- */

static alp_adc_t *open_input(uint32_t id)
{
	const alp_adc_config_t cfg = { .channel_id = id };
	alp_adc_t             *adc = alp_adc_open(&cfg);

	if (adc == NULL) printk("  open %u failed: %s\n", id, alp_status_name(alp_last_error()));
	return adc;
}

static void case_normal(void)
{
	uint32_t us_min = UINT32_MAX;
	uint32_t us_max = 0u;
	int32_t  raw    = -1;
	bool     good   = true;

	begin("100 reads of one input");
	alp_adc_t *adc = open_input(0u);
	check(adc != NULL, "open");
	for (int i = 0; adc != NULL && good && i < 100; i++) {
		jobs[0].adc = adc;
		start(&jobs[0], "read", job_alp_read);
		if (k_sem_take(&jobs[0].done, K_MSEC(HANG_ADC12_MS)) != 0) {
			(void)wait_for(&jobs[0], 1);
			good = false;
			break;
		}
		(void)k_thread_join(&jobs[0].thread, K_FOREVER);
		good   = jobs[0].rc == ALP_OK;
		raw    = jobs[0].raw;
		us_min = MIN(us_min, jobs[0].us);
		us_max = MAX(us_max, jobs[0].us);
	}
	printk("  %u to %u us, last value %d, last status %d\n", us_min, us_max, raw, jobs[0].rc);
	check(good, "all ALP_OK");
	check(us_max < LIMIT_MIN_US / 2u, "well below the limit");
	alp_adc_close(adc);
	end();
}

static void setup_raw(const struct device *dev, uint8_t input)
{
	const struct adc_channel_cfg cfg = {
		.gain             = ADC_GAIN_1,
		.reference        = ADC_REF_INTERNAL,
		.acquisition_time = ADC_ACQ_TIME_DEFAULT,
		.channel_id       = input,
	};

	check(adc_channel_setup(dev, &cfg) == 0, "channel setup");
}

static void case_adc24(void)
{
	uint32_t                  value = GUARD;
	const struct adc_sequence seq   = {
		.channels    = BIT(0),
		.buffer      = &value,
		.buffer_size = sizeof(value),
	};

	begin("one read of the ADC24");
	setup_raw(adc24, 0u);
	jobs[0].dev = adc24;
	jobs[0].seq = &seq;
	start(&jobs[0], "adc24 read", job_adc_read);
	check(wait_for(&jobs[0], HANG_ADC24_MS), "it returns");
	check(jobs[0].rc == 0, "no error");
	printk("  value 0x%08x; calculated time 256000 us\n", value);
	end();
}

static void case_sequence(uint32_t interval_us)
{
	uint32_t                          buf[5] = { GUARD, GUARD, GUARD, GUARD, GUARD };
	const struct adc_sequence_options opts   = {
		.interval_us     = interval_us,
		.extra_samplings = 3,
	};
	const struct adc_sequence seq = {
		.options     = &opts,
		.channels    = BIT(0),
		.buffer      = buf,
		.buffer_size = 4u * sizeof(buf[0]),
	};

	printk("  interval %u us\n", interval_us);
	jobs[0].dev = adc12;
	jobs[0].seq = &seq;
	start(&jobs[0], "sequence", job_adc_read);
	check(wait_for(&jobs[0], HANG_ADC12_MS), "it returns");
	printk("  values 0x%x 0x%x 0x%x 0x%x\n", buf[0], buf[1], buf[2], buf[3]);
	check(jobs[0].rc == 0, "no error");
	check(buf[0] != GUARD && buf[1] != GUARD && buf[2] != GUARD && buf[3] != GUARD, "four samples");
	check(buf[4] == GUARD, "nothing behind the buffer");
}

static void case_two_inputs(void)
{
	unsigned int good0 = 0u;
	unsigned int good6 = 0u;

	begin("inputs 0 and 6 of one ADC in turn");
	alp_adc_t *adc0 = open_input(0u);
	alp_adc_t *adc6 = open_input(1u);
	check(adc0 != NULL && adc6 != NULL, "both open");
	if (adc0 != NULL && adc6 != NULL) {
		for (int i = 0; i < 10; i++) {
			jobs[0].adc = adc0;
			start(&jobs[0], "input 0", job_alp_read);
			(void)wait_for(&jobs[0], HANG_ADC12_MS);
			jobs[1].adc = adc6;
			start(&jobs[1], "input 6", job_alp_read);
			(void)wait_for(&jobs[1], HANG_ADC12_MS);
			good0 += (jobs[0].rc == ALP_OK) ? 1u : 0u;
			good6 += (jobs[1].rc == ALP_OK) ? 1u : 0u;
		}
		printk("  last values: input 0 %d, input 6 %d\n", jobs[0].raw, jobs[1].raw);
	}
	printk("  good reads of 10: input 0 %u, input 6 %u\n", good0, good6);
	check(good0 == 10u && good6 == 10u, "all ALP_OK");
	alp_adc_close(adc0);
	alp_adc_close(adc6);
	end();
}

static void case_timeout(void)
{
	uint32_t                  buf[3] = { GUARD, GUARD, GUARD };
	const struct adc_sequence seq    = {
		.channels    = BIT(0),
		.buffer      = &buf[1],
		.buffer_size = sizeof(buf[1]),
	};

	begin("a read without its DONE1 interrupt");
	setup_raw(adc12, 0u);
	jobs[0].dev = adc12;
	jobs[0].seq = &seq;
	irq_disable(DONE1_IRQ);
	start(&jobs[0], "stuck read", job_adc_read);
	check(wait_for(&jobs[0], HANG_ADC12_MS), "it returns");
	check(jobs[0].rc == -ETIMEDOUT, "-ETIMEDOUT");
	check(jobs[0].us >= LIMIT_MIN_US && jobs[0].us <= LIMIT_MAX_US, "after 10 to 15 ms");

	/* The interrupt that waited in the core comes now. */
	irq_enable(DONE1_IRQ);
	k_msleep(5);
	check(buf[0] == GUARD && buf[1] == GUARD && buf[2] == GUARD, "it stores nothing");

	start(&jobs[0], "next read", job_adc_read);
	check(wait_for(&jobs[0], HANG_ADC12_MS) && jobs[0].rc == 0, "the next read is good");
	check(buf[0] == GUARD && buf[1] != GUARD && buf[2] == GUARD, "one sample stored");
	end();
}

static void case_close(void)
{
	begin("second reader and close during a stuck read");
	alp_adc_t *adc = open_input(0u);
	check(adc != NULL, "open");
	if (adc == NULL) {
		end();
		return;
	}
	for (size_t i = 0; i < ARRAY_SIZE(jobs); i++) {
		jobs[i].adc = adc;
	}
	irq_disable(DONE1_IRQ);
	start(&jobs[0], "first read", job_alp_read);
	k_msleep(1);
	start(&jobs[1], "second read", job_alp_read);
	k_msleep(1);
	start(&jobs[2], "close", job_close);
	check(wait_for(&jobs[0], HANG_ADC12_MS), "the first read returns");
	check(jobs[0].rc == ALP_ERR_TIMEOUT, "ALP_ERR_TIMEOUT");
	check(wait_for(&jobs[1], HANG_ADC12_MS), "the second read returns");
	check(jobs[1].rc == ALP_ERR_TIMEOUT, "ALP_ERR_TIMEOUT");
	check(wait_for(&jobs[2], HANG_ADC12_MS), "close returns");
	irq_enable(DONE1_IRQ);

	adc = open_input(0u);
	check(adc != NULL, "open again");
	if (adc != NULL) {
		jobs[0].adc = adc;
		start(&jobs[0], "read", job_alp_read);
		check(wait_for(&jobs[0], HANG_ADC12_MS) && jobs[0].rc == ALP_OK, "ALP_OK");
		alp_adc_close(adc);
	}
	end();
}

int main(void)
{
	printk("aen_adc_limit (#3247), %u ticks per second\n", CONFIG_SYS_CLOCK_TICKS_PER_SEC);

	if (!device_is_ready(adc12) || !device_is_ready(adc24)) {
		printk("an ADC is not ready\n");
		n_fail++;
		finish();
	}
	case_normal();
	case_adc24();

	begin("sequences of four samples");
	setup_raw(adc12, 0u);
	case_sequence(0u);
	case_sequence(20000u); /* longer than the limit of one round */
	end();

	case_two_inputs();
	case_timeout();
	case_close();
	finish();
	return 0;
}
