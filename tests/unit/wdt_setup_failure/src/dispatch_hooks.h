/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * CMakeLists.txt includes this in front of src/wdt_dispatch.c, so that a test
 * can interrupt a call between two of its steps (issue #3285).
 */
#ifndef DISPATCH_HOOKS_H
#define DISPATCH_HOOKS_H

#include "alp_slot_claim.h"

enum dispatch_point {
	NOWHERE = 0,
	BEFORE_ENTER, /* a feed or disable has not counted itself in yet */
	AFTER_LEAVE,  /* it has counted itself out, and has not looked for a close yet */
	BEFORE_CLOSE, /* a close has not done anything yet */
};

/* In test_wdt_close_in_irq.c. */
void dispatch_hook(enum dispatch_point point);

static inline bool hooked_op_enter(uint8_t *lifecycle, uint32_t *active_ops)
{
	dispatch_hook(BEFORE_ENTER);
	return alp_handle_op_enter(lifecycle, active_ops);
}

static inline bool hooked_take_marked_close(uint32_t *active_ops)
{
	dispatch_hook(AFTER_LEAVE);
	return alp_handle_take_marked_close(active_ops);
}

static inline bool hooked_begin_close(uint8_t *lifecycle, uint32_t *active_ops)
{
	dispatch_hook(BEFORE_CLOSE);
	return alp_handle_begin_close_any_context(lifecycle, active_ops);
}

#ifdef HOOK_THE_DISPATCHER
#define alp_handle_op_enter                hooked_op_enter
#define alp_handle_take_marked_close       hooked_take_marked_close
#define alp_handle_begin_close_any_context hooked_begin_close
#endif

#endif /* DISPATCH_HOOKS_H */
