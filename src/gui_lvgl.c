/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * <alp/gui.h> -- alp_gui_lvgl_attach() / alp_gui_lvgl_detach() LVGL
 * bridge (issues #23, #3251).
 *
 * Two bodies compiled from the same TU, split on ALP_HAS_LVGL (set by
 * the build whenever the app links upstream LVGL -- see <alp/gui.h>):
 *
 *   ALP_HAS_LVGL defined:     the real LVGL v9 hand-off below.  Creates
 *                             an lv_display_t sized to the alp_display_t's
 *                             reported geometry, binds a flush_cb that
 *                             forwards each dirty rect to
 *                             alp_display_blit(), and hands back ALP_OK.
 *   ALP_HAS_LVGL undefined:   the original guard-clause degrade (NULL ->
 *                             INVAL, else -> NOSUPPORT) -- kept verbatim
 *                             so the symbol always links even when no
 *                             build wires LVGL in (plain-CMake default,
 *                             Zephyr builds without CONFIG_LVGL).
 *
 * @par Tracking: github.com/alplabai/alp-sdk/issues/23
 */

#include <stddef.h>

#include "alp/gui.h"
#include "backends/display/display_ops.h"

#ifdef ALP_HAS_LVGL

#include <stdbool.h>
#include <stdlib.h>

/* Partial-refresh draw-buffer height, in display lines.  A Kconfig on
 * Zephyr (zephyr/kconfigs/hw-info.kconfig); a plain #define default
 * everywhere else (plain-CMake / Yocto have no Kconfig).  16 lines is a
 * conservative middle ground -- big enough that a 320px-wide RGB565
 * panel amortises LVGL's per-flush overhead, small enough (<= 10 KB at
 * 320 * 16 * 2 bytes) to not dent a constrained heap. */
#ifndef CONFIG_ALP_GUI_LVGL_BUF_LINES
#define CONFIG_ALP_GUI_LVGL_BUF_LINES 16
#endif

/**
 * @brief Map an alp_pixfmt_t to its LVGL v9 lv_color_format_t + bpp.
 *
 * Only the alp formats LVGL v9 can represent byte-for-byte are mapped;
 * ALP_PIXFMT_MONO_VLSB has no match -- LVGL's closest analogue,
 * LV_COLOR_FORMAT_I1, packs 8 pixels per byte MSB-first *horizontally*,
 * not the SSD1306-style vertical-byte packing alp_pixfmt_t's MONO_VLSB
 * documents, so mapping it would silently corrupt the image.  Refuse
 * instead of guessing.
 */
static bool _map_pixfmt(alp_pixfmt_t fmt, lv_color_format_t *lv_fmt, size_t *bytes_per_pixel)
{
	switch (fmt) {
	case ALP_PIXFMT_RGB565:
		*lv_fmt          = LV_COLOR_FORMAT_RGB565;
		*bytes_per_pixel = 2;
		return true;
	case ALP_PIXFMT_RGB888:
		*lv_fmt          = LV_COLOR_FORMAT_RGB888;
		*bytes_per_pixel = 3;
		return true;
	case ALP_PIXFMT_ARGB8888:
		*lv_fmt          = LV_COLOR_FORMAT_ARGB8888;
		*bytes_per_pixel = 4;
		return true;
	default:
		return false;
	}
}

/**
 * @brief LVGL flush callback -- forwards one dirty rect to alp_display_blit().
 *
 * Byte-order note: LVGL v9's LV_COLOR_FORMAT_RGB565 (and RGB888 /
 * ARGB8888) render into `px_map` as plain native-endian C values -- the
 * same in-memory layout the zephyr_drv display backend's
 * PIXEL_FORMAT_RGB_565 buffer expects (src/backends/display/
 * zephyr_drv.c passes the caller's buffer straight through to
 * display_write() with no swap).  Both sides therefore agree without a
 * byte-swap step.  If a future backend's panel disagrees (some SPI TFT
 * controllers want the 16-bit word big-endian on the wire), either
 * switch this display's format to LV_COLOR_FORMAT_RGB565_SWAPPED via
 * lv_conf.h, or byte-swap `px_map` here before the blit -- this bridge
 * does neither today.
 *
 * alp_display_blit() has no channel back to LVGL's flush contract (the
 * callback returns void), so a blit failure is not surfaced here; the
 * caller can inspect alp_last_error() out-of-band if it needs to detect
 * a dropped frame.  flush_ready() is always called so the render loop
 * never wedges on a failed rect.
 */
/* One attachment: everything alp_gui_lvgl_attach() allocated, plus the display
 * it draws on AND the slot generation that display had at attach time.  A bare
 * `alp_display_t *` is not a stable identity -- the handle pool is static, so
 * after alp_display_close() followed by another alp_display_open() the same
 * address is a DIFFERENT display (issue #1698; the general rule is in
 * src/common/alp_slot_claim.h).
 *
 * LVGL's user-data points at this struct, and it stays on the _bindings list
 * until alp_gui_lvgl_detach() frees it. */
struct lvgl_binding {
	struct lvgl_binding *next;
	alp_display_t       *display;
	uint32_t             epoch;
	/* NULL once LVGL has deleted the display itself (lv_deinit(), or an
	 * application calling lv_display_delete()). */
	lv_display_t *disp;
	void         *buf;
	/* true from LV_EVENT_REFR_START to LV_EVENT_REFR_READY, the window in
	 * which LVGL renders into `buf` and calls _flush_cb(). */
	bool refreshing;
};

/* Every live attachment, newest first.  No lock of its own: attach and detach
 * follow LVGL's threading rule, so the caller already excludes the LVGL timer
 * handler and any other attach/detach (see <alp/gui.h>). */
static struct lvgl_binding *_bindings;

static void _flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
	struct lvgl_binding *bind    = (struct lvgl_binding *)lv_display_get_user_data(disp);
	alp_display_t       *display = (bind != NULL) ? bind->display : NULL;
	uint16_t             x       = (uint16_t)area->x1;
	uint16_t             y       = (uint16_t)area->y1;
	uint16_t             w       = (uint16_t)(area->x2 - area->x1 + 1);
	uint16_t             h       = (uint16_t)(area->y2 - area->y1 + 1);

	/* Drop the frame if this is no longer the display we attached to.
	 *
	 * A closed handle is already safe on its own -- alp_display_blit()
	 * gates on the lifecycle byte and returns ALP_ERR_NOT_READY -- so the
	 * hazard here is NOT a use-after-free.  It is slot REUSE: close then
	 * open hands the same pool slot to a different display, whose
	 * lifecycle reads OPEN, so the blit would succeed against somebody
	 * else's screen.  Silent wrong-display corruption is worse than a
	 * dropped frame, so compare generations and skip.
	 *
	 * flush_ready() is still called either way, so the render loop never
	 * wedges on a skipped rect -- same contract as a failed blit. */
	if (display != NULL && bind->epoch == alp_display_slot_epoch(display)) {
		(void)alp_display_blit(display, x, y, w, h, px_map);
	}

	lv_display_flush_ready(disp);
}

/* Track what LVGL is doing with the display, for alp_gui_lvgl_detach(). */
static void _display_event_cb(lv_event_t *e)
{
	struct lvgl_binding *bind = (struct lvgl_binding *)lv_event_get_user_data(e);

	switch (lv_event_get_code(e)) {
	case LV_EVENT_REFR_START:
		bind->refreshing = true;
		break;
	case LV_EVENT_REFR_READY:
		bind->refreshing = false;
		break;
	case LV_EVENT_DELETE:
		bind->disp       = NULL;
		bind->refreshing = false;
		break;
	default:
		break;
	}
}

/* Find the link that points at @p display's attachment, or NULL.  The one made
 * for the slot's current generation wins.  An older one is the leftover of a
 * handle that was closed before it was detached and whose slot was then reused;
 * it is returned only when the current generation has no attachment. */
static struct lvgl_binding **_find_binding(alp_display_t *display)
{
	uint32_t              epoch = alp_display_slot_epoch(display);
	struct lvgl_binding **stale = NULL;

	for (struct lvgl_binding **link = &_bindings; *link != NULL; link = &(*link)->next) {
		if ((*link)->display != display) {
			continue;
		}
		if ((*link)->epoch == epoch) {
			return link;
		}
		if (stale == NULL) {
			stale = link;
		}
	}
	return stale;
}

alp_status_t alp_gui_lvgl_attach(alp_display_t *display)
{
	if (display == NULL) return ALP_ERR_INVAL;

	alp_display_caps_t caps;
	alp_status_t       rc = alp_display_get_caps(display, &caps);
	if (rc != ALP_OK) {
		return rc;
	}

	lv_color_format_t lv_fmt;
	size_t            bytes_per_pixel;
	if (!_map_pixfmt(caps.format, &lv_fmt, &bytes_per_pixel)) {
		return ALP_ERR_NOSUPPORT;
	}

	lv_display_t *disp = lv_display_create(caps.width, caps.height);
	if (disp == NULL) {
		return ALP_ERR_NOMEM;
	}

	lv_display_set_color_format(disp, lv_fmt);

	/* Clamp to the panel height: a display shorter than the configured
	 * line count would otherwise over-allocate for no benefit. */
	uint16_t lines = (uint16_t)CONFIG_ALP_GUI_LVGL_BUF_LINES;
	if (lines > caps.height) {
		lines = caps.height;
	}
	size_t buf_size = (size_t)caps.width * lines * bytes_per_pixel;

	void *buf = malloc(buf_size);
	if (buf == NULL) {
		lv_display_delete(disp);
		return ALP_ERR_NOMEM;
	}

	/* LVGL keeps this pointer for as long as the lv_display_t exists.
	 * alp_gui_lvgl_detach() frees it, after deleting the display. */
	lv_display_set_buffers(disp, buf, NULL, buf_size, LV_DISPLAY_RENDER_MODE_PARTIAL);

	/* Bind the display together with its CURRENT slot generation, so
	 * _flush_cb can tell "still my display" from "my slot, someone else's
	 * display" (issue #1698). */
	struct lvgl_binding *bind = (struct lvgl_binding *)malloc(sizeof(*bind));
	if (bind == NULL) {
		lv_display_delete(disp);
		free(buf);
		return ALP_ERR_NOMEM;
	}
	bind->display    = display;
	bind->epoch      = alp_display_slot_epoch(display);
	bind->disp       = disp;
	bind->buf        = buf;
	bind->refreshing = false;

	/* Without this callback detach could not tell a running refresh or an
	 * already deleted display, so an attachment that failed to register it
	 * must not exist.  Compare the count: lv_display_add_event_cb() returns
	 * void up to LVGL v9.5. */
	uint32_t events = lv_display_get_event_count(disp);
	lv_display_add_event_cb(disp, _display_event_cb, LV_EVENT_ALL, bind);
	if (lv_display_get_event_count(disp) == events) {
		lv_display_delete(disp);
		free(buf);
		free(bind);
		return ALP_ERR_NOMEM;
	}

	lv_display_set_user_data(disp, bind);
	lv_display_set_flush_cb(disp, _flush_cb);

	bind->next = _bindings;
	_bindings  = bind;

	return ALP_OK;
}

alp_status_t alp_gui_lvgl_detach(alp_display_t *display)
{
	if (display == NULL) return ALP_ERR_INVAL;

	struct lvgl_binding **link = _find_binding(display);
	if (link == NULL) {
		return ALP_ERR_NOT_READY;
	}

	struct lvgl_binding *bind = *link;
	if (bind->refreshing) {
		/* Called from inside LVGL's refresh of this display, for example
		 * from a draw event or from the display backend's blit.  LVGL
		 * still uses the display and `buf` when this call returns. */
		return ALP_ERR_BUSY;
	}

	/* Unlink first: deleting the display runs the application's
	 * LV_EVENT_DELETE handlers, and one of them may call attach or detach. */
	*link = bind->next;

	/* Then the display, which still refers to the other two, then those. */
	if (bind->disp != NULL) {
		lv_display_delete(bind->disp);
	}
	free(bind->buf);
	free(bind);

	return ALP_OK;
}

#else /* !ALP_HAS_LVGL */

alp_status_t alp_gui_lvgl_attach(alp_display_t *display)
{
	if (display == NULL) return ALP_ERR_INVAL;

	/* No build wires the real LVGL hand-off in -- ALP_HAS_LVGL is unset
     * (see <alp/gui.h>). Degrade to NOSUPPORT rather than claim a
     * binding that doesn't exist. */
	return ALP_ERR_NOSUPPORT;
}

alp_status_t alp_gui_lvgl_detach(alp_display_t *display)
{
	if (display == NULL) return ALP_ERR_INVAL;

	/* Same degrade as attach: without LVGL nothing was ever attached. */
	return ALP_ERR_NOSUPPORT;
}

#endif /* ALP_HAS_LVGL */
