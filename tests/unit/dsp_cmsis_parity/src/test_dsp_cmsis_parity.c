/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Parity tests for the DSP and audio paths that call CMSIS-DSP when the
 * build links it (#3203).  Each test runs the SDK path and a reference
 * model of the portable C, and compares:
 *   - decimator (arm_fir_decimate_q15)     exact, streamed and in place
 *   - FIR, ALP_DSP_MAX_FIR_TAPS taps       |err| <= 1e-5 * sum |taps|
 *     (arm_fir_f32)                        against a double run
 *   - audio volume (arm_scale_q15)         exact, every int16 input x
 *                                          every volume_q8 0..1024 plus
 *                                          spot values up to INT16_MAX
 *   - alp_sat_s16 (__SSAT on Cortex-M)     exact
 *   - IIR (arm_biquad_cascade_df1_f32)     well-conditioned section:
 *                                          |err| <= 1e-5 * peak; near-
 *                                          unit-circle cascade: error vs
 *                                          a double run <= 4x the
 *                                          portable loop's own error
 *                                          and <= 1e-3 * peak
 *   - FFT magnitude (arm_cmplx_mag_f32 +   |err| <= 1e-4 * peak |ref|,
 *     length-specific rfft init)           every length 32..1024
 *   - Q31 FIR taps (arm_q31_to_float)      exact (one int->float
 *                                          rounding, then a power-of-two
 *                                          scale, on every path)
 * The .portable scenario proves the models match the portable C; the
 * .cmsis* scenarios (CONFIG_CMSIS_DSP=y) prove CMSIS matches the models on
 * each CMSIS-DSP build: plain C (native_sim), DSP extension (QEMU
 * Cortex-M33) and Helium (QEMU Cortex-M55) -- see testcase.yaml.
 */

#include <math.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include "alp/dsp.h"
#include "alp/peripheral.h"

#include "alp_sat.h"
#include "audio_volume_scale.h"

#if defined(CONFIG_CMSIS_DSP) != defined(ALP_HAS_CMSIS_DSP)
#error "CONFIG_CMSIS_DSP and ALP_HAS_CMSIS_DSP disagree: the scenario does not test what it says"
#endif

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* xorshift32: deterministic, platform-independent test signal. */
static uint32_t g_rng = 0x12345678u;

static uint32_t rng_next(void)
{
	g_rng ^= g_rng << 13;
	g_rng ^= g_rng >> 17;
	g_rng ^= g_rng << 5;
	return g_rng;
}

static int16_t rng_s16(void)
{
	return (int16_t)(rng_next() & 0xFFFFu);
}

static float rng_f32(void)
{
	return ((float)(rng_next() & 0xFFFFFFu) / (float)0x800000) - 1.0f; /* [-1, 1) */
}

/* ================================================================== */
/* Decimator                                                           */
/* ================================================================== */

#define DEC_TAPS    ALP_DSP_DECIMATOR_TAPS
#define DEC_MAX_IN  10000u
#define DEC_MAX_CH  ALP_DSP_DECIMATOR_MAX_CHANNELS
#define DEC_MAX_OUT (DEC_MAX_IN / 2u + 1u)

static int16_t g_dec_in[DEC_MAX_IN * DEC_MAX_CH];
static int16_t g_dec_work[DEC_MAX_IN * DEC_MAX_CH];
static int16_t g_dec_out[DEC_MAX_OUT * DEC_MAX_CH];
static int16_t g_dec_ref[DEC_MAX_OUT * DEC_MAX_CH];

/* Straight 135-tap convolution over a shifted linear history, int64
 * accumulate, >> 15, clamp: the portable decimator's arithmetic without
 * its symmetric-pair and ring-buffer shortcuts. */
static size_t ref_decimate(const int16_t *coeffs,
                           uint32_t       ratio,
                           uint8_t        n_ch,
                           const int16_t *in,
                           size_t         n_frames,
                           int16_t       *out)
{
	static int16_t hist[DEC_MAX_CH][DEC_TAPS];
	memset(hist, 0, sizeof(hist));
	uint32_t phase = 0u;
	size_t   n_out = 0u;
	for (size_t i = 0u; i < n_frames; i++) {
		for (uint8_t ch = 0u; ch < n_ch; ch++) {
			memmove(&hist[ch][0], &hist[ch][1], (DEC_TAPS - 1u) * sizeof(int16_t));
			hist[ch][DEC_TAPS - 1u] = in[i * n_ch + ch];
		}
		if (++phase < ratio) {
			continue;
		}
		phase = 0u;
		for (uint8_t ch = 0u; ch < n_ch; ch++) {
			int64_t acc = 0;
			for (uint32_t j = 0u; j < DEC_TAPS; j++) {
				acc += (int64_t)coeffs[j] * hist[ch][j];
			}
			int64_t y = acc >> 15;
			y         = (y > INT16_MAX) ? INT16_MAX : ((y < INT16_MIN) ? INT16_MIN : y);
			out[n_out * n_ch + ch] = (int16_t)y;
		}
		n_out++;
	}
	return n_out;
}

/* Append zeros so the next DEC_TAPS frames end on an output, then a
 * window that drives every tap to the same sign as its coefficient
 * (positive rail) or the opposite sign (negative rail): the accumulator
 * then exceeds int16 full scale, which exercises the saturation. */
static size_t append_saturating_window(const int16_t *coeffs,
                                       uint32_t       ratio,
                                       uint8_t        n_ch,
                                       size_t         pos,
                                       bool           positive)
{
	while ((pos + DEC_TAPS) % ratio != 0u) {
		for (uint8_t ch = 0u; ch < n_ch; ch++) {
			g_dec_in[pos * n_ch + ch] = 0;
		}
		pos++;
	}
	for (uint32_t j = 0u; j < DEC_TAPS; j++) {
		const bool    up = (coeffs[j] >= 0) == positive;
		const int16_t x  = up ? INT16_MAX : INT16_MIN;
		for (uint8_t ch = 0u; ch < n_ch; ch++) {
			g_dec_in[pos * n_ch + ch] = (ch == 0u) ? x : (int16_t)-(x / 2);
		}
		pos++;
	}
	return pos;
}

static void check_decimator(uint32_t ratio, uint8_t n_ch)
{
	alp_dsp_decimator_t dec;
	zassert_equal(alp_dsp_decimator_init(&dec, ratio, n_ch), ALP_OK, NULL);

	/* Stimulus: both saturation windows, 6000 random full-scale frames,
	 * a slow sine, then the windows again at a different phase. */
	size_t pos = 0u;
	pos        = append_saturating_window(dec.coeffs, ratio, n_ch, pos, true);
	pos        = append_saturating_window(dec.coeffs, ratio, n_ch, pos, false);
	for (size_t i = 0u; i < 6000u; i++, pos++) {
		for (uint8_t ch = 0u; ch < n_ch; ch++) {
			g_dec_in[pos * n_ch + ch] = rng_s16();
		}
	}
	for (size_t i = 0u; i < 3000u; i++, pos++) {
		for (uint8_t ch = 0u; ch < n_ch; ch++) {
			g_dec_in[pos * n_ch + ch] =
			    (int16_t)(20000.0 * sin(2.0 * M_PI * (double)i * (double)(ch + 1u) / 97.0));
		}
	}
	/* One stray frame shifts the phase of what follows. */
	for (uint8_t ch = 0u; ch < n_ch; ch++) {
		g_dec_in[pos * n_ch + ch] = 1234;
	}
	pos++;
	pos = append_saturating_window(dec.coeffs, ratio, n_ch, pos, false);
	pos = append_saturating_window(dec.coeffs, ratio, n_ch, pos, true);
	zassert_true(pos <= DEC_MAX_IN, "stimulus overflow");

	const size_t ref_n = ref_decimate(dec.coeffs, ratio, n_ch, g_dec_in, pos, g_dec_ref);

	/* Sanity: the stimulus really did hit both rails. */
	bool hit_hi = false, hit_lo = false;
	for (size_t i = 0u; i < ref_n * n_ch; i++) {
		hit_hi |= (g_dec_ref[i] == INT16_MAX);
		hit_lo |= (g_dec_ref[i] == INT16_MIN);
	}
	zassert_true(hit_hi && hit_lo, "ratio %u: stimulus never saturated", ratio);

	/* Feed the SDK in uneven blocks so the phase and history carry
	 * across calls at every offset. */
	static const size_t blocks[] = { 1u, 7u, 13u, 64u, 256u, 1023u, 3u, 2u, 135u, 500u };
	size_t              in_off = 0u, out_off = 0u, b = 0u;
	while (in_off < pos) {
		size_t n   = blocks[b++ % ARRAY_SIZE(blocks)];
		n          = MIN(n, pos - in_off);
		size_t got = 0u;
		zassert_equal(alp_dsp_decimator_process(&dec,
		                                        &g_dec_in[in_off * n_ch],
		                                        n,
		                                        &g_dec_out[out_off * n_ch],
		                                        DEC_MAX_OUT - out_off,
		                                        &got),
		              ALP_OK,
		              NULL);
		in_off += n;
		out_off += got;
	}
	zassert_equal(
	    out_off, ref_n, "ratio %u ch %u: %zu frames, reference %zu", ratio, n_ch, out_off, ref_n);
	for (size_t i = 0u; i < ref_n * n_ch; i++) {
		zassert_equal(g_dec_out[i],
		              g_dec_ref[i],
		              "ratio %u ch %u: sample %zu = %d, reference %d",
		              ratio,
		              n_ch,
		              i,
		              g_dec_out[i],
		              g_dec_ref[i]);
	}

	/* Same stream again, in place (out == in), as the portable loop
	 * allows: each call's outputs land at the start of its own input. */
	memcpy(g_dec_work, g_dec_in, pos * n_ch * sizeof(int16_t));
	zassert_equal(alp_dsp_decimator_reset(&dec), ALP_OK, NULL);
	in_off  = 0u;
	out_off = 0u;
	b       = 0u;
	while (in_off < pos) {
		size_t n     = blocks[b++ % ARRAY_SIZE(blocks)];
		n            = MIN(n, pos - in_off);
		size_t   got = 0u;
		int16_t *io  = &g_dec_work[in_off * n_ch];
		zassert_equal(alp_dsp_decimator_process(&dec, io, n, io, n, &got), ALP_OK, NULL);
		memcpy(&g_dec_out[out_off * n_ch], io, got * n_ch * sizeof(int16_t));
		in_off += n;
		out_off += got;
	}
	zassert_equal(out_off, ref_n, "in place: %zu frames, reference %zu", out_off, ref_n);
	zassert_mem_equal(g_dec_out,
	                  g_dec_ref,
	                  ref_n * n_ch * sizeof(int16_t),
	                  "ratio %u ch %u: in-place output differs",
	                  ratio,
	                  n_ch);
}

ZTEST(dsp_cmsis_parity, test_decimator_bit_exact)
{
	static const uint32_t ratios[] = { 2u, 3u, 4u, 6u };
	for (size_t r = 0u; r < ARRAY_SIZE(ratios); r++) {
		for (uint8_t ch = 1u; ch <= DEC_MAX_CH; ch++) {
			check_decimator(ratios[r], ch);
		}
	}
}

/* ================================================================== */
/* Audio volume scale + saturation helper                              */
/* ================================================================== */

#define VOL_CHUNK 4096u
#define VOL_GUARD 8u
#define VOL_FENCE ((int16_t)0x5A5A)

static int16_t g_vol_in[VOL_CHUNK + VOL_GUARD];
static int16_t g_vol_out[VOL_CHUNK + VOL_GUARD];

/* Every int16 input, in calls of lengths that are mostly not multiples
 * of 8 (the Helium kernel's vector width), with a fence after each
 * call's output to catch a write past the end. */
static void check_volume(uint16_t v)
{
	static const size_t lens[] = { 4093u, 1u, 7u, 4096u, 9u, 4095u, 8u, 15u };
	int32_t             x0     = INT16_MIN;
	size_t              li     = 0u;
	while (x0 <= INT16_MAX) {
		size_t n = lens[li++ % ARRAY_SIZE(lens)];
		n        = MIN(n, (size_t)(INT16_MAX - x0 + 1));
		for (size_t i = 0u; i < n; i++) {
			g_vol_in[i] = (int16_t)(x0 + (int32_t)i);
		}
		for (size_t i = n; i < n + VOL_GUARD; i++) {
			g_vol_out[i] = VOL_FENCE;
		}
		alp_audio_scale_s16(g_vol_in, g_vol_out, n, v);
		for (size_t i = 0u; i < n; i++) {
			int32_t y = ((int32_t)g_vol_in[i] * v) >> 8;
			y         = (y > INT16_MAX) ? INT16_MAX : ((y < INT16_MIN) ? INT16_MIN : y);
			/* Plain compare in the hot loop; assert only on a mismatch. */
			if (g_vol_out[i] != (int16_t)y) {
				zassert_equal(g_vol_out[i],
				              (int16_t)y,
				              "volume_q8 %u, x %d: %d, reference %d",
				              v,
				              g_vol_in[i],
				              g_vol_out[i],
				              (int)y);
			}
		}
		for (size_t i = n; i < n + VOL_GUARD; i++) {
			zassert_equal(g_vol_out[i], VOL_FENCE, "volume_q8 %u, n %zu: wrote past end", v, n);
		}
		x0 += (int32_t)n;
	}
}

ZTEST(dsp_cmsis_parity, test_volume_scale_bit_exact)
{
	/* Every gain z_out_set_volume() can produce (0..256), with margin,
	 * then spot values to the helper's documented INT16_MAX bound. */
	for (uint32_t v = 0u; v <= 1024u; v++) {
		check_volume((uint16_t)v);
	}
	static const uint16_t spot[] = { 2047u, 4096u, 8191u, 16384u, 32767u };
	for (size_t i = 0u; i < ARRAY_SIZE(spot); i++) {
		check_volume(spot[i]);
	}
}

ZTEST(dsp_cmsis_parity, test_sat_s16_matches_clamp)
{
	static const int32_t edge[] = { INT32_MIN, INT32_MIN + 1, -65536,   -32769,
		                            -32768,    -32767,        -1,       0,
		                            1,         32766,         32767,    32768,
		                            65535,     INT32_MAX - 1, INT32_MAX };
	for (size_t i = 0u; i < ARRAY_SIZE(edge); i++) {
		const int32_t x = edge[i];
		const int32_t c = (x > INT16_MAX) ? INT16_MAX : ((x < INT16_MIN) ? INT16_MIN : x);
		zassert_equal(alp_sat_s16(x), (int16_t)c, "x %d", x);
	}
	for (uint32_t i = 0u; i < 100000u; i++) {
		const int32_t x = (int32_t)rng_next() >> (rng_next() & 15u);
		const int32_t c = (x > INT16_MAX) ? INT16_MAX : ((x < INT16_MIN) ? INT16_MIN : x);
		zassert_equal(alp_sat_s16(x), (int16_t)c, "x %d", x);
	}
}

/* ================================================================== */
/* IIR biquad cascade                                                  */
/* ================================================================== */

#define IIR_N 2048u

static float g_iir_in[IIR_N];
static float g_iir_out[IIR_N];
static float g_iir_ref[IIR_N];

static double g_iir_exact[IIR_N];

/* Runs @p n_sections through the SDK chain (in uneven blocks) and through
 * two references: the portable DF1 loop in float (subtracting a1, a2) and
 * the same loop in double.  Returns the error figures, as fractions of the
 * peak output: *sdk_vs_float, *sdk_vs_double, *float_vs_double. */
static void run_iir(float (*coeffs)[5],
                    uint16_t n_sections,
                    float   *sdk_vs_float,
                    float   *sdk_vs_double,
                    float   *float_vs_double)
{
	const alp_dsp_stage_t stage = {
		.kind  = ALP_DSP_STAGE_IIR,
		.u.iir = { .coeff_format = ALP_DSP_COEFF_FORMAT_F32,
		           .n_sections   = n_sections,
		           .coeffs       = &coeffs[0][0] },
	};
	alp_dsp_chain_t *c = alp_dsp_chain_open(&stage, 1u);
	zassert_not_null(c, NULL);

	for (size_t i = 0u; i < IIR_N; i++) {
		g_iir_in[i] =
		    0.5f * rng_f32() + 0.4f * sinf(2.0f * (float)M_PI * 440.0f * (float)i / 48000.0f);
	}
	g_iir_in[0] = 1.0f; /* impulse on top, so the transient is checked too */

	float  st[ALP_DSP_MAX_IIR_SECTIONS][4]  = { 0 };
	double dst[ALP_DSP_MAX_IIR_SECTIONS][4] = { 0 };
	float  peak                             = 0.0f;
	for (size_t n = 0u; n < IIR_N; n++) {
		float  v = g_iir_in[n];
		double d = g_iir_in[n];
		for (size_t s = 0u; s < n_sections; s++) {
			const float *k = coeffs[s];
			const float  y =
			    k[0] * v + k[1] * st[s][0] + k[2] * st[s][1] - k[3] * st[s][2] - k[4] * st[s][3];
			st[s][1]        = st[s][0];
			st[s][0]        = v;
			st[s][3]        = st[s][2];
			st[s][2]        = y;
			v               = y;
			const double yd = (double)k[0] * d + (double)k[1] * dst[s][0] +
			                  (double)k[2] * dst[s][1] - (double)k[3] * dst[s][2] -
			                  (double)k[4] * dst[s][3];
			dst[s][1]       = dst[s][0];
			dst[s][0]       = d;
			dst[s][3]       = dst[s][2];
			dst[s][2]       = yd;
			d               = yd;
		}
		g_iir_ref[n]   = v;
		g_iir_exact[n] = d;
		peak           = fmaxf(peak, fabsf(v));
	}

	/* Uneven blocks so the CMSIS state carries across calls. */
	static const size_t blocks[] = { 1u, 3u, 64u, 5u, 1000u, 7u, 256u };
	size_t              off = 0u, b = 0u;
	while (off < IIR_N) {
		size_t n   = MIN(blocks[b++ % ARRAY_SIZE(blocks)], IIR_N - off);
		size_t got = 0u;
		zassert_equal(
		    alp_dsp_chain_apply_samples_f32(c, &g_iir_in[off], n, &g_iir_out[off], n, &got),
		    ALP_OK,
		    NULL);
		zassert_equal(got, n, NULL);
		off += n;
	}
	alp_dsp_chain_close(c);

	double e_sf = 0.0, e_sd = 0.0, e_fd = 0.0;
	for (size_t n = 0u; n < IIR_N; n++) {
		e_sf = fmax(e_sf, fabs((double)g_iir_out[n] - (double)g_iir_ref[n]));
		e_sd = fmax(e_sd, fabs((double)g_iir_out[n] - g_iir_exact[n]));
		e_fd = fmax(e_fd, fabs((double)g_iir_ref[n] - g_iir_exact[n]));
	}
	*sdk_vs_float    = (float)(e_sf / (double)peak);
	*sdk_vs_double   = (float)(e_sd / (double)peak);
	*float_vs_double = (float)(e_fd / (double)peak);
	TC_PRINT("IIR %u sections: |sdk-float| %g, |sdk-double| %g, |float-double| %g (of peak)\n",
	         n_sections,
	         (double)*sdk_vs_float,
	         (double)*sdk_vs_double,
	         (double)*float_vs_double);
}

ZTEST(dsp_cmsis_parity, test_iir_within_tolerance)
{
	float coeffs[3][5];
	float sf, sd, fd;

	/* Well-conditioned: one 1 kHz Butterworth low-pass at 48 kHz.  Float
	 * evaluation-order differences stay near float epsilon here. */
	zassert_equal(
	    alp_dsp_biquad_design(ALP_DSP_BIQUAD_LOWPASS, 1000.0f, 48000.0f, 0.70710678f, coeffs[0]),
	    ALP_OK,
	    NULL);
	run_iir(coeffs, 1u, &sf, &sd, &fd);
	zassert_true(sf <= 1e-5f, "1-section |sdk-float| %g of peak", (double)sf);

	/* Ill-conditioned cascade: add a Q=4 high-pass at 120 Hz and a Q=10
	 * notch at 50 Hz, whose poles sit within 0.002 of the unit circle.
	 * Rounding is amplified by ~1/(1-r) here, and CMSIS-DSP evaluates in
	 * a different order (Zephyr builds it with -Ofast; Helium fuses the
	 * multiply-adds), so it cannot match the portable loop to the last
	 * bits.  Measured CMSIS vs portable error against a double run, in
	 * units of peak (IIR_N = 2048): native_sim 2.9e-4 vs 2.6e-4, QEMU
	 * Cortex-M33 hard-float 1.8e-4 vs 4.2e-4, QEMU Cortex-M55 Helium
	 * 4.5e-4 vs 4.2e-4.  The bound: within 4x the portable
	 * loop's own error and under 1e-3 of peak.  a1 is near -2 on these
	 * sections, so a sign slip on a1/a2 is a wrong or unstable filter,
	 * far outside it. */
	zassert_equal(alp_dsp_biquad_design(ALP_DSP_BIQUAD_HIGHPASS, 120.0f, 48000.0f, 4.0f, coeffs[1]),
	              ALP_OK,
	              NULL);
	zassert_equal(alp_dsp_biquad_design(ALP_DSP_BIQUAD_NOTCH, 50.0f, 48000.0f, 10.0f, coeffs[2]),
	              ALP_OK,
	              NULL);
	run_iir(coeffs, 3u, &sf, &sd, &fd);
	zassert_true(sd <= 4.0f * fd + 1e-6f && sd <= 1e-3f,
	             "3-section |sdk-double| %g of peak vs portable |float-double| %g",
	             (double)sd,
	             (double)fd);
}

/* ================================================================== */
/* FFT magnitude (every accepted length)                               */
/* ================================================================== */

static float  g_fft_in[ALP_DSP_MAX_FFT_POINTS];
static float  g_fft_out[ALP_DSP_MAX_FFT_POINTS];
static float  g_fft_ref[ALP_DSP_MAX_FFT_POINTS];
static double g_tw_cos[ALP_DSP_MAX_FFT_POINTS];
static double g_tw_sin[ALP_DSP_MAX_FFT_POINTS];

static void check_fft(uint16_t n, alp_dsp_fft_output_t fmt)
{
	const alp_dsp_stage_t stage = {
		.kind  = ALP_DSP_STAGE_FFT,
		.u.fft = { .n_points = n, .output_format = fmt },
	};
	alp_dsp_chain_t *c = alp_dsp_chain_open(&stage, 1u);
	zassert_not_null(c, "n %u", n);

	for (uint16_t i = 0u; i < n; i++) {
		g_fft_in[i] =
		    0.3f * rng_f32() + 0.5f + 0.8f * cosf(2.0f * (float)M_PI * 5.0f * (float)i / (float)n);
	}
	/* Reference: direct DFT in double, from a per-length twiddle table
	 * (n trig calls rather than n^2 -- this also runs under QEMU). */
	for (uint16_t t = 0u; t < n; t++) {
		const double a = -2.0 * M_PI * (double)t / (double)n;
		g_tw_cos[t]    = cos(a);
		g_tw_sin[t]    = sin(a);
	}
	const uint16_t n_bins = (fmt == ALP_DSP_FFT_OUTPUT_MAGNITUDE) ? n : (uint16_t)(n / 2u + 1u);
	float          peak   = 0.0f;
	for (uint16_t k = 0u; k < n_bins; k++) {
		double re = 0.0, im = 0.0;
		for (uint16_t t = 0u; t < n; t++) {
			const uint32_t idx = (uint32_t)k * t % n;
			re += (double)g_fft_in[t] * g_tw_cos[idx];
			im += (double)g_fft_in[t] * g_tw_sin[idx];
		}
		g_fft_ref[k] = (float)sqrt(re * re + im * im);
		peak         = fmaxf(peak, g_fft_ref[k]);
	}

	size_t got = 0u;
	zassert_equal(
	    alp_dsp_chain_apply_bins_f32(c, g_fft_in, n, g_fft_out, n, &got), ALP_OK, "n %u", n);
	alp_dsp_chain_close(c);
	zassert_equal(got, n_bins, "n %u", n);

	const float tol     = 1e-4f * peak;
	float       max_err = 0.0f;
	for (uint16_t k = 0u; k < n_bins; k++) {
		max_err = fmaxf(max_err, fabsf(g_fft_out[k] - g_fft_ref[k]));
	}
	TC_PRINT("FFT n %u fmt %d: max |err| %g of peak\n", n, (int)fmt, (double)(max_err / peak));
	for (uint16_t k = 0u; k < n_bins; k++) {
		zassert_true(fabsf(g_fft_out[k] - g_fft_ref[k]) <= tol,
		             "n %u bin %u: %g, reference %g",
		             n,
		             k,
		             (double)g_fft_out[k],
		             (double)g_fft_ref[k]);
	}
}

ZTEST(dsp_cmsis_parity, test_fft_magnitude_within_tolerance)
{
	for (uint16_t n = ALP_DSP_MIN_FFT_POINTS; n <= ALP_DSP_MAX_FFT_POINTS; n *= 2u) {
		check_fft(n, ALP_DSP_FFT_OUTPUT_MAGNITUDE_ONESIDED);
		check_fft(n, ALP_DSP_FFT_OUTPUT_MAGNITUDE);
	}
}

/* ================================================================== */
/* Q31 FIR taps                                                        */
/* ================================================================== */

ZTEST(dsp_cmsis_parity, test_q31_fir_taps_exact)
{
	/* Deliberately asymmetric: the impulse response must come out in
	 * tap order, taps[0] first. */
	static const int32_t  taps[] = { INT32_MAX,   INT32_MIN, 1,          -1,        0x40000000,
		                             -0x20000001, 12345678,  0x7FFFFF80, 0x00000081 };
	const alp_dsp_stage_t stage  = {
		.kind  = ALP_DSP_STAGE_FIR,
		.u.fir = { .coeff_format = ALP_DSP_COEFF_FORMAT_Q31,
		           .n_taps       = ARRAY_SIZE(taps),
		           .taps         = taps },
	};
	alp_dsp_chain_t *c = alp_dsp_chain_open(&stage, 1u);
	zassert_not_null(c, NULL);

	float  impulse[16] = { 1.0f };
	float  out[16];
	size_t got = 0u;
	zassert_equal(alp_dsp_chain_apply_samples_f32(c, impulse, 16u, out, 16u, &got), ALP_OK, NULL);
	alp_dsp_chain_close(c);
	zassert_equal(got, 16u, NULL);
	for (size_t i = 0u; i < 16u; i++) {
		const float want = (i < ARRAY_SIZE(taps)) ? (float)taps[i] * (1.0f / 2147483648.0f) : 0.0f;
		zassert_equal(out[i], want, "tap %zu: %.9g, want %.9g", i, (double)out[i], (double)want);
	}
}

/* ================================================================== */
/* FIR at the maximum tap count                                        */
/* ================================================================== */

#define FIR_N 2048u

static float  g_fir_in[FIR_N];
static float  g_fir_out[FIR_N];
static double g_fir_ref[FIR_N];

ZTEST(dsp_cmsis_parity, test_fir_max_taps_within_tolerance)
{
	/* ALP_DSP_MAX_FIR_TAPS asymmetric taps, streamed in uneven blocks:
	 * the CMSIS state buffer is at its largest here (on Helium it also
	 * holds a block of scratch), so an undersized buffer corrupts the
	 * instance that follows it. */
	float  taps[ALP_DSP_MAX_FIR_TAPS];
	double tap_abs = 0.0;
	for (size_t k = 0u; k < ALP_DSP_MAX_FIR_TAPS; k++) {
		taps[k] = rng_f32() / (float)(k + 1u);
		tap_abs += fabs((double)taps[k]);
	}
	const alp_dsp_stage_t stage = {
		.kind  = ALP_DSP_STAGE_FIR,
		.u.fir = { .coeff_format = ALP_DSP_COEFF_FORMAT_F32,
		           .n_taps       = ALP_DSP_MAX_FIR_TAPS,
		           .taps         = taps },
	};
	alp_dsp_chain_t *c = alp_dsp_chain_open(&stage, 1u);
	zassert_not_null(c, NULL);

	for (size_t i = 0u; i < FIR_N; i++) {
		g_fir_in[i] = rng_f32();
	}
	/* Reference: y[n] = sum taps[k] * x[n-k], in double. */
	for (size_t n = 0u; n < FIR_N; n++) {
		double acc = 0.0;
		for (size_t k = 0u; k < ALP_DSP_MAX_FIR_TAPS && k <= n; k++) {
			acc += (double)taps[k] * (double)g_fir_in[n - k];
		}
		g_fir_ref[n] = acc;
	}

	static const size_t blocks[] = { 1u, 31u, 33u, 64u, 5u, 1000u, 100u };
	size_t              off = 0u, b = 0u;
	while (off < FIR_N) {
		size_t n   = MIN(blocks[b++ % ARRAY_SIZE(blocks)], FIR_N - off);
		size_t got = 0u;
		zassert_equal(
		    alp_dsp_chain_apply_samples_f32(c, &g_fir_in[off], n, &g_fir_out[off], n, &got),
		    ALP_OK,
		    NULL);
		zassert_equal(got, n, NULL);
		off += n;
	}
	alp_dsp_chain_close(c);

	/* Float accumulation of 64 products, any order: well under 1e-5 of
	 * the tap magnitude sum (|x| < 1). */
	double max_err = 0.0;
	for (size_t n = 0u; n < FIR_N; n++) {
		max_err = fmax(max_err, fabs((double)g_fir_out[n] - g_fir_ref[n]));
	}
	TC_PRINT("FIR %u taps: max |err| %g of tap sum\n",
	         (unsigned)ALP_DSP_MAX_FIR_TAPS,
	         max_err / tap_abs);
	zassert_true(max_err <= 1e-5 * tap_abs, "FIR max |err| %g", max_err);
}

ZTEST(dsp_cmsis_parity, test_fir_short_calls_fenced)
{
	/* Calls of 1, 2, 3, 5 and 7 samples: the lengths where Helium
	 * arm_fir_f32 would load past the end of its input.  Each call's
	 * input sits in a buffer followed by NaN, and its output is followed
	 * by a fence.  An over-read itself cannot be observed under QEMU (the
	 * loaded lanes are discarded), so this checks the results stay exact
	 * against a double run and nothing is written past the output. */
	static const size_t lens[] = { 1u, 2u, 3u, 5u, 7u };
	float               taps[ALP_DSP_MAX_FIR_TAPS];
	double              tap_abs = 0.0;
	for (size_t k = 0u; k < ALP_DSP_MAX_FIR_TAPS; k++) {
		taps[k] = rng_f32() / (float)(k + 1u);
		tap_abs += fabs((double)taps[k]);
	}
	const alp_dsp_stage_t stage = {
		.kind  = ALP_DSP_STAGE_FIR,
		.u.fir = { .coeff_format = ALP_DSP_COEFF_FORMAT_F32,
		           .n_taps       = ALP_DSP_MAX_FIR_TAPS,
		           .taps         = taps },
	};
	alp_dsp_chain_t *c = alp_dsp_chain_open(&stage, 1u);
	zassert_not_null(c, NULL);

	size_t pos = 0u;
	for (size_t r = 0u; r < 40u; r++) {
		const size_t n = lens[r % ARRAY_SIZE(lens)];
		float        call_in[8u + 8u];
		float        call_out[8u + 8u];
		for (size_t i = 0u; i < ARRAY_SIZE(call_in); i++) {
			call_in[i]  = NAN;
			call_out[i] = 12345.0f;
		}
		for (size_t i = 0u; i < n; i++) {
			g_fir_in[pos + i] = rng_f32();
			call_in[i]        = g_fir_in[pos + i];
		}
		size_t got = 0u;
		zassert_equal(
		    alp_dsp_chain_apply_samples_f32(c, call_in, n, call_out, n, &got), ALP_OK, NULL);
		zassert_equal(got, n, NULL);
		for (size_t i = n; i < ARRAY_SIZE(call_out); i++) {
			zassert_equal(call_out[i], 12345.0f, "n %zu: wrote past the output", n);
		}
		for (size_t i = 0u; i < n; i++) {
			const size_t t   = pos + i;
			double       acc = 0.0;
			for (size_t k = 0u; k < ALP_DSP_MAX_FIR_TAPS && k <= t; k++) {
				acc += (double)taps[k] * (double)g_fir_in[t - k];
			}
			zassert_true(fabs((double)call_out[i] - acc) <= 1e-5 * tap_abs,
			             "call %zu n %zu sample %zu: %g, reference %g",
			             r,
			             n,
			             i,
			             (double)call_out[i],
			             acc);
		}
		pos += n;
	}
	alp_dsp_chain_close(c);
}

ZTEST_SUITE(dsp_cmsis_parity, NULL, NULL, NULL, NULL, NULL);
