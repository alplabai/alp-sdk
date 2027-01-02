/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file adc.h
 * @brief Alp SDK analog-to-digital converter abstraction.
 *
 * One-shot ADC reads against studio-resolved channel indices, plus
 * DMA-backed continuous-acquisition streaming on SoMs whose backend
 * supports it.  The channel-config side (resolution, gain, reference,
 * acquisition time) lives in devicetree on the Zephyr backend; this
 * header only exposes the runtime knobs apps actually tune.
 *
 * The DAC surface moved to its own @ref dac.h header.
 *
 * Backends:
 *   - Zephyr   : `adc_*` driver class.  On the V2N family
 *                (V2N + V2N-M1, both of which carry the GD32G553
 *                supervisor MCU) the SDK routes through the GD32
 *                IO MCU bridge (per the 2026-05-12 hardware decision
 *                — see `metadata/e1m_modules/v2n/gd32-io-mcu-map.tsv`).
 *   - Yocto    : Industrial I/O sysfs (`/sys/bus/iio/devices/`).
 *   - Baremetal: vendor HAL ADC sequencer.
 *
 * Typical usage (one-shot):
 * @code
 *     alp_adc_t *th = alp_adc_open(&(alp_adc_config_t){
 *         .channel_id = ALP_E1M_ADC0,     // E1M; use ALP_E1M_X_ADC0 on E1M-X
 *         .resolution_bits = 12,
 *         .reference  = ALP_ADC_REF_INTERNAL,
 *     });
 *     int32_t uv = 0;
 *     alp_adc_read_uv(th, &uv);   // 0..3300000 µV typical
 * @endcode
 *
 * Typical usage (streaming, V2N family only today):
 * @code
 *     alp_adc_stream_t *s = alp_adc_stream_open(&(alp_adc_stream_config_t){
 *         .channel_id     = ALP_E1M_X_ADC0,
 *         .sample_rate_hz = 100000,
 *     });
 *     uint16_t buf[32];
 *     size_t got = 0;
 *     alp_adc_stream_read_mv(s, buf, ARRAY_SIZE(buf), &got);  // drain ring
 *     ...
 *     alp_adc_stream_close(s);
 * @endcode
 *
 * ## Units
 *
 * The one-shot and streaming surfaces intentionally use different
 * units and sample widths.  The one-shot path favours precision
 * (32-bit microvolts resolve any supported 8-16 bit code against a
 * 3.3 V reference without rounding, ~50 uV/LSB at 16 bits); the
 * streaming path favours wire and
 * ring-buffer density (16-bit millivolts halve the DMA/bridge
 * bandwidth per sample, and mV granularity is what the 12-bit
 * hardware actually delivers at streaming rates).  The sample
 * widths are wire formats and will not change; every function name
 * carries its unit as a suffix so the split is visible at the call
 * site:
 *
 *   - @ref alp_adc_read_raw          — @c int32_t, native ADC code (no unit).
 *   - @ref alp_adc_read_uv           — @c int32_t, signed microvolts (µV).
 *   - @ref alp_adc_stream_read_mv    — @c uint16_t samples, unsigned millivolts (mV).
 *   - @ref alp_adc_filter_read_mv    — @c int16_t samples, signed millivolts (mV)
 *                                      (DSP chains need signed headroom).
 *   - @ref alp_adc_spectrum_read_bins — @c float FFT bins (input scale mV,
 *                                      so bin magnitudes are in mV·sample).
 *
 * Conversion: 1 mV = 1000 µV — a stream sample @c s sits at
 * @c s*1000 on the @ref alp_adc_read_uv scale (modulo the
 * quantisation the 16-bit mV format implies).
 *
 * @par ABI status: [ABI-STABLE]
 *      v0.2 + v0.5 additive (filter/spectrum types).  Base surface stable; new alp_adc_filter_t / alp_adc_spectrum_t may evolve [ABI-EXPERIMENTAL] at function granularity.
 *      v0.9.0: alp_adc_stream_read / alp_adc_filter_read renamed to alp_adc_stream_read_mv / alp_adc_filter_read_mv so every read entry point carries its unit suffix (pre-1.0 rename; parameter lists unchanged).
 *      See docs/abi-markers.md for the convention.
 */

#ifndef ALP_ADC_H
#define ALP_ADC_H

#include <stddef.h>
#include <stdint.h>

#include "alp/cap_instance.h"
#include "alp/dsp.h"
#include "alp/peripheral.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Reference voltage source. */
typedef enum {
	ALP_ADC_REF_INTERNAL   = 0, /**< On-die bandgap reference. */
	ALP_ADC_REF_EXTERNAL_0 = 1, /**< External pin pair 0 (VREF+ / VREF-). */
	ALP_ADC_REF_EXTERNAL_1 = 2, /**< Secondary external reference where present. */
	ALP_ADC_REF_VDD        = 3  /**< Use VDD as the reference. */
} alp_adc_ref_t;

/**
 * @brief ADC class-scoped capability bits.
 *
 * Carried in `alp_capabilities_t.class_flags` (see <alp/cap_instance.h>)
 * -- these are ADC facts, not universal instance facts, so they never
 * appear in `alp_capabilities_t.flags`.  Only meaningful once
 * `ALP_INSTANCE_CAP_REPORTED` is set in `flags`; see that header for
 * the reported/not-reported contract.
 */
#define ALP_ADC_CAP_HW_OVERSAMPLE (1u << 0) /**< Hardware oversampling/averaging. */
#define ALP_ADC_CAP_HW_TRIGGER    (1u << 1) /**< Hardware-triggered (timer/PWM) sampling. */
#define ALP_ADC_CAP_DIFFERENTIAL  (1u << 2) /**< Differential channel pairs supported. */

/** Opaque ADC channel handle.  Allocate via @ref alp_adc_open. */
typedef struct alp_adc alp_adc_t;

/** Configuration passed to @ref alp_adc_open. */
typedef struct {
	uint32_t channel_id; /**< Form-factor ADC instance ID: ALP_E1M_ADC0..7 or ALP_E1M_X_ADC0..7. */
	uint8_t  resolution_bits; /**< 8 / 10 / 12 / 14 / 16 typical. 0 = use DT default. */
	uint16_t acquisition_us;  /**< Sample-and-hold time, microseconds. */
	alp_adc_ref_t reference;
	uint8_t       gain_num; /**< Gain numerator (e.g. 1 for 1/1). */
	uint8_t       gain_den; /**< Gain denominator (e.g. 6 for 1/6). */
	/** Hardware oversampling ratio: 0 ("backend default") or a power of two
     *  (1 / 2 / 4 / 8 / 16 / 32 / 64 / 128 / 256).  A ratio that is not a
     *  power of two is refused with @ref ALP_ERR_NOSUPPORT at @ref
     *  alp_adc_open rather than silently rounded to one the hardware can
     *  represent.  Backends without HW oversampling ignore this field; the
     *  SoC-cap layer documents which SoMs honour it. */
	uint16_t oversampling_ratio;
	/** Extra sample-and-hold cycles at the ADC clock.  Backend-defined
     *  count, e.g. GD32 RSMP cycles (clamped to 2..638); no rounding to
     *  taps.  0 means "backend default".  Mutually independent from
     *  @c acquisition_us, which is the portable time-domain expression. */
	uint16_t sample_cycles;
} alp_adc_config_t;

/**
 * @brief Default-initialize an @ref alp_adc_config_t for channel @p id.
 *
 * Identity from @p id; canonical defaults: @c resolution_bits = 0 and
 * @c acquisition_us = 0 (both "use the backend/DT default"),
 * @c reference = @ref ALP_ADC_REF_INTERNAL (on-die bandgap -- needs no
 * external reference wiring), @c gain_num = 1 / @c gain_den = 1 (unity
 * gain, 1/1), @c oversampling_ratio = 0 and @c sample_cycles = 0 (both
 * documented as "backend default" when zero).
 *
 * @note Expands to a compound literal (a GCC/Clang extension in C++ -- the
 *       SDK's toolchains; standard through C23).  Usable as an initializer
 *       or an expression.  On a compiler that rejects compound literals in
 *       C++ (e.g. MSVC), initialize the config's fields individually.
 */
#define ALP_ADC_CONFIG_DEFAULT(id) \
	((alp_adc_config_t){ .channel_id         = (id), \
	                     .resolution_bits    = 0u, \
	                     .acquisition_us     = 0u, \
	                     .reference          = ALP_ADC_REF_INTERNAL, \
	                     .gain_num           = 1u, \
	                     .gain_den           = 1u, \
	                     .oversampling_ratio = 0u, \
	                     .sample_cycles      = 0u })

/**
 * @brief Acquire and configure an ADC channel.
 *
 * Resolves @p cfg->channel_id via the `alp-adc<N>` devicetree alias,
 * applies the channel-config registers, and returns a handle ready
 * for one-shot reads.  When the backend supports the optional tuning
 * fields (@c oversampling_ratio, @c sample_cycles, non-default
 * @c resolution_bits) and any of them are non-zero, the SDK pushes
 * them to the channel before returning the handle.  For DMA-backed
 * continuous acquisition use @ref alp_adc_stream_open.
 *
 * On the Alif backends the call waits while another thread reads an input of
 * the same ADC.  At the devicetree defaults that is up to 10 ms (ADC12) or
 * 2 s (ADC24) when that read does not finish, and longer if more readers
 * are waiting.  This holds for reads through this API: a Zephyr adc_read()
 * with intervals or a repeating callback keeps the ADC until its whole
 * sequence ends.
 *
 * On the Alif ADC12, values after a change between single-ended and
 * differential inputs are not verified on a board; discard the first sample
 * if accuracy matters.
 *
 * @param[in] cfg  Configuration.  Must be non-NULL; @c channel_id must
 *                 be less than the selected form factor's ADC count
 *                 (@ref ALP_E1M_ADC_COUNT or @ref ALP_E1M_X_ADC_COUNT).
 * @return Open handle on success, or NULL if the channel can't be
 *         resolved, configured, or the pool is exhausted.  Last-error
 *         ALP_ERR_NOSUPPORT: the Alif backends (alif_e7 / alif_e8) need
 *         a `zephyr,vref-mv` on the channel and refuse the open without
 *         one.
 */
alp_adc_t *alp_adc_open(const alp_adc_config_t *cfg);

/**
 * @brief One-shot read returning the raw conversion result.
 *
 * The raw value is the ADC's native code in the configured
 * resolution.  No reference / gain scaling is applied — use
 * @ref alp_adc_read_uv if you want microvolts.
 *
 * @param[in]  adc      Handle from @ref alp_adc_open.
 * @param[out] raw_out  Receives the raw code.  Sign-extended on
 *                      ADCs with differential inputs.
 * @return ALP_OK / ALP_ERR_NOT_READY / ALP_ERR_INVAL / ALP_ERR_IO / ALP_ERR_NOSUPPORT /
 *         ALP_ERR_TIMEOUT: the converter did not finish.  The handle stays
 *         usable.  The Alif backends report it after 10 ms or more for an ADC12
 *         input and after about 2 s for an ADC24 input at the devicetree
 *         defaults; the limit follows averaging and output rate.  The next
 *         read of that ADC first waits for the time of one conversion: about
 *         1 ms (ADC12) or 256 ms (ADC24) more.
 */
alp_status_t alp_adc_read_raw(alp_adc_t *adc, int32_t *raw_out);

/**
 * @brief Back-to-back burst of @p n raw conversions on one channel.
 *
 * Same value domain as @ref alp_adc_read_raw, but backends that sit
 * behind a command bridge (V2N's GD32 supervisor) fetch up to 8
 * samples per bus round trip instead of one, which is what makes
 * short bursts affordable.  Backends without a native burst fall
 * back to @p n calls of @ref alp_adc_read_raw.  Samples are NOT
 * averaged and NOT paced: use @ref alp_adc_stream_open for a
 * rate-controlled continuous capture.
 *
 * @param[in]  adc      Handle from @ref alp_adc_open.
 * @param[out] raw_out  Receives @p n raw codes (array of @p n entries).
 * @param[in]  n        Number of samples, >= 1.
 * @return ALP_OK / ALP_ERR_NOT_READY / ALP_ERR_INVAL (NULL, n == 0) /
 *         ALP_ERR_IO / ALP_ERR_NOSUPPORT /
 *         ALP_ERR_TIMEOUT: a conversion did not finish; the samples before
 *         it may be stored already.  The handle stays usable.
 */
alp_status_t alp_adc_read_raw_n(alp_adc_t *adc, int32_t *raw_out, size_t n);

/**
 * @brief One-shot read converted to microvolts (int32, µV).
 *
 * Applies the configured reference voltage and gain to the raw code.
 * Convertible to engineering units by the caller via the sensor's
 * transfer function.  Note the unit split against the streaming
 * surface: one-shot reads are signed 32-bit MICROvolts; stream
 * samples are 16-bit MILLIvolts (see the "Units" section in the
 * file header).
 *
 * @param[in]  adc     Handle from @ref alp_adc_open.
 * @param[out] uv_out  Receives the signed microvolt (µV) reading as
 *                     @c int32_t.
 * @return ALP_OK / ALP_ERR_NOT_READY / ALP_ERR_INVAL / ALP_ERR_IO / ALP_ERR_NOSUPPORT /
 *         ALP_ERR_TIMEOUT: the converter did not finish.  The handle stays
 *         usable.  See @ref alp_adc_read_raw for the limits.
 */
alp_status_t alp_adc_read_uv(alp_adc_t *adc, int32_t *uv_out);

/**
 * @brief Release an ADC handle back to the pool.
 *
 * Does not power-down the underlying converter; that's a SoC-wide
 * decision the studio's power-management layer handles.  NULL is a
 * no-op.
 *
 * @param[in] adc  Handle from @ref alp_adc_open, or NULL.
 */
void alp_adc_close(alp_adc_t *adc);

/**
 * @brief Query the capabilities of an opened ADC handle.
 *
 * Returns a pointer to the @ref alp_capabilities_t descriptor the
 * backend populated at open time. Useful for runtime gating
 * (e.g. only enabling DMA-stream code paths when the backend
 * advertises @ref ALP_INSTANCE_CAP_DMA).
 *
 * @param adc  Handle from @ref alp_adc_open, or NULL.
 * @return Pointer valid for the handle's lifetime; NULL if @p adc
 *         is NULL.
 */
const alp_capabilities_t *alp_adc_capabilities(const alp_adc_t *adc);

/* ================================================================== */
/* Streaming ADC acquisition                                           */
/* ================================================================== */

/** Opaque streaming-ADC handle.  Allocate via @ref alp_adc_stream_open. */
typedef struct alp_adc_stream alp_adc_stream_t;

/** Configuration passed to @ref alp_adc_stream_open. */
typedef struct {
	uint32_t channel_id; /**< Form-factor ADC instance ID: ALP_E1M_ADC0..7 or ALP_E1M_X_ADC0..7. */
	uint32_t sample_rate_hz; /**< Target sample rate (Hz).  Backend rounds
                                    *  down to its nearest achievable value and
                                    *  caps at the active SoM's hardware ceiling
                                    *  (~1.5 MSps on V2N at 12-bit). */
} alp_adc_stream_config_t;

/**
 * @brief Default-initialize an @ref alp_adc_stream_config_t for channel @p id.
 *
 * Identity from @p id; @c sample_rate_hz has no universally-safe rate
 * to default to (it's the whole point of the config) so it defaults to
 * 0 -- a deliberate "you must choose" sentinel: @ref alp_adc_stream_open
 * rejects a zero sample-rate with @ref ALP_ERR_INVAL, so a caller who
 * forgets to set it fails loudly at open() rather than streaming at an
 * unintended rate.  Set @c sample_rate_hz before calling open().
 *
 * @note Expands to a compound literal (a GCC/Clang extension in C++ -- the
 *       SDK's toolchains; standard through C23).  Usable as an initializer
 *       or an expression.  On a compiler that rejects compound literals in
 *       C++ (e.g. MSVC), initialize the config's fields individually.
 */
#define ALP_ADC_STREAM_CONFIG_DEFAULT(id) \
	((alp_adc_stream_config_t){ .channel_id = (id), .sample_rate_hz = 0u })

/**
 * @brief Open a DMA-backed continuous-conversion stream on an ADC channel.
 *
 * The SDK reserves one of the backend's internal stream slots and
 * binds it to @p cfg->channel_id at @p cfg->sample_rate_hz.  On the
 * V2N family (V2N + V2N-M1) up to two slots are available concurrently
 * (one per GD32 DMA controller); on SoMs without a comparable HW
 * streaming backend the call returns NULL with last-error =
 * @ref ALP_ERR_NOSUPPORT.
 *
 * @param[in] cfg  Configuration.  Must be non-NULL.
 * @return Open handle on success, or NULL with @ref alp_last_error set to
 *         one of:
 *         - @ref ALP_ERR_INVAL on NULL cfg or zero sample-rate,
 *         - @ref ALP_ERR_OUT_OF_RANGE on channel_id beyond the selected
 *           form factor's ADC count,
 *         - @ref ALP_ERR_NOSUPPORT on SoMs without a streaming backend,
 *         - @ref ALP_ERR_NOT_READY when the backend transport is not
 *           configured (e.g. V2N supervisor with no bus ids set),
 *         - @ref ALP_ERR_BUSY when all stream slots are already in use
 *           (including a slot whose earlier close could not confirm the
 *           backend stream-end -- see @ref alp_adc_stream_close),
 *         - @ref ALP_ERR_NOMEM when the handle pool is exhausted.
 */
alp_adc_stream_t *alp_adc_stream_open(const alp_adc_stream_config_t *cfg);

/**
 * @brief Drain pending samples from the stream's backend ring
 *        (uint16, mV).
 *
 * Samples are UNSIGNED 16-bit MILLIvolts -- the stream wire format
 * (see the "Units" section in the file header; multiply by 1000 for
 * the @ref alp_adc_read_uv microvolt scale).  The backend's per-call
 * sample ceiling is hardware-defined (32 on the V2N family's GD32 IO
 * MCU); callers wanting more than that per logical batch must loop.
 * A return value of @ref ALP_OK with @p *got == 0 means the backend
 * ring was empty since the last read -- not an error.
 *
 * @param[in]  stream  Handle from @ref alp_adc_stream_open.
 * @param[out] mv      Caller buffer for the sample values
 *                     (millivolts, @c uint16_t).  Length >= @p cap.
 * @param[in]  cap     Capacity of @p mv (samples, not bytes).
 * @param[out] got     Number of samples actually copied; may be 0.
 *
 * @return ALP_OK / ALP_ERR_NOT_READY (stream closed or backend not
 *         reachable) / ALP_ERR_INVAL (NULL out pointers) /
 *         ALP_ERR_BUSY (backend ring overran -- poll faster) /
 *         ALP_ERR_IO.
 */
alp_status_t
alp_adc_stream_read_mv(alp_adc_stream_t *stream, uint16_t *mv, size_t cap, size_t *got);

/**
 * @brief Close the stream, releasing its backend slot + handle.
 *
 * Issues the backend's stream-end so the DMA channel + ring buffer
 * are freed before the handle returns to the pool.  NULL is a no-op.
 * Blocks until any in-flight @ref alp_adc_stream_read_mv on the same
 * handle returns before tearing it down; idempotent (a second close
 * is a no-op).  The handle is always released, but the backend slot
 * is recycled only once the stream-end is confirmed: if the backend
 * stayed busy/unreachable through a bounded retry, the slot stays
 * reserved (a later open reports @ref ALP_ERR_BUSY) so a still-running
 * backend stream is never reused.  This function is void and cannot
 * report that.
 *
 * @param[in] stream  Handle from @ref alp_adc_stream_open, or NULL.
 */
void alp_adc_stream_close(alp_adc_stream_t *stream);

/* ================================================================== */
/* Streaming ADC with DSP pipeline (wave-2)                            */
/*                                                                     */
/* alp_adc_filter_t composes a streaming ADC source with a             */
/* filter-terminated DSP chain (FIR / IIR, optionally cascaded) so     */
/* the application receives FILTERED int16 mV samples without writing  */
/* the DSP plumbing itself.  The FFT-terminated sibling                */
/* alp_adc_spectrum_t lands in the v0.5.x (c) sub-commit alongside the */
/* spectrum-side of the wave-2 pipeline.                               */
/*                                                                     */
/* On SoMs with a HW DSP block on the bridge (V2N family today; AEN    */
/* via the wave-2 GD32-side wire-format extension landing v0.5.x), the */
/* chain runs on the bridge so raw samples never traverse the wire.   */
/* Today (v0.5.0): the host runs the chain over the existing          */
/* alp_adc_stream_t source.  SoMs without a streaming ADC backend at  */
/* all return NULL with last-error = ALP_ERR_NOSUPPORT, same as       */
/* @ref alp_adc_stream_open.                                            */
/* ================================================================== */

/** Opaque filter-stream handle.  Allocate via @ref alp_adc_filter_open. */
typedef struct alp_adc_filter alp_adc_filter_t;

/** Configuration passed to @ref alp_adc_filter_open. */
typedef struct {
	uint32_t channel_id; /**< Form-factor ADC instance ID: ALP_E1M_ADC0..7 or ALP_E1M_X_ADC0..7. */
	uint32_t sample_rate_hz; /**< Target acquisition rate (Hz). */
	/** DSP stages, filter-terminated (no FFT).  Copied into the
     *  internal chain at open time; caller may free immediately. */
	const alp_dsp_stage_t *stages;
	/** Stage count (1..@ref ALP_DSP_MAX_STAGES). */
	size_t n_stages;
} alp_adc_filter_config_t;

/**
 * @brief Default-initialize an @ref alp_adc_filter_config_t for channel @p id.
 *
 * Identity from @p id.  @c sample_rate_hz, @c stages, and @c n_stages
 * are all mandatory with no sensible default -- @ref alp_adc_filter_open
 * rejects a zero rate, a NULL @c stages, or @c n_stages == 0 with
 * @ref ALP_ERR_INVAL -- so the default zero-initializes them as an
 * explicit "you must set this" sentinel rather than inventing a chain.
 * Set @c sample_rate_hz / @c stages / @c n_stages before calling open().
 *
 * @note Expands to a compound literal (a GCC/Clang extension in C++ -- the
 *       SDK's toolchains; standard through C23).  Usable as an initializer
 *       or an expression.  On a compiler that rejects compound literals in
 *       C++ (e.g. MSVC), initialize the config's fields individually.
 */
#define ALP_ADC_FILTER_CONFIG_DEFAULT(id) \
	((alp_adc_filter_config_t){ \
	    .channel_id = (id), .sample_rate_hz = 0u, .stages = NULL, .n_stages = 0u })

/**
 * @brief Open a streaming ADC source with a FIR/IIR DSP chain applied.
 *
 * Composes @ref alp_adc_stream_open + @ref alp_dsp_chain_open under
 * one handle.  The chain MUST NOT contain an FFT stage; spectral
 * output lands in @c alp_adc_spectrum_open (v0.5.x).
 *
 * @param[in] cfg  Configuration.  Must be non-NULL.
 *
 * @return Handle on success; NULL with @ref alp_last_error set to:
 *         - @ref ALP_ERR_INVAL on NULL cfg, NULL stages, n_stages == 0,
 *           or an FFT-terminated chain.
 *         - @ref ALP_ERR_OUT_OF_RANGE on channel_id >=
 *           the selected form factor's ADC count, or any per-stage
 *           bound violation.
 *         - @ref ALP_ERR_NOSUPPORT on SoMs without a streaming ADC.
 *         - @ref ALP_ERR_NOT_READY when the backend transport is not
 *           configured.
 *         - @ref ALP_ERR_BUSY when all stream slots are in use.
 *         - @ref ALP_ERR_NOMEM when the handle pool or chain pool is
 *           exhausted.
 */
alp_adc_filter_t *alp_adc_filter_open(const alp_adc_filter_config_t *cfg);

/**
 * @brief Drain filtered samples from the stream (int16, mV).
 *
 * Polls the underlying @ref alp_adc_stream_t, converts the raw
 * unsigned uint16 mV samples to SIGNED int16 mV (DSP stages need
 * signed headroom -- see the "Units" section in the file header),
 * runs them through the DSP chain, and writes the result into the
 * caller's buffer.  The per-batch sample ceiling is backend-defined;
 * callers wanting more samples per call must loop.
 *
 * @param[in]  filter  Handle from @ref alp_adc_filter_open.
 * @param[out] out_mv  Caller buffer for filtered samples
 *                     (millivolts, @c int16_t).
 * @param[in]  cap     Capacity of @p out_mv (samples).
 * @param[out] got     Number of samples actually written; may be 0.
 *
 * @return ALP_OK / ALP_ERR_NOT_READY / ALP_ERR_INVAL / ALP_ERR_BUSY /
 *         ALP_ERR_IO / ALP_ERR_NOSUPPORT.
 */
alp_status_t
alp_adc_filter_read_mv(alp_adc_filter_t *filter, int16_t *out_mv, size_t cap, size_t *got);

/**
 * @brief Close a filter handle.  NULL is a no-op.
 *
 * Releases the internal stream slot + DSP chain.  After this call
 * @p filter is invalid.  Blocks until any in-flight
 * @ref alp_adc_filter_read_mv on the same handle returns before
 * tearing it down; idempotent (a second close is a no-op).
 */
void alp_adc_filter_close(alp_adc_filter_t *filter);

/** Opaque spectrum-stream handle.  Allocate via @ref alp_adc_spectrum_open. */
typedef struct alp_adc_spectrum alp_adc_spectrum_t;

/** Configuration passed to @ref alp_adc_spectrum_open. */
typedef struct {
	uint32_t channel_id; /**< Form-factor ADC instance ID: ALP_E1M_ADC0..7 or ALP_E1M_X_ADC0..7. */
	uint32_t sample_rate_hz; /**< Target acquisition rate (Hz). */
	/** DSP stages, FFT-terminated (optional WINDOW immediately
     *  before FFT).  Copied at open time. */
	const alp_dsp_stage_t *stages;
	/** Stage count (1..@ref ALP_DSP_MAX_STAGES). */
	size_t n_stages;
} alp_adc_spectrum_config_t;

/**
 * @brief Default-initialize an @ref alp_adc_spectrum_config_t for channel @p id.
 *
 * Identity from @p id.  Same "you must set this" reasoning as
 * @ref ALP_ADC_FILTER_CONFIG_DEFAULT -- @c sample_rate_hz, @c stages, and
 * @c n_stages are all mandatory (@ref alp_adc_spectrum_open rejects a
 * zero rate, a NULL @c stages, or @c n_stages == 0), so they default to
 * a zero sentinel rather than an invented FFT chain.  Set them before
 * calling open().
 *
 * @note Expands to a compound literal (a GCC/Clang extension in C++ -- the
 *       SDK's toolchains; standard through C23).  Usable as an initializer
 *       or an expression.  On a compiler that rejects compound literals in
 *       C++ (e.g. MSVC), initialize the config's fields individually.
 */
#define ALP_ADC_SPECTRUM_CONFIG_DEFAULT(id) \
	((alp_adc_spectrum_config_t){ \
	    .channel_id = (id), .sample_rate_hz = 0u, .stages = NULL, .n_stages = 0u })

/**
 * @brief Open a streaming ADC source with an FFT-terminated DSP chain.
 *
 * Composes @ref alp_adc_stream_open + @ref alp_dsp_chain_open under
 * one handle for spectral analysis.  The chain MUST end with
 * @ref ALP_DSP_STAGE_FFT; a @ref ALP_DSP_STAGE_WINDOW immediately
 * preceding the FFT is optional but recommended for narrow-spectral
 * analysis.
 *
 * @param[in] cfg  Configuration.  Must be non-NULL.
 *
 * @return Handle on success, or NULL with @ref alp_last_error set
 *         to ALP_ERR_INVAL (NULL cfg, NULL stages, n_stages==0, or
 *         a non-FFT-terminated chain) / ALP_ERR_OUT_OF_RANGE /
 *         ALP_ERR_NOSUPPORT / ALP_ERR_NOT_READY / ALP_ERR_BUSY /
 *         ALP_ERR_NOMEM (same gates as @ref alp_adc_filter_open).
 */
alp_adc_spectrum_t *alp_adc_spectrum_open(const alp_adc_spectrum_config_t *cfg);

/**
 * @brief Read one block of FFT bins from the spectrum stream.
 *
 * Internally buffers up to N raw samples (N = the chain's FFT
 * n_points) before running the chain.  Until N samples have
 * accumulated, returns @ref ALP_OK with @p *got = 0 -- not an
 * error.  Each successful block resets the accumulator (no
 * overlap; overlapping windows land in a later revision).
 *
 * Output element count when a block is emitted:
 *  - @ref ALP_DSP_FFT_OUTPUT_COMPLEX -- 2 * N (interleaved re,im pairs).
 *  - @ref ALP_DSP_FFT_OUTPUT_MAGNITUDE -- N.
 *
 * @param[in]  spec   Handle from @ref alp_adc_spectrum_open.
 * @param[out] bins   Caller buffer for FFT bins (float).
 * @param[in]  cap    Capacity of @p bins (elements).
 * @param[out] got    Number of bin elements written (0 if buffering).
 *
 * @return ALP_OK / ALP_ERR_NOT_READY / ALP_ERR_INVAL /
 *         ALP_ERR_OUT_OF_RANGE (cap < required) / ALP_ERR_IO /
 *         ALP_ERR_NOSUPPORT.
 */
alp_status_t
alp_adc_spectrum_read_bins(alp_adc_spectrum_t *spec, float *bins, size_t cap, size_t *got);

/**
 * @brief Close a spectrum handle.  NULL is a no-op.  Blocks until any
 * in-flight @ref alp_adc_spectrum_read_bins on the same handle
 * returns before tearing it down; idempotent (a second close is a
 * no-op).
 */
void alp_adc_spectrum_close(alp_adc_spectrum_t *spec);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* ALP_ADC_H */
