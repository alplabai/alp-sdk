/*
 * Copyright (c) 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Compute kernels for aen-core-microbench.  See kernels.h for why they sit in
 * their own file and why each one is __noinline.
 *
 * The loops are written plainly, the way application code would write them,
 * so that what the #3205 matrix measures is the compiler and the core, not a
 * hand-tuned kernel.  There are no intrinsics and no CMSIS-DSP calls here;
 * those are measured separately (#3202, #3203).
 */

#include <alp/protocol/crc16.h>

#include "kernels.h"

#include <zephyr/toolchain.h>

/* IEEE 802.3 polynomial in reflected (LSB-first) form. */
#define CRC32_POLY_REFLECTED 0xEDB88320u

/* 256 x 4 B = 1 KiB.  Filled by crc32_table_init(), read by crc32_table(). */
static uint32_t crc_lut[256];

void crc32_table_init(void)
{
	/* Entry i is the CRC register after shifting the byte i through the
	 * bitwise algorithm eight times -- the table just precomputes the inner
	 * loop of crc32_bitwise() for every possible byte value. */
	for (uint32_t i = 0; i < 256u; i++) {
		uint32_t c = i;

		for (int k = 0; k < 8; k++) {
			c = (c & 1u) ? (c >> 1) ^ CRC32_POLY_REFLECTED : c >> 1;
		}
		crc_lut[i] = c;
	}
}

__noinline uint32_t crc32_table(const uint8_t *buf, size_t len)
{
	uint32_t c = 0xFFFFFFFFu;

	/* The low byte of the register XOR the next input byte picks the table
	 * entry; the rest of the register shifts down by one byte. */
	for (size_t i = 0; i < len; i++) {
		c = crc_lut[(c ^ buf[i]) & 0xFFu] ^ (c >> 8);
	}
	return c ^ 0xFFFFFFFFu;
}

__noinline uint32_t crc32_bitwise(const uint8_t *buf, size_t len)
{
	uint32_t c = 0xFFFFFFFFu;

	for (size_t i = 0; i < len; i++) {
		c ^= buf[i];
		/* -(c & 1) is all ones when the low bit is set and zero otherwise,
		 * so the XOR with the polynomial needs no branch. */
		for (int k = 0; k < 8; k++) {
			c = (c >> 1) ^ (CRC32_POLY_REFLECTED & (0u - (c & 1u)));
		}
	}
	return c ^ 0xFFFFFFFFu;
}

__noinline uint16_t crc16_sdk(uint16_t seed, const uint8_t *buf, size_t len)
{
	return alp_crc16_ccitt_false_update(seed, buf, len);
}

__noinline uint16_t crc16_bitwise(uint16_t seed, const uint8_t *buf, size_t len)
{
	uint16_t c = seed;

	for (size_t i = 0; i < len; i++) {
		c ^= (uint16_t)((uint16_t)buf[i] << 8);
		for (int k = 0; k < 8; k++) {
			c = (c & 0x8000u) ? (uint16_t)((c << 1) ^ 0x1021u) : (uint16_t)(c << 1);
		}
	}
	return c;
}

__noinline void fmac_f32(const float *a, const float *b, const float *c, float *out, size_t n)
{
	/* Independent elements, so a compiler that vectorises (MVE/Helium on the
	 * M55, at -O2 with the FPU on) may process four lanes at once.  Whether it
	 * does is one of the things the configuration matrix shows. */
	for (size_t i = 0; i < n; i++) {
		out[i] = a[i] * b[i] + c[i];
	}
}

__noinline void
mac_q15(const int16_t *a, const int16_t *b, const int16_t *c, int16_t *out, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		/* 16 x 16 -> 32-bit product, back to q15, then add the offset. */
		int32_t v = (((int32_t)a[i] * (int32_t)b[i]) >> 15) + (int32_t)c[i];

		/* Saturate to the int16 range instead of wrapping, as q15 maths
		 * (and the Arm saturating instructions) do. */
		if (v > INT16_MAX) {
			v = INT16_MAX;
		} else if (v < INT16_MIN) {
			v = INT16_MIN;
		}
		out[i] = (int16_t)v;
	}
}
