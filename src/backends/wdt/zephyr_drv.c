/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Portable Zephyr wdt_* driver-class backend.  Used on every SoC
 * the SDK ships unless a vendor-specific backend registers a more
 * specific match.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/arch/cpu.h>
#include <zephyr/drivers/watchdog.h>
#include <zephyr/irq.h>
#include <zephyr/sys/sys_io.h>
#include <zephyr/sys/util.h>
#if defined(CONFIG_WDOG_CMSDK_APB)
#include <zephyr/arch/arm/nmi.h>
#endif

#include <alp/backend.h>
#include <alp/cap_instance.h>
#include <alp/peripheral.h>
#include <alp/soc_caps.h>
#include <alp/wdt.h>

#include "alp_errno.h"
#include "alp_slot_claim.h"
#include "wdt_ops.h"

#if defined(CONFIG_ALP_SDK_ALIF_SE_SOC_RESET)
#include "reset_mark.h"
#include "se_soc_reset.h"
#endif

#define ALP_WDT_DEV_OR_NULL(idx) \
	COND_CODE_1(DT_NODE_HAS_STATUS(DT_ALIAS(_CONCAT(alp_wdt, idx)), okay), \
	            (DEVICE_DT_GET(DT_ALIAS(_CONCAT(alp_wdt, idx)))), \
	            (NULL))

static const struct device *const _devs[] = {
	ALP_WDT_DEV_OR_NULL(0),
	ALP_WDT_DEV_OR_NULL(1),
};

/* Everything below is kept per wdt_id.  Two of them on one device would disable
 * each other's watchdog and take each other's callbacks. */
#define ALP_WDT_BOTH_EXIST \
	UTIL_AND(DT_NODE_EXISTS(DT_ALIAS(alp_wdt0)), DT_NODE_EXISTS(DT_ALIAS(alp_wdt1)))
#define ALP_WDT_SAME_NODE \
	COND_CODE_1(ALP_WDT_BOTH_EXIST, (DT_SAME_NODE(DT_ALIAS(alp_wdt0), DT_ALIAS(alp_wdt1))), (0))
BUILD_ASSERT(!ALP_WDT_SAME_NODE, "alp-wdt0 and alp-wdt1 point to the same watchdog");

/* What the wdt API cannot be asked at run time: how the driver behind each
 * alias treats a failed wdt_setup(), an option or a window.  A driver not
 * named here keeps the timeout after a failure and itself refuses an option,
 * a window or a timeout it cannot do.
 *
 * The CMSDK driver (wdt_cmsdk_apb, the E1M-AEN watchdog) refuses none of
 * them.  In Zephyr v4.5.0 it:
 *   - ignores a window and both options (#3271);
 *   - ignores the reset flags: the hardware always raises an NMI at the first
 *     expiry and requests a reset at the second.  On the M55-HE that request
 *     reset nothing (M55-HP: not confirmed), and a core that is reset alone does
 *     not start again, so RESET_CPU is refused.  RESET_SOC restarts the chip
 *     through the Secure Enclave, see _restart_chip(), but only with
 *     CONFIG_ALP_SDK_ALIF_SE_SOC_RESET; without it, it is accepted and a missed
 *     deadline keeps the core in the NMI (#3273).  The hardware's request also
 *     stops the counter for good, so INTERRUPT_ONLY switches it off, see
 *     _reset_request_off();
 *   - never clears the NMI.  Without a wdt_feed() in the callback the core
 *     enters the handler again and again (#3273);
 *   - computes timeout_ms * clock_khz in 32 bits, so a long timeout wraps
 *     around to a short one (#3273). */
#define ALP_WDT_HAS_COMPAT(idx, compat) DT_NODE_HAS_COMPAT(DT_ALIAS(_CONCAT(alp_wdt, idx)), compat)

/* The kHz value is rounded down first, exactly as the driver does it. */
#define ALP_WDT_CMSDK_MAX_MS(idx) \
	(UINT32_MAX / \
	 (DT_PROP_BY_PHANDLE(DT_ALIAS(_CONCAT(alp_wdt, idx)), clocks, clock_frequency) / 1000u))

/* The registers of that watchdog the backend uses itself, and only where the
 * driver has no call for it.  Everything else stays with the driver. */
#define CMSDK_CTRL        0x08u
#define CMSDK_CTRL_INTEN  BIT(0) /* counter and interrupt on; without BIT(1), no reset request */
#define CMSDK_MASKINTSTAT 0x14u  /* the status the driver's ISR checks */

#define ALP_WDT_IS_CMSDK(idx) \
	DT_NODE_HAS_COMPAT_STATUS(DT_ALIAS(_CONCAT(alp_wdt, idx)), arm_cmsdk_watchdog, okay)

BUILD_ASSERT(!(ALP_WDT_IS_CMSDK(0) || ALP_WDT_IS_CMSDK(1)) || IS_ENABLED(CONFIG_WDOG_CMSDK_APB),
             "alp-wdt0/1 is an arm,cmsdk-watchdog: this backend relies on Zephyr's "
             "wdt_cmsdk_apb driver for it, so set CONFIG_RUNTIME_NMI=y");

#define ALP_WDT_TRAITS(idx) \
	{ \
		/* The SDK's RZ/V2N driver drops the timeout when setup fails. */ \
		.setup_failure_frees = ALP_WDT_HAS_COMPAT(idx, renesas_rzv_wdt), \
		.ignores_window      = ALP_WDT_HAS_COMPAT(idx, arm_cmsdk_watchdog), \
		.no_cpu_reset        = ALP_WDT_HAS_COMPAT(idx, arm_cmsdk_watchdog), \
		.cmsdk_base          = COND_CODE_1( \
		    ALP_WDT_IS_CMSDK(idx), (DT_REG_ADDR(DT_ALIAS(_CONCAT(alp_wdt, idx)))), (0u)), \
		.max_timeout_ms = COND_CODE_1(ALP_WDT_HAS_COMPAT(idx, arm_cmsdk_watchdog), \
		                              (ALP_WDT_CMSDK_MAX_MS(idx)), \
		                              (UINT32_MAX)), \
		.refused_opts = \
		    (ALP_WDT_HAS_COMPAT(idx, zephyr_counter_watchdog) || \
		     ALP_WDT_HAS_COMPAT(idx, arm_cmsdk_watchdog)) \
		        ? (WDT_OPT_PAUSE_IN_SLEEP | WDT_OPT_PAUSE_HALTED_BY_DBG) \
		        : (ALP_WDT_HAS_COMPAT(idx, renesas_rzv_wdt) ? WDT_OPT_PAUSE_HALTED_BY_DBG : 0u), \
	}

static const struct {
	bool      setup_failure_frees; /* a failed wdt_setup() removes the timeout */
	bool      ignores_window;      /* window.min is accepted but has no effect */
	bool      no_cpu_reset;        /* WDT_FLAG_RESET_CPU_CORE is accepted but does not work */
	uint8_t   refused_opts;        /* WDT_OPT_* bits wdt_setup() refuses or ignores */
	uint32_t  max_timeout_ms;      /* a longer window.max is accepted but wraps around */
	uintptr_t cmsdk_base;          /* registers of wdt_cmsdk_apb; 0 = another driver, which
	                                * clears its expiry interrupt itself */
} _traits[ARRAY_SIZE(_devs)] = {
	ALP_WDT_TRAITS(0),
	ALP_WDT_TRAITS(1),
};

/* The timeout a failed wdt_setup() left installed, per wdt_id (#3250).
 * Zephyr has no per-channel uninstall, and wdt_disable() before a
 * successful setup is no substitute.  In Zephyr v4.5.0 it:
 *   - is refused and frees nothing: nrfx, renesas_rz (-EFAULT), gd32 and
 *     stm32 (-EPERM);
 *   - stops the counter but frees nothing: wdt_counter;
 *   - switches the watchdog off until the next reset: sam, mcux_cop;
 *   - frees the timeout: cmsdk_apb, mcux_wwdt and others.
 * The return value does not tell these apart, so open() never tries it.
 * It keeps the channel and starts that same one on the next open.  The
 * dispatcher's one-handle-per-wdt_id claim serialises the access. */
static struct {
	bool                   held;
	int                    channel_id;
	struct wdt_timeout_cfg cfg;
} _kept[ARRAY_SIZE(_devs)];

static bool _same_timeout(const struct wdt_timeout_cfg *a, const struct wdt_timeout_cfg *b)
{
	return a->window.min == b->window.min && a->window.max == b->window.max &&
	       a->callback == b->callback && a->flags == b->flags;
}

static alp_status_t _errno_to_alp(int err)
{
	/* Delegates to the shared negative-errno baseline (issue #1638).
	 * BEHAVIOUR CHANGE: this switch had no -EAGAIN and/or no -ETIMEDOUT
	 * arm, so a driver-reported deadline surfaced as ALP_ERR_IO.  Callers
	 * can now receive ALP_ERR_TIMEOUT here, and ALP_ERR_NOT_READY /
	 * ALP_ERR_NOMEM / ALP_ERR_NOSUPPORT for the other arms the switch
	 * lacked.  Every arm it DID carry agreed with the baseline. */
	return alp_status_from_zephyr_errno(err);
}

/* ISR-reachable expiry notification for ALP_WDT_INTERRUPT_ONLY.
 * Zephyr's wdt_callback_t is `void (*)(const struct device *, int
 * channel_id)` -- unlike counter's counter_alarm_cfg.user_data, it
 * carries no cookie of its own, so open() registers (dev, channel_id)
 * -> owner here and the trampoline below scans this small table
 * (bounded by ARRAY_SIZE(_devs), the same bound as wdt_id) (#1637).
 *
 * close() clears its entry before returning, but Zephyr's wdt API has
 * no per-channel uninstall -- a timeout already latched in hardware
 * can still fire after that, same as the counter backend's z_close()
 * comment on #1627 describes for its channel.  The owner==NULL check
 * in the trampoline turns that into a silent no-op instead of touching
 * freed/reused state; it cannot make the interrupt not fire.  On a driver
 * that leaves its interrupt pending, the trampoline clears it first, owner
 * or not: after close() the watchdog keeps running, and an expiry nobody
 * clears would keep the core in the handler for ever (#3273).  Bounding
 * that window needs a bench measurement on real silicon -- needs-
 * silicon, not verifiable from native_sim. */
static struct {
	const struct device *dev;
	int                  channel_id;
	struct alp_wdt      *owner; /* NULL = unregistered; set/cleared with
                                    * release/acquire so the trampoline
                                    * either sees a fully-published owner
                                    * or none at all. */
} _expiry[ARRAY_SIZE(_devs)];

/* Reads of the status register before _clear_expiry() gives up.  One or two are
 * expected; the bound only keeps a broken watchdog from holding the NMI. */
#define ALP_WDT_CLEAR_POLLS 1000u

/* Switch off the reset request that wdt_cmsdk_apb always switches on, whatever
 * the flags say.
 *
 * The watchdog makes that request when a deadline passes with the interrupt
 * still pending, so in an on_expire that runs past two deadlines.  Its counter
 * then stands still, and wdt_feed() does not start it again: the application
 * would run on without a watchdog.  Without the request the counter goes on
 * (both measured on E1M-AEN, #3273).
 *
 * The driver writes this register only in wdt_setup() and wdt_disable(), so one
 * write after each wdt_setup() is enough.  An expiry can come before that one,
 * so _clear_expiry() writes it too. */
static void _reset_request_off(uint32_t wdt_id)
{
	const uintptr_t base = _traits[wdt_id].cmsdk_base;

	if (base != 0u) sys_write32(CMSDK_CTRL_INTEN, base + CMSDK_CTRL);
}

/* Clear the expiry interrupt of wdt_cmsdk_apb; other drivers do it themselves.
 *
 * This runs in an NMI, so it must not lock or log.  wdt_feed() of that driver
 * is safe there: it only writes the interrupt-clear and the load register.
 *
 * The clear has to be complete before the handler returns, or the core enters
 * it again for the same expiry.  Reading the status back until it is 0 proves
 * that the watchdog has cleared, which a barrier would not.  It does not prove
 * that the core's NMI input has dropped too; only the board test can show that
 * (docs/bench/aen-wdt-expiry.md). */
static void _clear_expiry(const struct device *dev, int channel_id)
{
	for (size_t i = 0; i < ARRAY_SIZE(_devs); ++i) {
		if (_devs[i] != dev || _traits[i].cmsdk_base == 0u) continue;
		_reset_request_off(i);
		(void)wdt_feed(dev, channel_id);
		for (uint32_t n = 0; n < ALP_WDT_CLEAR_POLLS; ++n) {
			if (sys_read32(_traits[i].cmsdk_base + CMSDK_MASKINTSTAT) == 0u) break;
		}
		return;
	}
}

/* Set while on_expire runs on a driver that needs _clear_expiry().  A callback
 * that runs longer than the period has the next expiry pending already, and
 * clearing its status would lose that expiry.  Left alone, it is handled as a
 * normal one.  So z_feed() does nothing in a callback.  A disable works there,
 * also in a late one: it means to end that expiry, and _cmsdk_nmi() ignores the
 * NMI that is left over.  So do a close and a reopen, unless the interrupt hit a
 * call on the handle: then the reopen gets ALP_ERR_BUSY (#3285). */
static volatile bool _in_callback[ARRAY_SIZE(_devs)];

static void _expiry_trampoline(const struct device *dev, int channel_id)
{
	/* Before the callback, so that the next period starts here. */
	_clear_expiry(dev, channel_id);
	for (size_t i = 0; i < ARRAY_SIZE(_expiry); ++i) {
		struct alp_wdt *owner =
		    (struct alp_wdt *)__atomic_load_n(&_expiry[i].owner, __ATOMIC_ACQUIRE);
		if (owner == NULL || _expiry[i].dev != dev || _expiry[i].channel_id != channel_id) {
			continue;
		}
		/* Closed, but z_close() still has to wait for a call on the handle.  The
		 * application may already have given up what `user` points to (#3285).
		 * UNOPENED is not closed: it is an expiry during the open. */
		if (alp_lifecycle_get(&owner->lifecycle) == ALP_HANDLE_LC_CLOSING) return;
		if (owner->state.cfg.on_expire != NULL) {
			_in_callback[i] = (_traits[i].cmsdk_base != 0u);
			owner->state.cfg.on_expire((alp_wdt_t *)owner, owner->state.cfg.user);
			_in_callback[i] = false;
		}
		return;
	}
}

/* Can a missed deadline in a reset mode restart the chip?  Asked before the
 * watchdog is armed, because in the NMI it would be too late to report. */
static bool _restart_is_ready(uint32_t wdt_id)
{
#if defined(CONFIG_ALP_SDK_ALIF_SE_SOC_RESET)
	return _traits[wdt_id].cmsdk_base == 0u || alp_se_soc_reset_ready();
#else
	ARG_UNUSED(wdt_id);
	return true;
#endif
}

#if defined(CONFIG_WDOG_CMSDK_APB) && defined(CONFIG_ALP_SDK_ALIF_SE_SOC_RESET)
/* Reads of the status that must all be set before the chip is restarted. */
#define ALP_WDT_MISSED_READS 8u

/* Is the deadline really missed?  The clear of a feed in the last moment may show
 * in the status only a little later (see _clear_expiry()), and a restart cannot
 * be taken back.  On both M55 cores of an E1M-AEN803 such a late clear was never
 * seen, so this limit was kept, but not exercised (docs/bench/aen-wdt-expiry.md).
 * A missed deadline stays set: nobody clears it during the NMI. */
static bool _deadline_missed(uintptr_t base)
{
	for (uint32_t n = 0; n < ALP_WDT_MISSED_READS; ++n) {
		if (sys_read32(base + CMSDK_MASKINTSTAT) == 0u) return false;
	}
	return true;
}

/* A deadline was missed in ALP_WDT_RESET_SOC: ask the Secure Enclave to restart
 * the whole chip, again and again until it does.  Never returns: the
 * interrupted code could be in the middle of its own request to the Secure
 * Enclave, and it has just proved that it is stuck.
 *
 * It runs in the NMI, so nothing here may lock, log or use the kernel.  No
 * return value means that the restart comes or does not come, so none ends the
 * loop.  The wait between two requests is the one at the end of each attempt.
 *
 * If the Secure Enclave never answers, the core stays here: there is no
 * hardware reset behind this one. */
static FUNC_NORETURN void _restart_chip(uint32_t wdt_id)
{
	/* The watchdog's own request, at the next deadline, restarts nothing on the
	 * M55-HE.  What it does to the M55-HP is not known, and a core that is reset
	 * alone could not ask any more. */
	_reset_request_off(wdt_id);
	/* For hwinfo_get_reset_cause() after the restart. */
	alp_reset_mark_set(ALP_RESET_MARK_WATCHDOG);
	for (;;) {
		(void)alp_se_soc_reset_try();
	}
}
#endif

/* The SDK's own NMI handler for wdt_cmsdk_apb, in place of the driver's.
 *
 * A thread that feeds or disables (also through a reopen) within a few cycles
 * of the expiry clears the status after the NMI was raised and before the
 * handler reads it.  The driver's handler takes the status 0 for a foreign NMI
 * and calls sys_reboot(), which restarts the whole E1M-AEN chip or, without
 * CONFIG_ALP_SDK_ALIF_SE_SYS_REBOOT, hangs the core for good.  This one ignores
 * it: the call was as good as on time (#3273).
 *
 * The first open that gets the watchdog installs it, in every mode, and it
 * stays, because nothing can put the driver's static handler back.  So it
 * replaces an NMI handler of the application, and a later direct user of the
 * Zephyr device gets no callback.  If the last SDK open was an interrupt-only
 * one, such a user also loses its reset request at the first missed deadline,
 * because _clear_expiry() switches it off.  If it was a reset one, or none has
 * got that far yet, the user's missed deadline restarts the chip (with
 * CONFIG_ALP_SDK_ALIF_SE_SOC_RESET) or hangs the core (without).  The driver has
 * one instance and also takes the NMI for itself, so neither was ever shared
 * safely. */
#if defined(CONFIG_WDOG_CMSDK_APB)
static volatile bool _cmsdk_interrupt_only; /* the mode of the last open */

static void _cmsdk_nmi(void)
{
	for (size_t i = 0; i < ARRAY_SIZE(_devs); ++i) {
		const uintptr_t base = _traits[i].cmsdk_base;

		if (base == 0u || sys_read32(base + CMSDK_MASKINTSTAT) == 0u) continue;
		if (_cmsdk_interrupt_only) {
			_expiry_trampoline(_devs[i], 0); /* the driver's single channel */
			return;
		}
#if defined(CONFIG_ALP_SDK_ALIF_SE_SOC_RESET)
		if (_deadline_missed(base)) _restart_chip(i);
		return;
#else
		/* The driver has no callback here and leaves the interrupt pending; so
		 * does this.  The core comes back at once, for ever. */
		return;
#endif
	}
}
#endif

/* Before anything that can disable or start the watchdog, but not before it is
 * known to be free: an open that fails must leave the NMI alone. */
static void _take_nmi(uint32_t wdt_id)
{
#if defined(CONFIG_WDOG_CMSDK_APB)
	if (_traits[wdt_id].cmsdk_base != 0u) z_arm_nmi_set_handler(_cmsdk_nmi);
#else
	ARG_UNUSED(wdt_id);
#endif
}

/* While the watchdog is stopped, just before it starts in the new mode. */
static void _set_nmi_mode(uint32_t wdt_id, bool interrupt_only)
{
#if defined(CONFIG_WDOG_CMSDK_APB)
	if (_traits[wdt_id].cmsdk_base != 0u) _cmsdk_interrupt_only = interrupt_only;
#else
	ARG_UNUSED(wdt_id);
	ARG_UNUSED(interrupt_only);
#endif
}

static alp_status_t
z_open(const alp_wdt_config_t *cfg, alp_wdt_backend_state_t *st, alp_capabilities_t *caps_out)
{
	(void)caps_out;
	/* The owner back-ref the ISR trampoline needs (Zephyr's
	 * wdt_callback_t carries no user_data cookie of its own, unlike
	 * counter_alarm_cfg's) is recovered with CONTAINER_OF instead of
	 * being threaded through the vtable: the dispatcher always calls
	 * ops->open(cfg, &h->state, ...) with st == &h->state and `state`
	 * is struct alp_wdt's first member (wdt_ops.h), and no wdt backend
	 * delegates the way the CC3501E GPIO proxy does (gpio_ops.h), so
	 * that recovery is always correct here -- no per-backend owner
	 * plumbing needed (#1637). */
	struct alp_wdt *owner  = CONTAINER_OF(st, struct alp_wdt, state);
	const uint32_t  wdt_id = cfg->wdt_id;
	if (wdt_id >= ARRAY_SIZE(_devs)) return ALP_ERR_INVAL;
	if (wdt_id >= ALP_SOC_WDT_COUNT) return ALP_ERR_OUT_OF_RANGE;
	const struct device *dev = _devs[wdt_id];
	if (dev == NULL || !device_is_ready(dev)) return ALP_ERR_NOT_READY;
	st->dev                               = (void *)dev;
	st->wdt_id                            = wdt_id;
	st->cfg                               = *cfg;
	const bool             interrupt_only = (cfg->on_timeout == ALP_WDT_INTERRUPT_ONLY);
	struct wdt_timeout_cfg zcfg           = {
		.window   = { .min = cfg->window_min_ms, .max = cfg->timeout_ms },
		.callback = interrupt_only ? _expiry_trampoline : NULL,
		.flags    = interrupt_only ? WDT_FLAG_RESET_NONE
		                           : (cfg->on_timeout == ALP_WDT_RESET_CPU ? WDT_FLAG_RESET_CPU_CORE
		                                                                   : WDT_FLAG_RESET_SOC),
	};
	if (cfg->window_min_ms != 0u && _traits[wdt_id].ignores_window) return ALP_ERR_NOSUPPORT;
	if (cfg->on_timeout == ALP_WDT_RESET_CPU && _traits[wdt_id].no_cpu_reset)
		return ALP_ERR_NOSUPPORT;
	if (cfg->timeout_ms > _traits[wdt_id].max_timeout_ms) return ALP_ERR_INVAL;
	if (!interrupt_only && !_restart_is_ready(wdt_id)) return ALP_ERR_NOT_READY;
	/* Sleep / debug pause (#1637).  Options the driver is known to refuse
	 * or ignore are answered here, before a channel is installed (#3250).
	 * Any other driver answers -ENOTSUP from wdt_setup() below, which
	 * _errno_to_alp() maps to the same ALP_ERR_NOSUPPORT. */
	uint8_t opts = 0u;
	if ((cfg->flags & ALP_WDT_PAUSE_IN_SLEEP) != 0u) opts |= WDT_OPT_PAUSE_IN_SLEEP;
	if ((cfg->flags & ALP_WDT_PAUSE_HALTED_BY_DEBUG) != 0u) opts |= WDT_OPT_PAUSE_HALTED_BY_DBG;
	if ((opts & _traits[wdt_id].refused_opts) != 0u) return ALP_ERR_NOSUPPORT;
	int channel_id;
	if (_kept[wdt_id].held) {
		/* A second channel would be started together with the kept one,
		 * and nobody would feed the kept one: refuse instead. */
		if (!_same_timeout(&_kept[wdt_id].cfg, &zcfg)) return ALP_ERR_BUSY;
		channel_id = _kept[wdt_id].channel_id;
	} else {
		channel_id = wdt_install_timeout(dev, &zcfg);
	}
	if (channel_id == -EBUSY) {
		/* The dispatcher's per-wdt_id exclusivity (src/wdt_dispatch.c,
		 * #1650) already refused this call if another live alp_wdt_t
		 * handle owns wdt_id, so -EBUSY here can only mean the device
		 * itself is still wdt_setup() from an EARLIER handle that
		 * closed without an explicit alp_wdt_disable() first --
		 * wdt_install_timeout() "must be used before wdt_setup()" and
		 * refuses a second install otherwise (no per-channel
		 * uninstall to undo just the old one).  Reclaim the device
		 * with one wdt_disable() + retry rather than leaving this
		 * wdt_id un-reopenable.  Safe for the SDK's own handles by
		 * construction (exclusivity already rules out a live
		 * sibling); a non-SDK Zephyr consumer sharing this exact
		 * device (e.g. CONFIG_TASK_WDT) is the one case this can
		 * still disarm -- the same residual exposure the old
		 * unconditional close()-time wdt_disable() carried, just now
		 * triggered only on an actual reopen instead of on every
		 * close (#1637).
		 *
		 * wdt_disable()'s own status is checked, not discarded: not
		 * every watchdog CAN be disabled once armed (Zephyr's
		 * watchdog.h: "not all watchdogs can be restarted after they
		 * are disabled").  A driver that refuses (e.g. -EPERM) leaves
		 * the device exactly as armed as before, so retrying install
		 * would just re-fail -EBUSY against a device we already know
		 * is still armed -- return disable_rc itself instead, which
		 * names the real reason reclaim didn't happen rather than
		 * repeating the stale first -EBUSY (that stale repeat is the
		 * case alp_wdt_open()'s own ALP_ERR_BUSY doc in wdt.h still
		 * describes: a live non-SDK consumer, not a disable refusal).
		 *
		 * When disable_rc IS 0, the retry below can still fail
		 * (wdt_install_timeout() or the wdt_setup() call further
		 * down) -- Zephyr's WDT API has no way to undo a successful
		 * disable or restore the timeout it replaced, so a caller
		 * that had relied on this wdt_id's post-close armed state
		 * (wdt.h's alp_wdt_close() doc) loses that protection on this
		 * failure path with no dedicated status of its own.  Callers
		 * for whom that residual gap matters should not depend on the
		 * post-close armed state surviving a later open() attempt on
		 * the same wdt_id.
		 *
		 * This disable may meet the deadline, so take the NMI first.  If direct
		 * Zephyr code started the watchdog, _cmsdk_nmi() may not clear its expiry,
		 * and a deadline between the two calls would keep the core in the handler.
		 * The lock keeps other threads and interrupts out of that gap.  It does
		 * not mask the NMI, so the few cycles from the new handler to the write
		 * that stops the counter remain.  Other drivers do not need the lock, and
		 * their wdt_disable() might not work under it. */
		const bool         lock = (_traits[wdt_id].cmsdk_base != 0u);
		const unsigned int key  = lock ? irq_lock() : 0u;
		_take_nmi(wdt_id);
		int disable_rc = wdt_disable(dev);
		if (lock) irq_unlock(key);
		if (disable_rc != 0) {
			return _errno_to_alp(disable_rc);
		}
		channel_id = wdt_install_timeout(dev, &zcfg);
	}
	if (channel_id < 0) {
		/* Zephyr answers a window its driver cannot do with -EINVAL; the
		 * dispatcher already proved window.min < window.max, so here that
		 * is "this watchdog has no window mode" -- NOSUPPORT, as wdt.h's
		 * window_min_ms documents, not a caller argument error (#1637). */
		if (channel_id == -EINVAL && cfg->window_min_ms != 0u) return ALP_ERR_NOSUPPORT;
		return _errno_to_alp(channel_id);
	}
	st->channel_id = channel_id;
	_take_nmi(wdt_id);
	_set_nmi_mode(wdt_id, interrupt_only);
	if (interrupt_only) {
		/* Before wdt_setup(): an expiry may come before this function goes on,
		 * and without an owner nobody would hear of it (#3273).  No earlier
		 * handle is registered here, because z_close() has removed it. */
		_expiry[wdt_id].dev        = dev;
		_expiry[wdt_id].channel_id = channel_id;
		__atomic_store_n(&_expiry[wdt_id].owner, owner, __ATOMIC_RELEASE);
	}
	int err = wdt_setup(dev, opts);
	if (err != 0) {
		/* The dispatcher now frees this slot without calling close().  Nothing
		 * between the registration above and here may return. */
		__atomic_store_n(&_expiry[wdt_id].owner, NULL, __ATOMIC_RELEASE);
		/* The channel is still installed.  Keep it for the next open()
		 * instead of leaking it -- see _kept[] (#3250). */
		if (!_traits[wdt_id].setup_failure_frees) {
			_kept[wdt_id].held       = true;
			_kept[wdt_id].channel_id = channel_id;
			_kept[wdt_id].cfg        = zcfg;
		}
		return _errno_to_alp(err);
	}
	_kept[wdt_id].held = false;
	/* on_expire may have run by now, but it cannot have disabled the watchdog:
	 * the handle works only once alp_wdt_open() is through.  So this write does
	 * not start a disabled one. */
	if (interrupt_only) _reset_request_off(wdt_id);
	return ALP_OK;
}

static alp_status_t z_feed(alp_wdt_backend_state_t *st)
{
	const struct device *dev = (const struct device *)st->dev;
	if (_in_callback[st->wdt_id]) return ALP_OK; /* the period was just restarted */
	return _errno_to_alp(wdt_feed(dev, st->channel_id));
}

static alp_status_t z_disable(alp_wdt_backend_state_t *st)
{
	const struct device *dev = (const struct device *)st->dev;
	return _errno_to_alp(wdt_disable(dev));
}

static void z_close(alp_wdt_backend_state_t *st)
{
	/* Does NOT call wdt_disable(dev): that disarms the WHOLE device,
	 * not just this handle's channel -- Zephyr's wdt_* driver class has
	 * no per-channel disable.  The dispatcher's per-wdt_id exclusivity
	 * (src/wdt_dispatch.c, #1650) already rules out a second alp_wdt_t
	 * handle on this same device, so the reachable risk this guards
	 * against is a non-SDK Zephyr consumer sharing the device (e.g.
	 * CONFIG_TASK_WDT installing its own channel) -- disabling here
	 * would silently pull that consumer's protection out from under
	 * it, which was never this handle's decision to make for the
	 * device as a whole (#1637).  A caller that wants a best-effort
	 * SoC-wide disable calls alp_wdt_disable() explicitly before
	 * close() -- see its ALP_ERR_NOSUPPORT contract.  Leaving the
	 * device armed here does not strand this wdt_id on hardware that
	 * can actually be disabled: z_open()'s own -EBUSY handling above
	 * reclaims it on the next open.  On a watchdog that refuses
	 * wdt_disable() once armed (Zephyr watchdog.h: "not all watchdogs
	 * can be restarted after they are disabled"), that reclaim itself
	 * fails and surfaces the driver's own status instead of retrying
	 * -- see z_open()'s comment -- and this wdt_id genuinely stays
	 * un-reopenable until reset, a hardware limit, not something this
	 * SDK can work around without a Zephyr WDT API this class of
	 * device doesn't offer.
	 *
	 * Unregister the ISR trampoline so a timeout that fires after this
	 * point cannot resolve to this (about-to-be-freed) owner -- see the
	 * _expiry[] comment above for why this narrows, but cannot close,
	 * that window without silicon. */
	if (st->wdt_id < ARRAY_SIZE(_expiry)) {
		__atomic_store_n(&_expiry[st->wdt_id].owner, NULL, __ATOMIC_RELEASE);
	}
}

static const alp_wdt_ops_t _ops = {
	.open    = z_open,
	.feed    = z_feed,
	.disable = z_disable,
	.close   = z_close,
};

ALP_BACKEND_REGISTER(wdt,
                     zephyr_drv,
                     {
                         .silicon_ref = "*",
                         .vendor      = "zephyr",
                         .base_caps   = 0u,
                         .priority    = 100,
                         .ops         = &_ops,
                         .probe       = NULL,
                     });
