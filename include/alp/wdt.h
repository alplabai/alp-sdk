/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file wdt.h
 * @brief Alp SDK watchdog abstraction.
 *
 * Backends:
 *   - Zephyr   : `wdt_*` driver class.
 *   - Yocto    : `/dev/watchdogN` ioctl.
 *   - Baremetal: vendor HAL WDT peripheral.
 *
 * Most SoCs disable the watchdog after a feed-miss reset so the boot
 * code can choose whether to re-arm it; the ALP wrapper does **not**
 * mask that — apps are expected to know whether they re-installed the
 * timeout after a recovery boot.
 *
 * Typical usage:
 * @code
 *     alp_wdt_t *wdt = alp_wdt_open(&(alp_wdt_config_t){
 *         .wdt_id     = ALP_E1M_WDT0,     // E1M; use ALP_E1M_X_WDT0 on E1M-X
 *         .timeout_ms = 5000,
 *         .on_timeout = ALP_WDT_RESET_SOC,
 *     });
 *     if (wdt == NULL) {
 *         return alp_last_error();    // no watchdog is running
 *     }
 *     while (running) {
 *         do_work();
 *         alp_wdt_feed(wdt);    // every iteration; must be < 5 s
 *     }
 * @endcode
 *
 * @par ABI status: [ABI-STABLE]
 *      v0.2.  v0.9.0: wdt_id moved into alp_wdt_config_t so alp_wdt_open(const alp_wdt_config_t *) matches every other config-taking open (pre-1.0 signature change).
 *      v0.17.0 (#1637): alp_wdt_open() now enforces one live handle per
 *      wdt_id (before this, two subsystems could each open the same
 *      instance).  alp_wdt_close() no longer implicitly calls the
 *      equivalent of alp_wdt_disable() on the Zephyr backend -- closing
 *      one of those handles used to disarm the WHOLE watchdog device
 *      (Zephyr's wdt_* driver class has no per-channel disable), so a
 *      second subsystem holding the same wdt_id silently lost its
 *      protection with no error on either side.  Close now only
 *      releases the handle; call alp_wdt_disable() explicitly first for
 *      a best-effort SoC-wide disable.  alp_wdt_config_t additively
 *      gains on_expire + user so ALP_WDT_INTERRUPT_ONLY has a way to
 *      actually notify the app (previously accepted and silently inert
 *      on Zephyr; the Yocto backend now rejects it with
 *      ALP_ERR_NOSUPPORT instead of silently ignoring it, matching the
 *      Linux watchdog ABI's real capability). Pre-1.0, additive.
 *      See docs/abi-markers.md for the convention.
 */

#ifndef ALP_WDT_H
#define ALP_WDT_H

#include <stdint.h>

#include <alp/cap_instance.h>

#include "alp/peripheral.h"

#ifdef __cplusplus
extern "C" {
#endif

/** What happens when the watchdog fires.
 *
 *  @warning On E1M-AEN the watchdog hardware did not reset anything on the
 *           M55-HE, and a reset by it is not confirmed on the M55-HP.  What
 *           @ref ALP_WDT_RESET_SOC does at a missed deadline depends on
 *           `CONFIG_ALP_SDK_ALIF_SE_SOC_RESET` (default `n`, alp-sdk#3273):
 *             - `y`: the watchdog's interrupt handler asks the Secure Enclave
 *               to restart the chip, and repeats that until it does.  The
 *               WHOLE chip restarts, without a clean shutdown: this core, the
 *               other M55 core and Linux on the A32.  The interrupted code
 *               never runs again.  This is not a hardware reset: if the Secure
 *               Enclave does not answer, the chip does not restart, and the
 *               core stays in the handler until the board is reset or
 *               power-cycled.  Tested on both M55 cores of an E1M-AEN803 with
 *               the program in RAM, also with an idle core (all threads
 *               blocked, as in a deadlock).  Not tested: a chip on which every
 *               core is idle, a boot from flash without a debug probe, and
 *               another module.
 *             - `n`: the core stops in the handler, until the board is reset
 *               or power-cycled.  Do not rely on it for recovery.
 *           @ref ALP_WDT_RESET_CPU is refused there.
 *
 *  With `y` on E1M-AEN, know these limits too:
 *    - The chip also does not restart if a bus access never completes, if the
 *      core locks up inside the handler, or if the RAM the handler needs is
 *      destroyed.  Before the first @ref alp_wdt_open there is no restart
 *      either, also not with `CONFIG_WDOG_CMSDK_APB_START_AT_BOOT`.
 *    - The restart can cut a flash or MRAM write by Linux, the other M55 core
 *      or a debugger.
 *    - The watchdog stands still while a debugger halts the core, and goes on
 *      with it: a 5 s halt at a timeout of 2 s did not restart the chip.  This
 *      is measured on both M55 cores of an E1M-AEN803, for a halt through the
 *      core's DHCSR register and a program in RAM.
 *    - @b Flashing a module whose program has this watchdog running can be cut
 *      by the restart: the watchdog counts while J-Link writes the MRAM
 *      (measured).  The bench scripts (alp-sdk#3293) and `tan flash`
 *      (tan-cli#1754) switch off the watchdog of the core that they halt before
 *      they write.  On the Ensemble E8 both also hold the other M55 core:
 *      `tan flash` from tan v0.9.0 on (tan-cli#1825), the bench scripts tested in
 *      only one real write with a script (alp-sdk#3331).  `tan flash --ram` does
 *      not hold it.  Linux on the A32 can still restart the chip.
 *    - Writing 0 to the watchdog's control register (0x40100008) while the core
 *      is halted stops the watchdog.  It is then off until the next successful
 *      @ref alp_wdt_open or a restart, also after the debugger has gone. */
typedef enum {
	ALP_WDT_RESET_SOC      = 0, /**< Full SoC reset (default); see the warning for E1M-AEN. */
	ALP_WDT_RESET_CPU      = 1, /**< Core reset only — peripherals keep state. */
	ALP_WDT_INTERRUPT_ONLY = 2  /**< Generate an IRQ; no reset. */
} alp_wdt_action_t;

/** Opaque watchdog handle.  Allocate via @ref alp_wdt_open. */
typedef struct alp_wdt alp_wdt_t;

/**
 * @brief Watchdog expiry notification.
 *
 * Fires when the deadline is missed under @ref ALP_WDT_INTERRUPT_ONLY,
 * IF the underlying driver actually delivers it -- keep the body short
 * regardless; do not block, allocate, or take a mutex.  Never fires
 * under @ref ALP_WDT_RESET_SOC / @ref ALP_WDT_RESET_CPU, because the SDK does
 * not register it for those modes.
 *
 * On E1M-AEN the SDK clears the interrupt and restarts the period just
 * before it calls this, so an application that stays stuck gets one call
 * per @c timeout_ms and no reset.  There the callback must finish well
 * within @c timeout_ms: a longer one is called again at once and leaves the
 * application no time to run.  However many deadlines it runs past, it is
 * called again once for all of them, and the watchdog keeps running.  It need
 * not feed, and @ref alp_wdt_feed does nothing inside it.
 * @ref alp_wdt_disable works inside it, also when it is late: the watchdog is
 * off then, and the deadlines it ran past cause no further call.
 *
 * The first call can come before @ref alp_wdt_open has returned, if the thread
 * is held up for @c timeout_ms in the open.  The handle passed in is not open
 * yet then: @ref alp_wdt_feed and @ref alp_wdt_disable return
 * @ref ALP_ERR_NOT_READY.
 *
 * @par Closing a handle in the callback (alp-sdk#3285)
 * @ref alp_wdt_close works in @c on_expire, for the handle passed in and for
 * any other watchdog handle.  It never waits there:
 *   - The handle is closed at once: later calls on it return
 *     @ref ALP_ERR_NOT_READY, and its @c on_expire is not called again.
 *   - If the interrupt hit a call on that handle, the call still ends normally
 *     and frees the instance as it returns.  Until then @ref alp_wdt_open on
 *     the same @c wdt_id returns NULL with @ref ALP_ERR_BUSY.  Otherwise the
 *     instance is free as soon as the close returns.
 *   - The close does not stop the watchdog.  Call @ref alp_wdt_disable first.
 *   - Inside a call that comes before @ref alp_wdt_open has returned, the close
 *     normally does nothing, because the handle is not open yet.  If the open
 *     was just finishing, the close works, and @ref alp_wdt_open returns a
 *     handle that is already closed.
 *   - An @ref alp_wdt_open in the callback changes the @ref alp_last_error that
 *     the interrupted thread reads.
 * After the close no thread may use the handle any more.  A call that the
 * interrupt hit just before it began returns @ref ALP_ERR_NOT_READY, also after
 * a reopen.  Only if the same @c wdt_id is reopened twice before that call goes
 * on does it work on the newest handle.
 *
 * @warning Delivery is driver-dependent, not an SDK guarantee.  The
 *          Zephyr `wdt_*` driver class only promises to call back
 *          "when the watchdog expires" -- how, and whether at all, is
 *          per-driver.  On the CMSDK APB watchdog (the E1M-AEN801's
 *          `alp-wdt0`), the callback is wired from the core's NMI and
 *          needs `CONFIG_RUNTIME_NMI`, which defaults `n` and is NOT
 *          emitted by the SDK's own `board.yaml` -> Kconfig mapping.
 *          An app that uses this watchdog, in any mode, must set
 *          `CONFIG_RUNTIME_NMI=y` itself (see
 *          `examples/aen/aen-wdt-feed/prj.conf`); without it the
 *          image does not build, and the error names the option.
 *          The callback runs from the NMI handler, not a plain ISR --
 *          treat it as at least as restrictive as ISR context (no
 *          `k_sem_give` / `k_msgq_put` / `LOG_*` assumptions beyond
 *          what the target's NMI entry actually permits).  A driver
 *          that never calls back at all is silent, not an error --
 *          @ref alp_wdt_open still returns a valid handle, because the
 *          SDK cannot detect at open time whether a given Zephyr WDT
 *          driver honours the callback.
 *
 * @param[in] wdt   The handle whose deadline fired.
 * @param[in] user  The @c user pointer from @ref alp_wdt_config_t.
 */
typedef void (*alp_wdt_expiry_cb_t)(alp_wdt_t *wdt, void *user);

/** Configuration passed to @ref alp_wdt_open. */
typedef struct {
	uint32_t wdt_id;     /**< Form-factor WDT instance ID: ALP_E1M_WDT0..1 or ALP_E1M_X_WDT0..1. */
	uint32_t timeout_ms; /**< Feed deadline in milliseconds; must be non-zero.  A value
	                      *   above the hardware's longest period is either extended in
	                      *   software by the backend (reset then lands up to one short
	                      *   hardware period after the deadline) or rejected with
	                      *   @ref ALP_ERR_INVAL; see the per-SoC doc.  In the software-
	                      *   extended case a fed application still resets if interrupts
	                      *   stay masked or the system timer ISR is starved for longer
	                      *   than the hardware period minus one keeper tick, whatever
	                      *   @c timeout_ms is.  E1M-AEN rejects a value above 26843 ms on
	                      *   the M55-HE (160 MHz) and above 10737 ms on the M55-HP
	                      *   (400 MHz). */
	alp_wdt_action_t on_timeout; /**< Action when the deadline is missed. */
	/** Required when @c on_timeout == @ref ALP_WDT_INTERRUPT_ONLY;
	 *  ignored for the reset actions.  @ref alp_wdt_open fails with
	 *  @ref ALP_ERR_INVAL if INTERRUPT_ONLY is requested with this
	 *  NULL -- an interrupt-only watchdog nobody can observe neither
	 *  resets the SoC nor notifies anyone, which is worse than not
	 *  offering the mode. */
	alp_wdt_expiry_cb_t on_expire;
	void               *user; /**< Forwarded to @c on_expire; otherwise unused. */
	/** Windowed watchdog: a feed earlier than this many milliseconds after
	 *  the previous one (or after open) counts as a violation, exactly like
	 *  a missed deadline.  0 = no window (the default).  Must be below
	 *  @c timeout_ms.  Only the Zephyr backend implements it, and only on a
	 *  driver with window support; elsewhere a non-zero value makes
	 *  @ref alp_wdt_open fail with @ref ALP_ERR_NOSUPPORT rather than be
	 *  silently ignored. */
	uint32_t window_min_ms;
	/** Bitwise OR of @ref ALP_WDT_PAUSE_IN_SLEEP /
	 *  @ref ALP_WDT_PAUSE_HALTED_BY_DEBUG; 0 = the counter always runs.
	 *  A flag the backend or driver cannot honour fails
	 *  @ref alp_wdt_open with @ref ALP_ERR_NOSUPPORT. */
	uint32_t flags;
} alp_wdt_config_t;

/** @ref alp_wdt_config_t::flags -- stop the counter while the CPU sleeps. */
#define ALP_WDT_PAUSE_IN_SLEEP (1u << 0)
/** @ref alp_wdt_config_t::flags -- stop the counter while a debugger halts the CPU. */
#define ALP_WDT_PAUSE_HALTED_BY_DEBUG (1u << 1)

/**
 * @brief Default-initialize an @ref alp_wdt_config_t for watchdog @p id.
 *
 * Identity from @p id; canonical defaults: @c timeout_ms = 1000 (a
 * conservative 1 s feed deadline — @c timeout_ms must be non-zero, so
 * zero-init is not valid here and the default supplies a usable value),
 * @c on_timeout = @ref ALP_WDT_RESET_SOC (full SoC reset, the safest
 * action, but see the E1M-AEN warning at @ref alp_wdt_action_t).
 * Shorten @c timeout_ms for a tighter deadline after expansion.
 *
 * @note Expands to a compound literal (a GCC/Clang extension in C++ -- the
 *       SDK's toolchains; standard through C23).  Usable as an initializer
 *       or an expression.  On a compiler that rejects compound literals in
 *       C++ (e.g. MSVC), initialize the config's fields individually.
 */
#define ALP_WDT_CONFIG_DEFAULT(id) \
	((alp_wdt_config_t){ .wdt_id = (id), .timeout_ms = 1000u, .on_timeout = ALP_WDT_RESET_SOC })

/**
 * @brief Install a watchdog timeout and arm the timer.
 *
 * The watchdog starts feeding-required immediately on return.  Apps
 * must call @ref alp_wdt_feed before @c timeout_ms elapses or the
 * configured @c on_timeout action triggers.
 *
 * @note A watchdog instance is **exclusive**: at most one handle may be
 *       open on a given @c wdt_id at a time, and a second open returns
 *       NULL with @ref ALP_ERR_BUSY until the owner calls
 *       @ref alp_wdt_close.  This one-owner-per-instance rule is what
 *       actually protects a shared device: Zephyr's `wdt_*` driver
 *       class has no per-channel disable, so without it one
 *       subsystem's close could disarm a channel it does not own --
 *       see @ref alp_wdt_close's own doc for what close does and does
 *       not disarm.  Two subsystems that both need a deadline must
 *       either use two instances or share one handle.
 *
 * @warning On E1M-AEN the watchdog signals through the core's NMI.  Any open
 *          that gets the watchdog, in every mode, replaces an NMI handler the
 *          application has set with Zephyr's `z_arm_nmi_set_handler()`.  The
 *          SDK's handler stays after @ref alp_wdt_close, so the application
 *          must not set one of its own.
 *
 * @param[in] cfg  Configuration.  Must be non-NULL with non-zero
 *                 @c timeout_ms; @c wdt_id must be a valid watchdog
 *                 index on the active SoM (ALP_E1M_WDT0..1 or
 *                 ALP_E1M_X_WDT0..1); @c on_expire must be non-NULL
 *                 when @c on_timeout == @ref ALP_WDT_INTERRUPT_ONLY.
 * @return Open handle on success;
 *         NULL with @ref alp_last_error set to:
 *           @ref ALP_ERR_INVAL (NULL @p cfg; zero @c timeout_ms;
 *             INTERRUPT_ONLY requested with @c on_expire NULL;
 *             @c window_min_ms not below @c timeout_ms; an unknown
 *             bit in @c flags; or a @c timeout_ms above the longest
 *             one the watchdog can do);
 *           @ref ALP_ERR_OUT_OF_RANGE (@c wdt_id is a valid C index
 *             for the pool but exceeds the SoC's actual watchdog
 *             count, e.g. @c ALP_SOC_WDT_COUNT == 1);
 *           @ref ALP_ERR_BUSY (another handle already owns
 *             @c cfg->wdt_id -- checked before any backend runs, so
 *             this can never race a concurrent open on the same
 *             wdt_id; on the Zephyr backend a residual internal
 *             reclaim can also surface this if a non-SDK Zephyr
 *             consumer, e.g. CONFIG_TASK_WDT, still holds the same
 *             underlying device.  A watchdog that refuses to disarm
 *             at all once armed -- Zephyr's own watchdog.h: "not all
 *             watchdogs can be restarted after they are disabled" --
 *             surfaces that reclaim's own failure code here instead,
 *             not BUSY.  Also on the Zephyr backend: an earlier open of
 *             this @c wdt_id failed when the driver refused to start,
 *             its timeout is still installed, and this call asks for a
 *             different @c timeout_ms, @c window_min_ms or
 *             @c on_timeout.  Zephyr cannot remove that timeout, so
 *             retry with the first values; @c flags, @c on_expire and
 *             @c user may change);
 *           @ref ALP_ERR_NOT_READY (the underlying device isn't
 *             ready; or, on E1M-AEN with
 *             `CONFIG_ALP_SDK_ALIF_SE_SOC_RESET=y` and
 *             @ref ALP_WDT_RESET_SOC, the mailboxes to the Secure Enclave
 *             are not, so a missed deadline could not restart the chip);
 *           @ref ALP_ERR_NOSUPPORT (the backend cannot honour
 *             @c on_timeout -- e.g. the Yocto backend rejects
 *             INTERRUPT_ONLY, which the Linux watchdog ABI has no way
 *             to deliver, and E1M-AEN rejects RESET_CPU, because a core
 *             reset alone does not start again -- or a non-zero
 *             @c window_min_ms / a @c flags bit the backend or driver
 *             cannot apply);
 *           or another backend-reported code if the SoC rejected the
 *           requested timeout.  A timeout above the hardware's longest
 *           encodable period is rejected with @ref ALP_ERR_INVAL by
 *           backends that cannot express it, never clamped shorter.
 */
alp_wdt_t *alp_wdt_open(const alp_wdt_config_t *cfg);

/**
 * @brief Reset the watchdog timer.
 *
 * Apps must feed faster than @c timeout_ms or the configured action
 * triggers.  Cheap call — typically a single MMIO write.
 *
 * On E1M-AEN a call inside @c on_expire does nothing and returns ALP_OK.
 *
 * On E1M-AEN a feed that meets the deadline within a few clock cycles counts as
 * in time, in every mode.
 *
 * @param[in] wdt  Handle from @ref alp_wdt_open.
 * @return ALP_OK / ALP_ERR_NOT_READY / ALP_ERR_IO / ALP_ERR_NOSUPPORT.
 */
alp_status_t alp_wdt_feed(alp_wdt_t *wdt);

/**
 * @brief Disable the watchdog if the SoC supports it.
 *
 * Many M-class watchdogs are write-once-armed and cannot be disabled
 * without a reset.  @ref ALP_ERR_NOSUPPORT is the expected return on
 * such hardware; the caller can treat it as informational.
 *
 * @param[in] wdt  Handle from @ref alp_wdt_open.
 * @return ALP_OK on success;
 *         ALP_ERR_NOSUPPORT if the SoC's WDT is one-shot;
 *         ALP_ERR_NOT_READY if @p wdt is closed.
 */
alp_status_t alp_wdt_disable(alp_wdt_t *wdt);

/**
 * @brief Release the handle.  NULL is a no-op.
 *
 * @par Portable contract
 * Close releases the handle only; the SDK never asks the OS to disarm
 * the watchdog on close.  Zephyr never stops it: the installed timeout
 * keeps running, so after close() it must be fed by another owner or
 * the board resets.  On Linux the watchdog keeps running after close()
 * only when the driver supports magic close (WDIOF_MAGICCLOSE) or the
 * kernel is nowayout; otherwise watchdog_release() stops it on close.
 * Call @ref alp_wdt_disable explicitly BEFORE close() if a
 * best-effort disable is what the caller wants; its documented
 * @ref ALP_ERR_NOSUPPORT return tells you when the hardware can't
 * honour that.  See docs/abi-markers.md for the v0.17.0 behaviour
 * change.
 *
 * In a thread, close() waits until the calls in progress on the handle have
 * ended.  In an interrupt it never waits; see @ref alp_wdt_expiry_cb_t for
 * what that means for a reopen.  If an interrupt has already closed the
 * handle, a close() in a thread returns at once, and an open right after it
 * can still fail with @ref ALP_ERR_BUSY.
 *
 * @par Backend-specific behaviour
 *   - Zephyr: Zephyr also has no per-channel *uninstall*, so a
 *     caller that stops feeding after close() still gets @ref
 *     ALP_WDT_RESET_SOC / @ref ALP_WDT_RESET_CPU (the hardware reset
 *     needs no live handle to fire; on E1M-AEN the SDK's interrupt
 *     handler acts instead, see @ref alp_wdt_action_t).  @ref ALP_WDT_INTERRUPT_ONLY asks
 *     the driver for no reset at all (`WDT_FLAG_RESET_NONE`); close()
 *     additionally unregisters the ISR trampoline's owner before
 *     returning, so a deadline that fires after close() no longer
 *     calls @c on_expire (no owner to resolve to).  Whether the
 *     watchdog itself stays quiet too is driver-dependent: some
 *     in-tree Zephyr WDT drivers honour `WDT_FLAG_RESET_NONE`; others
 *     do not and arm a reset regardless of the requested mode -- e.g.
 *     the CMSDK APB watchdog of E1M-AEN stores the flags but never
 *     reads them back, and always asks for a reset at the second
 *     expiry in a row.  There the SDK switches that request off and
 *     clears each expiry itself, also after close(), so the core
 *     keeps running.  For other drivers the SDK only forwards the
 *     request and cannot make a driver honour a flag it ignores.
 *     A caller for whom the post-close window (silent @c on_expire loss, and on
 *     flag-ignoring hardware, a possible reset) is unacceptable must
 *     call @ref alp_wdt_disable before close(), or keep feeding until
 *     it no longer needs the deadline.  Separately: a *later*
 *     @ref alp_wdt_open on the same @c wdt_id that reclaims a stale
 *     `wdt_setup()` (see its own @ref ALP_ERR_BUSY entry) can disarm
 *     this handle's still-running post-close timeout as a side effect
 *     of that reclaim -- if the reclaim's own re-install then fails,
 *     that protection is not restored; the failed @ref alp_wdt_open
 *     call's return does not distinguish this from a reclaim attempt
 *     that never touched the device.
 *   - Yocto: closes this handle's own `/dev/watchdogN` WITHOUT issuing
 *     `WDIOS_DISABLECARD` or the magic-close character 'V'.  Whether the
 *     kernel then keeps the timer running is the driver's call: in
 *     `watchdog_dev.c` (`watchdog_release`) a close without the magic
 *     character keeps the watchdog running (and logs "watchdog did not
 *     stop!") only when the driver advertises `WDIOF_MAGICCLOSE` or the
 *     kernel is built with `CONFIG_WATCHDOG_NOWAYOUT` or the driver's `nowayout=` parameter.  On a driver that
 *     advertises neither, the kernel stops the watchdog on close (and on
 *     process exit or crash), so no reset follows.  A caller that needs
 *     the guaranteed reset must confirm the board's watchdog driver
 *     reports `WDIOF_MAGICCLOSE` (`WDIOC_GETSUPPORT`, or
 *     `/sys/class/watchdog/watchdogN/options`) or runs a nowayout
 *     kernel.
 *
 * @param[in] wdt  Handle from @ref alp_wdt_open, or NULL.
 */
void alp_wdt_close(alp_wdt_t *wdt);

/**
 * @brief Query the capabilities of an opened watchdog handle.
 *
 * @param wdt  Handle from @ref alp_wdt_open, or NULL.
 * @return Pointer valid for the handle's lifetime; NULL if @p wdt is NULL.
 */
const alp_capabilities_t *alp_wdt_capabilities(const alp_wdt_t *wdt);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* ALP_WDT_H */
