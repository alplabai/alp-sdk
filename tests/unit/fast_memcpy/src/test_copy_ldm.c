/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Host-side (native_sim) test of copy_ldm(), the LDM/STM memcpy() candidate
 * that aen-core-microbench times (issue #3227).
 *
 * WHAT IS AND IS NOT COVERED: the host build replaces the Arm LDM/STM blocks
 * with plain C word moves (copy_kernels.c), so this checks the C around them
 * -- the alignment prologue, the choice between the two block loops and the
 * word and byte tails.  The host copies unaligned words without complaint, so
 * the bytes alone cannot show a wrong prologue or branch: the build defines
 * COPY_KERNELS_ASSERT_ALIGN, and the word moves abort on an address the Arm
 * instructions could not take.  The assembly itself, and the Helium
 * copy_mve(), only run on a Cortex-M55; the example checks both there before
 * it times them.
 */
#include <stdint.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "copy_kernels.h"

ZTEST_SUITE(copy_ldm, NULL, NULL, NULL, NULL, NULL);

#define BUF_PAD    8
#define MAX_OFFSET 7
#define MAX_LEN    200 /* several 32-byte blocks and every tail length */
#define BUF_SIZE   (BUF_PAD + MAX_OFFSET + MAX_LEN + BUF_PAD)

ZTEST(copy_ldm, test_all_alignments_and_lengths)
{
	static uint8_t src_buf[BUF_SIZE] __aligned(32);
	static uint8_t dst_buf[BUF_SIZE] __aligned(32);
	static uint8_t ref_buf[BUF_SIZE];

	for (size_t i = 0; i < BUF_SIZE; i++) {
		src_buf[i] = (uint8_t)(i * 37u + 11u);
	}

	for (size_t src_off = 0; src_off <= MAX_OFFSET; src_off++) {
		for (size_t dst_off = 0; dst_off <= MAX_OFFSET; dst_off++) {
			for (size_t len = 0; len <= MAX_LEN; len++) {
				uint8_t       *dst = dst_buf + BUF_PAD + dst_off;
				const uint8_t *src = src_buf + BUF_PAD + src_off;

				/* The bytes around the destination are the guard. */
				memset(dst_buf, 0xA5, BUF_SIZE);
				memset(ref_buf, 0xA5, BUF_SIZE);
				for (size_t i = 0; i < len; i++) {
					ref_buf[BUF_PAD + dst_off + i] = src[i];
				}

				zassert_equal(copy_ldm(dst, src, len), dst, "return must be dst");
				zassert_mem_equal(dst_buf,
				                  ref_buf,
				                  BUF_SIZE,
				                  "mismatch at src_off=%zu dst_off=%zu len=%zu",
				                  src_off,
				                  dst_off,
				                  len);
			}
		}
	}
}
