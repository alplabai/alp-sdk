/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Alif Ensemble E8 Hantro VC9000E hardware JPEG-encoder backend for
 * <alp/jpeg.h>.  Drives the vendored + v4.4-ported Zephyr video driver
 * (zephyr/drivers/video/jpeg_hantro_vc9000e.c, compatible
 * "verisilicon,hantro-vc9000e-jpeg", ADR 0017 Tier-2) through the DT
 * node `jpeg0` on Ensemble E8 silicon.
 *
 * Registers silicon_ref="alif:ensemble:e8" at priority 100 -- outranks
 * both the NOT_IMPLEMENTED stub (priority 0, zephyr_stub.c) and the
 * portable TooJpeg software fallback (priority 50, sw_baseline.c) on
 * AEN801/E8 builds; every other SoM keeps encoding through the software
 * fallback.
 *
 * The driver is a single-ended m2m encoder: one raw YUV frame in, one
 * JPEG byte stream out, driven entirely through the standard v4.4
 * drivers/video/ API plus two controls:
 *   - VIDEO_CID_JPEG_COMPRESSION_QUALITY (upstream JPEG control class)
 *     reprograms the HW quantization tables immediately (no read-back
 *     needed -- see jpeg_hantro_vc9000e_set_ctrl()).
 *   - VIDEO_CID_JPEG_INPUT_BUFFER (private CID, <zephyr/drivers/video/
 *     video_alif.h>) smuggles the raw input-frame pointer through the
 *     control's int32 value slot -- sign-extended round-trip, sound on
 *     the M55's 32-bit address space.
 *
 * IMPORTANT input-layout constraint: the HW block only understands
 * semi-planar 4:2:0 (NV12/NV21 -- one Y plane immediately followed, at
 * `pitch * height`, by an interleaved UV plane); it latches a SINGLE
 * base pointer for the whole frame.  The portable <alp/jpeg.h> request
 * now makes this explicit via req->format (@ref ALP_PIXFMT_NV12,
 * <alp/peripheral.h>): this backend only accepts that format and treats
 * req->y_plane as the base of the already-NV12-laid-out buffer;
 * req->u_plane/v_plane are NOT consulted (NV12's interleaved U/V plane
 * lives inside the same y_plane allocation -- see the struct doc on
 * alp_jpeg_encode_req_t in <alp/jpeg.h>).  Callers that need genuine
 * planar Y/U/V on this SoM fall back to sw_baseline (priority 50) via
 * an explicit backend pick, or lay their frame out as NV12 to reach the
 * hardware path.
 *
 * ADR 0017 Tier-2 (interim; see jpeg_hantro_vc9000e.c for the retirement
 * note).  vendor-ext.  BENCH-VERIFIED on real E1M-AEN801 (Ensemble E8)
 * silicon: JPEG_SWREG0 reads back JPEG_HW_ID (0x90001000, HW version
 * 0x00c0c200) and alp_jpeg_encode() returns rc=0 out_len=935 for a 64x64
 * NV12 frame -- the 935-byte JPEG (SOI FF D8) was pulled off-target over
 * SWD and round-tripped through libjpeg to a correct 64x64 image.  The
 * earlier MemManage fault in jpeg_header_generation() from the
 * output-buffer handoff was fixed via video_import_buffer() (see
 * hantro_encode()) and is confirmed resolved by this run.
 */

#if defined(CONFIG_ALP_SDK_JPEG_ALIF_HANTRO)

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/video/video.h>
#include <zephyr/drivers/video/video_alif.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>
#include <zephyr/video/video.h> /* video_import_buffer() -- see hantro_encode(). */

#include <alp/backend.h>
#include <alp/jpeg.h>
#include <alp/peripheral.h>

#include "alp_errno.h"
#include "jpeg_ops.h"
#include "alp_slot_claim.h"

LOG_MODULE_REGISTER(alp_jpeg_alif_hantro, CONFIG_LOG_DEFAULT_LEVEL);

/*
 * dev-review addition (Alp Lab AB): bound on the pre-stop SW_ENC_E quiesce
 * poll in hantro_encode()'s -EAGAIN path below, run BEFORE video_stream_
 * stop() touches anything -- see the ownership-map comment at that call
 * site and jpeg_hantro_vc9000e_get_volatile_ctrl()'s doc comment for the
 * full caveat (a cleared SW_ENC_E is not proof any in-flight AXI write has
 * drained). A few milliseconds, not tied to any datasheet number.
 */
#define HANTRO_QUIESCE_POLL_TIMEOUT_MS 5

/*
 * DMA-reachable-buffer contract (DFP-confirmed, see the @note on
 * alp_jpeg_encode() in <alp/jpeg.h>): both Alif's own Driver_JPEG.c and this
 * driver's Zephyr port (jpeg_hantro_vc9000e.c) write the RAW caller pointer
 * into the Hantro AXI base registers (JPEG_SWREG8/12/13) -- no bounce
 * buffer, no CPU-local-to-system-bus translation.  That makes the M55's
 * ITCM/DTCM windows silently wrong destinations: they hold real data from
 * the CPU's point of view, but the JPEG block's AXI master cannot reach
 * them at those addresses (a global alias exists -- see the board dts
 * `global_base` comment above `&itcm`/`&dtcm` -- but nothing here would
 * rewrite the pointer to use it).  Reject them here, before programming the
 * hardware, rather than let the encode hang or corrupt memory.
 *
 * Ranges come from the DT itcm/dtcm nodes' `reg` (ensemble_rtss_he.dtsi),
 * not a hardcoded literal, so a core with different TCM sizing still gets
 * the right guard.
 */
#define _ITCM_BASE DT_REG_ADDR(DT_NODELABEL(itcm))
#define _ITCM_SIZE DT_REG_SIZE(DT_NODELABEL(itcm))
#define _DTCM_BASE DT_REG_ADDR(DT_NODELABEL(dtcm))
#define _DTCM_SIZE DT_REG_SIZE(DT_NODELABEL(dtcm))

static bool _range_overlaps(uintptr_t addr, size_t len, uintptr_t region_base, size_t region_size)
{
	uintptr_t addr_end   = addr + len;
	uintptr_t region_end = region_base + region_size;

	return (addr < region_end) && (addr_end > region_base);
}

/**
 * @brief True if [p, p+len) does NOT overlap a core-local TCM window.
 *
 * Only rejects the ITCM/DTCM local windows -- everything else (SRAM0/1,
 * MRAM, external RAM) is a valid HW-DMA destination and must pass, e.g.
 * the silicon-proven SRAM0 addresses 0x02000000 (out_buf) / 0x02002000
 * (nv12_buf) used by the bench example.
 */
static bool _is_dma_reachable(const void *p, size_t len)
{
	uintptr_t addr = (uintptr_t)p;

	if (_range_overlaps(addr, len, _ITCM_BASE, _ITCM_SIZE)) {
		return false;
	}
	if (_range_overlaps(addr, len, _DTCM_BASE, _DTCM_SIZE)) {
		return false;
	}
	return true;
}

/** Per-handle backend state, held via alp_jpeg_backend_state_t::be_data. */
typedef struct {
	const struct device *dev;
	bool                 in_use;
} alif_hantro_jpeg_state_t;

static alif_hantro_jpeg_state_t _state_pool[CONFIG_ALP_SDK_MAX_JPEG_HANDLES];

/* All handles drive the one jpeg0 device, and one encode is a sequence of
 * driver calls (format, controls, enqueue, dequeue) that must not mix with
 * another handle's.  The stream state belongs to the device as well: a second
 * video_stream_start() on a running stream returns -EALREADY.  So the lock,
 * the stream flag and the open count are shared, not per handle. */
static K_MUTEX_DEFINE(_dev_lock);
static bool     _dev_streaming;  /* guarded by _dev_lock */
static uint32_t _dev_open_count; /* guarded by _dev_lock */

/* issue #1115 round-2 dev review: claim atomically (in_use is the LAST
 * member; memset only the bytes ahead of it) instead of the previous
 * plain check-then-set scan. */
static alif_hantro_jpeg_state_t *_alloc_state(void)
{
	for (size_t i = 0; i < ARRAY_SIZE(_state_pool); ++i) {
		if (alp_slot_try_claim(&_state_pool[i].in_use)) {
			memset(&_state_pool[i], 0, offsetof(alif_hantro_jpeg_state_t, in_use));
			return &_state_pool[i];
		}
	}
	return NULL;
}

static void _free_state(alif_hantro_jpeg_state_t *st)
{
	if (st != NULL) {
		alp_slot_release(&st->in_use);
	}
}

/* -ENOBUFS from the Hantro encoder means the caller's OUTPUT buffer was too
 * small for the encoded frame -- an allocation-shaped failure specific to this
 * backend, not a general allocation failure, so it has no arm in the shared
 * baseline and is carried here instead.  The key is NEGATIVE: this table is
 * matched in the Zephyr domain, unlike can/yocto_drv.c's positively-keyed
 * POSIX one.  Issue #1638. */
static const alp_errno_override_t _hantro_errno_overrides[] = {
	{ -ENOBUFS, ALP_ERR_NOMEM },
};

static alp_status_t _errno_to_alp(int err)
{
	return alp_status_from_zephyr_errno_ex(err,
	                                       _hantro_errno_overrides,
	                                       sizeof(_hantro_errno_overrides) /
	                                           sizeof(_hantro_errno_overrides[0]));
}

static alp_status_t hantro_open(const alp_jpeg_config_t  *cfg,
                                alp_jpeg_backend_state_t *state,
                                alp_jpeg_caps_t          *caps_out)
{
	(void)cfg;

	const struct device *dev = DEVICE_DT_GET(DT_NODELABEL(jpeg0));
	if (!device_is_ready(dev)) {
		return ALP_ERR_NOT_READY;
	}

	alif_hantro_jpeg_state_t *st = _alloc_state();
	if (st == NULL) {
		return ALP_ERR_NOMEM;
	}
	st->dev = dev;

	/* Ask the driver for its real bounds (jpeg_hantro_vc9000e_get_caps())
	 * instead of hand-picking numbers -- NV12 and NV21 share one
	 * width/height range in jpeg_hantro_vc9000e_format_caps[], sourced
	 * from CONFIG_VIDEO_JPEG_HANTRO_VC9000E_MAX_WIDTH/MAX_HEIGHT
	 * (Kconfig default 16384x16384, not a smaller silicon limit). */
	struct video_caps vcaps = { .type = VIDEO_BUF_TYPE_INPUT };
	int               err   = video_get_caps(dev, &vcaps);

	/* If video_get_caps() fails or reports no format, max_w/max_h stay at
	 * UINT16_MAX -- the ceiling of their own uint16_t type, not a real
	 * silicon bound. This is NOT the same as the 0 sentinel
	 * src/jpeg_dispatch.c's alp_jpeg_encode() treats as "no bound
	 * advertised" (that path skips the OUT_OF_RANGE check entirely so a
	 * NOT_IMPLEMENTED-only stub still gets reached); here the dispatcher's
	 * check still runs, it just never rejects anything, because no
	 * uint16_t width/height can exceed UINT16_MAX in the first place. */
	uint16_t max_w = UINT16_MAX;
	uint16_t max_h = UINT16_MAX;
	if (err == 0 && vcaps.format_caps != NULL && vcaps.format_caps[0].pixelformat != 0u) {
		max_w = (uint16_t)MIN(vcaps.format_caps[0].width_max, UINT16_MAX);
		max_h = (uint16_t)MIN(vcaps.format_caps[0].height_max, UINT16_MAX);
	}

	*caps_out = (alp_jpeg_caps_t){
		.hw_accelerated  = true,
		.mjpeg_supported = true,
		.max_width       = max_w,
		.max_height      = max_h,
		/* Only 4:2:0 (semi-planar NV12/NV21) is real on this HW --
		 * see the file-header note on the y_plane-as-NV12-base
		 * constraint.  Do NOT also advertise _400/_422: the driver's
		 * format_caps table lists only NV12/NV21. */
		.subsample_mask = (1u << ALP_JPEG_SUBSAMPLE_420),
		/* Only layout this HW block understands -- see the file-header
		 * note; ALP_PIXFMT_YUV420_PLANAR (fully-planar) has no HW
		 * equivalent here. */
		.pixfmt_mask = (1u << ALP_PIXFMT_NV12),
	};

	k_mutex_lock(&_dev_lock, K_FOREVER);
	_dev_open_count++;
	k_mutex_unlock(&_dev_lock);

	state->be_data = st;
	return ALP_OK;
}

/* The body of hantro_encode().  Caller holds _dev_lock. */
static alp_status_t _encode_locked(alif_hantro_jpeg_state_t    *st,
                                   const alp_jpeg_encode_req_t *req,
                                   void                        *out_buf,
                                   size_t                       out_cap,
                                   size_t                      *out_len)
{
	/*
	 * This block programs a fixed VIDEO_PIX_FMT_NV12 (4:2:0) encode, so both
	 * the buffer layout (format) AND the chroma sampling (subsample) must be
	 * the values it actually honours -- validating format alone would let
	 * NV12 + subsample=422/400 through and silently emit 4:2:0.
	 */
	if (req->format != ALP_PIXFMT_NV12 || req->subsample != ALP_JPEG_SUBSAMPLE_420 ||
	    req->y_plane == NULL) {
		return ALP_ERR_NOSUPPORT;
	}

	/* NV12: one Y plane immediately followed, at stride*height, by an
	 * interleaved half-height UV plane -- see the struct doc on
	 * alp_jpeg_encode_req_t. Total footprint = stride*height*3/2.
	 *
	 * req->y_stride/width/height reach here only after src/jpeg_dispatch.c's
	 * alp_jpeg_encode() has rejected a nonzero stride smaller than width and
	 * capped width/height to this backend's own advertised max_width/
	 * max_height (issue #1645), and has already normalized a zero stride to
	 * width -- req->y_stride here is therefore always nonzero. That bounds
	 * width/height and gives stride a FLOOR, not a ceiling: an explicit
	 * y_stride larger than the caller's real y_plane allocation passes both
	 * checks unchanged, so in_len below can still exceed the buffer the
	 * caller actually owns -- neither the dispatcher nor _is_dma_reachable()
	 * below has a buffer-length parameter to check it against; both only
	 * ever see a pointer + the fields the caller chose to describe it with.
	 *
	 * `in_len`'s `size_t` multiply is also not a wrap-proof width on every
	 * target: on a build where size_t is 32 bits (this backend's own M55
	 * target), a large enough in_stride/height combination wraps in_len to
	 * a SMALL value, which then makes _is_dma_reachable() pass on a short
	 * range even though the HW transfer below is NOT programmed from
	 * in_len -- video_set_format() gets the un-wrapped .width/.height/
	 * .pitch directly, and the VC9000E's own DMA master walks the real,
	 * un-wrapped span those describe. _is_dma_reachable() therefore only
	 * ever catches a TCM-placement mistake, never an oversized stride. */
	uint32_t in_stride = req->y_stride;
	size_t   in_len    = (size_t)in_stride * req->height * 3u / 2u;

	if (!_is_dma_reachable(req->y_plane, in_len)) {
		LOG_ERR("hantro jpeg: input buffer %p is in core-local TCM; core-local "
		        "TCM is not reachable by the JPEG DMA master; place the buffer "
		        "in global SRAM",
		        req->y_plane);
		return ALP_ERR_NOSUPPORT;
	}
	if (!_is_dma_reachable(out_buf, out_cap)) {
		LOG_ERR("hantro jpeg: output buffer %p is in core-local TCM; core-local "
		        "TCM is not reachable by the JPEG DMA master; place the buffer "
		        "in global SRAM",
		        out_buf);
		return ALP_ERR_NOSUPPORT;
	}

	struct video_format fmt = {
		.type        = VIDEO_BUF_TYPE_INPUT,
		.pixelformat = VIDEO_PIX_FMT_NV12,
		.width       = req->width,
		.height      = req->height,
		/* Reuse the same in_stride computed above -- was a second,
		 * independently-evaluated copy of the identical ternary
		 * (issue #1645); one value now feeds both the DMA-span
		 * derivation and the HW pitch register. */
		.pitch = in_stride,
	};
	int err = video_set_format(st->dev, &fmt);
	if (err != 0) {
		return _errno_to_alp(err);
	}

	struct video_control qctrl = {
		.id  = VIDEO_CID_JPEG_COMPRESSION_QUALITY,
		.val = req->quality,
	};
	err = video_set_ctrl(st->dev, &qctrl);
	if (err != 0) {
		return _errno_to_alp(err);
	}

	/* Latch the raw-frame pointer -- see the file-header note on the
	 * int32 round-trip.  Must happen AFTER set_format (harmless order
	 * either way) and BEFORE enqueue (jpeg_hantro_vc9000e_enqueue()
	 * rejects a NULL input_buffer with -EINVAL). */
	struct video_control ibctrl = {
		.id  = VIDEO_CID_JPEG_INPUT_BUFFER,
		.val = (int32_t)(uintptr_t)req->y_plane,
	};
	err = video_set_ctrl(st->dev, &ibctrl);
	if (err != 0) {
		return _errno_to_alp(err);
	}

	/*
	 * Output-buffer handoff (fixes the silicon MPU fault: MMFAR=0x0,
	 * PC=jpeg_header_generation).  This v4.4 video subsystem's
	 * video_enqueue() (drivers/video/video_common.c) does NOT forward a
	 * caller's `struct video_buffer` to the driver: it copies only
	 * .type into ITS OWN framework-owned pool slot video_buf[buf->index]
	 * and hands the driver *that* struct instead.  The previous code
	 * built a plain stack-local video_buffer with .buffer=out_buf and
	 * an unset (so 0-defaulted) .index -- nothing had ever populated
	 * pool slot 0's .buffer, so the driver's jpeg_start_encode() read
	 * buf->buffer == NULL and faulted inside jpeg_header_generation().
	 *
	 * video_import_buffer() (<zephyr/video/video.h>) is the framework's
	 * supported way to hand it a caller-owned pointer without a copy:
	 * it claims a free pool slot, marks it VIDEO_MEMORY_EXTERNAL (so
	 * video_buffer_release() below frees the SLOT, not our caller's
	 * out_buf memory), and points that slot's .buffer at out_buf. Only
	 * .index / .type then need to travel through the local vbuf --
	 * .buffer/.size are already live on the pool slot the driver reads.
	 */
	struct video_buffer *imported = video_import_buffer((uint8_t *)out_buf, out_cap);
	if (imported == NULL) {
		return _errno_to_alp(-ENOMEM);
	}

	/* video_import_buffer() sets the pool slot's .size = out_cap and resets
	 * .bytesused to 0.  The driver derives the HW output-size-limit
	 * register (JPEG_SWREG9) from .size minus the JPEG header size --
	 * see jpeg_hantro_vc9000e_output_limit() in
	 * jpeg_hantro_vc9000e_limit.h -- so the capacity reaches the HW
	 * correctly (issue #2268 fixed this from a straight .size, which
	 * overran the buffer); no bytesused priming needed here. */
	struct video_buffer vbuf = {
		.type  = VIDEO_BUF_TYPE_OUTPUT,
		.index = imported->index,
	};
	err = video_enqueue(st->dev, &vbuf);
	if (err != 0) {
		(void)video_buffer_release(&vbuf); /* never reached the driver -- reclaim the slot. */
		return _errno_to_alp(err);
	}

	if (!_dev_streaming) {
		err = video_stream_start(st->dev, VIDEO_BUF_TYPE_OUTPUT);
		if (err != 0) {
			/* The imported slot is already latched into the driver's
			 * data->current_buf; releasing it here would race the
			 * driver's own view of the same struct, so it is
			 * intentionally left held on this error path -- see the
			 * repeat-encode caveat below hantro_encode(). */
			return _errno_to_alp(err);
		}
		_dev_streaming = true;
	}

	/* ponytail: timeout is a wide-margin heuristic scaled off frame area,
	 * not a datasheet number -- the driver's Kconfig help text quotes
	 * "up to 2MP @ 200 FPS" (~5 ms/2MP); this floors at 200 ms and adds
	 * ~0.5 ms per kilopixel on top.  Upgrade path: add a timeout_ms field
	 * to alp_jpeg_encode_req_t if a caller ever needs a tighter deadline. */
	uint32_t             timeout_ms = 200u + ((uint32_t)req->width * req->height) / 2000u;
	struct video_buffer *done       = NULL;
	err                             = video_dequeue(st->dev, &done, K_MSEC(timeout_ms));
	if (err != 0) {
		/*
		 * Ownership map for a dequeue failure (jpeg_hantro_vc9000e.c's
		 * jpeg_hantro_vc9000e_dequeue()):
		 *
		 * - err == -EAGAIN (k_sem_take() timeout): the driver returns
		 *   BEFORE touching data->current_buf -- it may still be
		 *   mid-DMA into out_buf, or simply wedged.
		 * - any other err (-ENOSPC JPEG_BUFFER_FULL, -EIO bus error):
		 *   the driver's dequeue() sets data->current_buf = NULL BEFORE
		 *   returning these -- ownership is unambiguously back with us.
		 *
		 * The pool slot is VIDEO_MEMORY_EXTERNAL bookkeeping only --
		 * video_buffer_release() never frees/touches out_buf itself for
		 * an imported buffer (see video_buffer_release() in
		 * drivers/video/video_common.c: it frees memory only for
		 * VIDEO_MEMORY_INTERNAL) -- so "park the slot forever" was never
		 * protecting the caller's out_buf from a live DMA; it only
		 * starved the POOL, one slot per timeout, until every later
		 * video_import_buffer() failed -ENOBUFS regardless of what the
		 * hardware was actually doing. Releasing it here can never be
		 * the unsafe half of this decision -- it always happens, on
		 * every error path, below.
		 *
		 * What -EAGAIN actually needs is the encoder genuinely done with
		 * out_buf, which is a real ownership question the slot's release
		 * can't answer by itself. Per the AE822FA0E5597BS0_CM55_HE_View.svd
		 * JPEG_SWREG5.SW_ENC_E field description ("encoder enable ...
		 * HW will reset this when picture is processed or bus error or
		 * timeout interrupt is given"), software SETS this bit to start an
		 * encode and HARDWARE clears it on completion -- so a live read of
		 * it, taken BEFORE anything here forces the encoder off, is the one
		 * genuine signal available that the job finished (or errored/timed
		 * out internally) on its own. Poll it first, via a new read-only
		 * volatile control (VIDEO_CID_JPEG_ENC_BUSY --
		 * jpeg_hantro_vc9000e_get_volatile_ctrl() reads SW_ENC_E live),
		 * for up to HANTRO_QUIESCE_POLL_TIMEOUT_MS. That bound (a few ms,
		 * not tied to the per-request timeout_ms formula above) is a
		 * deliberate choice: by the time we're here that budget is already
		 * exhausted -- that's what -EAGAIN means -- so there is no
		 * "remaining" fraction of it to poll against; a few ms is a small,
		 * fixed, additional allowance instead. ONLY THEN is
		 * video_stream_stop() called to force SW_ENC_E off if the poll
		 * never saw it clear -- calling stop FIRST (the earlier version of
		 * this fix) would make the poll read a bit software itself had
		 * just cleared, always observing "not busy" and proving nothing.
		 * A poll that times out with SW_ENC_E still set is logged (still
		 * genuinely uncertain whether the encoder has released out_buf);
		 * the slot is released unconditionally regardless, since parking
		 * it protects nothing (see above) -- which is exactly why
		 * <alp/jpeg.h>'s alp_jpeg_encode() documents out_buf as undefined
		 * after ALP_ERR_TIMEOUT until a later successful encode or
		 * close().
		 */
		if (err == -EAGAIN) {
			struct video_control busy     = { .id = VIDEO_CID_JPEG_ENC_BUSY };
			int64_t              deadline = k_uptime_get() + HANTRO_QUIESCE_POLL_TIMEOUT_MS;

			for (;;) {
				if (video_get_ctrl(st->dev, &busy) != 0 || busy.val == 0) {
					break;
				}
				if (k_uptime_get() >= deadline) {
					LOG_WRN("hantro jpeg: SW_ENC_E still set after "
					        "%d ms quiesce poll; forcing stop",
					        HANTRO_QUIESCE_POLL_TIMEOUT_MS);
					break;
				}
				k_sleep(K_MSEC(1));
			}

			(void)video_stream_stop(st->dev, VIDEO_BUF_TYPE_OUTPUT);
			_dev_streaming = false;
		}
		(void)video_buffer_release(&vbuf);
		/* -ENOSPC (JPEG_BUFFER_FULL): required size unknown; *out_len left
		 * untouched per <alp/jpeg.h>. */
		return _errno_to_alp(err); /* -EAGAIN -> ALP_ERR_TIMEOUT, see alp_errno.h. */
	}
	if (done == NULL) {
		return ALP_ERR_NOMEM;
	}
	if (done->bytesused > out_cap) {
		*out_len = done->bytesused; /* required size, when known -- see jpeg.h. */
		(void)video_buffer_release(done);
		return ALP_ERR_NOMEM;
	}

	*out_len = done->bytesused;
	(void)video_buffer_release(
	    done); /* clean success: reclaim the pool slot for the next encode. */
	return ALP_OK;
}

static alp_status_t hantro_encode(alp_jpeg_backend_state_t    *state,
                                  const alp_jpeg_encode_req_t *req,
                                  void                        *out_buf,
                                  size_t                       out_cap,
                                  size_t                      *out_len)
{
	alif_hantro_jpeg_state_t *st = (alif_hantro_jpeg_state_t *)state->be_data;
	if (st == NULL) {
		return ALP_ERR_NOT_READY;
	}

	/* The wait is bounded: every encode ahead of this one has a timeout. */
	k_mutex_lock(&_dev_lock, K_FOREVER);
	alp_status_t rc = _encode_locked(st, req, out_buf, out_cap, out_len);
	k_mutex_unlock(&_dev_lock);
	return rc;
}

/*
 * ponytail: repeat-encode caveat.  _dev_streaming is latched true on the
 * FIRST successful call, and (issue #2268) is now actively set back to
 * false on the -EAGAIN timeout path, which stops the encoder itself --
 * but a CLEAN success leaves it true, so a second alp_jpeg_encode() on the
 * same handle, or the first one on a second handle, skips
 * video_stream_start() and goes straight to video_enqueue() -- untested
 * (this backend is single-encode-validated on real silicon so far).  If
 * the driver ever rejects a mid-stream video_set_format() with -EBUSY
 * (format change between two encodes on an already-streaming device),
 * that surfaces as ALP_ERR_BUSY from this function rather than a
 * silent misencode -- a caller doing repeat encodes at a FIXED
 * width/height/format is unaffected.  Upgrade path: stop+restart
 * streaming per encode (or per format change) if a real
 * multi-encode workload needs it; not done here to avoid guessing at
 * the driver's actual re-arm behaviour without a bench to check it against.
 */

static void hantro_close(alp_jpeg_backend_state_t *state)
{
	alif_hantro_jpeg_state_t *st = (alif_hantro_jpeg_state_t *)state->be_data;
	if (st == NULL) {
		return;
	}
	/* Only the last handle stops the stream; the others still use it. */
	k_mutex_lock(&_dev_lock, K_FOREVER);
	_dev_open_count--;
	if (_dev_open_count == 0u && _dev_streaming) {
		(void)video_stream_stop(st->dev, VIDEO_BUF_TYPE_OUTPUT);
		_dev_streaming = false;
	}
	k_mutex_unlock(&_dev_lock);
	_free_state(st);
	state->be_data = NULL;
}

static const alp_jpeg_ops_t _ops = {
	.open   = hantro_open,
	.encode = hantro_encode,
	.close  = hantro_close,
};

ALP_BACKEND_REGISTER(jpeg,
                     alif_hantro,
                     {
                         .silicon_ref = "alif:ensemble:e8",
                         .vendor      = "alif",
                         .base_caps   = 0u,
                         .priority    = 100u,
                         .ops         = &_ops,
                         .probe       = NULL,
                     });

#endif /* CONFIG_ALP_SDK_JPEG_ALIF_HANTRO */
