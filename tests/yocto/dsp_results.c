/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * <alp/dsp.h> results on a Linux build, against the textbook definitions
 * computed here in double precision (the convolution sum, the difference
 * equation, a DFT).
 *
 * The same program runs on the portable C build and on the
 * ALP_HAS_CMSIS_DSP=ON build (the opt-in, see cmake/alp-sdk-cmsis-dsp.cmake),
 * so both must give these results; it prints which of the two it checked.
 * CI has no CMSIS-DSP source tree and checks the portable C only.
 *
 * What it drives on purpose: calls of one, a few and many samples on one
 * stream (a vector kernel's delay line), in place, every FFT size, every
 * window, every FFT output format, and the decimator.
 */

#include <math.h>
#include <stdint.h>
#include <string.h>

#include <alp/dsp.h>

#include "test_assert.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define N_STREAM 1500 /* longer than the backend's 1024-sample chunk */
#define N_FFT    ALP_DSP_MAX_FFT_POINTS

/* Call lengths, used round and round over the stream. */
static const size_t k_calls[] = { 1,  2,  3,  5,  1,  8, 31, 1, 32, 33, 4,   7,
	                              64, 12, 16, 17, 40, 1, 1,  6, 96, 9,  1100 };

/* ---------- helpers ------------------------------------------------------ */

static uint32_t g_seed;

/* Uniform in [-1, 1). */
static float rnd(void)
{
	g_seed ^= g_seed << 13;
	g_seed ^= g_seed >> 17;
	g_seed ^= g_seed << 5;
	return (float)((int32_t)(g_seed >> 8) - 0x800000) / 8388608.0f;
}

static void fill(float *p, size_t n, uint32_t seed, float scale)
{
	g_seed = seed;
	for (size_t i = 0; i < n; i++) {
		p[i] = scale * rnd();
	}
}

/* Largest |got - ref| against 1e-4 of the largest reference value. */
static int close_enough(const char *what, int arg, const float *got, const double *ref, size_t n)
{
	double peak = 1e-3, worst = 0.0;
	size_t at = 0;
	for (size_t i = 0; i < n; i++) {
		peak = fabs(ref[i]) > peak ? fabs(ref[i]) : peak;
	}
	for (size_t i = 0; i < n; i++) {
		const double d = fabs((double)got[i] - ref[i]);
		if (!(d <= worst)) { /* a NaN is the worst */
			worst = d;
			at    = i;
		}
	}
	if (!(worst <= 1e-4 * peak)) {
		ALP_TEST_FAIL("%s %d: [%zu] is %.9g, expected %.9g", what, arg, at, got[at], ref[at]);
		return 0;
	}
	ALP_TEST_PASS();
	return 1;
}

/* Feed in[] through the chain in changing call lengths, in place. */
static void stream_in_place(const alp_dsp_stage_t *st, const float *in, float *out)
{
	alp_dsp_chain_t *c = alp_dsp_chain_open(st, 1);
	ALP_ASSERT_TRUE(c != NULL);
	memcpy(out, in, N_STREAM * sizeof(float));
	size_t off = 0;
	for (size_t i = 0; c != NULL && off < N_STREAM; i++) {
		size_t len = k_calls[i % (sizeof(k_calls) / sizeof(k_calls[0]))];
		size_t got = 0;
		len        = len < N_STREAM - off ? len : N_STREAM - off;
		ALP_ASSERT_EQ_INT(alp_dsp_chain_apply_samples_f32(c, out + off, len, out + off, len, &got),
		                  ALP_OK);
		ALP_ASSERT_EQ_INT(got, len);
		off += len;
	}
	alp_dsp_chain_close(c);
}

/* ---------- filters ------------------------------------------------------ */

static void fir_ref(const double *taps, int n_taps, const float *in, double *ref)
{
	for (int n = 0; n < N_STREAM; n++) {
		ref[n] = 0.0;
		for (int k = 0; k < n_taps && k <= n; k++) {
			ref[n] += taps[k] * (double)in[n - k];
		}
	}
}

static void check_fir(void)
{
	static const int n_taps[] = { 1, 2, 3, 4, 5, 7, 8, 9, 31, 32, 33, 63, 64 };
	static float     in[N_STREAM], out[N_STREAM];
	static double    ref[N_STREAM];
	fill(in, N_STREAM, 11u, 1.0f);

	for (size_t t = 0; t < sizeof(n_taps) / sizeof(n_taps[0]); t++) {
		const int n = n_taps[t];
		float     taps[ALP_DSP_MAX_FIR_TAPS];
		int32_t   q31[ALP_DSP_MAX_FIR_TAPS];
		double    d[ALP_DSP_MAX_FIR_TAPS];
		/* Not symmetric: taps read backwards give another filter. */
		for (int i = 0; i < n; i++) {
			taps[i] = (float)((i * 5) % 17 - 7) / 64.0f;
			q31[i]  = (int32_t)(taps[i] * 2147483648.0f);
			d[i]    = taps[i];
		}
		fir_ref(d, n, in, ref);

		alp_dsp_stage_t st = {
			.kind  = ALP_DSP_STAGE_FIR,
			.u.fir = { .coeff_format = ALP_DSP_COEFF_FORMAT_F32,
			           .n_taps       = (uint16_t)n,
			           .taps         = taps },
		};
		stream_in_place(&st, in, out);
		close_enough("fir f32 taps", n, out, ref, N_STREAM);

		st.u.fir.coeff_format = ALP_DSP_COEFF_FORMAT_Q31;
		st.u.fir.taps         = q31;
		stream_in_place(&st, in, out);
		close_enough("fir q31 taps", n, out, ref, N_STREAM);
	}

	/* The int16 path, in place, one whole buffer. */
	static int16_t     mv[N_STREAM];
	static const float k_half[2] = { 0.5f, 0.25f };
	alp_dsp_stage_t    st        = {
		.kind  = ALP_DSP_STAGE_FIR,
		.u.fir = { .coeff_format = ALP_DSP_COEFF_FORMAT_F32, .n_taps = 2, .taps = k_half },
	};
	for (int i = 0; i < N_STREAM; i++) {
		mv[i] = (int16_t)(1000.0f * in[i]);
	}
	for (int i = N_STREAM - 1; i >= 0; i--) {
		ref[i] = 0.5 * mv[i] + (i > 0 ? 0.25 * mv[i - 1] : 0.0);
	}
	alp_dsp_chain_t *c   = alp_dsp_chain_open(&st, 1);
	size_t           got = 0;
	ALP_ASSERT_EQ_INT(alp_dsp_chain_apply_samples(c, mv, N_STREAM, mv, N_STREAM, &got), ALP_OK);
	ALP_ASSERT_EQ_INT(got, N_STREAM);
	int bad = 0;
	for (int i = 0; i < N_STREAM; i++) {
		bad += fabs((double)mv[i] - ref[i]) > 0.51; /* rounded to int16 */
	}
	ALP_ASSERT_EQ_INT(bad, 0);
	alp_dsp_chain_close(c);
}

static void check_iir(void)
{
	static float  in[N_STREAM], out[N_STREAM];
	static double ref[N_STREAM];
	fill(in, N_STREAM, 23u, 1.0f);

	for (int n_sect = 1; n_sect <= (int)ALP_DSP_MAX_IIR_SECTIONS; n_sect++) {
		float coeffs[ALP_DSP_MAX_IIR_SECTIONS * 5u];
		for (int s = 0; s < n_sect; s++) {
			ALP_ASSERT_EQ_INT(alp_dsp_biquad_design(ALP_DSP_BIQUAD_LOWPASS,
			                                        2000.0f + 500.0f * (float)s,
			                                        48000.0f,
			                                        0.7f,
			                                        &coeffs[5 * s]),
			                  ALP_OK);
		}
		for (int i = 0; i < N_STREAM; i++) {
			ref[i] = in[i];
		}
		for (int s = 0; s < n_sect; s++) {
			const float *c  = &coeffs[5 * s];
			double       x1 = 0, x2 = 0, y1 = 0, y2 = 0;
			for (int i = 0; i < N_STREAM; i++) {
				const double x = ref[i];
				const double y = c[0] * x + c[1] * x1 + c[2] * x2 - c[3] * y1 - c[4] * y2;
				x2             = x1;
				x1             = x;
				y2             = y1;
				y1             = y;
				ref[i]         = y;
			}
		}
		const alp_dsp_stage_t st = {
			.kind  = ALP_DSP_STAGE_IIR,
			.u.iir = { .coeff_format = ALP_DSP_COEFF_FORMAT_F32,
			           .n_sections   = (uint16_t)n_sect,
			           .coeffs       = coeffs },
		};
		stream_in_place(&st, in, out);
		close_enough("iir sections", n_sect, out, ref, N_STREAM);
	}
}

/* ---------- FFT ---------------------------------------------------------- */

static double window_value(alp_dsp_window_kind_t shape, int i, int n)
{
	const double t = 2.0 * M_PI * i / (n - 1);
	switch (shape) {
	case ALP_DSP_WINDOW_HANN:
		return 0.5 * (1.0 - cos(t));
	case ALP_DSP_WINDOW_HAMMING:
		return 0.54 - 0.46 * cos(t);
	case ALP_DSP_WINDOW_BLACKMAN:
		return 0.42 - 0.5 * cos(t) + 0.08 * cos(2.0 * t);
	default:
		return 1.0;
	}
}

/* X[k] of x[0..n), interleaved (re, im), and the magnitudes. */
static void dft(const double *x, int n, double *cplx, double *mag)
{
	for (int k = 0; k < n; k++) {
		double re = 0.0, im = 0.0;
		for (int i = 0; i < n; i++) {
			const double a = -2.0 * M_PI * (double)((k * i) % n) / n;
			re += x[i] * cos(a);
			im += x[i] * sin(a);
		}
		cplx[2 * k]     = re;
		cplx[2 * k + 1] = im;
		mag[k]          = sqrt(re * re + im * im);
	}
}

/* One chain of @p n_st stages ending in an FFT, fed twice (the second call
 * shows that nothing of the first is left in a scratch buffer). */
static void run_bins(alp_dsp_stage_t *st,
                     size_t           n_st,
                     const float     *in,
                     const int16_t   *in_mv,
                     int              n,
                     const double    *cplx,
                     const double    *mag)
{
	static float out[2 * N_FFT];
	const struct {
		alp_dsp_fft_output_t format;
		size_t               count;
		const double        *ref;
	} form[] = {
		{ ALP_DSP_FFT_OUTPUT_COMPLEX, 2u * (size_t)n, cplx },
		{ ALP_DSP_FFT_OUTPUT_MAGNITUDE, (size_t)n, mag },
		{ ALP_DSP_FFT_OUTPUT_MAGNITUDE_ONESIDED, (size_t)n / 2u + 1u, mag },
	};
	for (size_t f = 0; f < 3; f++) {
		st[n_st - 1].u.fft.output_format = form[f].format;
		/* A filter before the FFT keeps its history: one call per open. */
		for (int round = 0; round < 2; round++) {
			alp_dsp_chain_t *c = alp_dsp_chain_open(st, n_st);
			ALP_ASSERT_TRUE(c != NULL);
			if (c == NULL) {
				return;
			}
			size_t got = 0;
			if (in_mv != NULL) {
				ALP_ASSERT_EQ_INT(
				    alp_dsp_chain_apply_bins(c, in_mv, (size_t)n, out, form[f].count, &got),
				    ALP_OK);
			} else {
				ALP_ASSERT_EQ_INT(
				    alp_dsp_chain_apply_bins_f32(c, in, (size_t)n, out, form[f].count, &got),
				    ALP_OK);
			}
			ALP_ASSERT_EQ_INT(got, form[f].count);
			close_enough("fft points", n, out, form[f].ref, form[f].count);
			alp_dsp_chain_close(c);
		}
	}
}

static void check_fft(void)
{
	static float   in[N_FFT];
	static int16_t mv[N_FFT];
	static double  x[N_FFT], cplx[2 * N_FFT], mag[N_FFT];
	fill(in, N_FFT, 37u, 1.0f);
	for (int i = 0; i < (int)N_FFT; i++) {
		mv[i] = (int16_t)(2000.0f * in[i]);
	}

	for (int n = ALP_DSP_MIN_FFT_POINTS; n <= (int)ALP_DSP_MAX_FFT_POINTS; n *= 2) {
		for (int w = ALP_DSP_WINDOW_RECTANGULAR; w <= ALP_DSP_WINDOW_BLACKMAN; w++) {
			alp_dsp_stage_t st[2] = {
				{ .kind = ALP_DSP_STAGE_WINDOW, .u.window.shape = (alp_dsp_window_kind_t)w },
				{ .kind = ALP_DSP_STAGE_FFT, .u.fft.n_points = (uint16_t)n },
			};
			for (int i = 0; i < n; i++) {
				x[i] = window_value((alp_dsp_window_kind_t)w, i, n) * (double)in[i];
			}
			dft(x, n, cplx, mag);
			run_bins(st, 2, in, NULL, n, cplx, mag);
			for (int i = 0; i < n; i++) {
				x[i] = window_value((alp_dsp_window_kind_t)w, i, n) * (double)mv[i];
			}
			dft(x, n, cplx, mag);
			run_bins(st, 2, NULL, mv, n, cplx, mag);
		}

		/* No window, and a FIR in front of the FFT. */
		static const float taps[3] = { 0.5f, -0.25f, 0.125f };
		alp_dsp_stage_t    st[2]   = {
			{ .kind  = ALP_DSP_STAGE_FIR,
			  .u.fir = { .coeff_format = ALP_DSP_COEFF_FORMAT_F32, .n_taps = 3, .taps = taps } },
			{ .kind = ALP_DSP_STAGE_FFT, .u.fft.n_points = (uint16_t)n },
		};
		for (int i = 0; i < n; i++) {
			x[i] = in[i];
		}
		dft(x, n, cplx, mag);
		run_bins(&st[1], 1, in, NULL, n, cplx, mag);
		for (int i = n - 1; i >= 0; i--) {
			x[i] =
			    0.5 * in[i] - (i > 0 ? 0.25 * in[i - 1] : 0.0) + (i > 1 ? 0.125 * in[i - 2] : 0.0);
		}
		dft(x, n, cplx, mag);
		run_bins(st, 2, in, NULL, n, cplx, mag);
	}
}

/* ---------- statistics --------------------------------------------------- */

static void check_stats(void)
{
	static const size_t len[] = { 1, 2, 3, 4, 5, 7, 8, 9, 15, 16, 17, 100, 1023, 1024 };
	static float        x[1024];
	fill(x, 1024, 41u, 10.0f);

	for (size_t t = 0; t < sizeof(len) / sizeof(len[0]); t++) {
		const size_t n   = len[t];
		double       sum = 0, sq = 0, mn = x[0], mx = x[0], amax = 0;
		uint32_t     at = 0;
		for (size_t i = 0; i < n; i++) {
			sum += x[i];
			sq += (double)x[i] * (double)x[i];
			mn = x[i] < mn ? x[i] : mn;
			mx = x[i] > mx ? x[i] : mx;
			if (fabs((double)x[i]) > amax) {
				amax = fabs((double)x[i]);
				at   = (uint32_t)i;
			}
		}
		alp_dsp_stats_t s;
		ALP_ASSERT_EQ_INT(alp_dsp_stats_f32(x, n, &s), ALP_OK);
		const double ref[5] = { sum / (double)n, sqrt(sq / (double)n), mn, mx, amax };
		const float  got[5] = { s.mean, s.rms, s.min, s.max, s.abs_max };
		close_enough("stats length", (int)n, got, ref, 5);
		/* variance = rms^2 - mean^2 in float: its error scales with rms^2. */
		const double var = sq / (double)n - (sum / (double)n) * (sum / (double)n);
		ALP_ASSERT_TRUE(fabs((double)s.variance - var) <= 1e-4 * (sq / (double)n) + 1e-4);
		ALP_ASSERT_EQ_INT(s.abs_max_index, at);
	}
}

/* ---------- decimator ---------------------------------------------------- */

/* The decimator is integer arithmetic, so every build must give the same
 * bits: a stream cut into changing calls, in place, against the same stream
 * in one call. */
static void check_decimator(void)
{
	static const uint32_t ratios[] = { 2, 3, 4, 6 };
	static int16_t        in[2 * N_STREAM], whole[2 * N_STREAM], parts[2 * N_STREAM];
	g_seed = 53u;
	for (int i = 0; i < 2 * N_STREAM; i++) {
		in[i] = (int16_t)(30000.0f * rnd());
	}

	for (size_t r = 0; r < 4; r++) {
		for (uint8_t ch = 1; ch <= ALP_DSP_DECIMATOR_MAX_CHANNELS; ch++) {
			alp_dsp_decimator_t a, b;
			ALP_ASSERT_EQ_INT(alp_dsp_decimator_init(&a, ratios[r], ch), ALP_OK);
			ALP_ASSERT_EQ_INT(alp_dsp_decimator_init(&b, ratios[r], ch), ALP_OK);
			size_t n_whole = 0, n_parts = 0, off = 0;
			ALP_ASSERT_EQ_INT(
			    alp_dsp_decimator_process(&a, in, N_STREAM, whole, N_STREAM, &n_whole), ALP_OK);
			for (size_t i = 0; off < N_STREAM; i++) {
				size_t len = k_calls[i % (sizeof(k_calls) / sizeof(k_calls[0]))];
				size_t got = 0;
				len        = len < N_STREAM - off ? len : N_STREAM - off;
				static int16_t buf[2 * N_STREAM];
				memcpy(buf, &in[off * ch], len * ch * sizeof(int16_t));
				ALP_ASSERT_EQ_INT(alp_dsp_decimator_process(&b, buf, len, buf, len, &got), ALP_OK);
				memcpy(&parts[n_parts * ch], buf, got * ch * sizeof(int16_t));
				n_parts += got;
				off += len;
			}
			ALP_ASSERT_EQ_INT(n_parts, n_whole);
			ALP_ASSERT_TRUE(memcmp(parts, whole, n_whole * ch * sizeof(int16_t)) == 0);
		}
	}
}

int main(void)
{
#if defined(ALP_HAS_CMSIS_DSP)
	puts("dsp_results: built with CMSIS-DSP");
#else
	puts("dsp_results: built without CMSIS-DSP, checks the portable C only "
	     "(configure with -DALP_HAS_CMSIS_DSP=ON -DALP_CMSIS_DSP_DIR=<tree> for the other)");
#endif
	check_fir();
	check_iir();
	check_fft();
	check_stats();
	check_decimator();
	ALP_TEST_SUMMARY();
}
