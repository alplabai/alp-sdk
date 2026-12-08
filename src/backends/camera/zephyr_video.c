/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Portable Zephyr drivers/video/ camera backend.  Used on any SoC
 * unless a vendor-specific backend (e.g. v2n_n44_isp) registers a
 * more specific silicon_ref match at higher priority.
 *
 * The portable surface mirrored:
 *   alp_camera_open      -> video_get_caps + format negotiation +
 *                           video_set_format + video_buffer_aligned_alloc x N +
 *                           video_enqueue x N (warm the queue ahead
 *                           of stream_start, see Zephyr docs on
 *                           min_vbuf_count).
 *   alp_camera_start     -> video_stream_start
 *   alp_camera_stop      -> video_stream_stop
 *   alp_camera_capture   -> video_dequeue (blocking with timeout)
 *   alp_camera_release   -> video_enqueue (return the buffer to the
 *                           driver's incoming queue for reuse)
 *   alp_camera_close     -> video_stream_stop + drain-dequeue +
 *                           video_buffer_release x N (the pool is
 *                           whole again for the next open)
 *   configure_isp        -> NOSUPPORT (the portable video class has
 *                           no in-line ISP knobs; vendor backends
 *                           ride on top to add the configure_isp op).
 *
 * Registered as silicon_ref="*" at priority 50 -- always wins over
 * the zephyr_stub fallback (priority 0).  Vendor-specific real
 * backends (v2n_n44_isp, future alif_mali_c55_isp) register at
 * priority 100 so they win on their matching silicon.
 *
 * DT-alias table mirrors the SPI / I2C precedent: alp-camera0..3.
 * Apps select the camera via cfg->camera_id; absent aliases stay
 * NULL and the open returns ALP_ERR_NOT_READY.
 *
 * @par Tracking: github.com/alplabai/alp-sdk/issues/20
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/video.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include <alp/backend.h>
#include <alp/camera.h>
#include <alp/cap_instance.h>
#include <alp/peripheral.h>

LOG_MODULE_REGISTER(alp_camera_zephyr_video, CONFIG_LOG_DEFAULT_LEVEL);

#include "alp_errno.h"
#include "camera_frmival.h"
#include "camera_ops.h"
#include "alp_slot_claim.h"
#include "alp_sliced_wait.h"

#ifndef CONFIG_ALP_SDK_CAMERA_ZEPHYR_VIDEO_VBUF_COUNT
#define CONFIG_ALP_SDK_CAMERA_ZEPHYR_VIDEO_VBUF_COUNT 2
#endif

#define ALP_CAM_DEV_OR_NULL(idx) \
	COND_CODE_1(DT_NODE_HAS_STATUS(DT_ALIAS(_CONCAT(alp_camera, idx)), okay), \
	            (DEVICE_DT_GET(DT_ALIAS(_CONCAT(alp_camera, idx)))), \
	            (NULL))

static const struct device *const _devs[] = {
	ALP_CAM_DEV_OR_NULL(0),
	ALP_CAM_DEV_OR_NULL(1),
	ALP_CAM_DEV_OR_NULL(2),
	ALP_CAM_DEV_OR_NULL(3),
};

/* Camera supply enable (board.yaml camera_connectors.<CAMn>.enable), emitted by
 * the build as an `alp,camera-enable` node aliased alp-camera-enable<n>.  No
 * node (a board without `enable`) compiles every enable helper to a no-op. */
struct alp_cam_enable {
	int16_t  pin; /* E1M GPIO index; -1 = none */
	bool     active_low;
	uint16_t delay_ms;
};

#define ALP_CAM_ENABLE_OR_NONE(idx) \
	COND_CODE_1(DT_NODE_EXISTS(DT_ALIAS(_CONCAT(alp_camera_enable, idx))), \
	            ({ DT_PROP(DT_ALIAS(_CONCAT(alp_camera_enable, idx)), pin), \
	               DT_PROP(DT_ALIAS(_CONCAT(alp_camera_enable, idx)), active_low), \
	               DT_PROP(DT_ALIAS(_CONCAT(alp_camera_enable, idx)), delay_ms) }), \
	            ({ -1, false, 0 }))

static const struct alp_cam_enable _enables[] = {
	ALP_CAM_ENABLE_OR_NONE(0),
	ALP_CAM_ENABLE_OR_NONE(1),
	ALP_CAM_ENABLE_OR_NONE(2),
	ALP_CAM_ENABLE_OR_NONE(3),
};

/** Per-handle backend state.  Held inside the dispatcher's
 *  alp_camera struct via the `state.be_data` void * slot, allocated
 *  from a fixed pool sized to match CONFIG_ALP_SDK_MAX_CAMERA_HANDLES.
 *  The pool entries are reused via the in_use flag. */
typedef struct {
	const struct device *dev;
	struct video_format  fmt;
	alp_gpio_t          *enable; /* held while open; NULL when the camera has no enable */
	bool                 enable_active_low;
	struct video_buffer *vbufs[CONFIG_ALP_SDK_CAMERA_ZEPHYR_VIDEO_VBUF_COUNT];
	uint8_t              vbuf_count;
	/* held[i]: vbufs[i] was handed to the app by z_capture() and has not come
	 * back through z_release() yet.  Guards z_release() against re-enqueuing a
	 * node the driver already owns (double release), which would link the same
	 * video_buffer into the driver FIFO twice. */
	bool held[CONFIG_ALP_SDK_CAMERA_ZEPHYR_VIDEO_VBUF_COUNT];
	bool streaming;
	bool in_use;
} alp_z_video_state_t;

#ifndef CONFIG_ALP_SDK_MAX_CAMERA_HANDLES
#define CONFIG_ALP_SDK_MAX_CAMERA_HANDLES 2
#endif

static alp_z_video_state_t _state_pool[CONFIG_ALP_SDK_MAX_CAMERA_HANDLES];

/* issue #1115 round-2 dev review: claim atomically (in_use is the LAST
 * member; memset only the bytes ahead of it) instead of the previous
 * plain check-then-set scan. */
static alp_z_video_state_t *_alloc_state(void)
{
	for (size_t i = 0; i < ARRAY_SIZE(_state_pool); ++i) {
		if (alp_slot_try_claim(&_state_pool[i].in_use)) {
			memset(&_state_pool[i], 0, offsetof(alp_z_video_state_t, in_use));
			return &_state_pool[i];
		}
	}
	return NULL;
}

static void _free_state(alp_z_video_state_t *s)
{
	if (s != NULL) {
		alp_slot_release(&s->in_use);
	}
}

static alp_status_t _errno_to_alp(int err)
{
	/* Delegates to the shared negative-errno baseline (issue #1638).
	 * This switch was one of 27 hand-copied copies that had drifted; the
	 * arms it carried all agreed with the baseline, so the mapping it
	 * produced for them is unchanged. */
	return alp_status_from_zephyr_errno(err);
}

/** Whether @p fmt participates in FourCC negotiation at all.  MONO_VLSB /
 *  YUV420_PLANAR / NV12 have no Zephyr video FourCC this backend maps --
 *  z_open() refuses a request for one of those with ALP_ERR_NOSUPPORT
 *  rather than hand back frames in the sensor's default layout. */
static bool _pixfmt_is_negotiable(alp_pixfmt_t fmt)
{
	switch (fmt) {
	case ALP_PIXFMT_RGB565:
	case ALP_PIXFMT_RGB888:
	case ALP_PIXFMT_ARGB8888:
	case ALP_PIXFMT_GREY8:
	case ALP_PIXFMT_RAW8:
	case ALP_PIXFMT_RAW10:
		return true;
	default:
		return false;
	}
}

/** Whether a Zephyr video FourCC belongs to the class the portable
 *  @p fmt requests.  RGB565 / RGB888 / ARGB8888 / GREY8 map 1:1 to a
 *  single FourCC.  The two raw sensor formats accept ANY FourCC of
 *  that bit depth: a Bayer sensor's driver names its own CFA order in
 *  the FourCC (SBGGR8 vs SGRBG8 etc.), which the portable request
 *  deliberately does not pin (see alp_pixfmt_t's Doxygen in
 *  <alp/peripheral.h>) -- so whichever entry the device's own
 *  video_get_caps() advertises first for that bit depth wins, and the
 *  same open() call works unmodified across sensors with different
 *  native CFA orders. */
static bool _fourcc_in_class(alp_pixfmt_t fmt, uint32_t fourcc)
{
	switch (fmt) {
	case ALP_PIXFMT_RGB565:
		return fourcc == VIDEO_PIX_FMT_RGB565;
	case ALP_PIXFMT_RGB888:
		return fourcc == VIDEO_PIX_FMT_RGB24;
	case ALP_PIXFMT_ARGB8888:
		return fourcc == VIDEO_PIX_FMT_XRGB32;
	case ALP_PIXFMT_GREY8:
		return fourcc == VIDEO_PIX_FMT_GREY;
	case ALP_PIXFMT_RAW8:
		return fourcc == VIDEO_PIX_FMT_SBGGR8 || fourcc == VIDEO_PIX_FMT_SGBRG8 ||
		       fourcc == VIDEO_PIX_FMT_SGRBG8 || fourcc == VIDEO_PIX_FMT_SRGGB8 ||
		       fourcc == VIDEO_PIX_FMT_GREY;
	case ALP_PIXFMT_RAW10:
		return fourcc == VIDEO_PIX_FMT_SBGGR10P || fourcc == VIDEO_PIX_FMT_SGBRG10P ||
		       fourcc == VIDEO_PIX_FMT_SGRBG10P || fourcc == VIDEO_PIX_FMT_SRGGB10P ||
		       fourcc == VIDEO_PIX_FMT_Y10P;
	default:
		return false;
	}
}

/* Release every video_buffer this handle acquired, getting the driver's
 * queue out of the way first.  video_stream_stop() implies a CANCEL flush
 * (video.h: `video_flush(dev, true)` moves everything the driver holds
 * from its incoming queue to the outgoing one as VIDEO_BUF_ABORTED), so a
 * stop + drain-dequeue detaches the buffers from the device before
 * video_buffer_release() returns them to the shared pool.  Releasing a
 * buffer the driver still queues would recycle a pool slot the device can
 * later hand back -- a stale pointer on the next open (#246). */
static void _release_vbufs(alp_z_video_state_t *st)
{
	struct video_buffer *vb = NULL;

	(void)video_stream_stop(st->dev, VIDEO_BUF_TYPE_OUTPUT);
	while (video_dequeue(st->dev, &vb, K_NO_WAIT) == 0 && vb != NULL) {
		vb = NULL;
	}
	for (size_t i = 0; i < ARRAY_SIZE(st->vbufs); ++i) {
		if (st->vbufs[i] != NULL) {
			(void)video_buffer_release(st->vbufs[i]);
			st->vbufs[i] = NULL;
		}
	}
	st->vbuf_count = 0;
}

static alp_status_t z_open_sensor(const alp_camera_config_t  *cfg,
                                  alp_camera_backend_state_t *state,
                                  alp_capabilities_t         *caps_out)
{
	(void)caps_out;
	if (cfg == NULL || cfg->camera_id >= ARRAY_SIZE(_devs)) {
		return ALP_ERR_INVAL;
	}
	if (!_pixfmt_is_negotiable(cfg->format)) {
		return ALP_ERR_NOSUPPORT;
	}
	const struct device *dev = _devs[cfg->camera_id];
	if (dev == NULL || !device_is_ready(dev)) {
		return ALP_ERR_NOT_READY;
	}

	alp_z_video_state_t *st = _alloc_state();
	if (st == NULL) {
		return ALP_ERR_NOMEM;
	}
	st->dev = dev;

	/* Probe the sensor's caps so we know the buffer line-stride to
	 * use for video_buffer_aligned_alloc.  Treat -ENOSYS as success-with-
	 * minimal-info -- some bridges (e.g. CSI-2 SerDes pairs) leave
	 * get_caps unimplemented and only honour set_format.
	 *
	 * The v4.4 video API names the endpoint with an `enum video_buf_type`
	 * carried ON the caps / format / buffer structs rather than as a
	 * separate argument.  A camera's capture side -- the frames the app
	 * consumes -- is VIDEO_BUF_TYPE_OUTPUT. */
	struct video_caps vcaps = { .type = VIDEO_BUF_TYPE_OUTPUT };
	int               err   = video_get_caps(dev, &vcaps);
	if (err != 0 && err != -ENOSYS) {
		_free_state(st);
		return _errno_to_alp(err);
	}

	/* Walk the format_caps list -- accept the first entry whose
     * (pixelformat, width, height) bracket the requested config.
     * If the driver reports no format list the sensor's default format
     * stays in place. */
	bool fmt_negotiated = false;
	if (vcaps.format_caps != NULL) {
		for (const struct video_format_cap *fc = vcaps.format_caps; fc->pixelformat != 0u; ++fc) {
			if (!_fourcc_in_class(cfg->format, fc->pixelformat)) continue;
			if (cfg->width < fc->width_min || cfg->width > fc->width_max) continue;
			if (cfg->height < fc->height_min || cfg->height > fc->height_max) continue;
			st->fmt.type        = VIDEO_BUF_TYPE_OUTPUT;
			st->fmt.pixelformat = fc->pixelformat;
			st->fmt.width       = cfg->width;
			st->fmt.height      = cfg->height;
			st->fmt.pitch       = 0u; /* driver fills in via set_format */
			err                 = video_set_format(dev, &st->fmt);
			if (err != 0) {
				_free_state(st);
				return _errno_to_alp(err);
			}
			fmt_negotiated = true;
			break;
		}
		if (!fmt_negotiated) {
			_free_state(st);
			return ALP_ERR_OUT_OF_RANGE;
		}
	} else {
		/* Driver advertises no format list -- read back the
		 * sensor's default so our buffer allocations match.  get_format
		 * reads the endpoint named by fmt.type, so set it first. */
		st->fmt.type = VIDEO_BUF_TYPE_OUTPUT;
		(void)video_get_format(dev, &st->fmt);
	}

	/* fps AFTER format, never before: ov5647_set_fmt() re-derives its
	 * stored frame-interval request from the just-negotiated mode
	 * (zephyr/drivers/video/ov5647.c), so a frmival set ahead of
	 * set_format would be silently overwritten (#2278).  No backend
	 * default here -- cfg->fps == 0 leaves this device at whatever
	 * rate the sensor's default mode already runs. */
	alp_status_t fps_status = camera_apply_fps(dev, cfg->camera_id, cfg->fps, 0u, NULL);
	if (fps_status != ALP_OK) {
		/* Nothing allocated yet (vbufs come after this) -- releasing
		 * the state slot is the only cleanup an open failure this
		 * early needs (#246). */
		_free_state(st);
		return fps_status;
	}

	/* Decide buffer count: clamp the configured pool to the
     * driver's min_vbuf_count when reported. */
	uint8_t want = ARRAY_SIZE(st->vbufs);
	if (vcaps.min_vbuf_count > want) {
		_free_state(st);
		return ALP_ERR_OUT_OF_RANGE;
	}

	/* Per-buffer size: prefer the driver-negotiated pitch; when the driver
	 * reports none, derive bytes-per-pixel from the negotiated fourcc via
	 * Zephyr's own format table (video_bits_per_pixel: RGB565 = 16 bpp,
	 * RGB24 = 24 bpp, XRGB32 = 32 bpp).  A flat 2 B/px guess here
	 * under-allocates the RGB888 (3 B/px) and ARGB8888 (4 B/px) frames
	 * _to_video_fourcc() can negotiate, while the capture engine DMAs the
	 * full frame regardless (#245). */
	uint32_t bytes_per_buf = (st->fmt.pitch != 0u) ? (st->fmt.pitch * st->fmt.height)
	                                               : (((uint32_t)st->fmt.width * st->fmt.height *
	                                                   video_bits_per_pixel(st->fmt.pixelformat)) /
	                                                  BITS_PER_BYTE);
	if (bytes_per_buf == 0u) {
		if (st->fmt.width != 0u && st->fmt.height != 0u) {
			/* Real dimensions but a fourcc Zephyr's table can't size:
			 * refuse rather than under-allocate and let the capture
			 * DMA past the end of the pool block. */
			_free_state(st);
			return ALP_ERR_NOSUPPORT;
		}
		/* No format negotiated at all (driver without get_format):
		 * keep open() alive with a minimal dummy allocation. */
		bytes_per_buf = 64u;
	}

	/* Round the tail up to the pool's alignment too, so the last cache line
	 * of this buffer isn't shared with the next heap chunk. */
	bytes_per_buf = ROUND_UP(bytes_per_buf, CONFIG_VIDEO_BUFFER_POOL_ALIGN);

	/* Allocate at CONFIG_VIDEO_BUFFER_POOL_ALIGN (64 by default), not through
	 * video_buffer_alloc(): that one aligns to sizeof(void *) only, 4 on a
	 * 32-bit core.  Capture engines DMA straight into the buffer and need
	 * more -- the Alif CPI refuses anything not 8-byte aligned with -ENOBUFS
	 * at enqueue (seen on silicon: a 0x0200005C buffer failed every open) --
	 * and the per-buffer cache clean/invalidate must not share a cache line
	 * with the heap's neighbouring allocation. */
	for (uint8_t i = 0; i < want; ++i) {
		st->vbufs[i] =
		    video_buffer_aligned_alloc(bytes_per_buf, CONFIG_VIDEO_BUFFER_POOL_ALIGN, K_NO_WAIT);
		if (st->vbufs[i] == NULL) {
			/* Pool exhausted: give back vbufs[0..i-1] (already
			 * enqueued) before failing (#246). */
			_release_vbufs(st);
			_free_state(st);
			return ALP_ERR_NOMEM;
		}
		st->vbufs[i]->type = VIDEO_BUF_TYPE_OUTPUT;
		err                = video_enqueue(dev, st->vbufs[i]);
		if (err != 0) {
			/* Mid-loop enqueue failure: vbufs[0..i-1] sit in the
			 * driver's queue and vbufs[i] is loose -- release them
			 * all instead of leaking the pool (#246). */
			_release_vbufs(st);
			_free_state(st);
			return _errno_to_alp(err);
		}
	}
	st->vbuf_count = want;

	state->fps_x1000 = alp_camera_read_fps_x1000(dev); /* #2279 */

	state->be_data = st;
	/* No special caps from the portable Zephyr video class -- ISP
     * gates stay off, vendor backends layer them on. */
	return ALP_OK;
}

/* Drive the enable pad to its active (@p on) or inactive level; the route's
 * active_low is already folded into @p active_low. */
static void _enable_drive(alp_gpio_t *en, bool active_low, bool on)
{
	(void)alp_gpio_write(en, on != active_low);
}

/* Power the camera, wait for the supply + sensor to come up, then run the
 * normal open.  Any failure leaves the enable inactive again. */
static alp_status_t z_open(const alp_camera_config_t  *cfg,
                           alp_camera_backend_state_t *state,
                           alp_capabilities_t         *caps_out)
{
	const struct alp_cam_enable *ce =
	    (cfg != NULL && cfg->camera_id < ARRAY_SIZE(_enables)) ? &_enables[cfg->camera_id] : NULL;
	if (ce == NULL || ce->pin < 0) {
		return z_open_sensor(cfg, state, caps_out);
	}

	alp_gpio_t *en = alp_gpio_open((uint32_t)ce->pin);
	if (en == NULL) {
		return ALP_ERR_NOT_READY;
	}
	alp_status_t st = alp_gpio_configure(en, ALP_GPIO_OUTPUT, ALP_GPIO_PULL_NONE);
	if (st != ALP_OK) {
		alp_gpio_close(en);
		return st;
	}
	_enable_drive(en, ce->active_low, true);
	k_msleep(ce->delay_ms);

	st = z_open_sensor(cfg, state, caps_out);
	if (st != ALP_OK) {
		_enable_drive(en, ce->active_low, false);
		alp_gpio_close(en);
		return st;
	}
	alp_z_video_state_t *vs = (alp_z_video_state_t *)state->be_data;
	vs->enable              = en;
	vs->enable_active_low   = ce->active_low;
	return ALP_OK;
}

static alp_status_t z_start(alp_camera_backend_state_t *state)
{
	alp_z_video_state_t *st = (alp_z_video_state_t *)state->be_data;
	if (st == NULL) return ALP_ERR_NOT_READY;
	if (st->streaming) return ALP_OK; /* idempotent */
	int err = video_stream_start(st->dev, VIDEO_BUF_TYPE_OUTPUT);
	if (err == 0) st->streaming = true;
	return _errno_to_alp(err);
}

static alp_status_t z_stop(alp_camera_backend_state_t *state)
{
	alp_z_video_state_t *st = (alp_z_video_state_t *)state->be_data;
	if (st == NULL) return ALP_ERR_NOT_READY;
	if (!st->streaming) return ALP_OK;
	int err = video_stream_stop(st->dev, VIDEO_BUF_TYPE_OUTPUT);
	if (err == 0) {
		st->streaming = false;
		/* The stop's cancel flush moves every queued buffer to the done
		 * queue as VIDEO_BUF_ABORTED.  Queue them again so the next
		 * z_start() has buffers to fill (#2351); frames the caller still
		 * holds come back through z_release() as usual. */
		struct video_buffer *vb = NULL;
		while (video_dequeue(st->dev, &vb, K_NO_WAIT) == 0 && vb != NULL) {
			(void)video_enqueue(st->dev, vb);
			vb = NULL;
		}
	}
	return _errno_to_alp(err);
}

static alp_status_t
z_capture(alp_camera_backend_state_t *state, alp_camera_frame_t *out, uint32_t timeout_ms)
{
	alp_z_video_state_t *st = (alp_z_video_state_t *)state->be_data;
	if (st == NULL) return ALP_ERR_NOT_READY;
	if (!st->streaming) return ALP_ERR_NOT_READY;

	/* video_dequeue() has no cancel API: wait in slices and re-check the
	 * closing flag between them (see alp_sliced_wait.h). */
	struct video_buffer *vb  = NULL;
	int                  err = 0;
	uint32_t             slice;
	if (ALP_SLICED_WAIT(&state->closing,
	                    timeout_ms,
	                    slice,
	                    err,
	                    video_dequeue(st->dev, &vb, K_MSEC(slice)),
	                    err == -EAGAIN)) {
		return ALP_ERR_NOT_READY;
	}
	if (err != 0) return _errno_to_alp(err);
	if (vb == NULL) return ALP_ERR_IO;

	for (uint8_t i = 0; i < st->vbuf_count; ++i) {
		if (st->vbufs[i] == vb) {
			st->held[i] = true;
			break;
		}
	}
	out->data = vb->buffer;
	out->size = vb->bytesused;
	/* Zephyr's video_buffer timestamp is milliseconds; expose as
     * microseconds to the portable surface so callers don't need
     * to know the upstream unit. */
	out->timestamp_us = (uint64_t)vb->timestamp * 1000ull;
	return ALP_OK;
}

static alp_status_t z_release(alp_camera_backend_state_t *state, alp_camera_frame_t *frame)
{
	alp_z_video_state_t *st = (alp_z_video_state_t *)state->be_data;
	if (st == NULL) return ALP_ERR_NOT_READY;
	if (frame == NULL || frame->data == NULL) return ALP_ERR_INVAL;

	/* Find the vbuf whose buffer pointer matches and re-enqueue it, but only
	 * if the app actually holds it: a second release of the same frame must
	 * not put a node the driver already owns back into its FIFO. */
	for (uint8_t i = 0; i < st->vbuf_count; ++i) {
		if (st->vbufs[i] != NULL && st->vbufs[i]->buffer == frame->data) {
			if (!st->held[i]) {
				return ALP_ERR_INVAL;
			}
			int err = video_enqueue(st->dev, st->vbufs[i]);
			if (err == 0) {
				st->held[i] = false;
			}
			return _errno_to_alp(err);
		}
	}
	return ALP_ERR_INVAL;
}

static alp_status_t z_configure_isp(alp_camera_backend_state_t    *state,
                                    const alp_camera_isp_config_t *isp)
{
	(void)state;
	(void)isp;
	/* The portable Zephyr drivers/video/ class has no in-line ISP
     * surface.  Vendor backends (v2n_n44_isp, alif_mali_c55_isp)
     * register at higher priority on their matching silicon and
     * provide a real configure_isp body. */
	return ALP_ERR_NOSUPPORT;
}

static void z_close(alp_camera_backend_state_t *state)
{
	alp_z_video_state_t *st = (alp_z_video_state_t *)state->be_data;
	if (st == NULL) return;
	st->streaming = false;
	/* Stop + drain + release every buffer this handle allocated --
	 * _release_vbufs stops the stream itself (harmless when already
	 * stopped), so the pool is whole again for the next open (#246). */
	_release_vbufs(st);
	if (st->enable != NULL) {
		_enable_drive(st->enable, st->enable_active_low, false);
		alp_gpio_close(st->enable);
	}
	_free_state(st);
	state->be_data = NULL;
}

static const alp_camera_ops_t _ops = {
	.open          = z_open,
	.start         = z_start,
	.stop          = z_stop,
	.capture       = z_capture,
	.release       = z_release,
	.configure_isp = z_configure_isp,
	.close         = z_close,
};

ALP_BACKEND_REGISTER(camera,
                     zephyr_video,
                     {
                         .silicon_ref = "*",
                         .vendor      = "zephyr",
                         .base_caps   = 0u,
                         .priority    = 50,
                         .ops         = &_ops,
                         .probe       = NULL,
                     });
