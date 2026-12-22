/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * native_sim test for the memset override (issue #3205): the core
 * (src/common/alp_fast_memset_core.c) and the names in front of it
 * (src/zephyr/fast_memset.c, with memset renamed to alp_test_memset, see
 * CMakeLists.txt).
 *
 * The core runs every destination offset 0..7 crossed with every length
 * 0..130, which covers the byte loop, the alignment prologue, two 64-byte
 * blocks and every tail length. The buffer is prepared and compared with
 * plain loops, so the check does not depend on another memset() being right.
 */
#include <stdint.h>

#include <zephyr/ztest.h>

#include "alp_fast_memset_core.h"

void *alp_test_memset(void *dst, int c, size_t n);
void  __aeabi_memset(void *dst, size_t n, int c);
void  __aeabi_memset4(void *dst, size_t n, int c);
void  __aeabi_memset8(void *dst, size_t n, int c);
void  __aeabi_memclr(void *dst, size_t n);
void  __aeabi_memclr4(void *dst, size_t n);
void  __aeabi_memclr8(void *dst, size_t n);

ZTEST_SUITE(fast_memset, NULL, NULL, NULL, NULL, NULL);

#define GUARD_LEN  16
#define GUARD_BYTE 0xA5u
#define MAX_OFFSET 7
#define MAX_LEN    130
#define BUF_SIZE   (GUARD_LEN + MAX_OFFSET + MAX_LEN + GUARD_LEN)

static uint8_t buf[BUF_SIZE] __aligned(8);

/* Reset the whole buffer to the guard byte; return the start of the fill. */
static uint8_t *prepare(size_t off)
{
	for (size_t i = 0; i < BUF_SIZE; i++) {
		buf[i] = GUARD_BYTE;
	}

	return &buf[GUARD_LEN + off];
}

/* Every filled byte is `value`, and every byte around them is untouched. */
static void check(size_t off, size_t len, uint8_t value)
{
	for (size_t i = 0; i < BUF_SIZE; i++) {
		const bool    filled = i >= GUARD_LEN + off && i < GUARD_LEN + off + len;
		const uint8_t want   = filled ? value : GUARD_BYTE;

		zassert_equal(buf[i],
		              want,
		              "byte %zu is 0x%02x, want 0x%02x (off=%zu len=%zu)",
		              i,
		              buf[i],
		              want,
		              off,
		              len);
	}
}

static void fill_and_check(size_t off, size_t len, int c, uint8_t value)
{
	uint8_t *dst = prepare(off);
	void    *ret = alp_fast_memset_core(dst, c, len);

	zassert_equal_ptr(ret, dst, "return must be dst (off=%zu len=%zu)", off, len);
	check(off, len, value);
}

ZTEST(fast_memset, test_all_alignments_and_lengths)
{
	for (size_t off = 0; off <= MAX_OFFSET; off++) {
		for (size_t len = 0; len <= MAX_LEN; len++) {
			fill_and_check(off, len, 0x5A, 0x5Au);
			fill_and_check(off, len, 0, 0u);
		}
	}
}

/* The value is converted to unsigned char. A core that keeps the upper bits
 * would smear them into the neighbouring bytes of the word. */
ZTEST(fast_memset, test_value_is_truncated_to_unsigned_char)
{
	static const int values[] = { 0x80, 0xFF, -1, -128, 0x100, 0x1234, 0x7FFFFF01 };

	for (size_t i = 0; i < ARRAY_SIZE(values); i++) {
		for (size_t off = 0; off <= MAX_OFFSET; off++) {
			fill_and_check(off, 7, values[i], (uint8_t)values[i]);
			fill_and_check(off, MAX_LEN, values[i], (uint8_t)values[i]);
		}
	}
}

ZTEST(fast_memset, test_memset_returns_dst)
{
	uint8_t *dst = prepare(1);

	zassert_equal_ptr(alp_test_memset(dst, 0x5A, 100), dst);
	check(1, 100, 0x5Au);
}

/* The Arm run-time ABI swaps the last two arguments: (dest, n, c). The
 * lengths differ from the value, so a missed swap shows. */
ZTEST(fast_memset, test_aeabi_argument_order)
{
	static void (*const set_fns[])(void *, size_t, int) = {
		__aeabi_memset,
		__aeabi_memset4,
		__aeabi_memset8,
	};
	static void (*const clr_fns[])(void *, size_t) = {
		__aeabi_memclr,
		__aeabi_memclr4,
		__aeabi_memclr8,
	};

	for (size_t i = 0; i < ARRAY_SIZE(set_fns); i++) {
		set_fns[i](prepare(0), 100, 0x5A);
		check(0, 100, 0x5Au);
	}
	for (size_t i = 0; i < ARRAY_SIZE(clr_fns); i++) {
		clr_fns[i](prepare(0), 100);
		check(0, 100, 0u);
	}
}
