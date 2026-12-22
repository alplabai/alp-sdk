/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Doubleword memset core (CONFIG_ALP_SDK_FAST_MEMSET, issue #3205).
 *
 * WHY THIS EXISTS: turning the FPU on in a -O2 image makes the toolchain's
 * prebuilt picolibc supply memset() from memset-thumb2.S, whose bulk loop
 * stores one word per instruction. On a Cortex-M55 that is slower than the
 * generic C memset() an FPU-off image links (docs/bench/cpu-benchmarks.md,
 * table 3). The loop below stores doublewords, which GCC and Clang both
 * compile to `strd`.
 *
 * TWO THINGS THE COMPILER MUST NOT DO HERE:
 *
 *  1. Turn a loop back into a memset() call. This function is memset(), so
 *     that call would recurse until the stack overflows. GCC does it in
 *     -ftree-loop-distribute-patterns, Clang in its loop-idiom pass;
 *     ALP_FAST_MEMSET_NO_IDIOM switches it off for each of them.
 *  2. Use an FP or MVE register. memset() runs in early boot (clearing
 *     .bss) and in interrupt handlers, where the coprocessor may still be
 *     disabled or its registers may belong to an interrupted thread. Both
 *     compilers vectorise this file at -O2 unless told not to, so
 *     zephyr/CMakeLists.txt passes -mgeneral-regs-only (GCC) or
 *     -mno-implicit-float (Clang).
 *
 * tests/scripts/test_fast_memset_core_build_guard.py checks both on the
 * compiled object, with GCC and with Clang.
 */

#include "alp_fast_memset_core.h"

#include <stdint.h>

#if defined(__clang__)
#define ALP_FAST_MEMSET_NO_IDIOM __attribute__((no_builtin("memset")))
#else
#define ALP_FAST_MEMSET_NO_IDIOM __attribute__((optimize("no-tree-loop-distribute-patterns")))
#endif

/* The buffer can hold objects of any type, so the wide stores must be
 * exempt from strict aliasing. */
typedef uint16_t __attribute__((may_alias)) alias_u16_t;
typedef uint32_t __attribute__((may_alias)) alias_u32_t;
typedef uint64_t __attribute__((may_alias)) alias_u64_t;

/* Test-only alignment check, enabled by tests/unit/fast_memset alone. The
 * host tolerates unaligned stores, so a broken alignment prologue would
 * still write the right bytes there; a Cortex-M `strd` would fault. */
#ifdef ALP_FAST_MEMSET_CORE_ASSERT_ALIGN
#include <stdlib.h>
#define ALP_FAST_MEMSET_ASSERT_ALIGNED(p, size) \
	do { \
		if (((uintptr_t)(p) % (size)) != 0U) { \
			abort(); \
		} \
	} while (0)
#else
#define ALP_FAST_MEMSET_ASSERT_ALIGNED(p, size) ((void)0)
#endif

ALP_FAST_MEMSET_NO_IDIOM void *alp_fast_memset_core(void *dst, int c, size_t n)
{
	uint8_t      *d   = dst;
	const uint8_t u8  = (uint8_t)c;
	uint32_t      u32 = u8 * 0x01010101U;

	/* The prologue below consumes up to 7 bytes, so it needs n >= 8. */
	if (n >= 8U) {
		uint64_t     u64 = ((uint64_t)u32 << 32) | u32;
		alias_u64_t *d64;

		/* Reach 8-byte alignment with at most one store of each size. */
		if (((uintptr_t)d & 1U) != 0U) {
			*d = u8;
			d += 1;
			n -= 1U;
		}
		if (((uintptr_t)d & 2U) != 0U) {
			ALP_FAST_MEMSET_ASSERT_ALIGNED(d, 2U);
			*(alias_u16_t *)d = (uint16_t)u32;
			d += 2;
			n -= 2U;
		}
		if (((uintptr_t)d & 4U) != 0U) {
			ALP_FAST_MEMSET_ASSERT_ALIGNED(d, 4U);
			*(alias_u32_t *)d = u32;
			d += 4;
			n -= 4U;
		}

		d64 = (alias_u64_t *)d;
		ALP_FAST_MEMSET_ASSERT_ALIGNED(d64, 8U);

		/* 64 bytes per iteration keeps the loop overhead small. */
		while (n >= 64U) {
			d64[0] = u64;
			d64[1] = u64;
			d64[2] = u64;
			d64[3] = u64;
			d64[4] = u64;
			d64[5] = u64;
			d64[6] = u64;
			d64[7] = u64;
			d64 += 8;
			n -= 64U;
		}
		while (n >= 8U) {
			*d64++ = u64;
			n -= 8U;
		}

		d = (uint8_t *)d64;
	}

	/* 0 to 7 bytes left. */
	while (n > 0U) {
		*d++ = u8;
		n--;
	}

	return dst;
}
