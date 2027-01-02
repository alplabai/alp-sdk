/* SPDX-License-Identifier: Apache-2.0 */
/*
 * alp-sdk issue #3247: the real Alif ADC driver, zephyr/drivers/adc/adc_alif.c,
 * against a model of the converter.
 *
 * The model runs in a kernel timer: a start converts the selected inputs one
 * after the other, sets DONE1 for each and calls the driver's handler when the
 * interrupt is unmasked.  A test can stop it before a chosen input, slow it
 * down, or deliver an interrupt at a chosen point inside the driver.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/adc.h>
#include <zephyr/drivers/pinctrl.h>
#include <zephyr/irq.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/sys_io.h>
#include <zephyr/ztest.h>

#include <alp/adc.h>

#define REG_START_SRC 0x00
#define REG_INTERRUPT 0x10
#define REG_MASK      0x14
#define REG_CONTROL   0x30
#define REG_SEQUENCER 0x34
#define REG_ANALOG1   0x38
#define REG_SEL       0x3C
#define REG_SAMPLE0   0x50
#define ADC_BLOCK     0x49020000UL
#define AON_PERIPH    0x1A604040UL
#define INT_DONE1     0x2U
#define NEVER_STOPS   (-1)
#define GUARD         0xA5A5A5A5U

struct model {
	const struct device *dev;
	struct k_timer       timer;
	uint32_t             reg[64];
	uint32_t             conv_us;    /* one input */
	int                  stop_after; /* inputs until it hangs, or NEVER_STOPS */
	bool                 busy;
	bool                 again;
	uint8_t              input;
	uint8_t              left;
	uint32_t             starts;
	bool                 differential; /* mode at the last start */
	bool                 gain_on;
};

/* adc12_0, adc12_1, adc24_0 */
static struct model models[3];
static uint32_t     aon_periph;
static uint32_t     aon_writes;
static uint32_t     other_reg;
static bool         shared_unlocked; /* a shared register was used with interrupts on */

/* Points where a test lets the converter finish inside the driver. */
static struct model *finish_in_irq_lock;
static struct model *finish_in_stop;

static uint32_t     fake_read32(uintptr_t addr);
static void         fake_write32(uint32_t value, uintptr_t addr);
static void         model_finish_now(struct model *m);
static unsigned int hooked_irq_lock(void);

#undef irq_lock
#define irq_lock()               hooked_irq_lock()
#define sys_read32(addr)         fake_read32((uintptr_t)(addr))
#define sys_write32(value, addr) fake_write32((value), (uintptr_t)(addr))
#define sys_clear_bits(addr, bits) \
	fake_write32(fake_read32((uintptr_t)(addr)) & ~(uint32_t)(bits), (uintptr_t)(addr))

/* The model calls the handlers itself. */
#undef IRQ_CONNECT
#define IRQ_CONNECT(irq, prio, isr, arg, flags) ((void)(isr))

/* The real driver, unchanged. */
#include "../../../../zephyr/drivers/adc/adc_alif.c"

#define ADC12 DEVICE_DT_GET(DT_NODELABEL(adc12_0))
#define MULTI DEVICE_DT_GET(DT_NODELABEL(adc12_1))
#define ADC24 DEVICE_DT_GET(DT_NODELABEL(adc24_0))

/* Linked by adc_init(), never called: the nodes have no pinctrl. */
int pinctrl_lookup_state(const struct pinctrl_dev_config *config,
                         uint8_t                          id,
                         const struct pinctrl_state     **state)
{
	ARG_UNUSED(config);
	ARG_UNUSED(id);
	ARG_UNUSED(state);
	return -ENOTSUP;
}

int pinctrl_configure_pins(const pinctrl_soc_pin_t *pins, uint8_t pin_cnt, uintptr_t reg)
{
	ARG_UNUSED(pins);
	ARG_UNUSED(pin_cnt);
	ARG_UNUSED(reg);
	return -ENOTSUP;
}

static unsigned int hooked_irq_lock(void)
{
	struct model *m = finish_in_irq_lock;

	if (m != NULL) {
		finish_in_irq_lock = NULL;
		model_finish_now(m);
	}
	return arch_irq_lock();
}

static void check_shared(uintptr_t addr)
{
	if (addr == AON_PERIPH || addr == ADC_BLOCK + REG_ANALOG1) {
		unsigned int key = arch_irq_lock();

		if (arch_irq_unlocked(key)) {
			shared_unlocked = true;
		}
		arch_irq_unlock(key);
	}
}

static uint32_t *fake_reg(uintptr_t addr, struct model **owner)
{
	static const uint8_t index[8] = { 0, 1, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 2 };

	check_shared(addr);
	*owner = NULL;
	if (addr == AON_PERIPH) {
		return &aon_periph;
	}
	if (addr >= ADC_BLOCK && addr < ADC_BLOCK + 0x8000U) {
		uint8_t i = index[(addr - ADC_BLOCK) >> 12];

		if (i != 0xFF && (addr & 0xFFFU) < sizeof(models[i].reg)) {
			*owner = &models[i];
			return &models[i].reg[(addr & 0xFFFU) / 4U];
		}
	}
	return &other_reg; /* clocks and references: not modelled */
}

static bool model_fixed(const struct model *m)
{
	return (m->reg[REG_SEQUENCER / 4] & BIT(16)) != 0U;
}

static uint8_t model_next(const struct model *m, uint8_t input)
{
	for (int i = 0; i < 9; i++) {
		input = (input + 1U) % 9U;
		if ((m->reg[REG_SEQUENCER / 4] & BIT(input)) == 0U) {
			break;
		}
	}
	return input;
}

/* Same as a level interrupt: it fires as soon as it is set and not masked. */
static void model_interrupt(struct model *m)
{
	if ((m->reg[REG_INTERRUPT / 4] & ~m->reg[REG_MASK / 4] & INT_DONE1) != 0U) {
		adc_done1_irq_handler(m->dev);
	}
}

static uint32_t sample_of(const struct model *m, uint8_t input)
{
	return (m->starts << 8) | input;
}

/* In the register that the three ADC12 blocks share; the ADC24 has none. */
static uint32_t differential_bit(const struct model *m)
{
	return (m == &models[0]) ? BIT(1) : (m == &models[1]) ? BIT(7) : 0U;
}

static void model_start(struct model *m)
{
	if (m->busy) {
		m->again = true;
		return;
	}
	m->busy  = true;
	m->input = (m->reg[REG_SEQUENCER / 4] >> 12) & 0xFU;
	m->left  = model_fixed(m) ? 1U : 9U - POPCOUNT(m->reg[REG_SEQUENCER / 4] & 0x1FFU);
	m->starts++;
	m->differential = (models[0].reg[REG_ANALOG1 / 4] & differential_bit(m)) != 0U;
	m->gain_on      = (aon_periph & ((m == &models[2]) ? BIT(16) : BIT(4 * (m - models)))) != 0U;
	k_timer_start(&m->timer, K_USEC(m->conv_us), K_NO_WAIT);
}

static void model_input_done(struct model *m)
{
	uint8_t input = m->input;

	if (m->stop_after == 0) {
		m->busy = false; /* DONE1 never comes */
		return;
	}
	if (m->stop_after > 0) {
		m->stop_after--;
	}
	if (model_fixed(m)) {
		/* The input select is live: a change during a conversion counts. */
		input = (m->reg[REG_SEQUENCER / 4] >> 12) & 0xFU;
	}
	m->reg[REG_SAMPLE0 / 4 + input] = sample_of(m, input);
	m->input                        = model_fixed(m) ? input : model_next(m, input);
	m->reg[REG_SEL / 4]             = m->input;
	m->reg[REG_INTERRUPT / 4] |= INT_DONE1;
	m->left--;
	if (m->left > 0U) {
		k_timer_start(&m->timer, K_USEC(m->conv_us), K_NO_WAIT);
	} else {
		m->busy = false;
		if (m->again) {
			m->again = false;
			model_start(m);
		}
	}
	model_interrupt(m);
}

static void model_timer(struct k_timer *timer)
{
	model_input_done(CONTAINER_OF(timer, struct model, timer));
}

static void model_finish_now(struct model *m)
{
	k_timer_stop(&m->timer);
	m->stop_after = NEVER_STOPS;
	m->busy       = true;
	m->left       = 1U;
	model_input_done(m);
}

static uint32_t fake_read32(uintptr_t addr)
{
	struct model *m;

	return *fake_reg(addr, &m);
}

static void fake_write32(uint32_t value, uintptr_t addr)
{
	struct model *m;
	uint32_t     *reg = fake_reg(addr, &m);
	uint32_t      old = *reg;

	if (m == NULL) {
		aon_writes += (reg == &aon_periph) ? 1U : 0U;
		*reg = value;
		return;
	}
	switch (addr & 0xFFFU) {
	case REG_INTERRUPT:
		*reg &= ~value;
		break;
	case REG_MASK:
		*reg = value;
		if (m->dev != NULL) {
			model_interrupt(m);
		}
		break;
	case REG_CONTROL:
		*reg = value;
		/* The driver leaves the bit set between two rounds, so a write
		 * of 1 starts, not only the change to 1. */
		if ((value & BIT(0)) != 0U) {
			model_start(m);
		}
		if ((old & ~value & BIT(0)) != 0U && finish_in_stop == m) {
			finish_in_stop = NULL;
			model_finish_now(m);
			/* An interrupt that was already pending in the core. */
			adc_done1_irq_handler(m->dev);
		}
		break;
	default:
		*reg = value;
		break;
	}
}

static uint32_t mask_of(const struct model *m)
{
	return m->reg[REG_MASK / 4] & 0xFU;
}

/* buf[0..n) receives samples, the rest must keep GUARD. */
static int read_inputs(const struct device *dev, uint32_t channels, uint32_t *buf, size_t n)
{
	const struct adc_sequence seq = {
		.channels    = channels,
		.buffer      = buf,
		.buffer_size = n * sizeof(*buf),
	};

	return adc_read(dev, &seq);
}

static void setup_input_mode(const struct device *dev, uint8_t input, bool differential)
{
	const struct adc_channel_cfg cfg = {
		.gain             = ADC_GAIN_1,
		.reference        = ADC_REF_INTERNAL,
		.acquisition_time = ADC_ACQ_TIME_DEFAULT,
		.channel_id       = input,
		.differential     = differential,
	};

	zassert_ok(adc_channel_setup(dev, &cfg));
}

static void setup_input(const struct device *dev, uint8_t input)
{
	setup_input_mode(dev, input, false);
}

static uint32_t elapsed_us(int64_t start_ticks)
{
	return (uint32_t)k_ticks_to_us_floor64(k_uptime_ticks() - start_ticks);
}

static void before(void *fixture)
{
	static const struct device *const devs[] = { ADC12, MULTI, ADC24 };
	static bool                       once;

	ARG_UNUSED(fixture);
	for (size_t i = 0; i < ARRAY_SIZE(models); i++) {
		struct model *m = &models[i];

		if (!once) {
			k_timer_init(&m->timer, model_timer, NULL);
		}
		k_timer_stop(&m->timer);
		m->dev        = devs[i];
		m->conv_us    = (i == 2) ? 256000U : 100U;
		m->stop_after = NEVER_STOPS;
		m->busy       = false;
		m->again      = false;
		for (int input = 2; input >= 0; input--) {
			setup_input(devs[i], input);
		}
	}
	once               = true;
	finish_in_irq_lock = NULL;
	finish_in_stop     = NULL;
	/* Let the wait after an aborted read of the last case run out. */
	k_msleep(600);
}

ZTEST(adc_alif_limit, test_init_leaves_interrupts_masked)
{
	for (size_t i = 0; i < ARRAY_SIZE(models); i++) {
		zassert_equal(mask_of(&models[i]), 0xF);
	}
}

ZTEST(adc_alif_limit, test_limits_for_the_devicetree_defaults)
{
	uint32_t buf[4];

	zassert_ok(read_inputs(ADC12, BIT(0), buf, 1));
	/* 256 samples * (16 + 16) clocks * 16 / 150 MHz */
	zassert_equal(adc_alif_round_us(ADC12), 874);
	zassert_equal(adc_alif_limit_us(ADC12), 10000);

	zassert_ok(read_inputs(MULTI, BIT(0) | BIT(1) | BIT(2) | BIT(3), buf, 4));
	zassert_equal(adc_alif_limit_us(MULTI), 4 * 874 * 8);

	zassert_ok(read_inputs(ADC24, BIT(0), buf, 1));
	zassert_equal(adc_alif_round_us(ADC24), 256000);
	zassert_equal(adc_alif_limit_us(ADC24), 2048000);
}

ZTEST(adc_alif_limit, test_done1_never)
{
	uint32_t buf[3] = { GUARD, GUARD, GUARD };
	uint32_t us;
	int64_t  start;

	models[0].stop_after = 0;
	start                = k_uptime_ticks();
	zassert_equal(read_inputs(ADC12, BIT(0), &buf[1], 1), -ETIMEDOUT);
	us = elapsed_us(start);
	zassert_between_inclusive(us, 10000, 11000, "%u us", us);
	zassert_equal(buf[0], GUARD);
	zassert_equal(buf[1], GUARD);
	zassert_equal(buf[2], GUARD);
	zassert_equal(mask_of(&models[0]), 0xF);
	zassert_equal(models[0].reg[REG_START_SRC / 4] & BIT(7), 0);
	zassert_equal(models[0].reg[REG_CONTROL / 4] & BIT(0), 0);

	models[0].stop_after = NEVER_STOPS;
	zassert_ok(read_inputs(ADC12, BIT(0), &buf[1], 1));
	zassert_equal(buf[1], sample_of(&models[0], 0));
	zassert_equal(buf[2], GUARD);
}

ZTEST(adc_alif_limit, test_done1_never_on_adc24)
{
	uint32_t buf;
	uint32_t us;
	int64_t  start = k_uptime_ticks();

	zassert_ok(read_inputs(ADC24, BIT(0), &buf, 1), "256 ms is a normal ADC24 read");

	models[2].stop_after = 0;
	start                = k_uptime_ticks();
	zassert_equal(read_inputs(ADC24, BIT(0), &buf, 1), -ETIMEDOUT);
	us = elapsed_us(start);
	zassert_between_inclusive(us, 2048000, 2049000, "%u us", us);
}

ZTEST(adc_alif_limit, test_done1_after_the_return)
{
	uint32_t buf = GUARD;

	/* The sample comes 0.4 ms after the read gave up. */
	models[0].conv_us = 10500;
	zassert_equal(read_inputs(ADC12, BIT(0), &buf, 1), -ETIMEDOUT);
	k_msleep(2);
	zassert_equal(models[0].reg[REG_INTERRUPT / 4] & INT_DONE1, INT_DONE1);

	/* Even an interrupt that still reaches the core must not store it. */
	adc_done1_irq_handler(ADC12);
	adc_done0_irq_handler(ADC12);
	zassert_equal(buf, GUARD);
}

ZTEST(adc_alif_limit, test_done1_between_expiry_and_lock)
{
	uint32_t buf = GUARD;

	models[0].stop_after = 0;
	finish_in_irq_lock   = &models[0];
	zassert_ok(read_inputs(ADC12, BIT(0), &buf, 1));
	zassert_equal(buf, sample_of(&models[0], 0));
	zassert_is_null(finish_in_irq_lock);

	zassert_ok(read_inputs(ADC12, BIT(0), &buf, 1));
	zassert_equal(buf, sample_of(&models[0], 0));
}

ZTEST(adc_alif_limit, test_done1_during_the_stop)
{
	uint32_t buf = GUARD;

	models[0].stop_after = 0;
	finish_in_stop       = &models[0];
	zassert_equal(read_inputs(ADC12, BIT(0), &buf, 1), -ETIMEDOUT);
	zassert_is_null(finish_in_stop);
	zassert_equal(buf, GUARD);

	zassert_ok(read_inputs(ADC12, BIT(0), &buf, 1));
	zassert_equal(buf, sample_of(&models[0], 0));
}

ZTEST(adc_alif_limit, test_old_conversion_does_not_feed_the_next_read)
{
	uint32_t buf = GUARD;

	models[0].conv_us = 10500;
	zassert_equal(read_inputs(ADC12, BIT(0), &buf, 1), -ETIMEDOUT);

	/* Starts before the old conversion is over. */
	zassert_true(models[0].busy);
	models[0].conv_us = 100;
	zassert_ok(read_inputs(ADC12, BIT(0), &buf, 1));
	zassert_equal(models[0].starts & 0xFFU, buf >> 8 & 0xFFU, "sample of the aborted read");
}

ZTEST(adc_alif_limit, test_aborted_scan_then_new_scan)
{
	const uint32_t inputs = BIT(0) | BIT(2) | BIT(5);
	uint32_t       buf[4] = { GUARD, GUARD, GUARD, GUARD };

	models[1].stop_after = 1;
	zassert_equal(read_inputs(MULTI, inputs, buf, 3), -ETIMEDOUT);
	zassert_equal(buf[1], GUARD);

	models[1].stop_after = NEVER_STOPS;
	zassert_ok(read_inputs(MULTI, inputs, buf, 3));
	zassert_equal(buf[0], sample_of(&models[1], 0));
	zassert_equal(buf[1], sample_of(&models[1], 2));
	zassert_equal(buf[2], sample_of(&models[1], 5));
	zassert_equal(buf[3], GUARD);
}

ZTEST(adc_alif_limit, test_long_sequence_with_intervals)
{
	uint32_t                          buf[7] = { 0 };
	const struct adc_sequence_options opts   = {
		.interval_us     = 40000, /* four times the limit of a round */
		.extra_samplings = 5,
	};
	const struct adc_sequence seq = {
		.options     = &opts,
		.channels    = BIT(0),
		.buffer      = buf,
		.buffer_size = 6 * sizeof(buf[0]),
	};
	uint32_t first = models[0].starts + 1U;
	int64_t  start = k_uptime_ticks();

	buf[6] = GUARD;
	zassert_ok(adc_read(ADC12, &seq));
	zassert_true(elapsed_us(start) >= 200000U);
	for (uint32_t i = 0; i < 6U; i++) {
		zassert_equal(buf[i], (first + i) << 8);
	}
	zassert_equal(buf[6], GUARD);
}

ZTEST(adc_alif_limit, test_long_sequence_without_intervals)
{
	uint32_t                          buf[6] = { 0 };
	const struct adc_sequence_options opts   = { .extra_samplings = 5 };
	const struct adc_sequence         seq    = {
		.options     = &opts,
		.channels    = BIT(0),
		.buffer      = buf,
		.buffer_size = sizeof(buf),
	};

	/* Each round is in time, all together are not. */
	models[0].conv_us = 6000;
	zassert_ok(adc_read(ADC12, &seq));
	zassert_equal(buf[5], sample_of(&models[0], 0));
}

ZTEST(adc_alif_limit, test_hang_in_a_later_round)
{
	uint32_t                          buf[6] = { 0 };
	const struct adc_sequence_options opts   = {
		.interval_us     = 40000,
		.extra_samplings = 5,
	};
	const struct adc_sequence seq = {
		.options     = &opts,
		.channels    = BIT(0),
		.buffer      = buf,
		.buffer_size = sizeof(buf),
	};
	uint32_t starts;
	int64_t  start = k_uptime_ticks();

	models[0].stop_after = 2;
	zassert_equal(adc_read(ADC12, &seq), -ETIMEDOUT);
	zassert_between_inclusive(elapsed_us(start), 90000, 101000);

	/* The interval timer is off: no round starts any more. */
	starts = models[0].starts;
	k_msleep(200);
	zassert_equal(models[0].starts, starts);

	/* Nor does it disturb later reads, over more than one interval. */
	models[0].stop_after = NEVER_STOPS;
	models[0].conv_us    = 5000;
	for (int i = 0; i < 20; i++) {
		zassert_ok(read_inputs(ADC12, BIT(0), buf, 1), "read %d", i);
	}
}

static int repeats;

static enum adc_action
repeat_callback(const struct device *dev, const struct adc_sequence *seq, uint16_t index)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(seq);
	ARG_UNUSED(index);
	return (++repeats < 20) ? ADC_ACTION_REPEAT : ADC_ACTION_FINISH;
}

ZTEST(adc_alif_limit, test_repeating_callback)
{
	uint32_t                          buf[2] = { GUARD, GUARD };
	const struct adc_sequence_options opts   = { .callback = repeat_callback };
	const struct adc_sequence         seq    = {
		.options     = &opts,
		.channels    = BIT(0),
		.buffer      = buf,
		.buffer_size = sizeof(buf[0]),
	};

	repeats           = 0;
	models[0].conv_us = 2000;
	zassert_ok(adc_read(ADC12, &seq));
	zassert_equal(repeats, 20);
	zassert_equal(buf[0], sample_of(&models[0], 0));
	zassert_equal(buf[1], GUARD);
}

K_THREAD_STACK_DEFINE(helper_stack, 4096);
static struct k_thread helper;
static int             helper_result;
static uint32_t        helper_sample;

static void read_input0(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	helper_result = read_inputs(ADC12, BIT(0), &helper_sample, 1);
}

static void start_helper(k_thread_entry_t entry, void *arg)
{
	helper_result = 1;
	helper_sample = GUARD;
	k_thread_create(&helper,
	                helper_stack,
	                K_THREAD_STACK_SIZEOF(helper_stack),
	                entry,
	                arg,
	                NULL,
	                NULL,
	                K_PRIO_PREEMPT(1),
	                0,
	                K_NO_WAIT);
	k_msleep(1);
}

ZTEST(adc_alif_limit, test_second_reader_returns)
{
	uint32_t buf   = GUARD;
	int64_t  start = k_uptime_ticks();

	models[0].stop_after = 0;
	start_helper(read_input0, NULL);
	zassert_equal(helper_result, 1, "the first read is stuck");
	zassert_equal(read_inputs(ADC12, BIT(0), &buf, 1), -ETIMEDOUT);
	zassert_ok(k_thread_join(&helper, K_MSEC(100)));
	zassert_equal(helper_result, -ETIMEDOUT);
	zassert_true(elapsed_us(start) < 25000U);
}

static void alp_read(void *adc, void *b, void *c)
{
	int32_t raw;

	ARG_UNUSED(b);
	ARG_UNUSED(c);
	helper_result = alp_adc_read_raw(adc, &raw);
}

ZTEST(adc_alif_limit, test_close_returns_during_a_stuck_read)
{
	const alp_adc_config_t cfg = { .channel_id = 0 };
	alp_adc_t             *adc = alp_adc_open(&cfg);
	int32_t                raw;

	zassert_not_null(adc);
	models[0].stop_after = 0;
	start_helper(alp_read, adc);
	zassert_equal(helper_result, 1);
	alp_adc_close(adc);
	zassert_ok(k_thread_join(&helper, K_MSEC(100)));
	zassert_equal(helper_result, ALP_ERR_TIMEOUT);

	models[0].stop_after = NEVER_STOPS;
	adc                  = alp_adc_open(&cfg);
	zassert_not_null(adc, "the handle can be used again");
	zassert_equal(alp_adc_read_raw(adc, &raw), ALP_OK);
	zassert_equal((uint32_t)raw, sample_of(&models[0], 0));
	alp_adc_close(adc);
}

ZTEST(adc_alif_limit, test_two_inputs_alternating)
{
	const alp_adc_config_t cfg0 = { .channel_id = 0 }; /* input 0 */
	const alp_adc_config_t cfg1 = { .channel_id = 1 }; /* input 6 */
	alp_adc_t             *adc0 = alp_adc_open(&cfg0);
	alp_adc_t             *adc1 = alp_adc_open(&cfg1);
	int32_t                raw;

	zassert_not_null(adc0);
	zassert_not_null(adc1);
	for (int i = 0; i < 3; i++) {
		zassert_equal(alp_adc_read_raw(adc0, &raw), ALP_OK, "round %d", i);
		zassert_equal((uint32_t)raw, sample_of(&models[0], 0));
		zassert_equal(alp_adc_read_raw(adc1, &raw), ALP_OK, "round %d", i);
		zassert_equal((uint32_t)raw, sample_of(&models[0], 6));
	}
	alp_adc_close(adc0);
	alp_adc_close(adc1);
}

ZTEST(adc_alif_limit, test_inputs_that_do_not_exist)
{
	uint32_t buf2[2];
	uint32_t buf = GUARD;

	zassert_equal(read_inputs(ADC12, BIT(7), &buf, 1), -EINVAL);
	zassert_equal(read_inputs(ADC24, BIT(4), &buf, 1), -EINVAL);
	zassert_equal(read_inputs(ADC12, 0, &buf, 1), -EINVAL);
	zassert_equal(read_inputs(MULTI, BIT(0) | BIT(7), buf2, 2), -EINVAL);
	zassert_equal(buf, GUARD);
}

static void setup_input6(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	setup_input(ADC12, 6);
	helper_result = 0;
}

ZTEST(adc_alif_limit, test_setup_during_a_read)
{
	uint32_t buf = GUARD;

	/* The helper sets up input 6 while input 0 is being converted. */
	models[0].conv_us = 5000;
	k_thread_create(&helper,
	                helper_stack,
	                K_THREAD_STACK_SIZEOF(helper_stack),
	                setup_input6,
	                NULL,
	                NULL,
	                NULL,
	                K_PRIO_PREEMPT(1),
	                0,
	                K_MSEC(1));
	zassert_ok(read_inputs(ADC12, BIT(0), &buf, 1));
	zassert_equal(buf, sample_of(&models[0], 0));
	zassert_ok(k_thread_join(&helper, K_MSEC(100)));
}

ZTEST(adc_alif_limit, test_setup_returns_during_a_stuck_read)
{
	models[0].stop_after = 0;
	start_helper(read_input0, NULL);
	zassert_equal(helper_result, 1);
	setup_input(ADC12, 6);
	zassert_ok(k_thread_join(&helper, K_MSEC(100)));
	zassert_equal(helper_result, -ETIMEDOUT);
}

ZTEST(adc_alif_limit, test_shared_registers_are_locked)
{
	uint32_t buf;

	shared_unlocked = false;
	setup_input_mode(ADC12, 0, true);
	setup_input_mode(MULTI, 0, true);
	setup_input_mode(ADC24, 0, true);
	zassert_ok(read_inputs(ADC12, BIT(0), &buf, 1));
	zassert_false(shared_unlocked);
	zassert_not_equal(aon_periph, 0);
}

ZTEST(adc_alif_limit, test_scan_order_after_another_read)
{
	uint32_t buf[3];

	setup_input(MULTI, 5);
	zassert_ok(read_inputs(MULTI, BIT(5), buf, 1));
	zassert_ok(read_inputs(MULTI, BIT(0) | BIT(2) | BIT(5), buf, 3));
	zassert_equal(buf[0], sample_of(&models[1], 0));
	zassert_equal(buf[1], sample_of(&models[1], 2));
	zassert_equal(buf[2], sample_of(&models[1], 5));
}

ZTEST(adc_alif_limit, test_several_inputs_on_a_single_scan_node)
{
	uint32_t buf[2] = { GUARD, GUARD };
	uint32_t starts = models[0].starts;
	int64_t  start  = k_uptime_ticks();

	zassert_equal(read_inputs(ADC12, BIT(0) | BIT(6), buf, 2), -ENOTSUP);
	zassert_true(elapsed_us(start) < 1000U);
	zassert_equal(models[0].starts, starts, "nothing may start");
	zassert_equal(buf[0], GUARD);
}

ZTEST(adc_alif_limit, test_single_ended_and_differential_in_turn)
{
	const alp_adc_config_t single_cfg = { .channel_id = 0 }; /* input 0 */
	const alp_adc_config_t diff_cfg   = { .channel_id = 2 }; /* input 1 */
	int32_t                raw;

	for (int order = 0; order < 2; order++) {
		alp_adc_t *first  = alp_adc_open(order == 0 ? &single_cfg : &diff_cfg);
		alp_adc_t *second = alp_adc_open(order == 0 ? &diff_cfg : &single_cfg);
		alp_adc_t *single = (order == 0) ? first : second;
		alp_adc_t *diff   = (order == 0) ? second : first;

		zassert_not_null(first);
		zassert_not_null(second);
		for (int i = 0; i < 3; i++) {
			zassert_equal(alp_adc_read_raw(single, &raw), ALP_OK);
			zassert_equal((uint32_t)raw, sample_of(&models[0], 0));
			zassert_false(models[0].differential, "order %d, round %d", order, i);
			zassert_equal(alp_adc_read_raw(diff, &raw), ALP_OK);
			zassert_equal((uint32_t)raw, sample_of(&models[0], 1));
			zassert_true(models[0].differential, "order %d, round %d", order, i);
			zassert_true(models[0].gain_on);
		}
		alp_adc_close(first);
		alp_adc_close(second);
	}
}

ZTEST(adc_alif_limit, test_gain_is_written_at_setup_only)
{
	static const struct {
		const struct device *dev;
		uint32_t             field; /* gain and enable */
		uint32_t             value; /* the 12 dB of the devicetree */
	} adcs[] = {
		{ ADC12, 0xFU, (4U << 1) | 1U },
		{ MULTI, 0xFU << 4, ((4U << 1) | 1U) << 4 },
		{ ADC24, 0xFU << 16, ((2U << 1) | 1U) << 16 },
	};
	uint32_t others;
	uint32_t buf;

	for (size_t i = 0; i < ARRAY_SIZE(adcs); i++) {
		/* Another gain in the register: one write, no step in between. */
		aon_periph = (0x5A505A50U & ~adcs[i].field) | (adcs[i].field & 0xEEEEEEEEU);
		others     = aon_periph & ~adcs[i].field;
		aon_writes = 0;
		setup_input_mode(adcs[i].dev, 0, true);
		zassert_equal(aon_periph, others | adcs[i].value, "ADC %zu: 0x%x", i, aon_periph);
		zassert_equal(aon_writes, 1, "ADC %zu: %u writes", i, aon_writes);

		/* The right gain is there already. */
		setup_input_mode(adcs[i].dev, 1, true);
		setup_input_mode(adcs[i].dev, 2, false);
		zassert_ok(read_inputs(adcs[i].dev, BIT(0), &buf, 1));
		zassert_ok(read_inputs(adcs[i].dev, BIT(2), &buf, 1));
		zassert_ok(read_inputs(adcs[i].dev, BIT(1), &buf, 1));
		zassert_equal(aon_writes, 1, "ADC %zu: %u writes", i, aon_writes);
	}
}

ZTEST(adc_alif_limit, test_mode_is_per_adc)
{
	uint32_t buf;

	setup_input_mode(ADC12, 0, true);
	setup_input_mode(MULTI, 0, false);
	zassert_ok(read_inputs(ADC12, BIT(0), &buf, 1));
	zassert_ok(read_inputs(MULTI, BIT(0), &buf, 1));
	zassert_false(models[1].differential);
	zassert_not_equal(models[0].reg[REG_ANALOG1 / 4] & BIT(1), 0, "the other ADC keeps its mode");
}

ZTEST(adc_alif_limit, test_mixed_modes_in_one_read)
{
	uint32_t buf[2] = { GUARD, GUARD };
	uint32_t starts = models[1].starts;
	uint32_t sequencer;

	setup_input_mode(MULTI, 1, true);
	setup_input_mode(MULTI, 2, true);
	sequencer = models[1].reg[REG_SEQUENCER / 4];
	zassert_equal(read_inputs(MULTI, BIT(0) | BIT(1), buf, 2), -EINVAL);
	zassert_equal(models[1].starts, starts, "nothing may start");
	zassert_equal(models[1].reg[REG_SEQUENCER / 4], sequencer);
	zassert_equal(buf[0], GUARD);

	zassert_ok(read_inputs(MULTI, BIT(1) | BIT(2), buf, 2));
	zassert_true(models[1].differential);
}

ZTEST_SUITE(adc_alif_limit, NULL, NULL, before, NULL, NULL);
