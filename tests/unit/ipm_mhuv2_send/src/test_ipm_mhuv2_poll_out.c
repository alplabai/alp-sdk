/*
 * Copyright (c) 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * alp-sdk#3273: ACCESS_REQUEST after mhuv2_poll_out(). It has to stay raised
 * while the posted word is unread, and to go down once a later call finds the
 * word read.
 *
 * test_ipm_mhuv2_send.c uses plain memory for the registers, where a posted
 * word never shows up in CH_ST: every word looks read at once. Here a write to
 * CH_SET lands in CH_ST, so a word stays unread until the test clears it.
 */
#include <zephyr/ztest.h>

#ifndef ALP_TEST_IPM_POLL_API_MISSING
#include <zephyr/drivers/ipm.h>
#include <zephyr/kernel.h>

/* The header marks the status registers const; the driver has to be able to
 * write CH_ST here. */
#define const
#include "../../../../zephyr/drivers/ipm/ipm_arm_mhuv2.h"
#undef const
#define CH_SET CH_ST

#pragma GCC diagnostic ignored "-Wunused-function"
/* The header's irq_init_func_t has lost its const too. */
#pragma GCC diagnostic ignored "-Wdiscarded-qualifiers"
#include "../../../../zephyr/drivers/ipm/ipm_arm_mhuv2.c"

#define FIRST_WORD  0x80000000u /* bit 0 clear: the whole word counts */
#define SECOND_WORD 0xA5A5A5A5u

static struct MHUV2_SND           g_regs;
static struct mhuv2_device_config g_cfg;
static struct mhuv2_device_data   g_data = { .max_ch = 1 };
static const struct device g_dev = { .config = &g_cfg, .api = &mhuv2_driver_api, .data = &g_data };

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	memset((void *)&g_regs, 0, sizeof(g_regs));
	memset(&g_cfg, 0, sizeof(g_cfg));
	g_cfg.irq_type                    = true;
	g_regs.ACCESS_READY               = MHU_ACC_RDY;
	DEVICE_MMIO_ROM_PTR(&g_dev)->addr = (mm_reg_t)&g_regs;
}

ZTEST_SUITE(ipm_mhuv2_poll_out, NULL, NULL, before, NULL, NULL);

static int post(uint32_t word, k_timeout_t timeout)
{
	return mhuv2_poll_out(&g_dev, 0, &word, sizeof(word), timeout);
}

static void check_unread_word_keeps_access(k_timeout_t timeout)
{
	zassert_equal(post(FIRST_WORD, timeout), -EAGAIN);
	zassert_equal(g_regs.CHANNEL[0].CH_ST, FIRST_WORD);
	zassert_equal(g_regs.ACCESS_REQUEST, MHU_ACC_REQ, "the word is still in flight");

	/* A retry leaves both alone. */
	zassert_equal(post(SECOND_WORD, timeout), -EBUSY);
	zassert_equal(g_regs.CHANNEL[0].CH_ST, FIRST_WORD, "the unread word must survive");
	zassert_equal(g_regs.ACCESS_REQUEST, MHU_ACC_REQ, "a retry must not drop it either");

	/* Read at last: the next call can post again. */
	g_regs.CHANNEL[0].CH_ST = 0;
	zassert_equal(post(SECOND_WORD, timeout), -EAGAIN);
	zassert_equal(g_regs.CHANNEL[0].CH_ST, SECOND_WORD);
	zassert_equal(g_regs.ACCESS_REQUEST, MHU_ACC_REQ);
}

ZTEST(ipm_mhuv2_poll_out, test_unread_word_keeps_access_without_wait)
{
	check_unread_word_keeps_access(K_NO_WAIT);
}

ZTEST(ipm_mhuv2_poll_out, test_unread_word_keeps_access_after_wait)
{
	check_unread_word_keeps_access(K_USEC(100));
}

ZTEST(ipm_mhuv2_poll_out, test_leftover_access_goes_down_when_not_granted)
{
	/* The earlier word was read, and now the receiver grants no access. */
	g_regs.ACCESS_REQUEST = MHU_ACC_REQ;
	g_regs.ACCESS_READY   = 0;
	zassert_equal(post(SECOND_WORD, K_NO_WAIT), -EBUSY);
	zassert_equal(g_regs.CHANNEL[0].CH_ST, 0, "nothing may be posted");
	zassert_equal(g_regs.ACCESS_REQUEST, 0);
}
#endif /* ALP_TEST_IPM_POLL_API_MISSING */
