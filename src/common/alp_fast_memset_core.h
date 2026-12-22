/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Doubleword memset core, shared between the Zephyr memset override
 * (src/zephyr/fast_memset.c, CONFIG_ALP_SDK_FAST_MEMSET) and the
 * native_sim unit test (tests/unit/fast_memset). See
 * alp_fast_memset_core.c's file header for why this exists and how it
 * must be compiled.
 */

#ifndef ALP_COMMON_FAST_MEMSET_CORE_H
#define ALP_COMMON_FAST_MEMSET_CORE_H

#include <stddef.h>

/**
 * @brief Fill @p n bytes at @p dst with @p c, eight bytes at a time where possible.
 *
 * Same contract as C11 memset(). Every multi-byte store is naturally
 * aligned, whatever the alignment of @p dst.
 *
 * @param[out] dst  Destination buffer, at least @p n bytes.
 * @param[in]  c    Fill value, converted to unsigned char.
 * @param[in]  n    Number of bytes to fill, may be 0.
 * @return @p dst.
 */
void *alp_fast_memset_core(void *dst, int c, size_t n);

#endif /* ALP_COMMON_FAST_MEMSET_CORE_H */
