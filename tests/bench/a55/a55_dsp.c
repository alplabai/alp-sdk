/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * CMSIS-DSP on one Cortex-A55 core (#3205 row 12).  build.sh links this file
 * twice against the same CMSIS-DSP sources: once built plain (scalar C) and
 * once with ARM_MATH_NEON.  Only some kernels have a Neon path -- the README
 * lists them -- and the others are the control group: the same C in both
 * programs.
 */

#include "a55_harness.h" /* first: it defines _GNU_SOURCE */

#include <arm_math.h>

static float32_t fx[N_BLOCK], fy[N_BLOCK], taps[N_TAPS], fout[2 * N_BLOCK], scratch[2 * N_BLOCK];
#if defined(ARM_MATH_NEON)
static float32_t tmp[4 * N_BLOCK]; /* the Neon rfft's working buffer */
#endif
static q15_t     qx[N_BLOCK], qy[N_BLOCK], qout[N_BLOCK];
static q63_t     qdot;
static float32_t fdot;

/* FIR state: CMSIS wants n_taps + block - 1; the extra room is slack for
 * vector kernels that read past the end of the last block. */
static float32_t            fir_state[N_TAPS + 2 * N_BLOCK];
static arm_fir_instance_f32 fir;

static float32_t                    bq_coeffs[5 * N_SECT], bq_state[4 * N_SECT];
static arm_biquad_casd_df1_inst_f32 bq;

static arm_rfft_fast_instance_f32 rfft;

static float32_t ma[N_MAT * N_MAT], mb[N_MAT * N_MAT], mo[N_MAT * N_MAT];
static q31_t     la[N_MAT * N_MAT], lb[N_MAT * N_MAT], lo[N_MAT * N_MAT];
static q15_t     ha[N_MAT * N_MAT], hb[N_MAT * N_MAT], ho[N_MAT * N_MAT];
static q7_t      ba[N_MAT * N_MAT], bb[N_MAT * N_MAT], bo[N_MAT * N_MAT];
static q15_t     qstate[2 * N_MAT * N_MAT];
static q7_t      bstate[4 * N_MAT * N_MAT];

#define COPY_OUT(src_, n_) \
	do { \
		for (size_t i = 0; i < (n_); i++) { \
			out[i] = (double)(src_)[i]; \
		} \
		return (n_); \
	} while (0)

static void setup_f32(void)
{
	a55_fill_f32(fx, N_BLOCK, 1);
	a55_fill_f32(fy, N_BLOCK, 2);
}

static void setup_q15(void)
{
	a55_fill_i16(qx, N_BLOCK, 3, 0);
	a55_fill_i16(qy, N_BLOCK, 4, 0);
}

/* ---- FFT + magnitudes: the two steps the SDK's FFT stage does ---------- */

static void setup_fft(void)
{
	setup_f32();
	if (arm_rfft_fast_init_1024_f32(&rfft) != ARM_MATH_SUCCESS) {
		exit(2);
	}
}

static void run_fft(void)
{
	/* The scalar kernel overwrites its input, so copy it every time (the
	 * SDK path loads its scratch buffer every time too). */
	static float32_t in[N_BLOCK];
	memcpy(in, fx, sizeof(in));
#if defined(ARM_MATH_NEON)
	/* The Neon API takes a caller-owned temporary buffer. */
	arm_rfft_fast_f32(&rfft, in, scratch, tmp, 0);
#else
	arm_rfft_fast_f32(&rfft, in, scratch, 0);
#endif
	/* Packed layout: DC and Nyquist are real and share the first pair. */
	fout[0] = fabsf(scratch[0]);
	arm_cmplx_mag_f32(&scratch[2], &fout[1], N_BLOCK / 2 - 1);
	fout[N_BLOCK / 2] = fabsf(scratch[1]);
}

static size_t res_fft(double *out)
{
	COPY_OUT(fout, N_BINS);
}

/* ---- FIR and biquad ---------------------------------------------------- */

static void setup_fir(void)
{
	static float32_t rev[N_TAPS];
	setup_f32();
	a55_fir_taps(taps);
	for (int i = 0; i < N_TAPS; i++) {
		rev[i] = taps[N_TAPS - 1 - i]; /* CMSIS wants them oldest first */
	}
	arm_fir_init_f32(&fir, N_TAPS, rev, fir_state, N_BLOCK);
}

static void run_fir(void)
{
	/* The state carries over from call to call, as in a real stream; only
	 * the first call (from zero state) is compared with the reference. */
	arm_fir_f32(&fir, fx, fout, N_BLOCK);
}

static void setup_biquad(void)
{
	setup_f32();
	for (int s = 0; s < N_SECT; s++) {
		for (int k = 0; k < 5; k++) {
			bq_coeffs[5 * s + k] = (k < 3) ? k_biquad[k] : -k_biquad[k];
		}
	}
	arm_biquad_cascade_df1_init_f32(&bq, N_SECT, bq_coeffs, bq_state);
}

static void run_biquad(void)
{
	arm_biquad_cascade_df1_f32(&bq, fx, fout, N_BLOCK);
}

static size_t res_block(double *out)
{
	COPY_OUT(fout, N_BLOCK);
}

/* ---- Statistics, dot products, scale, complex magnitude ---------------- */

static void run_stats(void)
{
	uint32_t at;
	arm_mean_f32(fx, N_BLOCK, &fout[0]);
	arm_rms_f32(fx, N_BLOCK, &fout[1]);
	arm_min_f32(fx, N_BLOCK, &fout[2], &at);
	arm_max_f32(fx, N_BLOCK, &fout[3], &at);
	arm_absmax_f32(fx, N_BLOCK, &fout[4], &at);
}

static size_t res_stats(double *out)
{
	COPY_OUT(fout, 5);
}

static void run_dot_f32(void)
{
	arm_dot_prod_f32(fx, fy, N_BLOCK, &fdot);
}

static size_t res_dot_f32(double *out)
{
	out[0] = fdot;
	return 1;
}

static void run_dot_q15(void)
{
	arm_dot_prod_q15(qx, qy, N_BLOCK, &qdot);
}

static size_t res_dot_q15(double *out)
{
	out[0] = (double)qdot;
	return 1;
}

static void run_scale(void)
{
	/* The same call alp_audio_scale_s16() makes: Q8.8 gain, shift 7. */
	arm_scale_q15(qx, 384, 7, qout, N_BLOCK);
}

static size_t res_scale(double *out)
{
	COPY_OUT(qout, N_BLOCK);
}

static void run_cmag(void)
{
	arm_cmplx_mag_f32(fx, fout, N_CMAG);
}

static size_t res_cmag(double *out)
{
	COPY_OUT(fout, N_CMAG);
}

/* ---- 32 x 32 matrix products ------------------------------------------- */

#define MATRIX(type_, name_, p_) static arm_matrix_instance_##type_ name_ = { N_MAT, N_MAT, p_ }

MATRIX(f32, A32, ma);
MATRIX(f32, B32, mb);
MATRIX(f32, O32, mo);
MATRIX(q31, Al, la);
MATRIX(q31, Bl, lb);
MATRIX(q31, Ol, lo);
MATRIX(q15, Ah, ha);
MATRIX(q15, Bh, hb);
MATRIX(q15, Oh, ho);
MATRIX(q7, Ab, ba);
MATRIX(q7, Bb, bb);
MATRIX(q7, Ob, bo);

static void setup_mat(void)
{
	a55_fill_f32(ma, N_MAT * N_MAT, 5);
	a55_fill_f32(mb, N_MAT * N_MAT, 6);
	a55_fill_i32(la, N_MAT * N_MAT, 7, 4);
	a55_fill_i32(lb, N_MAT * N_MAT, 8, 4);
	a55_fill_i16(ha, N_MAT * N_MAT, 9, 3);
	a55_fill_i16(hb, N_MAT * N_MAT, 10, 3);
	a55_fill_i8(ba, N_MAT * N_MAT, 11, 2);
	a55_fill_i8(bb, N_MAT * N_MAT, 12, 2);
}

static void run_mat_f32(void)
{
	arm_mat_mult_f32(&A32, &B32, &O32);
}

static void run_mat_q31(void)
{
	arm_mat_mult_q31(&Al, &Bl, &Ol);
}

static void run_mat_q15(void)
{
	arm_mat_mult_q15(&Ah, &Bh, &Oh, qstate);
}

static void run_mat_q7(void)
{
	arm_mat_mult_q7(&Ab, &Bb, &Ob, bstate);
}

static size_t res_mat_f32(double *out)
{
	COPY_OUT(mo, N_MAT * N_MAT);
}

static size_t res_mat_q31(double *out)
{
	COPY_OUT(lo, N_MAT * N_MAT);
}

static size_t res_mat_q15(double *out)
{
	COPY_OUT(ho, N_MAT * N_MAT);
}

static size_t res_mat_q7(double *out)
{
	COPY_OUT(bo, N_MAT * N_MAT);
}

/* Float tolerance 1e-4 of the largest value: a vector kernel adds in another
 * order than the reference, which moves the last bits.  Integer tolerances
 * are output LSBs; a Q31 product may truncate each term before the sum, so
 * it gets one LSB per term. */
static const a55_work_t work[] = {
	{ "fft1024_mag_f32", 100, 1e-4, 1, setup_fft, run_fft, res_fft },
	{ "fir64_f32", 50, 1e-4, 1, setup_fir, run_fir, res_block },
	{ "biquad4_f32", 100, 1e-4, 1, setup_biquad, run_biquad, res_block },
	{ "stats_f32", 200, 1e-4, 1, setup_f32, run_stats, res_stats },
	{ "dot_f32", 1000, 1e-4, 1, setup_f32, run_dot_f32, res_dot_f32 },
	{ "dot_q15", 1000, 0, 0, setup_q15, run_dot_q15, res_dot_q15 },
	{ "scale_q15", 500, 0, 0, setup_q15, run_scale, res_scale },
	{ "cmplx_mag_f32", 500, 1e-4, 1, setup_f32, run_cmag, res_cmag },
	{ "mat32_f32", 50, 1e-4, 1, setup_mat, run_mat_f32, res_mat_f32 },
	{ "mat32_q31", 50, N_MAT, 0, setup_mat, run_mat_q31, res_mat_q31 },
	{ "mat32_q15", 50, 1, 0, setup_mat, run_mat_q15, res_mat_q15 },
	{ "mat32_q7", 50, 1, 0, setup_mat, run_mat_q7, res_mat_q7 },
};

int main(int argc, char **argv)
{
	return a55_main(argc, argv, "cmsis-dsp", work, sizeof(work) / sizeof(work[0]));
}
