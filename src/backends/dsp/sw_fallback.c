/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Software DSP fallback.  Wildcard backend at priority 0 -- picked
 * unconditionally on every SoC because no HW-DSP backend is
 * registered against the dsp class today (the V2N GD32G5 FFT/FAC
 * surfaces via wave-2's alp_adc_filter_t / alp_adc_spectrum_t in
 * <alp/adc.h>, not through this standalone class).  Future HW
 * backends at higher priority pre-empt this one transparently.
 *
 * Per-chain state (per-stage state + window samples + FFT scratch)
 * is struct dsp_be, owned by the backend and reached via
 * state->be_data; the dispatcher's handle (in dsp_ops.h) is a thin
 * wrapper.  CMSIS-DSP gating: ALP_HAS_CMSIS_DSP -> arm_fir_f32,
 * arm_biquad_cascade_df1_f32, arm_rfft_fast_f32 (length-specific init),
 * arm_cmplx_mag_f32 and arm_q31_to_float; otherwise portable-C
 * convolution, DF1 biquad loop, radix-2 FFT and sqrtf magnitudes.  With
 * ARM_MATH_NEON (Cortex-A) arm_rfft_fast_f32 takes one more argument, a
 * caller-owned temporary buffer.
 *
 * @par Cost: ROM varies with CMSIS-DSP linkage (8-30 KB).  RAM =
 *      sizeof(struct dsp_be) per backend slot = ~19 KB worst case
 *      (per-stage state + ALP_DSP_MAX_FFT_POINTS * 3 floats scratch
 *      + one window-sample buffer); two pool slots = ~38 KB static.
 *      Helium builds with CMSIS-DSP add the biquad kernel's 1 KB
 *      rearranged-coefficient table to every stage slot (about +5.4 KB
 *      across the pool); the FIR's extra 32-float Helium scratch block
 *      fits inside that same stage union, so it adds nothing more.
 *      Neon builds add the FFT's 2048-float temporary buffer (8 KB) to
 *      every slot.
 * @par Performance: CMSIS-DSP soft-FP on M-class cores with FPU; on
 *      Cortex-M55 + Helium a future vendor backend will be ~5-10x
 *      faster.  On Cortex-M33 / native_sim this is the best portable
 *      path; for SoMs without a HW DSP block this stays production.
 *      Portable-C path (ALP_HAS_CMSIS_DSP undefined) is O(N*M) FIR /
 *      O(N) biquad / O(N log N) radix-2 -- correct but slow.
 */

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <alp/backend.h>
#include <alp/cap_instance.h>
#include <alp/dsp.h>
#include <alp/peripheral.h>

#include "alp_slot_claim.h"
#include "dsp_ops.h"

#if defined(ALP_HAS_CMSIS_DSP) && (ALP_HAS_CMSIS_DSP == 1)
#include <arm_math.h>
#define ALP_DSP_USE_CMSIS 1
#else
#define ALP_DSP_USE_CMSIS 0
#endif

/* True when the CMSIS-DSP library runs its Helium float kernels, which
 * differ in what they need from the caller:
 *  - the biquad reads a per-section 8x4 table of rearranged coefficients
 *    that arm_biquad_cascade_df1_mve_init_f32 builds, not the plain
 *    {b0, b1, b2, a1, a2} array;
 *  - arm_fir_init_f32 / arm_fir_f32 use n_taps + 2 * block - 1 state
 *    floats (the extra block is scratch), not n_taps + block - 1.
 * CONFIG_CMSIS_DSP_AUTOVECTORIZE is checked too: it reaches only the
 * library's own compile flags, so this file would otherwise size for a
 * library running the plain kernels. */
#if ALP_DSP_USE_CMSIS && defined(ARM_MATH_MVEF) && !defined(ARM_MATH_AUTOVECTORIZE) && \
    !defined(CONFIG_CMSIS_DSP_AUTOVECTORIZE)
#define ALP_DSP_CMSIS_MVEF 1
#else
#define ALP_DSP_CMSIS_MVEF 0
#endif

#if ALP_DSP_USE_CMSIS && (ALP_DSP_MIN_FFT_POINTS != 32u || ALP_DSP_MAX_FFT_POINTS != 1024u)
#error "rfft_fast_init() below dispatches 32..1024 points; update it with the FFT limits"
#endif

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* Block size for the CMSIS-DSP streaming FIR.  arm_fir_f32 needs a
 * persistent state buffer of (n_taps + block - 1) floats and carries the
 * delay line across calls; we process the input in blocks of this size so
 * the state buffer stays bounded (vs. sizing for the whole 1024-sample
 * chunk).  Small enough to bound RAM, large enough to amortise the call.
 * The portable-C FIR uses the same block size. */
#define FIR_CMSIS_BLOCK 32u

/* FIR state floats beyond n_taps - 1 (see ALP_DSP_CMSIS_MVEF). */
#if ALP_DSP_CMSIS_MVEF
#define FIR_STATE_EXTRA (2u * FIR_CMSIS_BLOCK)
#elif ALP_DSP_USE_CMSIS && defined(ARM_MATH_NEON)
/* The Neon arm_fir_f32 loads 4 floats at a time and reads up to 4 past the
 * n_taps + block - 1 it writes. */
#define FIR_STATE_EXTRA (FIR_CMSIS_BLOCK + 4u)
#else
#define FIR_STATE_EXTRA FIR_CMSIS_BLOCK
#endif
#define FIR_STATE_LEN (ALP_DSP_MAX_FIR_TAPS + FIR_STATE_EXTRA)

/* ================================================================== */
/* Internal stage + backend representation                             */
/* ================================================================== */

typedef struct {
	alp_dsp_stage_kind_t kind;
	union {
		struct {
			uint16_t n_taps;
			/* Taps stored f32 regardless of caller-supplied format, and
			 * time-reversed on the CMSIS path (see copy_fir_taps). */
			float taps[ALP_DSP_MAX_FIR_TAPS];
			/* Portable path: the input history, oldest first, then the
			 * block being filtered (see fir_apply).  CMSIS path:
			 * arm_fir_f32's state ring, n_taps + FIR_CMSIS_BLOCK - 1 floats
			 * (plus one more block of scratch on Helium).  One buffer covers
			 * both (the larger CMSIS requirement). */
			float state[FIR_STATE_LEN];
#if ALP_DSP_USE_CMSIS
			/* Persistent CMSIS instance: init ONCE at open so the delay
			 * line carries across apply calls (arm_fir_init zeroes state,
			 * so re-initing per call would glitch the filter). */
			arm_fir_instance_f32 inst;
#endif
		} fir;
		struct {
			uint16_t n_sections;
			/* coeffs[s] = { b0, b1, b2, a1, a2 } for section s.  The CMSIS
			 * path stores a1 and a2 negated: CMSIS adds a1*y[n-1] and
			 * a2*y[n-2] where <alp/dsp.h> subtracts them. */
			float coeffs[ALP_DSP_MAX_IIR_SECTIONS][5];
			/* state[s] = { x[n-1], x[n-2], y[n-1], y[n-2] } (DF1) -- the
			 * same layout arm_biquad_cascade_df1_f32 keeps. */
			float state[ALP_DSP_MAX_IIR_SECTIONS][4];
#if ALP_DSP_USE_CMSIS
			/* Persistent instance, init'd once at open like the FIR's. */
			arm_biquad_casd_df1_inst_f32 inst;
#endif
#if ALP_DSP_CMSIS_MVEF
			arm_biquad_mod_coef_f32 coeffs_mve[ALP_DSP_MAX_IIR_SECTIONS];
#endif
		} iir;
		struct {
			alp_dsp_window_kind_t shape;
		} window;
		struct {
			uint16_t             n_points;
			alp_dsp_fft_output_t output;
		} fft;
	} u;
} dsp_stage_t;

/* in_use is the LAST member (see alp_slot_claim.h): the winning claimant
 * zeroes everything before it via offsetof (in sw_open() below), so no
 * stage/window/FFT state from a prior open()/close() cycle -- or from
 * another thread mid-populating this same slot -- can leak into a freshly
 * claimed handle. Round-2 dev review: every op's `!be->in_use` guard
 * below now reads it with __atomic_load_n(__ATOMIC_ACQUIRE) too, not a
 * plain load -- mixing a plain read with the atomic claim/release
 * RMW/store on the same object is a data race in the C memory model. */
struct dsp_be {
	bool        terminal_fft;
	uint8_t     n_stages;
	dsp_stage_t stages[ALP_DSP_MAX_STAGES];
	/* Window samples for the WINDOW stage (precomputed at open time;
     * length matches the immediately-following FFT's n_points). */
	float window_samples[ALP_DSP_MAX_FFT_POINTS];
	bool  window_ready;
	/* FFT working buffers (re / im, separate to keep the naive radix-2
     * loop straightforward).  Sized for the largest possible FFT. */
	float fft_re[ALP_DSP_MAX_FFT_POINTS];
	float fft_im[ALP_DSP_MAX_FFT_POINTS];
	/* CMSIS rfft output scratch -- kept here, NOT on the stack (a
	 * 1024-float / 4 KB stack array would overflow a default thread). */
	float fft_scratch[ALP_DSP_MAX_FFT_POINTS];
#if ALP_DSP_USE_CMSIS && defined(ARM_MATH_NEON)
	/* The Neon arm_rfft_fast_f32's temporary buffer: 2 * nfft floats. */
	float fft_tmp[2u * ALP_DSP_MAX_FFT_POINTS];
#endif
	bool in_use;
};

/* Static backend-data pool, one slot per dispatcher handle. */
static struct dsp_be g_be_pool[CONFIG_ALP_SDK_MAX_DSP_HANDLES];

/* issue #1115: this used to be a plain `if (!in_use) return &slot;` scan
 * that returned a pointer WITHOUT claiming it -- in_use was only set
 * (non-atomically) at the very end of sw_open() below, after a full
 * memset and per-stage copy/validate. That left the ENTIRE open() body a
 * TOCTOU window: a second thread's concurrent sw_open() could scan the
 * same pool, see the same slot still `in_use == false`, and get the
 * SAME struct dsp_be* back while the first thread was still populating
 * it -- much wider than the plain check-then-set in the other backends
 * this issue also covers. Claim atomically here, at the point of
 * acquisition, so a second opener can never observe this slot as free
 * again until it is released. */
static struct dsp_be *acquire_be_slot(void)
{
	for (size_t i = 0u; i < (size_t)CONFIG_ALP_SDK_MAX_DSP_HANDLES; i++) {
		if (alp_slot_try_claim(&g_be_pool[i].in_use)) {
			return &g_be_pool[i];
		}
	}
	return NULL;
}

/* ================================================================== */
/* Helpers                                                             */
/* ================================================================== */

/* Named dsp_-prefixed, not the bare `is_power_of_two`: pulling in
 * "alp_slot_claim.h" (issue #1115) transitively includes
 * <zephyr/kernel.h> on Zephyr builds (via alp_thread_token.h), which
 * already declares an inline `is_power_of_two()` in
 * <zephyr/sys/util.h> -- a same-named static here redefines it. */
static bool dsp_is_power_of_two(uint32_t v)
{
	return (v != 0u) && ((v & (v - 1u)) == 0u);
}

#if !ALP_DSP_USE_CMSIS
static float q31_to_f32(int32_t q)
{
	/* Q31 full-scale = 2^31; map to +/-1.0. */
	return (float)q * (1.0f / 2147483648.0f);
}
#endif

/* Saturating cast from float (sample magnitude in mV-scale) to int16. */
static int16_t f32_to_i16_sat(float f)
{
	if (f > 32767.0f) return 32767;
	if (f < -32768.0f) return -32768;
	return (int16_t)lrintf(f);
}

static void compute_window_samples(alp_dsp_window_kind_t shape, uint16_t n_points, float *dst)
{
	if (n_points == 0u) return;
	if (shape == ALP_DSP_WINDOW_RECTANGULAR) {
		for (uint16_t i = 0u; i < n_points; i++) {
			dst[i] = 1.0f;
		}
		return;
	}
	const float denom = (n_points <= 1u) ? 1.0f : (float)(n_points - 1u);
	for (uint16_t i = 0u; i < n_points; i++) {
		const float theta = 2.0f * (float)M_PI * (float)i / denom;
		switch (shape) {
		case ALP_DSP_WINDOW_HANN:
			dst[i] = 0.5f * (1.0f - cosf(theta));
			break;
		case ALP_DSP_WINDOW_HAMMING:
			dst[i] = 0.54f - 0.46f * cosf(theta);
			break;
		case ALP_DSP_WINDOW_BLACKMAN:
			dst[i] = 0.42f - 0.5f * cosf(theta) + 0.08f * cosf(2.0f * theta);
			break;
		default:
			dst[i] = 1.0f; /* defensive fall-through to rectangular */
			break;
		}
	}
}

/* ================================================================== */
/* Math kernels (portable C fallback)                                  */
/* ================================================================== */

/* Run a FIR filter over @p in (length @p in_n).  Writes to @p out
 * (same length, in-place safe if out == in).  Updates @p stage state. */
static void fir_apply(dsp_stage_t *stage, const float *in, size_t in_n, float *out)
{
#if ALP_DSP_USE_CMSIS
	/* Stream through the persistent instance (init'd once at open) in
	 * FIR_CMSIS_BLOCK-sized blocks so the state ring stays bounded and
	 * the delay line carries correctly across calls -- NOT re-init'd
	 * per call, which would zero the state and glitch the filter. */
	size_t off = 0u;
	while (off < in_n) {
		const uint32_t blk =
		    ((in_n - off) < FIR_CMSIS_BLOCK) ? (uint32_t)(in_n - off) : FIR_CMSIS_BLOCK;
#if ALP_DSP_CMSIS_MVEF
		/* Helium arm_fir_f32 keeps its delay line at pState + blockSize
		 * (the first blockSize floats are scratch), so a call shorter
		 * than the last one would read the delay line from the wrong
		 * place.  Start pState FIR_CMSIS_BLOCK - blk floats in, which
		 * pins the delay line at state[FIR_CMSIS_BLOCK] for every blk. */
		arm_fir_instance_f32 inst = stage->u.fir.inst;
		inst.pState               = &stage->u.fir.state[FIR_CMSIS_BLOCK - blk];
		/* Its copy-in also loads 4 floats at a time without predication,
		 * reading up to 3 past the input when blk % 4 != 0 (its stores
		 * are predicated).  Only the last chunk of a call can be such a
		 * length; run it from a local copy. */
		const float *src = in + off;
		float        staged[FIR_CMSIS_BLOCK];
		if ((blk & 3u) != 0u) {
			memcpy(staged, src, blk * sizeof(float));
			src = staged;
		}
		arm_fir_f32(&inst, src, out + off, blk);
#else
		arm_fir_f32(&stage->u.fir.inst, (float *)in + off, out + off, blk);
#endif
		off += blk;
	}
#else
	/* state[] holds the input history in time order: first the last
	 * n_taps - 1 samples of the earlier calls, then the block being
	 * filtered.  So the history moves once per block of at most
	 * FIR_CMSIS_BLOCK samples (not once per sample), and the block fits:
	 * n_taps - 1 + FIR_CMSIS_BLOCK < FIR_STATE_LEN.
	 *
	 * The block is copied in before the first output is written, so
	 * out == in works: every sample read below is the caller's input, never
	 * the filter's own output (issue #1629).
	 *
	 * Eight outputs are computed side by side.  Their sums do not wait for
	 * each other, so a pipelined FPU stays busy.  Each sum adds its
	 * products in the order taps[0], taps[1], ... like a one-output loop.
	 * Eight separate variables, not four: with four, GCC 14 at -O3 on a
	 * Cortex-A55 vectorises along the taps instead and loses the fused
	 * multiply-add. */
	const size_t hist_n = (size_t)stage->u.fir.n_taps - 1u; /* n_taps >= 1 */
	const float *taps   = stage->u.fir.taps;
	float       *state  = stage->u.fir.state;
	size_t       off    = 0u;
	while (off < in_n) {
		const size_t blk = ((in_n - off) < FIR_CMSIS_BLOCK) ? (in_n - off) : FIR_CMSIS_BLOCK;
		memcpy(&state[hist_n], &in[off], blk * sizeof(float));

		size_t n = 0u;
		for (; n + 8u <= blk; n += 8u) {
			const float *x    = &state[hist_n + n]; /* newest sample of out[off + n] */
			float        acc0 = taps[0] * x[0];
			float        acc1 = taps[0] * x[1];
			float        acc2 = taps[0] * x[2];
			float        acc3 = taps[0] * x[3];
			float        acc4 = taps[0] * x[4];
			float        acc5 = taps[0] * x[5];
			float        acc6 = taps[0] * x[6];
			float        acc7 = taps[0] * x[7];
			for (size_t k = 1u; k <= hist_n; k++) {
				const float  c   = taps[k];
				const float *old = x - k;
				acc0 += c * old[0];
				acc1 += c * old[1];
				acc2 += c * old[2];
				acc3 += c * old[3];
				acc4 += c * old[4];
				acc5 += c * old[5];
				acc6 += c * old[6];
				acc7 += c * old[7];
			}
			out[off + n]      = acc0;
			out[off + n + 1u] = acc1;
			out[off + n + 2u] = acc2;
			out[off + n + 3u] = acc3;
			out[off + n + 4u] = acc4;
			out[off + n + 5u] = acc5;
			out[off + n + 6u] = acc6;
			out[off + n + 7u] = acc7;
		}
		for (; n < blk; n++) { /* the last 1 to 7 outputs of the block */
			const float *x   = &state[hist_n + n];
			float        acc = taps[0] * x[0];
			for (size_t k = 1u; k <= hist_n; k++) {
				acc += taps[k] * *(x - k);
			}
			out[off + n] = acc;
		}

		/* The newest n_taps - 1 samples are the next block's history. */
		memmove(state, &state[blk], hist_n * sizeof(float));
		off += blk;
	}
#endif
}

/* Run an IIR biquad cascade over @p in (length @p in_n).  In-place
 * safe if out == in.  Updates per-section state. */
static void iir_apply(dsp_stage_t *stage, const float *in, size_t in_n, float *out)
{
#if ALP_DSP_USE_CMSIS
	/* Persistent instance (init'd at open, a1/a2 already negated).  CMSIS
	 * reads each input before writing its output, so in-place is safe. */
#if ALP_DSP_CMSIS_MVEF
	/* The Helium kernel computes a 1-sample call correctly but stores x2
	 * from a vector lane that only a 4-sample step has filled, so x2
	 * comes out 0 instead of the old x1.  Restore it. */
	float x1_before[ALP_DSP_MAX_IIR_SECTIONS];
	if (in_n == 1u) {
		for (uint16_t s = 0u; s < stage->u.iir.n_sections; s++) {
			x1_before[s] = stage->u.iir.state[s][0];
		}
	}
	arm_biquad_cascade_df1_f32(&stage->u.iir.inst, in, out, (uint32_t)in_n);
	if (in_n == 1u) {
		for (uint16_t s = 0u; s < stage->u.iir.n_sections; s++) {
			stage->u.iir.state[s][1] = x1_before[s];
		}
	}
#else
	arm_biquad_cascade_df1_f32(&stage->u.iir.inst, in, out, (uint32_t)in_n);
#endif
#else
	for (size_t n = 0u; n < in_n; n++) {
		float v = in[n];
		for (uint16_t s = 0u; s < stage->u.iir.n_sections; s++) {
			const float *c  = stage->u.iir.coeffs[s];
			float       *st = stage->u.iir.state[s];
			const float  y  = c[0] * v + c[1] * st[0] + c[2] * st[1] - c[3] * st[2] - c[4] * st[3];
			/* Shift state for next sample. */
			st[1] = st[0];
			st[0] = v;
			st[3] = st[2];
			st[2] = y;
			v     = y;
		}
		out[n] = v;
	}
#endif
}

#if ALP_DSP_USE_CMSIS
/* Length-specific rfft init: each arm_rfft_fast_init_<N>_f32 references
 * only its own twiddle and bit-reversal tables, so the image carries the
 * tables for 32..1024 points.  The generic arm_rfft_fast_init_f32 also
 * pulls in the 2048- and 4096-point tables, which <alp/dsp.h> never
 * accepts. */
static arm_status rfft_fast_init(arm_rfft_fast_instance_f32 *inst, uint16_t n)
{
	switch (n) {
	case 32u:
		return arm_rfft_fast_init_32_f32(inst);
	case 64u:
		return arm_rfft_fast_init_64_f32(inst);
	case 128u:
		return arm_rfft_fast_init_128_f32(inst);
	case 256u:
		return arm_rfft_fast_init_256_f32(inst);
	case 512u:
		return arm_rfft_fast_init_512_f32(inst);
	case 1024u:
		return arm_rfft_fast_init_1024_f32(inst);
	default:
		return ARM_MATH_ARGUMENT_ERROR;
	}
}
#endif

/* Portable in-place radix-2 Cooley-Tukey FFT.  N MUST be a
 * power-of-two; chain validation already enforces this.
 *
 * Real input -> complex output: caller fills @p re from samples and
 * sets @p im to zero. */
#if !ALP_DSP_USE_CMSIS
static void fft_radix2_inplace(float *re, float *im, uint16_t n)
{
	/* Bit-reversal permutation. */
	uint16_t j = 0u;
	for (uint16_t i = 1u; i < n; i++) {
		uint16_t bit = n >> 1u;
		for (; j & bit; bit >>= 1u) {
			j ^= bit;
		}
		j ^= bit;
		if (i < j) {
			float tr = re[i];
			re[i]    = re[j];
			re[j]    = tr;
			float ti = im[i];
			im[i]    = im[j];
			im[j]    = ti;
		}
	}
	/* Butterfly stages. */
	for (uint16_t len = 2u; len <= n; len <<= 1u) {
		const float ang     = -2.0f * (float)M_PI / (float)len;
		const float wlen_re = cosf(ang);
		const float wlen_im = sinf(ang);
		for (uint16_t i = 0u; i < n; i += len) {
			float          w_re = 1.0f;
			float          w_im = 0.0f;
			const uint16_t half = len >> 1u;
			for (uint16_t k = 0u; k < half; k++) {
				const uint16_t a_idx = (uint16_t)(i + k);
				const uint16_t b_idx = (uint16_t)(a_idx + half);
				const float    t_re  = w_re * re[b_idx] - w_im * im[b_idx];
				const float    t_im  = w_re * im[b_idx] + w_im * re[b_idx];
				re[b_idx]            = re[a_idx] - t_re;
				im[b_idx]            = im[a_idx] - t_im;
				re[a_idx]            = re[a_idx] + t_re;
				im[a_idx]            = im[a_idx] + t_im;
				const float nw_re    = w_re * wlen_re - w_im * wlen_im;
				const float nw_im    = w_re * wlen_im + w_im * wlen_re;
				w_re                 = nw_re;
				w_im                 = nw_im;
			}
		}
	}
}
#endif

/* ================================================================== */
/* Stage validation helpers                                            */
/* ================================================================== */

static alp_status_t copy_fir_taps(const alp_dsp_fir_params_t *src, dsp_stage_t *dst)
{
	if (src->n_taps == 0u || src->n_taps > ALP_DSP_MAX_FIR_TAPS) {
		return ALP_ERR_OUT_OF_RANGE;
	}
	if (src->taps == NULL) {
		return ALP_ERR_INVAL;
	}
	dst->u.fir.n_taps = src->n_taps;
	if (src->coeff_format == ALP_DSP_COEFF_FORMAT_F32) {
		const float *p = (const float *)src->taps;
		for (uint16_t i = 0u; i < src->n_taps; i++) {
			dst->u.fir.taps[i] = p[i];
		}
	} else if (src->coeff_format == ALP_DSP_COEFF_FORMAT_Q31) {
		const int32_t *p = (const int32_t *)src->taps;
#if ALP_DSP_USE_CMSIS
		arm_q31_to_float(p, dst->u.fir.taps, src->n_taps);
#else
		for (uint16_t i = 0u; i < src->n_taps; i++) {
			dst->u.fir.taps[i] = q31_to_f32(p[i]);
		}
#endif
	} else {
		return ALP_ERR_INVAL;
	}
	/* Zero the unused taps: Helium arm_fir_f32 reads the taps in groups
	 * of 4 and needs the padding up to the next multiple of 4 to be 0. */
	for (uint16_t i = src->n_taps; i < ALP_DSP_MAX_FIR_TAPS; i++) {
		dst->u.fir.taps[i] = 0.0f;
	}
	/* Zero the (enlarged) state buffer. */
	for (uint16_t i = 0u; i < FIR_STATE_LEN; i++) {
		dst->u.fir.state[i] = 0.0f;
	}
#if ALP_DSP_USE_CMSIS
	/* arm_fir_f32 applies pCoeffs[0] to the OLDEST sample in its window,
	 * so it wants the taps time-reversed ({b[N-1], ..., b[0]}); <alp/dsp.h>
	 * taps[0] multiplies the newest.  Reverse once here. */
	for (uint16_t i = 0u, j = (uint16_t)(dst->u.fir.n_taps - 1u); i < j; i++, j--) {
		const float t      = dst->u.fir.taps[i];
		dst->u.fir.taps[i] = dst->u.fir.taps[j];
		dst->u.fir.taps[j] = t;
	}
	/* Init the persistent CMSIS instance ONCE (state carries across
	 * apply calls thereafter).  State buffer holds n_taps + block - 1
	 * floats, which fits the enlarged state[] above. */
	arm_fir_init_f32(
	    &dst->u.fir.inst, dst->u.fir.n_taps, dst->u.fir.taps, dst->u.fir.state, FIR_CMSIS_BLOCK);
#endif
	return ALP_OK;
}

static alp_status_t copy_iir_coeffs(const alp_dsp_iir_params_t *src, dsp_stage_t *dst)
{
	if (src->n_sections == 0u || src->n_sections > ALP_DSP_MAX_IIR_SECTIONS) {
		return ALP_ERR_OUT_OF_RANGE;
	}
	if (src->coeffs == NULL) {
		return ALP_ERR_INVAL;
	}
	dst->u.iir.n_sections = src->n_sections;
	if (src->coeff_format == ALP_DSP_COEFF_FORMAT_F32) {
		const float *p = (const float *)src->coeffs;
		for (uint16_t s = 0u; s < src->n_sections; s++) {
			for (uint8_t c = 0u; c < 5u; c++) {
				dst->u.iir.coeffs[s][c] = p[s * 5u + c];
			}
		}
	} else if (src->coeff_format == ALP_DSP_COEFF_FORMAT_Q31) {
		/* Q31 maps full-scale to +/-1.0, but a biquad's a1 coefficient
		 * ranges to +/-2, so a direct Q31->f32 map silently wraps every
		 * real IIR coefficient set into the wrong filter.  Rather than
		 * ship a subtly-wrong filter, reject Q31 on IIR: callers pass F32
		 * coefficients (or design them with alp_dsp_biquad_*).  Q31 stays
		 * valid for FIR, whose taps are bounded to +/-1. */
		return ALP_ERR_NOSUPPORT;
	} else {
		return ALP_ERR_INVAL;
	}
	for (uint16_t s = 0u; s < ALP_DSP_MAX_IIR_SECTIONS; s++) {
		for (uint8_t k = 0u; k < 4u; k++) {
			dst->u.iir.state[s][k] = 0.0f;
		}
	}
#if ALP_DSP_USE_CMSIS
	/* Negate a1/a2 once here so the per-sample kernel needs no sign fix. */
	for (uint16_t s = 0u; s < dst->u.iir.n_sections; s++) {
		dst->u.iir.coeffs[s][3] = -dst->u.iir.coeffs[s][3];
		dst->u.iir.coeffs[s][4] = -dst->u.iir.coeffs[s][4];
	}
#if ALP_DSP_CMSIS_MVEF
	arm_biquad_cascade_df1_mve_init_f32(&dst->u.iir.inst,
	                                    (uint8_t)dst->u.iir.n_sections,
	                                    &dst->u.iir.coeffs[0][0],
	                                    dst->u.iir.coeffs_mve,
	                                    &dst->u.iir.state[0][0]);
#else
	arm_biquad_cascade_df1_init_f32(&dst->u.iir.inst,
	                                (uint8_t)dst->u.iir.n_sections,
	                                &dst->u.iir.coeffs[0][0],
	                                &dst->u.iir.state[0][0]);
#endif
#endif
	return ALP_OK;
}

static alp_status_t validate_fft(const alp_dsp_fft_params_t *src, dsp_stage_t *dst)
{
	if (src->n_points < ALP_DSP_MIN_FFT_POINTS || src->n_points > ALP_DSP_MAX_FFT_POINTS) {
		return ALP_ERR_OUT_OF_RANGE;
	}
	if (!dsp_is_power_of_two((uint32_t)src->n_points)) {
		return ALP_ERR_OUT_OF_RANGE;
	}
	if (src->output_format != ALP_DSP_FFT_OUTPUT_COMPLEX &&
	    src->output_format != ALP_DSP_FFT_OUTPUT_MAGNITUDE &&
	    src->output_format != ALP_DSP_FFT_OUTPUT_MAGNITUDE_ONESIDED) {
		return ALP_ERR_INVAL;
	}
	dst->u.fft.n_points = src->n_points;
	dst->u.fft.output   = src->output_format;
	return ALP_OK;
}

static alp_status_t validate_window(const alp_dsp_window_params_t *src, dsp_stage_t *dst)
{
	switch (src->shape) {
	case ALP_DSP_WINDOW_RECTANGULAR:
	case ALP_DSP_WINDOW_HANN:
	case ALP_DSP_WINDOW_HAMMING:
	case ALP_DSP_WINDOW_BLACKMAN:
		dst->u.window.shape = src->shape;
		return ALP_OK;
	default:
		return ALP_ERR_INVAL;
	}
}

/* ================================================================== */
/* Ops                                                                 */
/* ================================================================== */

static alp_status_t sw_open(const alp_dsp_stage_t   *stages,
                            size_t                   n_stages,
                            alp_dsp_backend_state_t *state,
                            alp_capabilities_t      *caps_out)
{
	if (n_stages > ALP_DSP_MAX_STAGES) {
		return ALP_ERR_INVAL;
	}

	/* Structural ordering check first: at most one FFT (terminal);
     * WINDOW only valid immediately preceding FFT. */
	int fft_idx = -1;
	for (size_t i = 0u; i < n_stages; i++) {
		if (stages[i].kind == ALP_DSP_STAGE_FFT) {
			if (fft_idx >= 0) {
				return ALP_ERR_INVAL;
			}
			fft_idx = (int)i;
		}
	}
	if (fft_idx >= 0 && fft_idx != (int)(n_stages - 1u)) {
		return ALP_ERR_INVAL;
	}
	for (size_t i = 0u; i < n_stages; i++) {
		if (stages[i].kind == ALP_DSP_STAGE_WINDOW) {
			if (fft_idx < 0 || (int)i != fft_idx - 1) {
				return ALP_ERR_INVAL;
			}
		}
	}

	struct dsp_be *be = acquire_be_slot();
	if (be == NULL) {
		return ALP_ERR_NOMEM;
	}

	/* Zero the slot (everything but in_use, already atomically claimed
	 * above) so we don't carry over state from a prior open() / close()
	 * cycle. */
	memset(be, 0, offsetof(struct dsp_be, in_use));
	be->n_stages     = (uint8_t)n_stages;
	be->terminal_fft = (fft_idx >= 0);

	for (size_t i = 0u; i < n_stages; i++) {
		dsp_stage_t *dst = &be->stages[i];
		dst->kind        = stages[i].kind;
		alp_status_t s   = ALP_OK;
		switch (stages[i].kind) {
		case ALP_DSP_STAGE_FIR:
			s = copy_fir_taps(&stages[i].u.fir, dst);
			break;
		case ALP_DSP_STAGE_IIR:
			s = copy_iir_coeffs(&stages[i].u.iir, dst);
			break;
		case ALP_DSP_STAGE_WINDOW:
			s = validate_window(&stages[i].u.window, dst);
			break;
		case ALP_DSP_STAGE_FFT:
			s = validate_fft(&stages[i].u.fft, dst);
			break;
		default:
			s = ALP_ERR_INVAL;
			break;
		}
		if (s != ALP_OK) {
			alp_slot_release(&be->in_use); /* hand the slot back */
			return s;
		}
	}

	/* Precompute window samples if WINDOW stage present (it precedes
     * FFT and uses FFT's n_points). */
	if (be->terminal_fft && n_stages >= 2u &&
	    be->stages[n_stages - 2u].kind == ALP_DSP_STAGE_WINDOW) {
		const uint16_t n = be->stages[n_stages - 1u].u.fft.n_points;
		compute_window_samples(be->stages[n_stages - 2u].u.window.shape, n, be->window_samples);
		be->window_ready = true;
	}

	/* Already atomically claimed true by acquire_be_slot() -- nothing
	 * further to publish here.  caps_out left untouched: this backend
	 * has nothing to report (Wave 1, #1640). */
	(void)caps_out;
	state->be_data = be;
	return ALP_OK;
}

static alp_status_t sw_apply_samples(alp_dsp_backend_state_t *state,
                                     const int16_t           *in_mv,
                                     size_t                   in_n,
                                     int16_t                 *out_mv,
                                     size_t                   out_cap,
                                     size_t                  *got)
{
	struct dsp_be *be = (struct dsp_be *)state->be_data;
	if (be == NULL || !__atomic_load_n(&be->in_use, __ATOMIC_ACQUIRE)) {
		return ALP_ERR_INVAL;
	}
	if (be->terminal_fft) {
		return ALP_ERR_NOSUPPORT;
	}
	if ((in_mv == NULL && in_n > 0u) || (out_mv == NULL && out_cap > 0u)) {
		return ALP_ERR_INVAL;
	}
	const size_t n = (in_n < out_cap) ? in_n : out_cap;
	*got           = 0u;
	if (n == 0u) return ALP_OK;

	/* Walk through the buffer in chunks bounded by the FFT scratch
     * size, even though there's no FFT here -- reusing the same
     * scratch keeps the working set bounded. */
	const size_t chunk_max = ALP_DSP_MAX_FFT_POINTS;
	size_t       produced  = 0u;
	while (produced < n) {
		const size_t this_chunk = ((n - produced) < chunk_max) ? (n - produced) : chunk_max;
		for (size_t i = 0u; i < this_chunk; i++) {
			be->fft_re[i] = (float)in_mv[produced + i];
		}
		float *buf = be->fft_re;
		for (uint8_t st = 0u; st < be->n_stages; st++) {
			dsp_stage_t *s = &be->stages[st];
			switch (s->kind) {
			case ALP_DSP_STAGE_FIR:
				fir_apply(s, buf, this_chunk, buf);
				break;
			case ALP_DSP_STAGE_IIR:
				iir_apply(s, buf, this_chunk, buf);
				break;
			default:
				/* WINDOW / FFT cannot appear in a filter-terminated chain
                 * after the structural check; defensive fall-through. */
				break;
			}
		}
		for (size_t i = 0u; i < this_chunk; i++) {
			out_mv[produced + i] = f32_to_i16_sat(buf[i]);
		}
		produced += this_chunk;
	}
	*got = produced;
	return ALP_OK;
}

/* Float-native twin of sw_apply_samples: identical stage processing, no
 * int16 quantisation on the way in or out (the backend is float end to
 * end; int16 is purely edge glue for the ADC-domain variant). */
static alp_status_t sw_apply_samples_f32(alp_dsp_backend_state_t *state,
                                         const float             *in,
                                         size_t                   in_n,
                                         float                   *out,
                                         size_t                   out_cap,
                                         size_t                  *got)
{
	struct dsp_be *be = (struct dsp_be *)state->be_data;
	if (be == NULL || !__atomic_load_n(&be->in_use, __ATOMIC_ACQUIRE)) {
		return ALP_ERR_INVAL;
	}
	if (be->terminal_fft) {
		return ALP_ERR_NOSUPPORT;
	}
	if ((in == NULL && in_n > 0u) || (out == NULL && out_cap > 0u)) {
		return ALP_ERR_INVAL;
	}
	const size_t n = (in_n < out_cap) ? in_n : out_cap;
	*got           = 0u;
	if (n == 0u) return ALP_OK;

	const size_t chunk_max = ALP_DSP_MAX_FFT_POINTS;
	size_t       produced  = 0u;
	while (produced < n) {
		const size_t this_chunk = ((n - produced) < chunk_max) ? (n - produced) : chunk_max;
		for (size_t i = 0u; i < this_chunk; i++) {
			be->fft_re[i] = in[produced + i];
		}
		float *buf = be->fft_re;
		for (uint8_t st = 0u; st < be->n_stages; st++) {
			dsp_stage_t *s = &be->stages[st];
			switch (s->kind) {
			case ALP_DSP_STAGE_FIR:
				fir_apply(s, buf, this_chunk, buf);
				break;
			case ALP_DSP_STAGE_IIR:
				iir_apply(s, buf, this_chunk, buf);
				break;
			default:
				break;
			}
		}
		for (size_t i = 0u; i < this_chunk; i++) {
			out[produced + i] = buf[i];
		}
		produced += this_chunk;
	}
	*got = produced;
	return ALP_OK;
}

/* Shared FFT core: assumes be->fft_re[0..n) already holds the real input
 * samples.  Runs the pre-FFT stages, the FFT, and writes the selected
 * output format to out_bins.  Used by both the int16 and f32 apply_bins
 * wrappers (which differ only in how they load fft_re). */
static alp_status_t fft_apply_core(struct dsp_be *be, float *out_bins, size_t out_cap, size_t *got)
{
	const dsp_stage_t *fft   = &be->stages[be->n_stages - 1u];
	const uint16_t     n     = fft->u.fft.n_points;
	const uint16_t     half1 = (uint16_t)(n / 2u + 1u); /* one-sided bin count */

	size_t required;
	switch (fft->u.fft.output) {
	case ALP_DSP_FFT_OUTPUT_COMPLEX:
		required = (size_t)(2u * n);
		break;
	case ALP_DSP_FFT_OUTPUT_MAGNITUDE:
		required = (size_t)n;
		break;
	case ALP_DSP_FFT_OUTPUT_MAGNITUDE_ONESIDED:
		required = (size_t)half1;
		break;
	default:
		return ALP_ERR_INVAL;
	}
	if (out_cap < required) {
		return ALP_ERR_OUT_OF_RANGE;
	}

	/* Real input: clear the imaginary half. */
	for (uint16_t i = 0u; i < n; i++) {
		be->fft_im[i] = 0.0f;
	}

	/* Run pre-FFT non-terminal stages over fft_re (in-place). */
	for (uint8_t st = 0u; st < (be->n_stages - 1u); st++) {
		dsp_stage_t *s = &be->stages[st];
		switch (s->kind) {
		case ALP_DSP_STAGE_FIR:
			fir_apply(s, be->fft_re, n, be->fft_re);
			break;
		case ALP_DSP_STAGE_IIR:
			iir_apply(s, be->fft_re, n, be->fft_re);
			break;
		case ALP_DSP_STAGE_WINDOW:
			if (!be->window_ready) {
				return ALP_ERR_NOT_READY;
			}
			for (uint16_t i = 0u; i < n; i++) {
				be->fft_re[i] *= be->window_samples[i];
			}
			break;
		default:
			return ALP_ERR_INVAL; /* unexpected */
		}
	}

#if ALP_DSP_USE_CMSIS
	{
		/* CMSIS-DSP real FFT: arm_rfft_fast_f32 produces N/2+1 complex
         * bins packed into N floats with DC and Nyquist real-valued
         * in slots 0 and 1.  Unpack into our full N-bin layout. */
		arm_rfft_fast_instance_f32 inst;
		if (rfft_fast_init(&inst, n) != ARM_MATH_SUCCESS) {
			return ALP_ERR_IO;
		}
#if defined(ARM_MATH_NEON)
		arm_rfft_fast_f32(&inst, be->fft_re, be->fft_scratch, be->fft_tmp, 0u);
#else
		arm_rfft_fast_f32(&inst, be->fft_re, be->fft_scratch, 0u);
#endif
		if (fft->u.fft.output != ALP_DSP_FFT_OUTPUT_COMPLEX) {
			/* Magnitudes straight from the packed layout: bins 1..N/2-1
			 * are interleaved (re, im) pairs from slot 2 on, which is
			 * what arm_cmplx_mag_f32 takes; DC and Nyquist are real. */
			out_bins[0] = fabsf(be->fft_scratch[0]);
			arm_cmplx_mag_f32(&be->fft_scratch[2], &out_bins[1], (uint32_t)(n / 2u - 1u));
			out_bins[n / 2u] = fabsf(be->fft_scratch[1]);
			if (fft->u.fft.output == ALP_DSP_FFT_OUTPUT_MAGNITUDE_ONESIDED) {
				*got = (size_t)half1;
				return ALP_OK;
			}
			/* Two-sided: |X[N-k]| == |X[k]| for real input. */
			for (uint16_t k = 1u; k < n / 2u; k++) {
				out_bins[n - k] = out_bins[k];
			}
			*got = (size_t)n;
			return ALP_OK;
		}
		/* Re-spread CMSIS's packed layout into our (re, im) arrays. */
		be->fft_re[0]      = be->fft_scratch[0]; /* DC re   */
		be->fft_im[0]      = 0.0f;               /* DC im=0 */
		be->fft_re[n / 2u] = be->fft_scratch[1]; /* Nyquist */
		be->fft_im[n / 2u] = 0.0f;
		for (uint16_t k = 1u; k < n / 2u; k++) {
			be->fft_re[k] = be->fft_scratch[2u * k];
			be->fft_im[k] = be->fft_scratch[2u * k + 1u];
			/* Mirror conjugate for k = n - bin. */
			be->fft_re[n - k] = be->fft_re[k];
			be->fft_im[n - k] = -be->fft_im[k];
		}
	}
#else
	fft_radix2_inplace(be->fft_re, be->fft_im, n);
#endif

	/* The CMSIS path returns its magnitudes above; only COMPLEX gets here. */
	switch (fft->u.fft.output) {
	case ALP_DSP_FFT_OUTPUT_COMPLEX:
		for (uint16_t k = 0u; k < n; k++) {
			out_bins[2u * k]      = be->fft_re[k];
			out_bins[2u * k + 1u] = be->fft_im[k];
		}
		*got = (size_t)(2u * n);
		break;
	case ALP_DSP_FFT_OUTPUT_MAGNITUDE_ONESIDED:
		/* Positive-frequency half only: bins 0..N/2 (N/2+1 values). */
		for (uint16_t k = 0u; k < half1; k++) {
			out_bins[k] = sqrtf(be->fft_re[k] * be->fft_re[k] + be->fft_im[k] * be->fft_im[k]);
		}
		*got = (size_t)half1;
		break;
	default: /* ALP_DSP_FFT_OUTPUT_MAGNITUDE -- full two-sided */
		for (uint16_t k = 0u; k < n; k++) {
			out_bins[k] = sqrtf(be->fft_re[k] * be->fft_re[k] + be->fft_im[k] * be->fft_im[k]);
		}
		*got = (size_t)n;
		break;
	}
	return ALP_OK;
}

static alp_status_t sw_apply_bins(alp_dsp_backend_state_t *state,
                                  const int16_t           *in_mv,
                                  size_t                   in_n,
                                  float                   *out_bins,
                                  size_t                   out_cap,
                                  size_t                  *got)
{
	struct dsp_be *be = (struct dsp_be *)state->be_data;
	if (be == NULL || !__atomic_load_n(&be->in_use, __ATOMIC_ACQUIRE)) {
		return ALP_ERR_INVAL;
	}
	if (!be->terminal_fft) {
		return ALP_ERR_NOSUPPORT;
	}
	if (in_mv == NULL || out_bins == NULL) {
		return ALP_ERR_INVAL;
	}
	const uint16_t n = be->stages[be->n_stages - 1u].u.fft.n_points;
	if (in_n < (size_t)n) {
		return ALP_ERR_OUT_OF_RANGE;
	}
	for (uint16_t i = 0u; i < n; i++) {
		be->fft_re[i] = (float)in_mv[i]; /* ADC mV -> float */
	}
	return fft_apply_core(be, out_bins, out_cap, got);
}

/* Float-native twin of sw_apply_bins (no int16 quantisation on input). */
static alp_status_t sw_apply_bins_f32(alp_dsp_backend_state_t *state,
                                      const float             *in,
                                      size_t                   in_n,
                                      float                   *out_bins,
                                      size_t                   out_cap,
                                      size_t                  *got)
{
	struct dsp_be *be = (struct dsp_be *)state->be_data;
	if (be == NULL || !__atomic_load_n(&be->in_use, __ATOMIC_ACQUIRE)) {
		return ALP_ERR_INVAL;
	}
	if (!be->terminal_fft) {
		return ALP_ERR_NOSUPPORT;
	}
	if (in == NULL || out_bins == NULL) {
		return ALP_ERR_INVAL;
	}
	const uint16_t n = be->stages[be->n_stages - 1u].u.fft.n_points;
	if (in_n < (size_t)n) {
		return ALP_ERR_OUT_OF_RANGE;
	}
	for (uint16_t i = 0u; i < n; i++) {
		be->fft_re[i] = in[i];
	}
	return fft_apply_core(be, out_bins, out_cap, got);
}

static void sw_close(alp_dsp_backend_state_t *state)
{
	struct dsp_be *be = (struct dsp_be *)state->be_data;
	if (be == NULL) return;
	be->n_stages     = 0u;
	be->terminal_fft = false;
	be->window_ready = false;
	state->be_data   = NULL;
	alp_slot_release(&be->in_use);
}

/* ---------- Registration ---------- */

static const alp_dsp_ops_t _ops = {
	.open              = sw_open,
	.apply_samples     = sw_apply_samples,
	.apply_samples_f32 = sw_apply_samples_f32,
	.apply_bins        = sw_apply_bins,
	.apply_bins_f32    = sw_apply_bins_f32,
	.close             = sw_close,
};

ALP_BACKEND_ANCHOR_DEFINE(dsp);
ALP_BACKEND_REGISTER(dsp,
                     sw_fallback,
                     {
                         .silicon_ref = "*",
                         .vendor      = "sw_fallback",
                         .base_caps   = 0u,
                         .priority    = 0,
                         .ops         = &_ops,
                         .probe       = NULL,
                     });
