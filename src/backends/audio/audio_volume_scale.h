/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Software volume scale for the Zephyr audio-out backend (#3203):
 * out[i] = sat16((in[i] * volume_q8) >> 8), volume_q8 in Q8.8.
 *
 * With CMSIS-DSP linked this is arm_scale_q15(in, volume_q8, 7, ...),
 * which is bit-identical to the portable loop for every
 * volume_q8 in 0..INT16_MAX (z_out_set_volume() only produces 0..256):
 *  - scalar and DSP-extension builds compute
 *    sat16((in * scaleFract) >> (15 - shift)) = sat16((in * volume_q8) >> 8),
 *    the same expression as the portable loop;
 *  - Helium computes sat16(sat32((in * scaleFract) << 7) >> 15).  While
 *    |in * volume_q8| < 2^24 the << 7 does not saturate and
 *    ((p << 7) >> 15) == (p >> 8) (both are floor(p / 256)).  At or above
 *    2^24, p >> 8 is at least 2^16 in magnitude and the saturated value
 *    >> 15 is 65535 or -65536, so both paths saturate to the same int16
 *    rail.
 *
 * Header-only, no Zephyr includes, so tests/unit/dsp_cmsis_parity can
 * check it on native_sim with no I2S device.
 */

#ifndef ALP_AUDIO_VOLUME_SCALE_H
#define ALP_AUDIO_VOLUME_SCALE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "alp_sat.h"

#if defined(ALP_HAS_CMSIS_DSP) && (ALP_HAS_CMSIS_DSP == 1)
#include <arm_math.h>
#define ALP_AUDIO_VOLUME_USE_CMSIS 1
#else
#define ALP_AUDIO_VOLUME_USE_CMSIS 0
#endif

/**
 * @brief Scale @p n int16 samples by the Q8.8 gain @p volume_q8.
 *
 * @param[in]  src        Input samples.
 * @param[out] dst        Output samples; may not overlap @p src partially.
 * @param[in]  n          Sample count (all channels).
 * @param[in]  volume_q8  Q8.8 gain, 0..INT16_MAX (0x0100 = unity).
 */
static inline void
alp_audio_scale_s16(const int16_t *src, int16_t *dst, size_t n, uint16_t volume_q8)
{
#if ALP_AUDIO_VOLUME_USE_CMSIS
	/* Helium arm_scale_q15 loads 8 samples per step and does not
	 * predicate the last load, so it reads up to 7 int16 past the end of
	 * src when n % 8 != 0.  src is the caller's alp_audio_out_write()
	 * buffer and may end at a memory-region boundary, so the tail goes
	 * through a local 8-sample copy instead. */
	const size_t body = n & ~(size_t)7u;
	if (body > 0u) {
		arm_scale_q15(src, (q15_t)volume_q8, 7, dst, (uint32_t)body);
	}
	if (body < n) {
		q15_t tail[8] = { 0 };
		memcpy(tail, &src[body], (n - body) * sizeof(int16_t));
		arm_scale_q15(tail, (q15_t)volume_q8, 7, tail, 8u);
		memcpy(&dst[body], tail, (n - body) * sizeof(int16_t));
	}
#else
	for (size_t i = 0u; i < n; ++i) {
		dst[i] = alp_sat_s16(((int32_t)src[i] * volume_q8) >> 8);
	}
#endif
}

#endif /* ALP_AUDIO_VOLUME_SCALE_H */
