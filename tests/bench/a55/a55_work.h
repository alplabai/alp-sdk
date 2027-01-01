/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Inputs and sizes shared by the three programs of this benchmark: the host
 * reference generator (a55_ref.c), the CMSIS-DSP program (a55_dsp.c) and the
 * SDK program (a55_sdk.c).  They MUST see the same numbers, or the result
 * check compares two different problems and the CMSIS-DSP and SDK timings of
 * one function are not comparable.
 */

#ifndef ALP_A55_WORK_H_
#define ALP_A55_WORK_H_

#include <stddef.h>
#include <stdint.h>

#define N_BLOCK 1024 /* FIR, biquad, dot, scale, stats; also the FFT length */
#define N_BINS  (N_BLOCK / 2 + 1)
#define N_TAPS  64 /* the largest FIR <alp/dsp.h> accepts */
#define N_SHORT 8  /* a short FIR: the first N_SHORT of the same taps */
#define N_SECT  4
#define N_MAT   32
#define N_DECIM 960 /* 20 ms of 48 kHz mono, decimated by 3 */
#define N_CMAG  512
#define N_CRC   4096
#define N_STEPS 1000 /* PID and AHRS steps per operation */
#define MAX_OUT 1024

/* One biquad section as <alp/dsp.h> takes it: { b0, b1, b2, a1, a2 }, with
 * a1 and a2 SUBTRACTED.  CMSIS-DSP adds them, so a55_dsp.c negates both. */
static const float k_biquad[5] = { 0.2f, 0.4f, 0.2f, -0.5f, 0.2f };

/* xorshift32: the same sequence on the host and on the target. */
static inline uint32_t a55_rand(uint32_t *s)
{
	uint32_t x = *s;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	return *s = x;
}

/* Uniform in [-1, 1).  24 bits, so the value is exact in a float. */
static inline void a55_fill_f32(float *p, size_t n, uint32_t seed)
{
	for (size_t i = 0; i < n; i++) {
		p[i] = (float)((int32_t)(a55_rand(&seed) >> 8) - 0x800000) / 8388608.0f;
	}
}

static inline void a55_fill_i16(int16_t *p, size_t n, uint32_t seed, int shift)
{
	for (size_t i = 0; i < n; i++) {
		p[i] = (int16_t)((int16_t)(a55_rand(&seed) >> 16) >> shift);
	}
}

static inline void a55_fill_i32(int32_t *p, size_t n, uint32_t seed, int shift)
{
	for (size_t i = 0; i < n; i++) {
		p[i] = (int32_t)a55_rand(&seed) >> shift;
	}
}

static inline void a55_fill_i8(int8_t *p, size_t n, uint32_t seed, int shift)
{
	for (size_t i = 0; i < n; i++) {
		p[i] = (int8_t)((int8_t)(a55_rand(&seed) >> 24) >> shift);
	}
}

/* Deliberately not symmetric: a filter that reads its taps backwards then
 * fails the result check. */
static inline void a55_fir_taps(float *taps)
{
	for (int i = 0; i < N_TAPS; i++) {
		taps[i] = (float)((i * 5) % 17 - 8) / 256.0f;
	}
}

#endif /* ALP_A55_WORK_H_ */
