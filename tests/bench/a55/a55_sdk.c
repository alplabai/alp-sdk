/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * The portable C parts of alp-sdk on one Cortex-A55 core (#3205 row 11).
 * build.sh compiles the SDK sources below and this file once per optimisation
 * setting; CMSIS-DSP is NOT linked, so <alp/dsp.h> runs its portable
 * fallback, the same code libalp_sdk runs on Linux.
 *
 * Everything but the gain step goes through the public <alp/...> headers, so
 * those timings include the dispatcher and the int16/float copies an
 * application pays for.  The gain step is the audio backend's inline helper.
 */

#include "a55_harness.h" /* first: it defines _GNU_SOURCE */

#include <alp/ahrs.h>
#include <alp/dsp.h>
#include <alp/pid.h>
#include <alp/protocol/crc16.h>

/* src/backends/audio: the gain step behind alp_audio_out_write(). */
#include "audio_volume_scale.h"

static float    fx[N_BLOCK], fout[N_BLOCK];
static int16_t  qx[N_BLOCK], qout[N_BLOCK];
static uint8_t  bytes[N_CRC];
static uint16_t crc;

static alp_dsp_chain_t    *chain;
static alp_dsp_decimator_t decim;
static alp_dsp_stats_t     stats;
static size_t              got;

/* libalp_sdk keeps alp_last_error() next to its peripheral backends, which
 * this program does not link.  The dispatchers only write it. */
void alp_internal_set_last_error(alp_status_t s);
void alp_internal_set_last_error(alp_status_t s)
{
	(void)s;
}

static void must(int ok)
{
	if (!ok) {
		printf("BENCH-ERR setup or call failed\nRESULT FAIL\n");
		exit(2);
	}
}

static void setup_f32(void)
{
	a55_fill_f32(fx, N_BLOCK, 1);
}

/* A workload's chain replaces the previous one; the handle pool holds two. */
static void open_chain(const alp_dsp_stage_t *stage)
{
	alp_dsp_chain_close(chain);
	chain = alp_dsp_chain_open(stage, 1);
	must(chain != NULL);
}

static void setup_fft(void)
{
	const alp_dsp_stage_t stage = {
		.kind  = ALP_DSP_STAGE_FFT,
		.u.fft = { .n_points = N_BLOCK, .output_format = ALP_DSP_FFT_OUTPUT_MAGNITUDE_ONESIDED },
	};
	setup_f32();
	open_chain(&stage);
}

static void run_fft(void)
{
	must(alp_dsp_chain_apply_bins_f32(chain, fx, N_BLOCK, fout, N_BLOCK, &got) == ALP_OK);
}

static size_t res_bins(double *out)
{
	for (size_t i = 0; i < got; i++) {
		out[i] = fout[i];
	}
	return got;
}

static void open_fir(uint16_t n_taps)
{
	static float taps[N_TAPS];
	a55_fir_taps(taps);
	const alp_dsp_stage_t stage = {
		.kind  = ALP_DSP_STAGE_FIR,
		.u.fir = { .coeff_format = ALP_DSP_COEFF_FORMAT_F32, .n_taps = n_taps, .taps = taps },
	};
	setup_f32();
	open_chain(&stage);
}

static void setup_fir(void)
{
	open_fir(N_TAPS);
}

static void setup_fir_short(void)
{
	open_fir(N_SHORT);
}

/* The same N_BLOCK samples as run_filter(), `len` of them per call. */
static void run_calls(size_t len)
{
	for (size_t off = 0; off < N_BLOCK; off += len) {
		must(alp_dsp_chain_apply_samples_f32(chain, fx + off, len, fout + off, len, &got) ==
		         ALP_OK &&
		     got == len);
	}
}

static void run_call1(void)
{
	run_calls(1);
}

static void run_call4(void)
{
	run_calls(4);
}

static void run_call8(void)
{
	run_calls(8);
}

static void run_call16(void)
{
	run_calls(16);
}

/* `got` is the last call's count here, so take the whole block. */
static size_t res_calls(double *out)
{
	for (size_t i = 0; i < N_BLOCK; i++) {
		out[i] = fout[i];
	}
	return N_BLOCK;
}

static void setup_biquad(void)
{
	static float coeffs[5 * N_SECT];
	for (int i = 0; i < 5 * N_SECT; i++) {
		coeffs[i] = k_biquad[i % 5];
	}
	const alp_dsp_stage_t stage = {
		.kind  = ALP_DSP_STAGE_IIR,
		.u.iir = { .coeff_format = ALP_DSP_COEFF_FORMAT_F32,
		           .n_sections   = N_SECT,
		           .coeffs       = coeffs },
	};
	setup_f32();
	open_chain(&stage);
}

static void run_filter(void)
{
	must(alp_dsp_chain_apply_samples_f32(chain, fx, N_BLOCK, fout, N_BLOCK, &got) == ALP_OK);
}

static void run_stats(void)
{
	must(alp_dsp_stats_f32(fx, N_BLOCK, &stats) == ALP_OK);
}

static size_t res_stats(double *out)
{
	out[0] = stats.mean;
	out[1] = stats.rms;
	out[2] = stats.min;
	out[3] = stats.max;
	out[4] = stats.abs_max;
	return 5;
}

static void setup_q15(void)
{
	a55_fill_i16(qx, N_BLOCK, 3, 0);
}

static void run_scale(void)
{
	alp_audio_scale_s16(qx, qout, N_BLOCK, 384u);
}

static size_t res_scale(double *out)
{
	for (size_t i = 0; i < N_BLOCK; i++) {
		out[i] = qout[i];
	}
	return N_BLOCK;
}

static void setup_decim(void)
{
	setup_q15();
	must(alp_dsp_decimator_init(&decim, 3, 1) == ALP_OK);
}

static void run_decim(void)
{
	must(alp_dsp_decimator_process(&decim, qx, N_DECIM, qout, N_BLOCK, &got) == ALP_OK);
}

static size_t res_decim(double *out)
{
	for (size_t i = 0; i < got; i++) {
		out[i] = qout[i];
	}
	return got;
}

/* PID and AHRS: every run starts from a fresh state and does N_STEPS steps,
 * so each run returns the same numbers. */
static double ctl_out[4];

static void run_pid(void)
{
	const alp_pid_config_t cfg = { .kp                   = 1.2f,
		                           .ki                   = 0.4f,
		                           .kd                   = 0.01f,
		                           .out_min              = -10.0f,
		                           .out_max              = 10.0f,
		                           .deriv_on_measurement = true };
	alp_pid_t              pid;
	float                  meas = 0.0f;

	must(alp_pid_init(&pid, &cfg) == ALP_OK);
	for (int i = 0; i < N_STEPS; i++) {
		meas += alp_pid_step(&pid, 1.0f, meas, 0.001f) * 0.001f; /* toy plant */
	}
	ctl_out[0] = meas;
}

static size_t res_pid(double *out)
{
	out[0] = ctl_out[0];
	return 1;
}

static void run_ahrs(void)
{
	alp_ahrs_t ahrs;
	float      r, p, y;

	must(alp_ahrs_init(&ahrs, NULL) == ALP_OK);
	for (int i = 0; i < N_STEPS; i++) {
		alp_ahrs_update_imu(&ahrs, 0.01f, -0.02f, 0.03f, 0.1f, 0.2f, 0.97f, 0.001f);
	}
	alp_ahrs_euler(&ahrs, &r, &p, &y);
	ctl_out[0] = r;
	ctl_out[1] = p;
	ctl_out[2] = y;
}

static size_t res_ahrs(double *out)
{
	out[0] = ctl_out[0];
	out[1] = ctl_out[1];
	out[2] = ctl_out[2];
	return 3;
}

static void setup_none(void)
{
}

static void setup_crc(void)
{
	a55_fill_i8((int8_t *)bytes, N_CRC, 13, 0);
}

static void run_crc(void)
{
	crc = alp_crc16_ccitt_false(bytes, N_CRC);
}

static size_t res_crc(double *out)
{
	out[0] = crc;
	return 1;
}

/* The first five names match a55_dsp.c's and use the same reference. */
static const a55_work_t work[] = {
	{ "fft1024_mag_f32", 20, 1e-4, 1, setup_fft, run_fft, res_bins },
	{ "fir64_f32", 10, 1e-4, 1, setup_fir, run_filter, res_bins },
	{ "biquad4_f32", 50, 1e-4, 1, setup_biquad, run_filter, res_bins },
	{ "stats_f32", 200, 1e-4, 1, setup_f32, run_stats, res_stats },
	{ "scale_q15", 500, 0, 0, setup_q15, run_scale, res_scale },
	{ "decim3_q15", 100, 0, 0, setup_decim, run_decim, res_decim },
	{ "pid_1000steps", 50, 1e-4, 1, setup_none, run_pid, res_pid },
	{ "ahrs_1000steps", 20, 1e-4, 1, setup_none, run_ahrs, res_ahrs },
	{ "crc16_4k", 200, 0, 0, setup_crc, run_crc, res_crc },
	/* FIR in short calls.  build.sh and judge.py know these names. */
	{ "fir64_call1", 10, 1e-4, 1, setup_fir, run_call1, res_calls },
	{ "fir64_call4", 10, 1e-4, 1, setup_fir, run_call4, res_calls },
	{ "fir64_call8", 10, 1e-4, 1, setup_fir, run_call8, res_calls },
	{ "fir64_call16", 10, 1e-4, 1, setup_fir, run_call16, res_calls },
	{ "fir8_call1", 20, 1e-4, 1, setup_fir_short, run_call1, res_calls },
	{ "fir8_call4", 20, 1e-4, 1, setup_fir_short, run_call4, res_calls },
	{ "fir8_call8", 20, 1e-4, 1, setup_fir_short, run_call8, res_calls },
	{ "fir8_call16", 20, 1e-4, 1, setup_fir_short, run_call16, res_calls },
};

int main(int argc, char **argv)
{
	return a55_main(argc, argv, "alp-sdk", work, sizeof(work) / sizeof(work[0]));
}
