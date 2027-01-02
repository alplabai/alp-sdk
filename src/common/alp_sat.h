/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Signed-saturation helper for the DSP and audio paths (#3203).
 *
 * On a Zephyr Cortex-M build this is CMSIS-Core's __SSAT, one SSAT
 * instruction on every core with the saturation extension (CMSIS-Core
 * supplies a C fallback on Armv6-M).  Everywhere else -- native_sim, the
 * Cortex-A55 Yocto/plain-CMake builds, bare metal without CMSIS-Core -- it
 * is the plain compare-and-clamp.  Both give the same result for every
 * int32_t input.
 *
 * Internal only: NOT part of the public Alp ABI, and never re-exported
 * under include/alp/.
 */

#ifndef ALP_SAT_H
#define ALP_SAT_H

#include <stdint.h>

#if defined(__ZEPHYR__) && defined(CONFIG_CPU_CORTEX_M)
#include <cmsis_core.h>
#define ALP_SAT_USE_CMSIS_CORE 1
#else
#define ALP_SAT_USE_CMSIS_CORE 0
#endif

/**
 * @brief Saturate @p x to the int16_t range [INT16_MIN, INT16_MAX].
 */
static inline int16_t alp_sat_s16(int32_t x)
{
#if ALP_SAT_USE_CMSIS_CORE
	return (int16_t)__SSAT(x, 16);
#else
	if (x > INT16_MAX) {
		return INT16_MAX;
	}
	if (x < INT16_MIN) {
		return INT16_MIN;
	}
	return (int16_t)x;
#endif
}

#endif /* ALP_SAT_H */
