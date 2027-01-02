/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Shared Alif Secure Enclave result -> alp_status_t mapping (#3248).
 *
 * Used by the storage, mproc, power, power-profile, security and soc_info
 * backends for the Secure Enclave (SE).  Not every SE result goes through it:
 * the security backend returns ALP_ERR_IO for any transport failure of a hash
 * or AEAD request, and the update_log metadata backend returns
 * ALP_ERR_NOSUPPORT.  Do not add a private copy to a backend:
 * tests/scripts/test_aen_se_backend_scope.py rejects one.
 *
 * Internal header.  It needs no vendor header, so host tests can include it.
 */

#ifndef ALP_COMMON_ALIF_SE_RC_H_
#define ALP_COMMON_ALIF_SE_RC_H_

#include <errno.h>

#include "alp/peripheral.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Map an Alif Secure Enclave service result to an @ref alp_status_t.
 *
 * @p rc is either the return value of an `se_service_*` call or the
 * `resp_error_code` field of an SE response packet.  So it mixes two
 * kinds of value:
 *  - negative: an errno from the transport (`-EINVAL` bad argument,
 *    `-EAGAIN` timeout, `-EBUSY` SE busy);
 *  - positive: an SE firmware error code.  The SE answered but refused
 *    or failed the request.
 *
 * @par Why this is not alp_status_from_zephyr_errno()
 *      That mapper (alp_errno.h) is for Zephyr driver calls and differs
 *      from this one in more than one arm:
 *       - `-EAGAIN` is @ref ALP_ERR_TIMEOUT there, because a driver
 *         reports an expired transfer deadline with it.  Here it means
 *         that the SE did not answer within the bounded wait of the
 *         client, so the service is not available yet.
 *       - `-EBUSY` is @ref ALP_ERR_BUSY there.  Here the SE is occupied,
 *         which the caller handles in the same way as no answer: try
 *         again later.
 *       - Other negative values, such as `-ETIMEDOUT` or `-ENODEV`, have
 *         their own status there.  Here they are all @ref ALP_ERR_IO.
 *      The callers of the SE backends see these values, so moving to the
 *      Zephyr mapper would change behaviour.
 *
 * @param[in] rc  0, a negative transport errno or a positive SE firmware
 *                error code.
 * @return @ref ALP_OK for 0, @ref ALP_ERR_INVAL for `-EINVAL`,
 *         @ref ALP_ERR_NOT_READY for `-EAGAIN` and `-EBUSY`, and
 *         @ref ALP_ERR_IO for anything else, including every positive value.
 */
static inline alp_status_t se_rc_to_alp(int rc)
{
	switch (rc) {
	case 0:
		return ALP_OK;
	case -EINVAL:
		return ALP_ERR_INVAL;
	case -EAGAIN:
	case -EBUSY:
		return ALP_ERR_NOT_READY;
	default:
		return ALP_ERR_IO;
	}
}

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* ALP_COMMON_ALIF_SE_RC_H_ */
