/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * memset() / __aeabi_memset*() / __aeabi_memclr*() override for -O2
 * Cortex-M55 images with the FPU on (CONFIG_ALP_SDK_FAST_MEMSET, #3205).
 *
 * WHY THIS EXISTS: the toolchain ships picolibc prebuilt, one build per
 * option set, and the builds an FPU-on image links have a slow memset() for
 * this core: a loop of single-word stores (GCC, and Clang with the
 * hard-float ABI) or a byte loop (Clang with the softfp ABI). The code below
 * stores doublewords, which both compilers turn into `strd`.
 *
 * WHAT THE COMPILER MUST NOT DO HERE:
 *
 *  1. Turn a loop back into a memset() call. This IS memset(), so that
 *     call would recurse until the stack overflows. GCC does it in
 *     -ftree-loop-distribute-patterns, Clang in its loop-idiom pass, for
 *     simpler loops than the one below today; FILL_ATTR switches it off for
 *     each of them, so that no later edit or compiler can bring it in.
 *  2. Use an FP or MVE register. memset() runs in early boot (clearing
 *     .bss) and in interrupt handlers, where the coprocessor may still be
 *     disabled or its registers may belong to an interrupted thread.
 *     zephyr/CMakeLists.txt passes -mgeneral-regs-only (GCC) or
 *     -mno-implicit-float (Clang).
 *  3. Merge stores into unaligned ones, which device memory and
 *     CCR.UNALIGN_TRP do not allow. zephyr/CMakeLists.txt passes
 *     -mno-unaligned-access.
 *  4. Add instrumentation hooks or coverage counters, which may call
 *     memset() themselves. NO_INSTRUMENT, for every function here.
 *
 * tests/scripts/test_fast_memset_build_guard.py checks all four on the
 * compiled object, with GCC and with Clang. tests/unit/fast_memset checks
 * the results.
 *
 * NO MULTIPLE-DEFINITION RISK: Zephyr links this module's library with
 * --whole-archive, so these symbols are already defined when the linker
 * reaches picolibc and compiler-rt, and it never pulls the archive members
 * that hold only these names. All six __aeabi_ names must stay defined
 * here: a missing one would pull a member that also defines the others.
 * picolibc's bzero() shares a member with __aeabi_memclr*(), but those
 * copies are weak and lose to the ones below.
 */

#include <stddef.h>
#include <stdint.h>

#define NO_INSTRUMENT __attribute__((no_instrument_function, no_profile_instrument_function))

#if defined(__clang__)
#define FILL_ATTR NO_INSTRUMENT __attribute__((no_builtin("memset")))
#define NO_UNROLL _Pragma("clang loop unroll(disable)")
#define LOOP_TAIL inline __attribute__((always_inline))
#else
/* The last two options only save instructions in fill_large(): GCC would otherwise
 * recompute the pointer after the loop from the start address, and the block
 * count from the end address. */
#define FILL_ATTR \
	NO_INSTRUMENT \
	__attribute__((optimize("no-tree-loop-distribute-patterns", "no-tree-scev-cprop", "no-ivopts")))
#define NO_UNROLL _Pragma("GCC unroll 1")
/* A real call: with the tail inlined, GCC addresses it from the pointer of
 * the last iteration and copies that pointer in every iteration. */
#define LOOP_TAIL __attribute__((noinline, used))
#endif

/* The buffer can hold objects of any type, so the wide stores must be
 * exempt from strict aliasing. */
typedef uint16_t __attribute__((may_alias)) alias_u16_t;
typedef uint32_t __attribute__((may_alias)) alias_u32_t;

/* Test-only alignment check, enabled by tests/unit/fast_memset alone: the
 * host tolerates unaligned stores, a Cortex-M `strd` faults on them. */
#ifdef ALP_FAST_MEMSET_ASSERT_ALIGN
#include <stdlib.h>
#define ASSERT_ALIGNED(p, size) \
	do { \
		if (((uintptr_t)(p) % (size)) != 0U) { \
			abort(); \
		} \
	} while (0)
#else
#define ASSERT_ALIGNED(p, size) ((void)0)
#endif

/* Store v into eight bytes. Two words, not one uint64_t: both compilers
 * pair them into `strd Rt, Rt` and need no second register for v. */
#define STORE8(w, i, v) \
	do { \
		(w)[2 * (i)]     = (v); \
		(w)[2 * (i) + 1] = (v); \
	} while (0)

/* Fill the last n % 64 bytes from the 8-byte aligned w. Each bit of n
 * selects one block, so there is no loop and no byte-by-byte tail. */
static inline __attribute__((always_inline)) NO_INSTRUMENT void
fill_tail(alias_u32_t *w, uint32_t v, size_t n)
{
	uint8_t *d;

	ASSERT_ALIGNED(w, 8U);
	w = __builtin_assume_aligned(w, 8);

	if ((n & 48U) != 0U) {
		if ((n & 32U) != 0U) {
			STORE8(w, 0, v);
			STORE8(w, 1, v);
			STORE8(w, 2, v);
			STORE8(w, 3, v);
			w += 8;
		}
		if ((n & 16U) != 0U) {
			STORE8(w, 0, v);
			STORE8(w, 1, v);
			w += 4;
		}
	}
	if ((n & 8U) != 0U) {
		STORE8(w, 0, v);
		w += 2;
	}
	if ((n & 7U) == 0U) {
		return;
	}
	if ((n & 4U) != 0U) {
		*w++ = v;
	}
	d = (uint8_t *)w;
	if ((n & 2U) != 0U) {
		*(alias_u16_t *)d = (uint16_t)v;
		d += 2;
	}
	if ((n & 1U) != 0U) {
		*d = (uint8_t)v;
	}
}

/* The tail after fill_large()'s loop. */
FILL_ATTR static LOOP_TAIL void *fill_end(void *dst, uint32_t v, size_t n, alias_u32_t *w)
{
	fill_tail(w, v, n);

	return dst;
}

/* n >= 64, w 8-byte aligned. A function of its own, so that short fills do
 * not save the registers its loop needs. `used` stops Clang from dropping
 * the dst argument, which would cost the caller its tail call. */
FILL_ATTR static __attribute__((noinline, used)) void *
fill_large(void *dst, uint32_t v, size_t n, alias_u32_t *w)
{
	size_t blocks = n / 64U;

	if (blocks == 0U) {
		__builtin_unreachable();
	}
	ASSERT_ALIGNED(w, 8U);
	w = __builtin_assume_aligned(w, 8);

	NO_UNROLL
	do {
		STORE8(w, 0, v);
		STORE8(w, 1, v);
		STORE8(w, 2, v);
		STORE8(w, 3, v);
		STORE8(w, 4, v);
		STORE8(w, 5, v);
		STORE8(w, 6, v);
		STORE8(w, 7, v);
		w += 16;
	} while (--blocks != 0U);

	if (n % 64U != 0U) {
		return fill_end(dst, v, n, w);
	}

	return dst;
}

/* memset(), under a name the compiler does not know: a call to memset() from
 * __aeabi_memclr() below could be compiled into a call to __aeabi_memclr(). */
void *alp_fast_memset(void *dst, int c, size_t n);

FILL_ATTR void *alp_fast_memset(void *dst, int c, size_t n)
{
	uint8_t      *d  = dst;
	const uint8_t u8 = (uint8_t)c;

	if (n < 8U) {
		if ((n & 4U) != 0U) {
			d[0] = u8;
			d[1] = u8;
			d[2] = u8;
			d[3] = u8;
			d += 4;
		}
		if ((n & 2U) != 0U) {
			d[0] = u8;
			d[1] = u8;
			d += 2;
		}
		if ((n & 1U) != 0U) {
			d[0] = u8;
		}
		return dst;
	}

	const uint32_t v    = u8 * 0x01010101U;
	const size_t   head = -(uintptr_t)dst & 7U; /* bytes to 8-byte alignment */

	if (head != 0U) {
		if ((head & 1U) != 0U) {
			*d++ = u8;
		}
		if ((head & 2U) != 0U) {
			ASSERT_ALIGNED(d, 2U);
			*(alias_u16_t *)d = (uint16_t)v;
			d += 2;
		}
		if ((head & 4U) != 0U) {
			ASSERT_ALIGNED(d, 4U);
			*(alias_u32_t *)d = v;
			d += 4;
		}
		n -= head;
	}

	if (n >= 64U) {
		return fill_large(dst, v, n, (alias_u32_t *)d);
	}
	fill_tail((alias_u32_t *)d, v, n);

	return dst;
}

/* GCC gives "memset" implicit builtin attributes and warns that the target
 * of the alias lacks them. */
#pragma GCC diagnostic push
#if !defined(__clang__)
#pragma GCC diagnostic ignored "-Wmissing-attributes"
#endif
void *memset(void *dst, int c, size_t n) __attribute__((alias("alp_fast_memset")));
#pragma GCC diagnostic pop

/* Arm run-time ABI helpers (RTABI32, "Memory copying, clearing, and
 * setting"): compilers emit calls to these on their own. Note the argument
 * order of memset, (dest, n, c), which is NOT the C one. The 4 / 8 suffix
 * promises an aligned dest; the code above needs no such promise. */
void __aeabi_memset(void *dst, size_t n, int c);
void __aeabi_memset4(void *dst, size_t n, int c) __attribute__((alias("__aeabi_memset")));
void __aeabi_memset8(void *dst, size_t n, int c) __attribute__((alias("__aeabi_memset")));
void __aeabi_memclr(void *dst, size_t n);
void __aeabi_memclr4(void *dst, size_t n) __attribute__((alias("__aeabi_memclr")));
void __aeabi_memclr8(void *dst, size_t n) __attribute__((alias("__aeabi_memclr")));

NO_INSTRUMENT void __aeabi_memset(void *dst, size_t n, int c)
{
	(void)alp_fast_memset(dst, c, n);
}

NO_INSTRUMENT void __aeabi_memclr(void *dst, size_t n)
{
	(void)alp_fast_memset(dst, 0, n);
}
