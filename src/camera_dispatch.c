/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Camera class dispatcher.  Owns the public alp_camera_* API
 * surface and routes through the backend registry mechanism
 * shipped in Slice 0 (PR #17).
 *
 * The handle struct layout (struct alp_camera) lives in
 * src/backends/camera/camera_ops.h so per-backend .c files can
 * reach the fields without duplicating the layout.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <alp/backend.h>
#include <alp/camera.h>
#include <alp/cap_instance.h>
#include <alp/peripheral.h>
#include <alp/soc_caps.h>

#include "alp_slot_claim.h"
#include "backends/camera/camera_ops.h"

/* Every Zephyr camera backend allocates its frames from the video buffer
 * pool, a sys_heap, unless CONFIG_VIDEO_BUFFER_USE_SHARED_MULTI_HEAP routes
 * allocation through the shared-multi-heap allocator instead (that path
 * doesn't use CONFIG_VIDEO_BUFFER_POOL_HEAP_SIZE, so this check doesn't
 * apply).  Zephyr picks SYS_HEAP_SMALL_ONLY by default when the kernel's
 * SRAM is <= 256 KB (the Alif M55 DTCM), and a small heap cannot span more
 * than 262136 bytes -- a bigger pool (2 MiB in SRAM0 is the norm for a
 * camera) then misbehaves at run time instead of failing: allocations come
 * back 4-byte aligned and the second frame buffer fails, so open() reports
 * ALP_ERR_NOMEM.  Fail the build instead; the fix is CONFIG_SYS_HEAP_AUTO=y
 * (or _BIG_ONLY) in the application's prj.conf.
 * Only builds with a pool-allocating backend are checked.  ALP_SDK_CAMERA_
 * ZEPHYR_VIDEO defaults to y whenever VIDEO=y, so an app that turns VIDEO on
 * for another driver and wants to keep the camera stub must set
 * CONFIG_ALP_SDK_CAMERA_ZEPHYR_VIDEO=n explicitly (as aen-evk-demo,
 * aen-isp-regcheck and aen-jpeg-regcheck do) or size the heap instead. */
#if defined(CONFIG_SYS_HEAP_SMALL_ONLY) && defined(CONFIG_VIDEO_BUFFER_POOL_HEAP_SIZE) && \
    !defined(CONFIG_VIDEO_BUFFER_USE_SHARED_MULTI_HEAP) && \
    (defined(CONFIG_ALP_SDK_CAMERA_ZEPHYR_VIDEO) || defined(CONFIG_ALP_SDK_CAMERA_ALIF_ISP) || \
     defined(CONFIG_ALP_SDK_CAMERA_V2N_N44_ISP))
#include <zephyr/toolchain.h>
BUILD_ASSERT(CONFIG_VIDEO_BUFFER_POOL_HEAP_SIZE <= 262136,
             "video buffer pool is bigger than a small sys_heap can hold: "
             "set CONFIG_SYS_HEAP_AUTO=y");
#endif

ALP_BACKEND_DEFINE_CLASS(camera);
ALP_BACKEND_ANCHOR(camera);

/* Reuse the existing TLS-backed last-error mechanism from
 * src/zephyr/last_error.c.  Forward-declared here to avoid
 * pulling in the broader handles.h header (which carries
 * unrelated peripheral pool declarations the dispatcher does
 * not touch). */
#include "alp_z_last_error.h"

/* Zephyr takes this from Kconfig; the plain-CMake builds have none. */
#if !defined(__ZEPHYR__) && !defined(CONFIG_ALP_SDK_MAX_CAMERA_HANDLES)
#define CONFIG_ALP_SDK_MAX_CAMERA_HANDLES 2
#endif

static struct alp_camera _pool[CONFIG_ALP_SDK_MAX_CAMERA_HANDLES];

static struct alp_camera *_alloc(void)
{
	for (size_t i = 0; i < (size_t)CONFIG_ALP_SDK_MAX_CAMERA_HANDLES; ++i) {
		/* Atomic claim: only the winner of the flag flip may touch the
		 * slot's other fields (in_use is the struct's last member, so
		 * zero everything before it -- incl. lifecycle/active_ops,
		 * parking a fresh slot at LC_UNOPENED). Issue #629. */
		if (alp_slot_try_claim(&_pool[i].in_use)) {
			memset(&_pool[i], 0, offsetof(struct alp_camera, in_use));
			return &_pool[i];
		}
	}
	return NULL;
}

static void _free(struct alp_camera *h)
{
	alp_slot_release(&h->in_use);
}

alp_camera_t *alp_camera_open(const alp_camera_config_t *cfg)
{
	alp_z_clear_last_error();
	if (cfg == NULL) {
		alp_z_set_last_error(ALP_ERR_INVAL);
		return NULL;
	}
	const alp_backend_t *be = alp_backend_select("camera", ALP_SOC_REF_STR);
	if (be == NULL) {
		alp_z_set_last_error(ALP_ERR_NOT_PRESENT_ON_THIS_SOC);
		return NULL;
	}
	const alp_camera_ops_t *ops = (const alp_camera_ops_t *)be->ops;
	if (ops == NULL || ops->open == NULL) {
		alp_z_set_last_error(ALP_ERR_NOT_IMPLEMENTED);
		return NULL;
	}
	struct alp_camera *h = _alloc();
	if (h == NULL) {
		alp_z_set_last_error(ALP_ERR_NOMEM);
		return NULL;
	}
	h->backend              = be;
	h->state.ops            = ops;
	alp_capabilities_t caps = { .flags = be->base_caps, .class_flags = be->base_class_flags };
	alp_status_t       rc   = ops->open(cfg, &h->state, &caps);
	if (rc != ALP_OK) {
		_free(h);
		alp_z_set_last_error(rc);
		return NULL;
	}
	h->cached_caps = caps;
	alp_lifecycle_set(&h->lifecycle, ALP_HANDLE_LC_OPEN); /* #629 */
	return h;
}

alp_status_t alp_camera_start(alp_camera_t *h)
{
	/* Gate on the lifecycle byte, not a plain in_use read: in_use is
	 * claimed/released atomically in _alloc/_free, so mixing it with a
	 * plain read here is a data race, and a racing close could free the
	 * slot mid-op. op_enter counts this op in; begin_close drains it. #629 */
	if (h == NULL || !alp_handle_op_enter(&h->lifecycle, &h->active_ops)) {
		return ALP_ERR_NOT_READY;
	}
	alp_status_t rc;
	if (h->state.ops->start == NULL) {
		rc = ALP_ERR_NOSUPPORT;
	} else {
		rc = h->state.ops->start(&h->state);
	}
	alp_handle_op_leave(&h->active_ops);
	return rc;
}

alp_status_t alp_camera_stop(alp_camera_t *h)
{
	if (h == NULL || !alp_handle_op_enter(&h->lifecycle, &h->active_ops)) {
		return ALP_ERR_NOT_READY;
	}
	alp_status_t rc;
	if (h->state.ops->stop == NULL) {
		rc = ALP_ERR_NOSUPPORT;
	} else {
		rc = h->state.ops->stop(&h->state);
	}
	alp_handle_op_leave(&h->active_ops);
	return rc;
}

alp_status_t alp_camera_capture(alp_camera_t *h, alp_camera_frame_t *out, uint32_t timeout_ms)
{
	/* Counted via alp_handle_op_enter/leave (issue #629): capture() can
	 * block up to timeout_ms waiting for a frame, so alp_camera_close()
	 * drains this op with alp_handle_begin_close_blocking()
	 * (src/common/alp_slot_claim.c), which sleeps between polls instead
	 * of busy-spinning (issue #1114: unsafe regardless of op duration) --
	 * generalised from rpc_dispatch.c's _rpc_op_enter()/
	 * _rpc_begin_close()/_rpc_drain() (GHSA-xhm8). A close() racing an
	 * in-flight capture() can no longer tear down state underneath it.
	 *
	 * A NULL handle is a caller bug and returns ALP_ERR_INVAL, as
	 * <alp/camera.h> documents for capture(); a non-NULL handle that is
	 * closed (or closing) is the state error ALP_ERR_NOT_READY. */
	if (h == NULL) {
		return ALP_ERR_INVAL;
	}
	if (!alp_handle_op_enter(&h->lifecycle, &h->active_ops)) {
		return ALP_ERR_NOT_READY;
	}
	alp_status_t rc;
	if (out == NULL) {
		rc = ALP_ERR_INVAL;
	} else if (h->state.ops->capture == NULL) {
		rc = ALP_ERR_NOSUPPORT;
	} else {
		rc = h->state.ops->capture(&h->state, out, timeout_ms);
	}
	alp_handle_op_leave(&h->active_ops);
	return rc;
}

alp_status_t alp_camera_release(alp_camera_t *h, alp_camera_frame_t *frame)
{
	if (h == NULL || !alp_handle_op_enter(&h->lifecycle, &h->active_ops)) {
		return ALP_ERR_NOT_READY;
	}
	if (frame == NULL) {
		alp_handle_op_leave(&h->active_ops);
		return ALP_ERR_INVAL;
	}
	alp_status_t rc;
	if (h->state.ops->release == NULL) {
		rc = ALP_ERR_NOSUPPORT;
	} else {
		rc = h->state.ops->release(&h->state, frame);
	}
	alp_handle_op_leave(&h->active_ops);
	return rc;
}

alp_status_t alp_camera_configure_isp(alp_camera_t *h, const alp_camera_isp_config_t *isp)
{
	if (isp == NULL) {
		return ALP_ERR_INVAL;
	}
	if (h == NULL || !alp_handle_op_enter(&h->lifecycle, &h->active_ops)) {
		return ALP_ERR_NOT_READY;
	}
	alp_status_t rc;
	if (h->state.ops->configure_isp == NULL) {
		rc = ALP_ERR_NOSUPPORT;
	} else {
		rc = h->state.ops->configure_isp(&h->state, isp);
	}
	alp_handle_op_leave(&h->active_ops);
	return rc;
}

alp_status_t alp_camera_get_fps(alp_camera_t *h, uint32_t *fps_x1000)
{
	if (fps_x1000 == NULL) {
		return ALP_ERR_INVAL;
	}
	if (h == NULL || !alp_handle_op_enter(&h->lifecycle, &h->active_ops)) {
		return ALP_ERR_NOT_READY;
	}
	const uint32_t v = h->state.fps_x1000;
	alp_handle_op_leave(&h->active_ops);
	if (v == 0u) {
		return ALP_ERR_NOSUPPORT;
	}
	*fps_x1000 = v;
	return ALP_OK;
}

void alp_camera_close(alp_camera_t *h)
{
	if (h == NULL) {
		return;
	}
	/* Cancel, then sleep-poll drain (issue #629): this pool counts
	 * alp_camera_capture(), which can block up to its caller's
	 * timeout_ms.  Mark the handle closing, wake the blocked capture()
	 * (it returns ALP_ERR_NOT_READY), and only then wait for it to leave
	 * -- the drain sleeps between polls instead of busy-spinning (same
	 * rationale as rpc_dispatch.c's _rpc_drain(), GHSA-xhm8).
	 * Idempotent: a second/never-opened close no-ops. */
	if (!alp_handle_mark_closing(&h->lifecycle, &h->state.closing)) {
		return;
	}
	if (h->state.ops != NULL && h->state.ops->cancel != NULL) {
		h->state.ops->cancel(&h->state);
	}
	alp_handle_drain_blocking(&h->active_ops);
	if (h->state.ops != NULL && h->state.ops->close != NULL) {
		h->state.ops->close(&h->state);
	}
	alp_lifecycle_set(&h->lifecycle, ALP_HANDLE_LC_UNOPENED);
	_free(h);
}

const alp_capabilities_t *alp_camera_capabilities(const alp_camera_t *h)
{
	return (h != NULL) ? &h->cached_caps : NULL;
}
