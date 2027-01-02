/*
 * Copyright (c) 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * The memcpy() candidates aen-core-microbench compares (#3227).  Each has its
 * own name and is never linked as memcpy(), so an image holds all of them next
 * to the C library's.  Like memcpy(), none of them handles overlapping buffers,
 * and each returns `dst`.
 *
 * The SDK's word loop is not here: main.c calls alp_fast_memcpy_core()
 * (src/common/alp_fast_memcpy_core.c) directly.
 */

#ifndef AEN_CORE_MICROBENCH_COPY_KERNELS_H_
#define AEN_CORE_MICROBENCH_COPY_KERNELS_H_

#include <stddef.h>

/*
 * Integer copy with LDM/STM.  Bytes until `dst` is word-aligned; then 32 bytes
 * per turn, read with one LDM when `src` is word-aligned too, else with eight
 * unaligned LDR (LDM faults on an unaligned address), and written with one STM.
 * Words, then bytes, for the rest.  On a host build the 32-byte blocks are plain
 * C word moves.
 */
void *copy_ldm(void *restrict dst, const void *restrict src, size_t n);

/* Helium (MVE) only where the compiler targets it: never on a host build. */
#if defined(__ARM_FEATURE_MVE) && ((__ARM_FEATURE_MVE & 1) != 0)
#define COPY_HAS_MVE 1

/*
 * Tail-predicated byte-lane Helium loop: 16 bytes per turn, the last turn
 * masks off the lanes past `n`.  Byte lanes have no alignment requirement, so
 * the same code serves every source and destination alignment.  Call it only
 * with the FPU/MVE enabled (CONFIG_FPU=y), else it takes a NOCP UsageFault.
 */
void *copy_mve(void *restrict dst, const void *restrict src, size_t n);
#endif

#endif /* AEN_CORE_MICROBENCH_COPY_KERNELS_H_ */
