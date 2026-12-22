/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * memset() / __aeabi_memset*() / __aeabi_memclr*() override for hard-float
 * -O2 Cortex-M55 images (CONFIG_ALP_SDK_FAST_MEMSET, issue #3205). See
 * src/common/alp_fast_memset_core.c for the why.
 *
 * Only the C library names live here. The unit test (tests/unit/fast_memset)
 * compiles this file with memset renamed, so it does not replace the host's.
 *
 * No multiple-definition risk: Zephyr links this module's library with
 * --whole-archive, so these symbols are already defined when the linker
 * reaches picolibc and compiler-rt, and it never pulls the archive members
 * that hold only these names. All six __aeabi_ names must stay defined
 * here: a missing one would pull a member that also defines the others.
 * picolibc's bzero() shares a member with __aeabi_memclr*(), but those
 * copies are weak and lose to the ones below.
 */

#include "alp_fast_memset_core.h"

void *memset(void *dst, int c, size_t n)
{
	return alp_fast_memset_core(dst, c, n);
}

/* Arm run-time ABI helpers (RTABI32, "Memory copying, clearing, and
 * setting"): compilers emit calls to these on their own. Note the argument
 * order of memset, (dest, n, c), which is NOT the C one. The 4 / 8 suffix
 * promises an aligned dest; the core needs no such promise. */
void __aeabi_memset(void *dst, size_t n, int c);
void __aeabi_memset4(void *dst, size_t n, int c) __attribute__((alias("__aeabi_memset")));
void __aeabi_memset8(void *dst, size_t n, int c) __attribute__((alias("__aeabi_memset")));
void __aeabi_memclr(void *dst, size_t n);
void __aeabi_memclr4(void *dst, size_t n) __attribute__((alias("__aeabi_memclr")));
void __aeabi_memclr8(void *dst, size_t n) __attribute__((alias("__aeabi_memclr")));

void __aeabi_memset(void *dst, size_t n, int c)
{
	(void)alp_fast_memset_core(dst, c, n);
}

void __aeabi_memclr(void *dst, size_t n)
{
	(void)alp_fast_memset_core(dst, 0, n);
}
