/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Lock-free slot claim/release for the static handle + sidecar pools
 * used by the class dispatchers (src/<class>_dispatch.c) and the
 * Zephyr backends.  The pools used to claim slots with an unlocked
 * check-then-set, so two threads opening concurrently could both win
 * the same slot; these helpers make the claim a single atomic
 * compare-exchange instead.
 *
 * Compiler-builtin atomics (GCC/Clang __atomic_*) rather than an OS
 * mutex so the same header serves every ALP_OS backend -- the
 * dispatcher TUs compile for Zephyr today and are written to stay
 * portable to the yocto/baremetal trees, which have no k_mutex.  The
 * SDK already requires GCC/Clang (the backend registry rides on
 * __attribute__((section))), so the builtins are always available.
 *
 * Handle lifetime rule
 * --------------------
 * Slots are reused: after a close, the next open can return the same
 * address for a different object.  A handle pointer alone therefore does
 * not identify the object behind it.  Any object that keeps a pointer to
 * another handle must do one of these two things:
 *
 *   1. Keep the handle's generation next to the pointer, and compare it
 *      before every use.  The generation is a counter in the handle that
 *      the dispatcher raises on every claim.  It must sit after `in_use`,
 *      because a claim zeroes everything before `in_use`.
 *   2. Be told when the handle closes, and drop the pointer then.
 *
 * The lifecycle check in alp_handle_op_enter() does not replace this.  It
 * refuses a closed handle, but a reused slot is open again, so the call
 * would succeed on somebody else's object.
 *
 * Example of (1): src/gui_lvgl.c.  LVGL keeps a display pointer for as
 * long as the attachment lives, so `struct lvgl_binding` stores it together
 * with alp_display_slot_epoch(), and _flush_cb() drops the frame when the
 * two no longer match.  The counter is `epoch` in
 * src/backends/display/display_ops.h, raised in src/display_dispatch.c.
 */

#ifndef ALP_COMMON_SLOT_CLAIM_H
#define ALP_COMMON_SLOT_CLAIM_H

#include <stdbool.h>
#include <stdint.h>

#include "alp_thread_token.h"

/**
 * @brief Atomically claim a pool slot guarded by @p in_use.
 *
 * Compare-exchange false -> true with acquire semantics: exactly one
 * concurrent caller wins a free slot.  The winner may then initialise
 * the slot's other fields -- losers never touch a slot whose flag they
 * failed to flip.
 *
 * @param[in,out] in_use  The slot's in-use flag.
 * @return true when this caller claimed the slot.
 */
static inline bool alp_slot_try_claim(bool *in_use)
{
	bool expected = false;
	return __atomic_compare_exchange_n(
	    in_use, &expected, true, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
}

/**
 * @brief Whether a pool slot is currently claimed.
 *
 * Acquire-load counterpart to @ref alp_slot_try_claim -- pairs with
 * @ref alp_slot_release's release-store, so a caller that observes the
 * flag set also sees every field the claimer wrote before publishing it.
 *
 * For SWEEPING a pool (issue #1697: tearing down a radio's surviving
 * connections at close), not for claiming: it reports a moment-in-time
 * observation, so a slot may be freed by another thread the instant after
 * it returns true.  Callers must therefore be safe against acting on a
 * slot that has since been released -- the teardown ops in this tree are,
 * because each re-checks with its own compare-exchange and no-ops on a
 * lost race.  Never use this to gate a claim; use
 * @ref alp_slot_try_claim, which is atomic.
 *
 * @param[in] in_use  The slot's in-use flag.
 * @return true when the slot was claimed at the moment of the load.
 */
static inline bool alp_slot_is_claimed(const bool *in_use)
{
	return __atomic_load_n(in_use, __ATOMIC_ACQUIRE);
}

/**
 * @brief Return a slot to its pool.
 *
 * Release-store so every field written while the slot was held is
 * visible to the next claimer before the flag reads free.
 *
 * @param[in,out] in_use  The slot's in-use flag.
 */
static inline void alp_slot_release(bool *in_use)
{
	__atomic_store_n(in_use, false, __ATOMIC_RELEASE);
}

/**
 * @brief Sleep one scheduler tick -- the portable "wait, don't spin"
 *        primitive backing every sleep-poll wait in this header (issue
 *        #1114: a caller that instead busy-spins waiting on another
 *        thread's in-flight claim can starve that thread on a
 *        single-core preemptive-priority scheduler regardless of how
 *        short the wait "should" be).  Defined out-of-line in
 *        src/common/alp_slot_claim.c (needs an OS sleep header this
 *        header deliberately does not pull in -- see the file comment
 *        at the top of this header).
 *
 * Callers: a dispatcher that must poll-wait on ANOTHER thread's
 * in-progress claim before it can decide join-vs-allocate (e.g.
 * ble_dispatch.c's alp_ble_open(), issue #1118 round-2 dev review: a
 * second alp_ble_open() racing the first must not read the size-1 pool
 * as "full" just because the first opener has claimed the slot but not
 * yet published its refcount).
 */
void alp_slot_sleep_tick(void);

/**
 * @brief Atomically step a one-byte handle lifecycle state machine.
 *
 * Compare-exchange @p from -> @p to.  The dispatchers use this to make
 * transitions like idle -> transfer-in-flight and idle -> closing
 * mutually exclusive, which is what turns "close while another thread
 * is blocked in a transceive" from a use-after-free into a clean
 * ALP_ERR_BUSY.
 *
 * @param[in,out] state  Lifecycle byte inside the handle.
 * @param[in]     from   Expected current state.
 * @param[in]     to     Desired next state.
 * @return true when the transition happened.
 */
static inline bool alp_lifecycle_cas(uint8_t *state, uint8_t from, uint8_t to)
{
	return __atomic_compare_exchange_n(state, &from, to, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

/**
 * @brief Read a lifecycle byte with acquire semantics.
 *
 * @param[in] state  Lifecycle byte inside the handle.
 * @return Current state value.
 */
static inline uint8_t alp_lifecycle_get(const uint8_t *state)
{
	return __atomic_load_n(state, __ATOMIC_ACQUIRE);
}

/**
 * @brief Write a lifecycle byte with release semantics.
 *
 * @param[in,out] state  Lifecycle byte inside the handle.
 * @param[in]     value  New state value.
 */
static inline void alp_lifecycle_set(uint8_t *state, uint8_t value)
{
	__atomic_store_n(state, value, __ATOMIC_RELEASE);
}

/* --------------------------------------------------------------------
 * Generic open/op/close guard (issue #629).
 *
 * The I2C/SPI *target* handles above hand-roll a lifecycle CAS
 * (UNOPENED -> IDLE -> CLOSING) because their close() can afford to
 * return ALP_ERR_BUSY when a transfer is in flight -- alp_status_t is
 * their existing return type.  Every *controller*-mode class
 * (gpu2d/uart/gpio/can/i2c/spi) instead ships a `void alp_*_close()`
 * that predates this fix; changing that return type is an ABI break
 * this ticket does not take.  These three helpers give those classes
 * the same race-freedom with a "close blocks until idle" contract
 * instead of "close refuses while busy":
 *
 *   - alp_handle_op_enter()  -- call before touching backend state;
 *     false means the handle is closed/closing, caller must bail
 *     with NOT_READY without touching state.
 *   - alp_handle_op_leave()  -- call after, unconditionally, on every
 *     exit path (including the false branch is NOT needed there --
 *     op_enter already backed the counter out).
 *   - alp_handle_begin_close_blocking() -- CAS OPEN -> CLOSING (false =
 *     already closing/closed/never-opened, caller's close() is then a
 *     no-op, matching every existing void-close idempotency contract),
 *     then sleep-poll waits until every op that entered before the CAS
 *     has left.
 *
 * The count-then-check order in alp_handle_op_enter is what removes
 * the TOCTOU window: the increment always happens before the
 * lifecycle read, so an op that observes OPEN is guaranteed counted
 * before alp_handle_begin_close_blocking's wait can pass, and an op
 * that loses the race to a CLOSING transition backs its own count back
 * out before touching backend state.
 *
 * Round-2 dev review: this drain used to have TWO entry points -- a
 * short-op alp_handle_begin_close() that busy-spun the wait, and
 * alp_handle_begin_close_blocking() that sleep-polled it, picked per
 * call site on whether the ops behind that handle were "always short"
 * or could genuinely block on a caller `timeout_ms`. Issue #1114 found
 * the busy-spin unsafe UNCONDITIONALLY (a higher-priority closing
 * thread spinning never yields the core to a lower-priority op thread
 * on Zephyr's preemptive scheduler, regardless of how short that op
 * "should" be), so alp_handle_begin_close() became a pure wrapper over
 * the sleep-poll drain -- at which point the two names described
 * IDENTICAL behaviour. Every call site has been repointed at
 * alp_handle_begin_close_blocking() directly and the short-op name
 * removed, so there is now exactly one close-drain entry point (plus
 * the self-aware variant below for the callback-reentrancy case). */
#define ALP_HANDLE_LC_UNOPENED 0u
#define ALP_HANDLE_LC_OPEN     1u
#define ALP_HANDLE_LC_CLOSING  2u

/**
 * @brief Enter a synchronous backend op, gated on the handle being open.
 *
 * @param[in,out] lifecycle   Handle lifecycle byte (ALP_HANDLE_LC_*).
 * @param[in,out] active_ops  Handle's in-flight-op counter.
 * @return true if the op may proceed (counted); false if the handle
 *         is closed/closing -- the counter has already been backed out.
 */
static inline bool alp_handle_op_enter(uint8_t *lifecycle, uint32_t *active_ops)
{
	__atomic_fetch_add(active_ops, 1u, __ATOMIC_ACQ_REL);
	if (alp_lifecycle_get(lifecycle) == ALP_HANDLE_LC_OPEN) {
		return true;
	}
	__atomic_fetch_sub(active_ops, 1u, __ATOMIC_ACQ_REL);
	return false;
}

/**
 * @brief Leave a synchronous backend op entered via alp_handle_op_enter().
 *
 * @param[in,out] active_ops  Handle's in-flight-op counter.
 */
static inline void alp_handle_op_leave(uint32_t *active_ops)
{
	__atomic_fetch_sub(active_ops, 1u, __ATOMIC_ACQ_REL);
}

/**
 * @brief Begin closing a handle: gate out new ops, then sleep-poll drain
 *        in-flight ones.
 *
 * CAS OPEN -> CLOSING, then wait for every op counted before the CAS to
 * leave. The drain SLEEPS between polls (never busy-spins -- issue
 * #1114: a spinning closer thread never yields the core to a strictly
 * lower-priority op thread on a single-core preemptive-priority
 * scheduler, no matter how short that op is), so this is equally safe
 * for a handle whose ops are always short AND one that counts an op
 * taking a caller `timeout_ms` (a real link-layer/broker/transfer
 * round-trip). This is the generalisation of rpc_dispatch.c's
 * _rpc_begin_close()/_rpc_drain() (GHSA-xhm8-7f87-93q5) to the shared
 * handle-pool helpers: same sleep-poll-never-spin rationale, same
 * portable sleep-tick primitive (see src/common/alp_slot_claim.c).
 * Defined out-of-line in src/common/alp_slot_claim.c (not inline here)
 * because the sleep primitive needs an OS header (k_sleep / nanosleep)
 * this header deliberately does not pull in -- see the file comment at
 * the top of this header.
 *
 * @param[in,out] lifecycle   Handle lifecycle byte (ALP_HANDLE_LC_*).
 * @param[in,out] active_ops  Handle's in-flight-op counter.
 * @return true if this caller won the OPEN -> CLOSING transition and
 *         may now tear the handle down; false if it was already
 *         closed/closing/never-opened (caller's close() is a no-op).
 */
bool alp_handle_begin_close_blocking(uint8_t *lifecycle, uint32_t *active_ops);

/**
 * @brief Sleep-poll wait for @p active_ops to reach 0 -- the drain half
 *        of alp_handle_begin_close_blocking(), without the CAS.
 *
 * Used by a close protocol that needs to elect single ownership by
 * some OTHER means before deciding whether/when to drain (e.g. a
 * two-step shutdown()/destroy() split for a backend with a worker
 * thread -- see can_ops.h's alp_can_close_finalize(), issue #756,
 * mirroring rpc_dispatch.c's _rpc_drain()).
 *
 * @param[in,out] active_ops  Handle's in-flight-op counter.
 */
void alp_handle_drain_blocking(uint32_t *active_ops);

/**
 * @brief First half of a cancelling close: CAS OPEN -> CLOSING, then
 *        publish @p closing so a blocked op can see it.
 *
 * Used by handle classes whose ops block (camera capture, hwsem lock,
 * audio read/write, BLE GATT).  The closer runs the backend's cancel()
 * hook and then alp_handle_drain_blocking() -- together the same drain
 * alp_handle_begin_close_blocking() performs, with a wake-up in between.
 * The flag is level-triggered (never cleared before the slot is
 * re-claimed), so a waiter that has not yet reached its wait still
 * sees it.
 *
 * @return false if the handle was not OPEN (idempotent close).
 */
static inline bool alp_handle_mark_closing(uint8_t *lifecycle, bool *closing)
{
	if (!alp_lifecycle_cas(lifecycle, ALP_HANDLE_LC_OPEN, ALP_HANDLE_LC_CLOSING)) {
		return false;
	}
	__atomic_store_n(closing, true, __ATOMIC_RELEASE);
	return true;
}

/* --------------------------------------------------------------------
 * Reentrant self-close guard (issue #756).
 *
 * A handle op that invokes an application callback SYNCHRONOUSLY,
 * inline, before returning (alp_mqtt_loop()'s message callback,
 * alp_ble_scan_start()'s scan callback) can have that callback call
 * close() on its OWN handle, on the SAME thread and call stack that is
 * still inside the op's own alp_handle_op_enter() count.
 * alp_handle_begin_close_blocking() above would sleep-poll forever in
 * that case: the count it is waiting to see drop to zero cannot drop
 * until this very thread returns from the op, which it cannot do while
 * it is asleep inside close().
 *
 * The two helpers below split the close in two so the callback-
 * invoking op's OWN wrapper can finish the close AFTER it leaves,
 * instead of the reentrant close() call blocking on itself -- the same
 * "defer teardown to the context that can safely run it" shape
 * rpc_dispatch.c/src/backends/rpc/yocto_drv.c use for a worker-thread
 * self-close (GHSA-xhm8-7f87-93q5), specialised here for a callback
 * that runs on the calling thread's own stack rather than a separate
 * worker thread.
 *
 * Usage (see src/mqtt_dispatch.c's alp_mqtt_loop()/alp_mqtt_close() or
 * src/ble_dispatch.c's alp_ble_scan_start()/alp_ble_close()):
 *
 *   op wrapper (the one that may invoke a callback synchronously):
 *     alp_handle_op_enter(...);
 *     bool cb_owner = alp_handle_cb_enter(&h->cb_thread, &h->cb_active);
 *     rc = ops->the_op(...);            // may synchronously self-close
 *     alp_handle_cb_leave(&h->cb_thread, &h->cb_active, cb_owner);
 *     // Consume close_pending BEFORE op_leave (dev-review follow-up):
 *     // this thread still holds its own counted op here, so `h` cannot
 *     // yet be freed by anyone -- a concurrent EXTERNAL closer's own
 *     // drain cannot complete until the op_leave below runs.  Reading
 *     // close_pending any LATER (after op_leave) would race that
 *     // external closer, which is free the instant active_ops hits 0.
 *     bool self_closed = alp_handle_take_deferred_close(&h->close_pending);
 *     alp_handle_op_leave(&h->active_ops);
 *     if (self_closed) {
 *         // begin_close_selfaware()'s CAS already elected this thread
 *         // the unique owner of this handle's close -- safe to drain
 *         // (any OTHER concurrent op) and tear down, exactly like the
 *         // ALP_HANDLE_CLOSE_NOW path alp_*_close() runs itself.
 *         alp_handle_drain_blocking(&h->active_ops);
 *         ops->close(...); lifecycle_set(UNOPENED); free the slot.
 *     }
 *
 *   close():
 *     alp_handle_close_mode_t mode;
 *     if (!alp_handle_begin_close_selfaware(&h->lifecycle, &h->active_ops,
 *                                           &h->cb_active, &h->cb_thread,
 *                                           &mode, &h->close_pending)) {
 *         return; // already closing/closed/never-opened -- no-op
 *     }
 *     if (mode == ALP_HANDLE_CLOSE_DEFERRED) {
 *         return; // the op wrapper above finishes the close once it leaves
 *     }
 *     // mode == ALP_HANDLE_CLOSE_NOW: active_ops already drained to 0.
 *     ops->close(...); lifecycle_set(UNOPENED); free the slot.
 *
 * Known limitation (documented, not defended): the marker tracks at
 * most ONE thread per handle -- the first one to claim it with
 * alp_handle_cb_enter().  A second thread that overlaps a
 * callback-invoking op on the SAME handle (alp_mqtt_loop()/
 * alp_ble_scan_start() from two threads is discouraged usage for these
 * single-broker/single-radio classes, matching alp_rpc_call()'s own
 * single-sync-slot design) does NOT overwrite the owner's marker or
 * clear it on its way out, so the owner's self-close stays detectable;
 * a self-close from the non-owner's callback is not recognised.
 */

/** @brief Whether a self-close was detected by
 *         alp_handle_begin_close_selfaware(). */
typedef enum {
	/** No self-close: active_ops has ALREADY been drained to 0 on
	 *  return.  Safe to tear the handle down right here. */
	ALP_HANDLE_CLOSE_NOW = 0,
	/** The calling thread is the SAME thread currently running this
	 *  handle's callback-invoking op.  active_ops has NOT been
	 *  drained -- the caller must return immediately without touching
	 *  backend state; the op's own wrapper finishes the close (see
	 *  alp_handle_take_deferred_close()) once it leaves. */
	ALP_HANDLE_CLOSE_DEFERRED = 1,
} alp_handle_close_mode_t;

/**
 * @brief Mark the calling thread as "inside this handle's callback-
 *        invoking op" (issue #756).  Call before invoking the backend
 *        op that may synchronously run an application callback.
 *
 * Only ONE thread at a time owns the marker: the CAS false -> true
 * elects the owner, and a second concurrent caller on the same handle
 * (whose backend call is typically rejected with BUSY) neither
 * overwrites cb_thread nor, via alp_handle_cb_leave(), clears the
 * owner's cb_active.  Pass the returned flag to alp_handle_cb_leave().
 *
 * @param[out] cb_thread  Set to this thread's token (owner only).
 * @param[out] cb_active  Claimed false -> true (acq_rel CAS).
 * @return true if this call claimed the marker (the caller must pass
 *         true to alp_handle_cb_leave()); false if another thread
 *         already owns it.
 */
static inline bool alp_handle_cb_enter(uintptr_t *cb_thread, bool *cb_active)
{
	bool expected = false;
	if (!__atomic_compare_exchange_n(
	        cb_active, &expected, true, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
		return false;
	}
	/* Published after the CAS: a closer that sees cb_active==true while
	 * this store is still pending reads cb_thread == 0 (cb_leave zeroes
	 * it first) which never matches a live thread token. */
	__atomic_store_n(cb_thread, alp_thread_token_self(), __ATOMIC_RELEASE);
	return true;
}

/**
 * @brief Clear the "inside this handle's callback-invoking op" marker.
 *        Call right after the backend op returns, BEFORE
 *        alp_handle_op_leave().
 *
 * @param[out] cb_thread  Zeroed (owner only).
 * @param[out] cb_active  Set false (release store; owner only).
 * @param[in]  owned      Return value of the matching
 *                        alp_handle_cb_enter(); a non-owner leaves the
 *                        marker untouched.
 */
static inline void alp_handle_cb_leave(uintptr_t *cb_thread, bool *cb_active, bool owned)
{
	if (!owned) {
		return;
	}
	__atomic_store_n(cb_thread, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(cb_active, false, __ATOMIC_RELEASE);
}

/**
 * @brief Self-close-aware begin-close (issue #756).  See this
 *        section's block comment above for the full usage contract.
 *
 * @param[in,out] lifecycle     Handle lifecycle byte (ALP_HANDLE_LC_*).
 * @param[in,out] active_ops    Handle's in-flight-op counter.
 * @param[in]     cb_active     Set by alp_handle_cb_enter()/_leave().
 * @param[in]     cb_thread     Set by alp_handle_cb_enter().
 * @param[out]    mode          ALP_HANDLE_CLOSE_NOW or _DEFERRED; only
 *                               meaningful when this function returns true.
 * @param[out]    close_pending Set true on the DEFERRED path; consumed
 *                               by alp_handle_take_deferred_close().
 * @return true if this caller won the OPEN -> CLOSING transition
 *         (false = already closing/closed/never-opened, caller's
 *         close() is a no-op -- matches every other void-close
 *         idempotency contract in this header).
 */
bool alp_handle_begin_close_selfaware(uint8_t                 *lifecycle,
                                      uint32_t                *active_ops,
                                      const bool              *cb_active,
                                      const uintptr_t         *cb_thread,
                                      alp_handle_close_mode_t *mode,
                                      bool                    *close_pending);

/**
 * @brief Atomically consume a pending deferred self-close (issue #756,
 *        dev-review follow-up).  Call from the callback-invoking op's
 *        own wrapper AFTER the backend op returns but BEFORE
 *        alp_handle_op_leave() -- see this section's usage contract
 *        above.
 *
 * Reading (and clearing) close_pending here, while this thread still
 * holds its own counted op, is what makes this race-free: a concurrent
 * EXTERNAL close cannot free the handle until active_ops drains to 0,
 * which cannot happen before the caller's OWN alp_handle_op_leave()
 * runs.  Doing this check any later (after op_leave, the pre-fix
 * ordering) let a genuine external closer -- whose own drain unblocks
 * the instant this op leaves -- free the handle while this thread was
 * still about to dereference it to check close_pending, an exact
 * use-after-free / double-free window.
 *
 * @param[in,out] close_pending Set by alp_handle_begin_close_selfaware();
 *                               atomically cleared here.
 * @return true if a self-close was pending (now consumed) -- the
 *         caller uniquely owns this handle's teardown from here: call
 *         alp_handle_op_leave(), THEN alp_handle_drain_blocking()
 *         (safe now -- this thread has already left), THEN run
 *         ops->close(), set UNOPENED, release the slot.  false if
 *         nothing was pending (the common case) -- the caller must not
 *         touch the handle again after alp_handle_op_leave().
 */
static inline bool alp_handle_take_deferred_close(bool *close_pending)
{
	return __atomic_exchange_n(close_pending, false, __ATOMIC_ACQ_REL);
}

/* --------------------------------------------------------------------
 * Close from an interrupt (issue #3285).
 *
 * A callback that runs in an interrupt can close a handle while the
 * interrupted thread is inside an op on it.  That op cannot leave before
 * the interrupt returns, so the closer must not wait.  The #756 marker
 * above does not see this case: the callback was not started by the op, and
 * in an interrupt alp_thread_token_self() names the interrupted thread.
 *
 * So the closer only marks the handle, and whoever finds it marked with no
 * op inside finishes the close.  The mark is a bit of active_ops itself: one
 * atomic step then tells an op that leaves whether it was the last one of a
 * marked handle, and the step that takes the mark away has one winner.
 * Only compiler atomics are used, so this also works in an NMI.
 *
 * Usage (see src/wdt_dispatch.c):
 *
 *   close():
 *     if (alp_handle_begin_close_any_context(&h->lifecycle, &h->active_ops))
 *         teardown(h);
 *   op, instead of alp_handle_op_leave(), and also after an
 *   alp_handle_op_enter() that returned false (its count may have been the one
 *   the closer saw):
 *     alp_handle_op_leave(...);          (not after a refused op_enter)
 *     if (alp_handle_take_marked_close(&h->active_ops)) teardown(h);
 *
 * Every op of the class has to do that, or a marked handle is never freed.
 * teardown() then runs in whichever context finishes the close, so the
 * backend's close() must be safe in an interrupt too, and it must stop the
 * callbacks. */
#define ALP_HANDLE_OPS_CLOSE_MARK (1u << 31)

/** @brief Whether the caller runs in an interrupt (an NMI counts).  Always
 *         false on Linux and bare metal, where close() may wait. */
bool alp_in_interrupt(void);

/**
 * @brief Take over a marked close if no op is inside the handle any more.
 *
 * @param[in,out] active_ops  Handle's in-flight-op counter.
 * @return true if the caller now has to tear the handle down (exactly one
 *         caller gets this for each marked close).
 */
static inline bool alp_handle_take_marked_close(uint32_t *active_ops)
{
	uint32_t expected = ALP_HANDLE_OPS_CLOSE_MARK;

	return __atomic_compare_exchange_n(
	    active_ops, &expected, 0u, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

/**
 * @brief alp_handle_begin_close_blocking() for a class whose handles may be
 *        closed in an interrupt.  Waits in a thread, marks in an interrupt.
 *
 * @param[in,out] lifecycle   Handle lifecycle byte (ALP_HANDLE_LC_*).
 * @param[in,out] active_ops  Handle's in-flight-op counter.
 * @return true if the caller has to tear the handle down now; false if it was
 *         not open, or if the last op inside finishes the close.
 */
bool alp_handle_begin_close_any_context(uint8_t *lifecycle, uint32_t *active_ops);

#endif /* ALP_COMMON_SLOT_CLAIM_H */
