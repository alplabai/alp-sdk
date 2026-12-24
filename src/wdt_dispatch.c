/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * WDT class dispatcher.  Owns the public alp_wdt_* surface and
 * routes through the .alp_backends_wdt registry.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <alp/backend.h>
#include <alp/cap_instance.h>
#include <alp/peripheral.h>
#include <alp/soc_caps.h>
#include <alp/wdt.h>

#include "alp_slot_claim.h"
#include "backends/wdt/wdt_ops.h"

ALP_BACKEND_DEFINE_CLASS(wdt);
/* Pull the wdt registry section into a static-archive link (#368). */
ALP_BACKEND_ANCHOR(wdt);

#include "alp_z_last_error.h"

/* The pool is indexed by wdt_id: one slot per watchdog INSTANCE, not
 * one per caller.  The watchdog is the class where a second handle on
 * the same instance is itself the defect: before #1637, the backend
 * close path disabled the whole DEVICE rather than the handle's
 * channel (src/backends/wdt/zephyr_drv.c z_close used to call
 * wdt_disable(dev) with the error (void)-cast away), so two
 * subsystems each holding ALP_E1M_WDT0 meant the first one to close
 * silently removed the other's protection, with no error on any path.
 * z_close() no longer calls wdt_disable(dev) at all -- see its own
 * comment for what closing does and does not disarm now -- so it is
 * indexing by id, below, that actually prevents this class of defect:
 * making the existing atomic slot claim BE the exclusivity check, one
 * compare-exchange, no scan of the pool, and no TOCTOU window between
 * "is this instance taken?" and "take it".  Issue #1637.
 *
 * The pool size is therefore also the portable instance bound, which
 * is exactly what the public surface names -- ALP_E1M_WDT0..1 /
 * ALP_E1M_X_WDT0..1 are 0u and 1u (include/alp/e1m_pinout.h:165-166,
 * include/alp/e1m_x_pinout.h:194-195). */
#ifndef CONFIG_ALP_SDK_MAX_WDT_HANDLES
#define CONFIG_ALP_SDK_MAX_WDT_HANDLES 2
#endif

/* One claim flag per instance, but two handles that take turns.  on_expire can
 * close and reopen while the interrupted thread is about to enter a call with
 * the old pointer.  That pointer then names the handle that is not open, so the
 * call cannot disable or close the new one.  A second reopen before that thread
 * goes on would bring the old pointer back to life (#3285). */
static struct {
	struct alp_wdt handle[2];
	uint8_t        turn; /* the handle for the next open; only the claimer touches it */
	bool           in_use;
} _pool[CONFIG_ALP_SDK_MAX_WDT_HANDLES];

/* Claim the slot belonging to @p wdt_id.  Caller has already bounded
 * wdt_id against the pool.  NULL means the instance is already open. */
static struct alp_wdt *_alloc(uint32_t wdt_id)
{
	/* Atomic claim: only the winner of the flag flip may touch the
	 * slot's other fields.  Issue #629. */
	if (!alp_slot_try_claim(&_pool[wdt_id].in_use)) {
		return NULL;
	}
	struct alp_wdt *h = &_pool[wdt_id].handle[_pool[wdt_id].turn];

	/* Not lifecycle, which is LC_UNOPENED already, and not active_ops. */
	memset(h, 0, offsetof(struct alp_wdt, lifecycle));
	h->state.wdt_id = wdt_id;
	return h;
}

static void _free(struct alp_wdt *h)
{
	alp_slot_release(&_pool[h->state.wdt_id].in_use);
}

alp_wdt_t *alp_wdt_open(const alp_wdt_config_t *cfg)
{
	alp_z_clear_last_error();
	if (cfg == NULL || cfg->timeout_ms == 0u ||
	    cfg->wdt_id >= (uint32_t)CONFIG_ALP_SDK_MAX_WDT_HANDLES ||
	    (cfg->on_timeout == ALP_WDT_INTERRUPT_ONLY && cfg->on_expire == NULL) ||
	    cfg->window_min_ms >= cfg->timeout_ms ||
	    (cfg->flags & ~(ALP_WDT_PAUSE_IN_SLEEP | ALP_WDT_PAUSE_HALTED_BY_DEBUG)) != 0u) {
		/* The last arm rejects an INTERRUPT_ONLY request with no way to
		 * observe the interrupt -- that combination neither resets the
		 * SoC nor notifies anyone, which is strictly worse than not
		 * offering the mode at all (#1637). */
		alp_z_set_last_error(ALP_ERR_INVAL);
		return NULL;
	}
	const alp_backend_t *be = alp_backend_select("wdt", ALP_SOC_REF_STR);
	if (be == NULL) {
		alp_z_set_last_error(ALP_ERR_NOT_PRESENT_ON_THIS_SOC);
		return NULL;
	}
	const alp_wdt_ops_t *ops = (const alp_wdt_ops_t *)be->ops;
	if (ops == NULL || ops->open == NULL) {
		alp_z_set_last_error(ALP_ERR_NOT_IMPLEMENTED);
		return NULL;
	}
	struct alp_wdt *h = _alloc(cfg->wdt_id);
	if (h == NULL) {
		/* The instance already has an owner.  Not NOMEM: the pool is
		 * indexed by wdt_id, so a failed claim is always "this
		 * watchdog is taken", never "no free slots". */
		alp_z_set_last_error(ALP_ERR_BUSY);
		return NULL;
	}
	h->backend              = be;
	h->state.ops            = ops;
	alp_capabilities_t caps = { .flags = be->base_caps, .class_flags = be->base_class_flags };
	if (be->probe != NULL) {
		uint32_t refined = caps.flags;
		(void)be->probe(cfg->wdt_id, &refined);
		caps.flags = refined;
	}
	alp_status_t rc = ops->open(cfg, &h->state, &caps);
	if (rc != ALP_OK) {
		_free(h);
		alp_z_set_last_error(rc);
		return NULL;
	}
	h->cached_caps = caps;
	/* Only here: a failed open has given nobody a pointer that works. */
	_pool[cfg->wdt_id].turn ^= 1u;
	alp_lifecycle_set(&h->lifecycle, ALP_HANDLE_LC_OPEN);
	return h;
}

static void _teardown(struct alp_wdt *h)
{
	if (h->state.ops != NULL && h->state.ops->close != NULL) {
		h->state.ops->close(&h->state);
	}
	alp_lifecycle_set(&h->lifecycle, ALP_HANDLE_LC_UNOPENED);
	_free(h);
}

/* on_expire may close the handle, and its interrupt may have hit a call on that
 * handle.  The close then waits for nobody; the last call to leave finishes it
 * here.  A refused call counts too: the closer may have seen its count (#3285). */
static void _finish_marked_close(struct alp_wdt *h)
{
	if (alp_handle_take_marked_close(&h->active_ops)) {
		_teardown(h);
	}
}

static bool _enter(struct alp_wdt *h)
{
	if (h == NULL) {
		return false;
	}
	if (alp_handle_op_enter(&h->lifecycle, &h->active_ops)) {
		return true;
	}
	_finish_marked_close(h);
	return false;
}

static void _leave(struct alp_wdt *h)
{
	alp_handle_op_leave(&h->active_ops);
	_finish_marked_close(h);
}

alp_status_t alp_wdt_feed(alp_wdt_t *h)
{
	if (!_enter(h)) {
		return ALP_ERR_NOT_READY;
	}
	alp_status_t rc;
	if (h->state.ops->feed == NULL) {
		rc = ALP_ERR_NOSUPPORT;
	} else {
		rc = h->state.ops->feed(&h->state);
	}
	_leave(h);
	return rc;
}

alp_status_t alp_wdt_disable(alp_wdt_t *h)
{
	if (!_enter(h)) {
		return ALP_ERR_NOT_READY;
	}
	alp_status_t rc;
	if (h->state.ops->disable == NULL) {
		rc = ALP_ERR_NOSUPPORT;
	} else {
		rc = h->state.ops->disable(&h->state);
	}
	_leave(h);
	return rc;
}

void alp_wdt_close(alp_wdt_t *h)
{
	if (h == NULL) {
		return;
	}
	/* CAS OPEN->CLOSING, then in a thread wait until every op that entered
	 * before the CAS has left -- so teardown never races an in-flight op
	 * (#629).  In an interrupt it does not wait: the last such op calls
	 * _finish_marked_close() (#3285).  Idempotent: a second/never-opened
	 * close no-ops. */
	if (alp_handle_begin_close_any_context(&h->lifecycle, &h->active_ops)) {
		_teardown(h);
	}
}

const alp_capabilities_t *alp_wdt_capabilities(const alp_wdt_t *h)
{
	return (h != NULL) ? &h->cached_caps : NULL;
}
