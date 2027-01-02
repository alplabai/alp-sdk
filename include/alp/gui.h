/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file gui.h
 * @brief Alp SDK GUI library — LVGL re-export with ALP defaults.
 *
 * This header pulls in upstream LVGL (when ALP_HAS_LVGL is set by the
 * build) and exposes ALP-specific helpers for binding LVGL to
 * alp_display_t and alp_input_*.  No custom widgets ship.
 *
 * Including <alp/gui.h> requires the LVGL package to be on the
 * include path; this is a build option, not bundled source.  On
 * Zephyr, set CONFIG_LVGL=y -- CONFIG_ALP_SDK_HAS_LVGL then defaults
 * on and the build defines ALP_HAS_LVGL automatically (see
 * zephyr/kconfigs/hw-info.kconfig); on plain-CMake / Yocto builds set
 * -DALP_HAS_LVGL=ON and supply the LVGL include path yourself.
 *

 * @par ABI status: [ABI-STABLE]
 *      v0.2 LVGL re-export shim.
 *      See docs/abi-markers.md for the convention.
 */

#ifndef ALP_GUI_H
#define ALP_GUI_H

#include "alp/display.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifdef ALP_HAS_LVGL
/* The upstream LVGL umbrella header.  Configured via lv_conf.h
 * shipped under cmake/ — see docs/architecture.md. */
#include "lvgl.h"
#endif

/**
 * @brief Bind an alp_display_t to LVGL's display driver.
 *
 * Allocates an lv_display_t (LVGL v9) sized to @p display's reported
 * geometry, wires its flush callback to @ref alp_display_blit, and
 * allocates a partial-refresh draw buffer (height set by
 * CONFIG_ALP_GUI_LVGL_BUF_LINES on Zephyr, default 16 lines elsewhere).
 * Call @c lv_init() once before attaching any display.
 *
 * The allocations stay until @ref alp_gui_lvgl_detach releases them.
 * @ref alp_display_close does not release them.
 *
 * LVGL is not thread-safe: call this from the thread that runs
 * @c lv_timer_handler(), or while holding the LVGL lock.
 *
 * @param[in] display  Open handle from @ref alp_display_open.
 *                     Must be non-NULL.
 *
 * @return ALP_OK / ALP_ERR_INVAL (NULL display) /
 *         ALP_ERR_NOSUPPORT (build not compiled with ALP_HAS_LVGL, or
 *         @p display's pixel format has no LVGL v9 equivalent) /
 *         ALP_ERR_NOMEM (LVGL or the draw buffer could not allocate
 *         memory) / any error @ref alp_display_get_caps propagates.
 */
alp_status_t alp_gui_lvgl_attach(alp_display_t *display);

/**
 * @brief Undo @ref alp_gui_lvgl_attach.
 *
 * Deletes the lv_display_t that attach created, then frees its draw
 * buffer and the binding.  Deleting the lv_display_t also deletes every
 * screen and widget on it, so do not use those objects afterwards.
 * @p display itself stays open.
 *
 * @par Order with alp_display_close()
 *      Detach first, then close.  Closing first is also safe: LVGL's
 *      frames are dropped from then on, and the closed handle is still
 *      accepted here to release the memory.  Do it before the next
 *      @ref alp_display_open, which may return the same pointer for a
 *      different display.  If both the old and the new display were
 *      attached under one pointer, this call releases the new one, and a
 *      second call releases the old one.
 *
 * @par While a refresh or flush is running
 *      LVGL is not thread-safe: call this from the thread that runs
 *      @c lv_timer_handler(), or while holding the LVGL lock.  A flush on
 *      another thread has then finished before this call starts.  A call
 *      made from inside the refresh of this display (a draw event, or the
 *      display backend's blit) changes nothing and returns ALP_ERR_BUSY;
 *      call again after the refresh.
 *
 * One call releases one attachment.  If the same open display was
 * attached more than once, the newest attachment goes first.  An
 * lv_display_t that is already gone (@c lv_deinit() or
 * @c lv_display_delete()) is not deleted again; only the memory is freed.
 *
 * @code
 * alp_gui_lvgl_attach(display);
 * // ... run the user interface ...
 * alp_gui_lvgl_detach(display);
 * alp_display_close(display);
 * @endcode
 *
 * @param[in] display  The handle that was passed to
 *                     @ref alp_gui_lvgl_attach.  Must be non-NULL.
 *
 * @return ALP_OK / ALP_ERR_INVAL (NULL display) /
 *         ALP_ERR_NOT_READY (@p display is not attached) /
 *         ALP_ERR_BUSY (called from inside a refresh of this display) /
 *         ALP_ERR_NOSUPPORT (build not compiled with ALP_HAS_LVGL).
 */
alp_status_t alp_gui_lvgl_detach(alp_display_t *display);

#ifdef __cplusplus
}
#endif

#endif /* ALP_GUI_H */
