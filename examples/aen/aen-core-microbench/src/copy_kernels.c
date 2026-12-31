/*
 * Copyright (c) 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * The memcpy() candidates of aen-core-microbench, see copy_kernels.h.
 *
 * THE MEMCPY TRAP: GCC and Clang may recognise a copy loop and replace it with
 * a call to memcpy().  The line would then time the C library under another
 * name.  CMakeLists.txt compiles this file with the loop-to-memcpy rewrite and
 * auto-vectorisation off (the latter so copy_ldm() stays an integer loop when
 * the FPU is on).  After a change here, read the disassembly: no function in
 * this file may branch to memcpy.
 */

#include <stdint.h>

#include "copy_kernels.h"

#if defined(COPY_HAS_MVE)
#include <arm_mve.h>
#endif

/* A word at any byte address.  On the M55 this is one LDR, which may be
 * unaligned on Normal memory (the TCMs, SRAM, MRAM). */
struct __attribute__((packed)) any_word {
	uint32_t v;
};

#define LOAD_WORD(p) (((const struct any_word *)(p))->v)

/* Test-only, as ALP_FAST_MEMCPY_CORE_ASSERT_ALIGN is for the SDK's word loop:
 * the host accepts unaligned words, so a wrong prologue or branch still copies
 * the right bytes there.  tests/unit/fast_memcpy defines it. */
#if defined(COPY_KERNELS_ASSERT_ALIGN)
#include <stdlib.h>
#define ASSERT_WORD_ALIGNED(p) \
	do { \
		if (((uintptr_t)(p) & 3u) != 0u) { \
			abort(); \
		} \
	} while (0)
#else
#define ASSERT_WORD_ALIGNED(p) ((void)0)
#endif

void *copy_ldm(void *restrict dst, const void *restrict src, size_t n)
{
	uint8_t       *d = dst;
	const uint8_t *s = src;

	/* LDM and STM need word addresses: bring the destination to one first. */
	while (n != 0u && ((uintptr_t)d & 3u) != 0u) {
		*d++ = *s++;
		n--;
	}

	if (((uintptr_t)s & 3u) == 0u) {
		while (n >= 32u) {
#if defined(__arm__)
			__asm__ volatile("ldmia %[s]!, {r3, r4, r5, r6, r8, r9, r10, r12}\n\t"
			                 "stmia %[d]!, {r3, r4, r5, r6, r8, r9, r10, r12}"
			                 : [d] "+r"(d), [s] "+r"(s)
			                 :
			                 : "r3", "r4", "r5", "r6", "r8", "r9", "r10", "r12", "memory");
#else
			ASSERT_WORD_ALIGNED(d);
			ASSERT_WORD_ALIGNED(s);
			for (int i = 0; i < 8; i++) {
				((uint32_t *)d)[i] = ((const uint32_t *)s)[i];
			}
			d += 32;
			s += 32;
#endif
			n -= 32u;
		}
	} else {
		/* The source stays off a word boundary, where LDM faults: eight
		 * unaligned LDR, then one STM to the aligned destination. */
		while (n >= 32u) {
#if defined(__arm__)
			__asm__ volatile("ldr r3, [%[s]], #4\n\t"
			                 "ldr r4, [%[s]], #4\n\t"
			                 "ldr r5, [%[s]], #4\n\t"
			                 "ldr r6, [%[s]], #4\n\t"
			                 "ldr r8, [%[s]], #4\n\t"
			                 "ldr r9, [%[s]], #4\n\t"
			                 "ldr r10, [%[s]], #4\n\t"
			                 "ldr r12, [%[s]], #4\n\t"
			                 "stmia %[d]!, {r3, r4, r5, r6, r8, r9, r10, r12}"
			                 : [d] "+r"(d), [s] "+r"(s)
			                 :
			                 : "r3", "r4", "r5", "r6", "r8", "r9", "r10", "r12", "memory");
#else
			ASSERT_WORD_ALIGNED(d);
			for (int i = 0; i < 8; i++) {
				((uint32_t *)d)[i] = LOAD_WORD(s + 4 * i);
			}
			d += 32;
			s += 32;
#endif
			n -= 32u;
		}
	}

	while (n >= 4u) {
		ASSERT_WORD_ALIGNED(d);
		*(uint32_t *)d = LOAD_WORD(s);
		d += 4;
		s += 4;
		n -= 4u;
	}

	while (n != 0u) {
		*d++ = *s++;
		n--;
	}

	return dst;
}

#if defined(COPY_HAS_MVE)
void *copy_mve(void *restrict dst, const void *restrict src, size_t n)
{
	uint8_t       *d = dst;
	const uint8_t *s = src;

	/* vctp8q(left) enables min(left, 16) byte lanes.  A compiler may turn
	 * this shape into a DLSTP/LETP low-overhead loop; the disassembly says
	 * which form a build got. */
	for (int32_t left = (int32_t)n; left > 0; left -= 16) {
		const mve_pred16_t lanes = vctp8q((uint32_t)left);

		vstrbq_p_u8(d, vldrbq_z_u8(s, lanes), lanes);
		d += 16;
		s += 16;
	}

	return dst;
}
#endif
