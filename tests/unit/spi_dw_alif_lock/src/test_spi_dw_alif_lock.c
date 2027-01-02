/*
 * Copyright (c) 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Two threads on one SPI controller (#3247).  The real driver,
 * zephyr/drivers/spi/spi_dw_alif.c, runs here against a model of the
 * controller: two FIFOs in internal loopback, which SSIENR = 0 empties.  A
 * data register write with SSIENR = 0 counts as an error: on an E1M-AEN803 the
 * old lock order ended in a bus fault.
 *
 * No devicetree node with its compatible exists in this test, so the driver
 * makes no device of its own; the one below is built by hand.
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "../../../../zephyr/drivers/spi/spi_dw_alif.c"

#define DEPTH 16u
#define LEN   100u

/* ---- The controller ---- */

struct fifo {
	uint32_t slot[DEPTH];
	unsigned n;
};

static struct {
	bool        enabled;
	bool        loopback;
	uint32_t    reg[0x100 / 4];
	struct fifo tx;
	struct fifo rx;

	k_tid_t  user;         /* whose transfer is running */
	unsigned foreign_off;  /* SSIENR cleared by another thread meanwhile */
	unsigned bad_writes;   /* registers that need SSIENR = 0, written with 1 */
	unsigned dr_while_off; /* data register writes with SSIENR = 0 */
	unsigned overflows;
	unsigned dr_writes;
	unsigned wake_at; /* let the other thread run at this DR write */
} hw;

static K_SEM_DEFINE(wake, 0, 1);

static void push(struct fifo *f, uint32_t v)
{
	if (f->n == DEPTH) {
		hw.overflows++;
		return;
	}
	f->slot[f->n++] = v;
}

static uint32_t pop(struct fifo *f)
{
	if (f->n == 0u) return 0u;

	const uint32_t v = f->slot[0];

	f->n--;
	memmove(&f->slot[0], &f->slot[1], f->n * sizeof(f->slot[0]));
	return v;
}

static uint32_t hw_read(uint8_t size, mm_reg_t base, uint32_t off)
{
	ARG_UNUSED(size);
	ARG_UNUSED(base);
	switch (off) {
	case DW_SPI_REG_DR:
		return pop(&hw.rx);
	case DW_SPI_REG_RXFLR:
		/* One frame per look at the level, so both FIFOs are in use. */
		if (hw.enabled && hw.loopback && hw.tx.n != 0u) push(&hw.rx, pop(&hw.tx));
		return hw.rx.n;
	case DW_SPI_REG_TXFLR:
		return hw.tx.n;
	case DW_SPI_REG_ISR:
		return (hw.rx.n != 0u) ? DW_SPI_ISR_RXFIS : 0u;
	default:
		return hw.reg[off / 4u];
	}
}

static void hw_write(uint8_t size, uint32_t data, mm_reg_t base, uint32_t off)
{
	ARG_UNUSED(size);
	ARG_UNUSED(base);
	if (off == DW_SPI_REG_DR) {
		if (hw.enabled) {
			push(&hw.tx, data);
		} else {
			hw.dr_while_off++;
		}
		if (++hw.dr_writes == hw.wake_at) k_sem_give(&wake);
		return;
	}
	if (hw.enabled &&
	    (off == DW_SPI_REG_CTRLR0 || off == DW_SPI_REG_CTRLR1 || off == DW_SPI_REG_BAUDR)) {
		hw.bad_writes++;
	}
	hw.reg[off / 4u] = data;
}

static void hw_set_bit(uint8_t bit, mm_reg_t base, uint32_t off)
{
	ARG_UNUSED(base);
	zassert_true(off == DW_SPI_REG_SSIENR && bit == DW_SPI_SSIENR_SSIEN_BIT);
	hw.enabled = true;
	hw.user    = k_current_get();
}

static void hw_clear_bit(uint8_t bit, mm_reg_t base, uint32_t off)
{
	ARG_UNUSED(base);
	zassert_true(off == DW_SPI_REG_SSIENR && bit == DW_SPI_SSIENR_SSIEN_BIT);
	if (hw.user != NULL && hw.user != k_current_get()) hw.foreign_off++;
	hw.enabled = false;
	hw.user    = NULL;
	hw.tx.n    = 0u;
	hw.rx.n    = 0u;
}

static int hw_test_bit(uint8_t bit, mm_reg_t base, uint32_t off)
{
	ARG_UNUSED(bit);
	ARG_UNUSED(base);
	ARG_UNUSED(off);
	return 0; /* SR.BUSY, and ICR, where the read is what counts */
}

/* ---- Its device ---- */

#define CONFIG(target_mode) \
	{ \
		.clock_frequency = 100000000u, \
		.serial_target   = (target_mode), \
		.fifo_depth      = DEPTH, \
		.max_xfer_size   = 16u, \
		.read_func       = hw_read, \
		.write_func      = hw_write, \
		.set_bit_func    = hw_set_bit, \
		.clear_bit_func  = hw_clear_bit, \
		.test_bit_func   = hw_test_bit, \
	}

static const struct spi_dw_config controller_cfg = CONFIG(false);
static const struct spi_dw_config target_cfg     = CONFIG(true);
static struct spi_dw_data         data;
static struct device_state        state = { .initialized = true };

static const struct device controller = { .name   = "spi",
	                                      .config = &controller_cfg,
	                                      .api    = &dw_spi_api,
	                                      .state  = &state,
	                                      .data   = &data };
static const struct device target     = { .name   = "spi-target",
	                                      .config = &target_cfg,
	                                      .api    = &dw_spi_api,
	                                      .state  = &state,
	                                      .data   = &data };

#define OPERATION (SPI_WORD_SET(8) | SPI_TRANSFER_MSB)

static const struct spi_config cfg_a = {
	.frequency = 1000000u,
	.operation = SPI_OP_MODE_CONTROLLER | SPI_MODE_LOOP | OPERATION,
};
static const struct spi_config cfg_b = {
	.frequency = 2000000u,
	.operation = SPI_OP_MODE_CONTROLLER | SPI_MODE_LOOP | OPERATION,
};
static const struct spi_config cfg_target = {
	.operation = SPI_OP_MODE_PERIPHERAL | OPERATION,
};

struct job {
	const struct spi_config *cfg;
	uint8_t                  tx[LEN];
	uint8_t                  rx[LEN];
	int                      rc;
};

static struct job job_a;
static struct job job_b;

static void run_job(struct job *j)
{
	const struct spi_buf     t  = { .buf = j->tx, .len = LEN };
	const struct spi_buf     r  = { .buf = j->rx, .len = LEN };
	const struct spi_buf_set ts = { .buffers = &t, .count = 1u };
	const struct spi_buf_set rs = { .buffers = &r, .count = 1u };

	j->rc = spi_dw_transceive(&controller, j->cfg, &ts, &rs);
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	memset(&hw, 0, sizeof(hw));
	hw.loopback = true;
	k_sem_reset(&wake);

	memset(&data, 0, sizeof(data));
	data.dwc_ssi = 1u;
	k_sem_init(&data.ctx.lock, 1, 1);
	k_sem_init(&data.ctx.sync, 0, 1);

	job_a = (struct job){ .cfg = &cfg_a, .rc = 1 };
	job_b = (struct job){ .cfg = &cfg_b, .rc = 1 };
	for (unsigned i = 0u; i < LEN; i++) {
		job_a.tx[i] = (uint8_t)(i + 1u);
		job_b.tx[i] = (uint8_t)(0xFFu - i);
	}
}

static void check_job(const struct job *j, const char *name)
{
	zassert_equal(j->rc, 0, "%s: rc %d", name, j->rc);
	zassert_mem_equal(j->rx, j->tx, LEN, "%s: wrong data", name);
}

/* ---- Tests ---- */

static K_THREAD_STACK_DEFINE(stack_a, 4096);
static K_THREAD_STACK_DEFINE(stack_b, 4096);
static struct k_thread thread_a;
static struct k_thread thread_b;

static void entry(void *j, void *wait_first, void *unused)
{
	ARG_UNUSED(unused);
	if (wait_first != NULL) k_sem_take(&wake, K_FOREVER);
	run_job(j);
}

/* B has the higher priority and starts while bytes of A are in the FIFOs. */
ZTEST(spi_dw_alif_lock, test_second_thread_waits_with_its_hands_off)
{
	hw.wake_at = LEN / 2u;
	k_thread_create(&thread_a,
	                stack_a,
	                K_THREAD_STACK_SIZEOF(stack_a),
	                entry,
	                &job_a,
	                NULL,
	                NULL,
	                K_PRIO_PREEMPT(5),
	                0,
	                K_NO_WAIT);
	k_thread_create(&thread_b,
	                stack_b,
	                K_THREAD_STACK_SIZEOF(stack_b),
	                entry,
	                &job_b,
	                &wake,
	                NULL,
	                K_PRIO_PREEMPT(3),
	                0,
	                K_NO_WAIT);
	zassert_ok(k_thread_join(&thread_a, K_SECONDS(30)));
	zassert_ok(k_thread_join(&thread_b, K_SECONDS(30)));

	/* Both are reported, whichever comes first. */
	zexpect_equal(hw.foreign_off, 0u, "SSIENR cleared under the transfer of another thread");
	zexpect_equal(hw.dr_while_off, 0u, "%u DR writes with SSIENR = 0", hw.dr_while_off);
	check_job(&job_a, "first thread");
	check_job(&job_b, "second thread");
	zassert_equal(hw.overflows, 0u);
}

/* The move must not lose the disable: the first transfer finds SSIENR = 1. */
ZTEST(spi_dw_alif_lock, test_registers_are_written_with_the_controller_off)
{
	hw.enabled = true;
	run_job(&job_a);
	check_job(&job_a, "controller");
	zassert_equal(hw.bad_writes, 0u, "CTRLR0, CTRLR1 or BAUDR written with SSIENR = 1");
	zassert_equal(hw.dr_while_off, 0u, "DR written with SSIENR = 0");
	zassert_false(hw.enabled);
}

static void remote_controller(void *n, void *b, void *c)
{
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	for (unsigned i = 0u; i < POINTER_TO_UINT(n); i++) {
		push(&hw.rx, 0x50u + i);
	}
	hw.user = k_current_get(); /* the interrupt ends the transfer, that is no mistake */
	spi_dw_isr(&target);
}

ZTEST(spi_dw_alif_lock, test_target_mode_too)
{
	uint8_t                  rx[4] = { 0 };
	const struct spi_buf     r     = { .buf = rx, .len = sizeof(rx) };
	const struct spi_buf_set rs    = { .buffers = &r, .count = 1u };

	hw.enabled  = true;
	hw.loopback = false;
	/* Runs as soon as this thread waits for the end of its transfer. */
	k_thread_create(&thread_a,
	                stack_a,
	                K_THREAD_STACK_SIZEOF(stack_a),
	                remote_controller,
	                UINT_TO_POINTER(sizeof(rx)),
	                NULL,
	                NULL,
	                K_PRIO_PREEMPT(5),
	                0,
	                K_NO_WAIT);
	zassert_equal(spi_dw_transceive(&target, &cfg_target, NULL, &rs), (int)sizeof(rx));
	zassert_ok(k_thread_join(&thread_a, K_SECONDS(5)));
	zassert_equal(rx[0], 0x50u);
	zassert_equal(rx[3], 0x53u);
	zassert_equal(hw.bad_writes, 0u, "CTRLR0 or CTRLR1 written with SSIENR = 1");
}

/* A refused transfer must give the lock back. */
ZTEST(spi_dw_alif_lock, test_a_refused_transfer_releases_the_lock)
{
	job_a.cfg = &cfg_target; /* not possible on a controller */
	run_job(&job_a);
	zassert_equal(job_a.rc, -ENOTSUP);
	run_job(&job_b);
	check_job(&job_b, "after the refusal");
}

ZTEST_SUITE(spi_dw_alif_lock, NULL, NULL, before, NULL, NULL);
