/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Host program: the textbook result of every DSP workload, computed in double
 * precision straight from the definition (a DFT instead of an FFT, the
 * convolution sum instead of a block filter).  It shares no code with
 * CMSIS-DSP or with the SDK, so "the fast code agrees with this" means
 * something.  build.sh runs it and compiles its output into the target
 * programs.
 */

#define A55_EMIT_REF 1
#include "a55_harness.h"

static double out[MAX_OUT];

static double sat(double v, double lim)
{
	return v > lim - 1 ? lim - 1 : (v < -lim ? -lim : v);
}

/* Matrix product of two N_MAT x N_MAT integer matrices, shifted and
 * saturated the way the CMSIS-DSP fixed-point kernels document it. */
static void mat_ref(const char *name, const int32_t *a, const int32_t *b, int shift, double lim)
{
	for (int r = 0; r < N_MAT; r++) {
		for (int c = 0; c < N_MAT; c++) {
			int64_t acc = 0;
			for (int k = 0; k < N_MAT; k++) {
				acc += (int64_t)a[r * N_MAT + k] * b[k * N_MAT + c];
			}
			out[r * N_MAT + c] = sat((double)(acc >> shift), lim);
		}
	}
	a55_print_ref(name, out, N_MAT * N_MAT);
}

int main(void)
{
	static float   x[N_BLOCK], y[N_BLOCK], taps[N_TAPS];
	static int16_t p[N_BLOCK], q[N_BLOCK];
	const double   pi = 3.14159265358979323846;

	a55_fill_f32(x, N_BLOCK, 1);
	a55_fill_f32(y, N_BLOCK, 2);
	a55_fir_taps(taps);

	for (int k = 0; k < N_BINS; k++) {
		double re = 0, im = 0;
		for (int n = 0; n < N_BLOCK; n++) {
			const double a = -2.0 * pi * (double)((k * n) % N_BLOCK) / N_BLOCK;
			re += x[n] * cos(a);
			im += x[n] * sin(a);
		}
		out[k] = sqrt(re * re + im * im);
	}
	a55_print_ref("fft1024_mag_f32", out, N_BINS);

	for (int n = 0; n < N_BLOCK; n++) {
		double acc = 0;
		for (int k = 0; k < N_TAPS && k <= n; k++) {
			acc += (double)taps[k] * x[n - k];
		}
		out[n] = acc;
	}
	a55_print_ref("fir64_f32", out, N_BLOCK);
	/* The short-call rows filter the same block in pieces: same result. */
	a55_print_ref("fir64_call1", out, N_BLOCK);
	a55_print_ref("fir64_call4", out, N_BLOCK);
	a55_print_ref("fir64_call8", out, N_BLOCK);
	a55_print_ref("fir64_call16", out, N_BLOCK);

	for (int n = 0; n < N_BLOCK; n++) {
		double acc = 0;
		for (int k = 0; k < N_SHORT && k <= n; k++) {
			acc += (double)taps[k] * x[n - k];
		}
		out[n] = acc;
	}
	a55_print_ref("fir8_call1", out, N_BLOCK);
	a55_print_ref("fir8_call4", out, N_BLOCK);
	a55_print_ref("fir8_call8", out, N_BLOCK);
	a55_print_ref("fir8_call16", out, N_BLOCK);

	for (int n = 0; n < N_BLOCK; n++) {
		out[n] = x[n];
	}
	for (int s = 0; s < N_SECT; s++) {
		double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
		for (int n = 0; n < N_BLOCK; n++) {
			const double v = out[n];
			const double o = k_biquad[0] * v + k_biquad[1] * x1 + k_biquad[2] * x2 -
			                 k_biquad[3] * y1 - k_biquad[4] * y2;
			x2             = x1;
			x1             = v;
			y2             = y1;
			y1             = o;
			out[n]         = o;
		}
	}
	a55_print_ref("biquad4_f32", out, N_BLOCK);

	/* stats: mean, rms, min, max, abs max -- the alp_dsp_stats_f32() set. */
	double mean = 0, sq = 0, mn = x[0], mx = x[0];
	for (int n = 0; n < N_BLOCK; n++) {
		mean += x[n];
		sq += (double)x[n] * x[n];
		mn = fmin(mn, x[n]);
		mx = fmax(mx, x[n]);
	}
	out[0] = mean / N_BLOCK;
	out[1] = sqrt(sq / N_BLOCK);
	out[2] = mn;
	out[3] = mx;
	out[4] = fmax(fabs(mn), fabs(mx));
	a55_print_ref("stats_f32", out, 5);

	double dot = 0;
	for (int n = 0; n < N_BLOCK; n++) {
		dot += (double)x[n] * y[n];
	}
	out[0] = dot;
	a55_print_ref("dot_f32", out, 1);

	a55_fill_i16(p, N_BLOCK, 3, 0);
	a55_fill_i16(q, N_BLOCK, 4, 0);
	int64_t idot = 0;
	for (int n = 0; n < N_BLOCK; n++) {
		idot += (int32_t)p[n] * q[n];
	}
	out[0] = (double)idot; /* below 2^53, so exact */
	a55_print_ref("dot_q15", out, 1);

	for (int n = 0; n < N_BLOCK; n++) {
		/* Q8.8 gain 0x0180 = 1.5: (x * 384) >> 8, saturated. */
		out[n] = sat((double)(((int32_t)p[n] * 384) >> 8), 32768.0);
	}
	a55_print_ref("scale_q15", out, N_BLOCK);

	for (int n = 0; n < N_CMAG; n++) {
		out[n] = sqrt((double)x[2 * n] * x[2 * n] + (double)x[2 * n + 1] * x[2 * n + 1]);
	}
	a55_print_ref("cmplx_mag_f32", out, N_CMAG);

	static float a[N_MAT * N_MAT], b[N_MAT * N_MAT];
	a55_fill_f32(a, N_MAT * N_MAT, 5);
	a55_fill_f32(b, N_MAT * N_MAT, 6);
	for (int r = 0; r < N_MAT; r++) {
		for (int c = 0; c < N_MAT; c++) {
			double acc = 0;
			for (int k = 0; k < N_MAT; k++) {
				acc += (double)a[r * N_MAT + k] * b[k * N_MAT + c];
			}
			out[r * N_MAT + c] = acc;
		}
	}
	a55_print_ref("mat32_f32", out, N_MAT * N_MAT);

	static int32_t ia[N_MAT * N_MAT], ib[N_MAT * N_MAT];
	static int16_t a16[N_MAT * N_MAT], b16[N_MAT * N_MAT];
	static int8_t  a8[N_MAT * N_MAT], b8[N_MAT * N_MAT];

	a55_fill_i32(ia, N_MAT * N_MAT, 7, 4);
	a55_fill_i32(ib, N_MAT * N_MAT, 8, 4);
	mat_ref("mat32_q31", ia, ib, 31, 2147483648.0);
	a55_fill_i16(a16, N_MAT * N_MAT, 9, 3);
	a55_fill_i16(b16, N_MAT * N_MAT, 10, 3);
	for (int i = 0; i < N_MAT * N_MAT; i++) {
		ia[i] = a16[i];
		ib[i] = b16[i];
	}
	mat_ref("mat32_q15", ia, ib, 15, 32768.0);
	a55_fill_i8(a8, N_MAT * N_MAT, 11, 2);
	a55_fill_i8(b8, N_MAT * N_MAT, 12, 2);
	for (int i = 0; i < N_MAT * N_MAT; i++) {
		ia[i] = a8[i];
		ib[i] = b8[i];
	}
	mat_ref("mat32_q7", ia, ib, 7, 128.0);
	return 0;
}
