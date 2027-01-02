/*
 * Copyright (c) 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * alp-sdk#3273: the whole-chip restart request to the Alif Secure Enclave
 * (zephyr/soc-bridge/alif/se_soc_reset.c) against two fake IPM mailboxes.
 *
 * The fakes return at once, so these tests prove the calls, the message and
 * the return values. How long an attempt takes on silicon is measured by
 * tests/zephyr/aen_se_soc_reset.
 *
 * NOT covered: the memory barrier and the cache flush before the post. Both do
 * nothing on native_sim, so removing them does not fail a test here.
 */
#include <zephyr/ztest.h>

#ifdef ALP_TEST_IPM_POLL_API_MISSING
/* Only the patched Zephyr has ipm_poll_out()/ipm_poll_in()
 * (zephyr/patches/zephyr/0002-ipm-add-poll-out-poll-in.patch). */
ZTEST_SUITE(alif_se_soc_reset, NULL, NULL, NULL, NULL, NULL);

ZTEST(alif_se_soc_reset, test_needs_patched_ipm_api)
{
	ztest_test_skip();
}
#else
/* The real TU, so that the test can look at its static message buffer. */
#include "../../../../zephyr/soc-bridge/alif/se_soc_reset.c"

#define GLOBAL_ADDR 0x58801234u

/* What the fakes saw and what they answer. */
static struct {
	int              out_calls;
	int              in_calls;
	int              busy_left; /* poll_out calls that still answer -EBUSY */
	int              out_ret;   /* poll_out's answer once it is not busy */
	bool             answer_pending;
	uint32_t         out_id;
	uint32_t         out_word;
	k_timeout_t      out_timeout;
	k_timeout_t      in_timeout;
	service_header_t msg_at_post;
	const void      *translated;
	bool             caller_locked; /* the test itself holds irq_lock() */
} f;

#define TX_NODE DT_NODELABEL(fake_tx)
#define RX_NODE DT_NODELABEL(fake_rx)

static bool interrupts_locked(void)
{
	unsigned int key    = irq_lock();
	bool         locked = !arch_irq_unlocked(key);

	irq_unlock(key);
	return locked;
}

uint32_t local_to_global(const volatile void *local_addr)
{
	f.translated = (const void *)local_addr;
	return GLOBAL_ADDR;
}

static int fake_poll_out(const struct device *dev,
                         uint32_t             id,
                         const void          *data,
                         int                  size,
                         k_timeout_t          timeout)
{
	zassert_equal_ptr(dev, DEVICE_DT_GET(TX_NODE), "posted to the wrong mailbox");
	zassert_true(interrupts_locked(), "another sender could get in between");
	zassert_equal(size, (int)sizeof(uint32_t));
	f.out_calls++;
	f.out_id      = id;
	f.out_word    = *(const uint32_t *)data;
	f.out_timeout = timeout;
	f.msg_at_post = *(const service_header_t *)f.translated;
	if (f.busy_left > 0) {
		f.busy_left--;
		return -EBUSY;
	}
	return f.out_ret;
}

static int
fake_poll_in(const struct device *dev, uint32_t id, const void *data, int size, k_timeout_t timeout)
{
	ARG_UNUSED(size);
	zassert_equal_ptr(dev, DEVICE_DT_GET(RX_NODE), "answer read from the wrong mailbox");
	zassert_equal(interrupts_locked(), f.caller_locked, "the wait must not hold the lock");
	zassert_equal(id, 0);
	/* The request goes out before the attempt spends time on the answer. */
	zassert_true(f.out_calls > f.in_calls);
	f.in_calls++;
	f.in_timeout = timeout;
	if (!f.answer_pending) {
		return -EAGAIN;
	}
	f.answer_pending  = false;
	*(uint32_t *)data = 0xdeadbeefu;
	return 0;
}

static int fake_send(const struct device *dev, int wait, uint32_t id, const void *data, int size)
{
	zassert_unreachable("the interrupt-mode send must not be used");
	return -ENOTSUP;
}

static DEVICE_API(ipm, fake_api) = {
	.send     = fake_send,
	.poll_out = fake_poll_out,
	.poll_in  = fake_poll_in,
};

DEVICE_DT_DEFINE(TX_NODE, NULL, NULL, NULL, NULL, POST_KERNEL, 0, &fake_api);
DEVICE_DT_DEFINE(RX_NODE, NULL, NULL, NULL, NULL, POST_KERNEL, 0, &fake_api);

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	memset(&f, 0, sizeof(f));
	/* Garbage: every attempt has to write the whole request. */
	memset(&reset_msg, 0xA5, sizeof(reset_msg));
	DEVICE_DT_GET(TX_NODE)->state->initialized = true;
	DEVICE_DT_GET(RX_NODE)->state->initialized = true;
}

ZTEST_SUITE(alif_se_soc_reset, NULL, NULL, before, NULL, NULL);

static void assert_request(void)
{
	zassert_equal(f.msg_at_post.hdr_service_id, SERVICE_BOOT_RESET_SOC);
	zassert_equal(f.msg_at_post.hdr_flags, 0);
	zassert_equal(f.msg_at_post.hdr_error_code, 0);
	zassert_equal(f.msg_at_post.hdr_padding, 0);
}

ZTEST(alif_se_soc_reset, test_accepted)
{
	zassert_equal(alp_se_soc_reset_try(), 0);
	zassert_equal(f.out_calls, 1);
	zassert_equal(f.in_calls, 1);
	assert_request();
}

ZTEST(alif_se_soc_reset, test_address_is_translated_and_on_channel_0)
{
	zassert_equal(alp_se_soc_reset_try(), 0);
	zassert_equal_ptr(f.translated, &reset_msg);
	zassert_equal(f.out_word, GLOBAL_ADDR);
	zassert_equal(f.out_id, 0);
}

ZTEST(alif_se_soc_reset, test_buffer_has_whole_cache_lines_of_its_own)
{
	zassert_equal((uintptr_t)&reset_msg % MSG_ALIGN, 0);
	zassert_equal(sizeof(reset_msg) % MSG_ALIGN, 0);
}

ZTEST(alif_se_soc_reset, test_busy_then_accepted)
{
	f.busy_left = 2;
	zassert_equal(alp_se_soc_reset_try(), -EBUSY);
	zassert_equal(alp_se_soc_reset_try(), -EBUSY);
	/* The SE may write its error code into the buffer between attempts. */
	reset_msg.hdr.hdr_error_code = 0x77;
	zassert_equal(alp_se_soc_reset_try(), 0);
	zassert_equal(f.out_calls, 3);
	assert_request();
}

ZTEST(alif_se_soc_reset, test_busy_for_ever_is_bounded)
{
	f.busy_left = INT_MAX;
	for (int i = 1; i <= 50; i++) {
		zassert_equal(alp_se_soc_reset_try(), -EBUSY);
		/* One post and one wait per attempt, no loop of its own. */
		zassert_equal(f.out_calls, i);
		zassert_equal(f.in_calls, i);
	}
	zassert_true(K_TIMEOUT_EQ(f.out_timeout, K_USEC(ALP_SE_SOC_RESET_ACK_WAIT_US)));
	zassert_true(K_TIMEOUT_EQ(f.in_timeout, K_USEC(ALP_SE_SOC_RESET_ANSWER_WAIT_US)));
	zassert_false(K_TIMEOUT_EQ(f.out_timeout, K_FOREVER));
	zassert_false(K_TIMEOUT_EQ(f.in_timeout, K_FOREVER));
}

ZTEST(alif_se_soc_reset, test_posted_but_not_read)
{
	f.out_ret = -EAGAIN;
	zassert_equal(alp_se_soc_reset_try(), -EAGAIN);
	zassert_equal(f.in_calls, 1);

	/* The next attempts find our own word unread. The SE can read the
	 * request at any moment, so the buffer has to stay complete. */
	f.busy_left = 2;
	for (int i = 0; i < 2; i++) {
		zassert_equal(alp_se_soc_reset_try(), -EBUSY);
		assert_request();
		zassert_equal(reset_msg.hdr.hdr_service_id, SERVICE_BOOT_RESET_SOC);
	}
}

ZTEST(alif_se_soc_reset, test_old_answer_is_drained_and_is_not_success)
{
	/* The SE is stuck on an answer that nobody has taken. */
	f.answer_pending = true;
	f.busy_left      = 1;
	zassert_equal(alp_se_soc_reset_try(), -EBUSY);
	zassert_false(f.answer_pending);
	zassert_equal(alp_se_soc_reset_try(), 0);
}

ZTEST(alif_se_soc_reset, test_device_not_ready)
{
	zassert_true(alp_se_soc_reset_ready());
	DEVICE_DT_GET(TX_NODE)->state->initialized = false;
	zassert_equal(alp_se_soc_reset_try(), -ENODEV);
	zassert_false(alp_se_soc_reset_ready());
	DEVICE_DT_GET(TX_NODE)->state->initialized = true;
	DEVICE_DT_GET(RX_NODE)->state->initialized = false;
	zassert_equal(alp_se_soc_reset_try(), -ENODEV);
	zassert_false(alp_se_soc_reset_ready());
	zassert_equal(alp_se_soc_reset_try_on(NULL, NULL), -ENODEV);
	zassert_equal(f.out_calls, 0);
	zassert_equal(f.in_calls, 0);
}

static volatile int isr_ret = 1;

static void isr_body(const void *arg)
{
	ARG_UNUSED(arg);
	zassert_true(k_is_in_isr());
	isr_ret = alp_se_soc_reset_try();
}

ZTEST(alif_se_soc_reset, test_from_an_interrupt_and_with_interrupts_locked)
{
	unsigned int key;

	irq_offload(isr_body, NULL);
	zassert_equal(isr_ret, 0);

	key             = irq_lock();
	f.caller_locked = true;
	zassert_equal(alp_se_soc_reset_try(), 0);
	zassert_true(interrupts_locked(), "the caller's lock must survive");
	irq_unlock(key);
	zassert_false(interrupts_locked());
}
#endif /* ALP_TEST_IPM_POLL_API_MISSING */
