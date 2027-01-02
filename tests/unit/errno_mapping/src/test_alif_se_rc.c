/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Tests for the Alif Secure Enclave result mapping in
 * src/common/alif_se_rc.h (issue #3248).  All Secure Enclave backends share
 * it, so every case is pinned here.
 */

#include <errno.h>
#include <limits.h>

#include <zephyr/ztest.h>

#include "alif_se_rc.h"
#include "alp_errno.h"

ZTEST_SUITE(alp_alif_se_rc, NULL, NULL, NULL, NULL, NULL);

ZTEST(alp_alif_se_rc, test_zero_is_ok)
{
	zassert_equal(se_rc_to_alp(0), ALP_OK);
}

ZTEST(alp_alif_se_rc, test_transport_errno_arms)
{
	zassert_equal(se_rc_to_alp(-EINVAL), ALP_ERR_INVAL);
	zassert_equal(se_rc_to_alp(-EAGAIN), ALP_ERR_NOT_READY);
	zassert_equal(se_rc_to_alp(-EBUSY), ALP_ERR_NOT_READY);
}

ZTEST(alp_alif_se_rc, test_other_negative_errno_is_io)
{
	zassert_equal(se_rc_to_alp(-EIO), ALP_ERR_IO);
	zassert_equal(se_rc_to_alp(-ETIMEDOUT), ALP_ERR_IO);
	zassert_equal(se_rc_to_alp(-ENODEV), ALP_ERR_IO);
	zassert_equal(se_rc_to_alp(INT_MIN), ALP_ERR_IO);
}

/* A positive value is a Secure Enclave firmware error code, not an errno.
 * Even one with the same number as an errno must not match an errno arm. */
ZTEST(alp_alif_se_rc, test_positive_se_error_code_is_io)
{
	zassert_equal(se_rc_to_alp(1), ALP_ERR_IO);
	zassert_equal(se_rc_to_alp(EINVAL), ALP_ERR_IO);
	zassert_equal(se_rc_to_alp(EAGAIN), ALP_ERR_IO);
	zassert_equal(se_rc_to_alp(EBUSY), ALP_ERR_IO);
	zassert_equal(se_rc_to_alp(INT_MAX), ALP_ERR_IO);
}

/* The difference from the Zephyr driver mapper is intended.  See the comment
 * on se_rc_to_alp() before making the two agree. */
ZTEST(alp_alif_se_rc, test_differs_from_zephyr_errno_mapper)
{
	zassert_equal(alp_status_from_zephyr_errno(-EAGAIN), ALP_ERR_TIMEOUT);
	zassert_equal(alp_status_from_zephyr_errno(-EBUSY), ALP_ERR_BUSY);
	zassert_not_equal(se_rc_to_alp(-EAGAIN), alp_status_from_zephyr_errno(-EAGAIN));
	zassert_not_equal(se_rc_to_alp(-EBUSY), alp_status_from_zephyr_errno(-EBUSY));
}
