/* SPDX-License-Identifier: Apache-2.0
 *
 * ZTESTs for alp_gui_lvgl_attach() -- the <alp/gui.h> LVGL v9 bridge
 * (issue #23).  Two twister scenarios, split at compile time:
 *
 *   - alp_sdk.gui.lvgl_attach            -- CONFIG_LVGL=y.  Registers a
 *     local priority-255 test-double display backend (the
 *     ALP_BACKEND_REGISTER test-double convention documented on
 *     <alp/backend.h>, precedented by tests/zephyr/security_fallback/'s
 *     fake_hw/fake_sw) and proves the real flush_cb path reaches
 *     alp_display_blit() once LVGL renders a frame.  Also proves the
 *     unsupported-pixel-format (MONO_VLSB) rejection, and that
 *     alp_gui_lvgl_detach() releases everything attach allocated
 *     (issue #3251).
 *   - alp_sdk.gui.lvgl_attach_nosupport  -- CONFIG_LVGL=n.  Confirms the
 *     guard-clause degrade (NOSUPPORT) still holds when no build wires
 *     LVGL in.
 *
 * NULL-rejection (ALP_ERR_INVAL) is common to both: attach and detach
 * check it before ever branching on ALP_HAS_LVGL.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/ztest.h>

#include <alp/display.h>
#include <alp/gui.h>
#include <alp/peripheral.h>

#ifdef CONFIG_LVGL
#include <lvgl.h>

/* Runs once, before every test: LVGL must be initialised before the first
 * lv_display_create(), whichever test runs first. */
static void *suite_setup(void)
{
	lv_init();
	return NULL;
}
#else
#define suite_setup NULL
#endif

ZTEST_SUITE(alp_gui_lvgl, NULL, suite_setup, NULL, NULL, NULL);

ZTEST(alp_gui_lvgl, test_attach_null_rejected)
{
	zassert_equal(alp_gui_lvgl_attach(NULL), ALP_ERR_INVAL);
}

ZTEST(alp_gui_lvgl, test_detach_null_rejected)
{
	zassert_equal(alp_gui_lvgl_detach(NULL), ALP_ERR_INVAL);
}

#ifdef CONFIG_LVGL

#include <malloc.h>

#include <zephyr/sys/mem_stats.h>

#include <lvgl_mem.h>

#include <alp/backend.h>
#include <alp/cap_instance.h>

#include "../../../../src/backends/display/display_ops.h"

/* ---------------------------------------------------------------------
 * Local priority-255 test-double display backend -- outranks every real
 * backend (see the priority note on ALP_BACKEND_REGISTER in
 * <alp/backend.h>).  display_id 0 reports a small RGB565 panel and
 * counts blits, so the test can prove the LVGL flush_cb path actually
 * reaches alp_display_blit() without any real/emulated display
 * controller; display_id 1 reports MONO_VLSB, to exercise
 * alp_gui_lvgl_attach()'s unsupported-format rejection.
 * --------------------------------------------------------------------- */

#define TD_WIDTH  32
#define TD_HEIGHT 16

static uint32_t g_blit_count;
static uint16_t g_last_w;
static uint16_t g_last_h;

/* When set, td_blit() calls alp_gui_lvgl_detach() on it once, from inside
 * LVGL's flush, and stores the result. */
static alp_display_t *g_detach_in_blit;
static alp_status_t   g_detach_in_blit_rc;

static alp_status_t td_open(const alp_display_config_t  *cfg,
                            alp_display_backend_state_t *st,
                            alp_capabilities_t          *caps_out)
{
	(void)cfg;
	(void)caps_out;
	st->be_data = NULL;
	return ALP_OK;
}

static alp_status_t td_get_caps(alp_display_backend_state_t *st, alp_display_caps_t *out)
{
	out->width  = TD_WIDTH;
	out->height = TD_HEIGHT;
	out->format = (st->display_id == 1) ? ALP_PIXFMT_MONO_VLSB : ALP_PIXFMT_RGB565;
	return ALP_OK;
}

static alp_status_t td_blit(alp_display_backend_state_t *st,
                            uint16_t                     x,
                            uint16_t                     y,
                            uint16_t                     w,
                            uint16_t                     h,
                            const void                  *pixels)
{
	(void)st;
	(void)x;
	(void)y;
	(void)pixels;
	g_blit_count++;
	g_last_w = w;
	g_last_h = h;
	if (g_detach_in_blit != NULL) {
		alp_display_t *d = g_detach_in_blit;

		g_detach_in_blit    = NULL;
		g_detach_in_blit_rc = alp_gui_lvgl_detach(d);
	}
	return ALP_OK;
}

static alp_status_t td_clear(alp_display_backend_state_t *st)
{
	(void)st;
	return ALP_OK;
}

static void td_close(alp_display_backend_state_t *st)
{
	(void)st;
}

static const alp_display_ops_t _td_ops = {
	.open     = td_open,
	.get_caps = td_get_caps,
	.blit     = td_blit,
	.clear    = td_clear,
	.close    = td_close,
};

ALP_BACKEND_REGISTER(display,
                     alp_gui_lvgl_test,
                     {
                         .silicon_ref = "*",
                         .vendor      = "alp_gui_test",
                         .base_caps   = 0u,
                         .priority    = 255,
                         .ops         = &_td_ops,
                         .probe       = NULL,
                     });

ZTEST(alp_gui_lvgl, test_attach_ok_and_flush_reaches_blit)
{
	g_blit_count = 0;
	g_last_w     = 0;
	g_last_h     = 0;

	const alp_display_config_t cfg = { .display_id = 0 };
	alp_display_t             *d   = alp_display_open(&cfg);
	zassert_not_null(d, "open failed: last_error=%d", alp_last_error());

	zassert_equal(alp_gui_lvgl_attach(d), ALP_OK);

	lv_obj_t *label = lv_label_create(lv_screen_active());
	lv_label_set_text(label, "alp");

	/* Force a synchronous render + flush cycle -- lv_refr_now() drives
	 * the dirty area straight through to our flush_cb. */
	lv_refr_now(NULL);

	zassert_true(g_blit_count > 0, "flush_cb never reached alp_display_blit");
	zassert_true(g_last_w > 0 && g_last_h > 0, "flush rect had zero area");

	zassert_equal(alp_gui_lvgl_detach(d), ALP_OK);
	alp_display_close(d);
}

/* ---------------------------------------------------------------------
 * alp_gui_lvgl_detach() (issue #3251)
 * --------------------------------------------------------------------- */

/* attach takes the draw buffer and the binding from malloc(), and the
 * lv_display_t from LVGL's own pool, so both heaps are measured. */
#define DETACH_CYCLES 500
#define WARMUP_CYCLES 10 /* one-time caches of LVGL and the libc fill up here */

static size_t lvgl_heap_used(void)
{
	struct sys_memory_stats stats;

	lvgl_heap_stats(&stats);
	return stats.allocated_bytes;
}

/* This suite only runs on native_sim, where malloc() is the host's glibc. */
static size_t malloc_heap_used(void)
{
	return mallinfo2().uordblks;
}

static alp_display_t *open_panel(void)
{
	const alp_display_config_t cfg = { .display_id = 0 };

	return alp_display_open(&cfg);
}

ZTEST(alp_gui_lvgl, test_detach_releases_every_allocation)
{
	size_t lvgl_before   = 0;
	size_t malloc_before = 0;

	for (int i = 0; i < DETACH_CYCLES; i++) {
		if (i == WARMUP_CYCLES) {
			lvgl_before   = lvgl_heap_used();
			malloc_before = malloc_heap_used();
		}

		alp_display_t *d = open_panel();

		zassert_not_null(d, "cycle %d: open failed", i);
		zassert_equal(alp_gui_lvgl_attach(d), ALP_OK, "cycle %d: attach failed", i);
		zassert_not_null(lv_label_create(lv_screen_active()));
		lv_refr_now(NULL);
		zassert_equal(alp_gui_lvgl_detach(d), ALP_OK, "cycle %d: detach failed", i);
		alp_display_close(d);
	}
	zassert_equal(lvgl_heap_used(), lvgl_before, "LVGL's pool lost memory");
	zassert_true(malloc_heap_used() <= malloc_before,
	             "malloc() heap grew by %zu bytes",
	             malloc_heap_used() - malloc_before);
	zassert_is_null(lv_display_get_next(NULL), "an lv_display_t was left behind");
}

ZTEST(alp_gui_lvgl, test_detach_after_close)
{
	for (int i = 0; i < DETACH_CYCLES; i++) {
		alp_display_t *d = open_panel();

		zassert_not_null(d, "cycle %d: open failed", i);
		zassert_equal(alp_gui_lvgl_attach(d), ALP_OK, "cycle %d: attach failed", i);
		alp_display_close(d);

		/* A refresh between close and detach must not reach the panel. */
		g_blit_count = 0;
		lv_refr_now(NULL);
		zassert_equal(g_blit_count, 0, "a closed display was drawn on");

		zassert_equal(alp_gui_lvgl_detach(d), ALP_OK, "cycle %d: detach failed", i);
	}
	zassert_is_null(lv_display_get_next(NULL), "an lv_display_t was left behind");
}

ZTEST(alp_gui_lvgl, test_detach_without_attach_is_not_ready)
{
	alp_display_t *d = open_panel();
	zassert_not_null(d);

	zassert_equal(alp_gui_lvgl_detach(d), ALP_ERR_NOT_READY);

	/* A second detach finds nothing to release, and attach works again. */
	zassert_equal(alp_gui_lvgl_attach(d), ALP_OK);
	zassert_equal(alp_gui_lvgl_detach(d), ALP_OK);
	zassert_equal(alp_gui_lvgl_detach(d), ALP_ERR_NOT_READY);
	zassert_equal(alp_gui_lvgl_attach(d), ALP_OK);
	zassert_equal(alp_gui_lvgl_detach(d), ALP_OK);

	alp_display_close(d);
}

ZTEST(alp_gui_lvgl, test_detach_during_flush_is_busy)
{
	alp_display_t *d = open_panel();
	zassert_not_null(d);
	zassert_equal(alp_gui_lvgl_attach(d), ALP_OK);

	g_detach_in_blit_rc = ALP_OK;
	g_detach_in_blit    = d;
	lv_refr_now(NULL);

	zassert_is_null(g_detach_in_blit, "no flush ran");
	zassert_equal(g_detach_in_blit_rc, ALP_ERR_BUSY);

	/* The refused call changed nothing: the display still draws ... */
	g_blit_count = 0;
	lv_obj_invalidate(lv_screen_active());
	lv_refr_now(NULL);
	zassert_true(g_blit_count > 0, "the attachment was damaged");

	/* ... and a detach outside the refresh succeeds. */
	zassert_equal(alp_gui_lvgl_detach(d), ALP_OK);
	alp_display_close(d);
}

ZTEST(alp_gui_lvgl, test_detach_prefers_current_owner_of_a_reused_slot)
{
	/* Close without detach, then reopen: the pool hands out the same
	 * pointer for a different display. */
	alp_display_t *old = open_panel();
	zassert_not_null(old);
	zassert_equal(alp_gui_lvgl_attach(old), ALP_OK);
	lv_display_t *old_lv = lv_display_get_next(NULL);
	alp_display_close(old);

	alp_display_t *d = open_panel();
	zassert_equal_ptr(d, old, "this test needs the slot to be reused");
	zassert_equal(alp_gui_lvgl_attach(d), ALP_OK);

	/* First the attachment of the open display, then the leftover. */
	zassert_equal(alp_gui_lvgl_detach(d), ALP_OK);
	zassert_equal_ptr(lv_display_get_next(NULL), old_lv, "the wrong attachment was released");
	zassert_equal(alp_gui_lvgl_detach(d), ALP_OK);
	zassert_is_null(lv_display_get_next(NULL));
	zassert_equal(alp_gui_lvgl_detach(d), ALP_ERR_NOT_READY);

	alp_display_close(d);
}

ZTEST(alp_gui_lvgl, test_detach_after_lvgl_deleted_the_display)
{
	alp_display_t *d = open_panel();
	zassert_not_null(d);
	zassert_equal(alp_gui_lvgl_attach(d), ALP_OK);

	lv_display_delete(lv_display_get_next(NULL));

	/* The lv_display_t is gone; only the memory is left to free. */
	zassert_equal(alp_gui_lvgl_detach(d), ALP_OK);
	zassert_equal(alp_gui_lvgl_detach(d), ALP_ERR_NOT_READY);

	alp_display_close(d);
}

ZTEST(alp_gui_lvgl, test_attach_rejects_unsupported_pixfmt)
{
	/* display_id 1 -> the test double reports MONO_VLSB, which has no
	 * LVGL v9 equivalent (see src/gui_lvgl.c's _map_pixfmt comment). */
	const alp_display_config_t cfg = { .display_id = 1 };
	alp_display_t             *d   = alp_display_open(&cfg);
	zassert_not_null(d, "open failed: last_error=%d", alp_last_error());

	zassert_equal(alp_gui_lvgl_attach(d), ALP_ERR_NOSUPPORT);

	alp_display_close(d);
}

#else /* !CONFIG_LVGL */

ZTEST(alp_gui_lvgl, test_attach_degrades_to_nosupport_without_lvgl)
{
	/* The guard clause (src/gui_lvgl.c's #else body) never dereferences
	 * a non-NULL display -- it only branches on NULL vs not -- so a
	 * fake handle exercises the contract without needing a real open().
	 * (The test-double backend above is compiled out in this
	 * CONFIG_LVGL=n build, and zephyr_drv/zephyr_stub's own open()
	 * paths don't hand back a usable handle here either, so a fake
	 * handle is the simplest correct fixture.)  Mirrors
	 * tests/zephyr/chips/src/test_core_surfaces.c's identical
	 * guard-clause test. */
	alp_display_t *fake_handle = (alp_display_t *)0x1;
	zassert_equal(alp_gui_lvgl_attach(fake_handle), ALP_ERR_NOSUPPORT);
	zassert_equal(alp_gui_lvgl_detach(fake_handle), ALP_ERR_NOSUPPORT);
}

#endif /* CONFIG_LVGL */
