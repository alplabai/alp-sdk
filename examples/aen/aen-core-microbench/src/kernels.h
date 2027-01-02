/*
 * Copyright (c) 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * The compute kernels aen-core-microbench times.  They live in their own
 * translation unit (kernels.c) on purpose: when main.c calls them, the compiler
 * cannot see that the input buffers were filled from a fixed seed, so it cannot
 * fold a whole benchmark into a constant at -O2.  Only an LTO build can look
 * across the two files, and every kernel is marked __noinline so even LTO keeps
 * one real call per timed run.  The call boundary is then the same in every
 * configuration of the #3205 matrix, and the cycle counts stay comparable.
 */

#ifndef AEN_CORE_MICROBENCH_KERNELS_H_
#define AEN_CORE_MICROBENCH_KERNELS_H_

#include <stddef.h>
#include <stdint.h>

/*
 * CRC-32 (IEEE 802.3, the zlib/Ethernet one): reflected polynomial 0xEDB88320,
 * initial value 0xFFFFFFFF, final XOR 0xFFFFFFFF.  The standard check value
 * is crc32("123456789") == 0xCBF43926; main.c tests both kernels against it
 * before timing anything.
 */

/* Fill the 256-entry (1 KiB) lookup table crc32_table() reads.  Call once. */
void crc32_table_init(void);

/* Table-driven CRC-32: one table lookup per byte. */
uint32_t crc32_table(const uint8_t *buf, size_t len);

/* Bitwise CRC-32: eight shift/XOR steps per byte, no table. */
uint32_t crc32_bitwise(const uint8_t *buf, size_t len);

/*
 * CRC-16/CCITT-FALSE (the bridge frame CRC): polynomial 0x1021, initial value
 * 0xFFFF, no reflection, no final XOR; crc16("123456789") == 0x29B1.  Both
 * take the running CRC as `seed`, so a frame can be folded in two calls.
 */

/* The SDK's own alp_crc16_ccitt_false_update() (<alp/protocol/crc16.h>,
 * slicing-by-4); with seed 0xFFFF it is alp_crc16_ccitt_false(). */
uint16_t crc16_sdk(uint16_t seed, const uint8_t *buf, size_t len);

/* Bit-by-bit reference for the same CRC: the oracle, never timed. */
uint16_t crc16_bitwise(uint16_t seed, const uint8_t *buf, size_t len);

/* out[i] = a[i] * b[i] + c[i] in single-precision float, for i in [0, n). */
void fmac_f32(const float *a, const float *b, const float *c, float *out, size_t n);

/*
 * The q15 fixed-point twin of fmac_f32(): out[i] = sat16(((a[i] * b[i]) >> 15)
 * + c[i]).  A q15 value v stands for v / 32768, so the product of two q15
 * numbers is a q30 number and the >> 15 brings it back to q15.
 */
void mac_q15(const int16_t *a, const int16_t *b, const int16_t *c, int16_t *out, size_t n);

#endif /* AEN_CORE_MICROBENCH_KERNELS_H_ */
