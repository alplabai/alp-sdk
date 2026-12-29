/*
 * Copyright (c) 2026 Alp Lab AB
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Alif Ensemble: who uses which part of the 4 KB backup RAM (BKRAM, devicetree
 * node `bkram`). Both M55 cores and every image share it, and it keeps its
 * contents over a chip restart, so every user takes its place from here.
 * Offsets in bytes from the start of the region.
 */
#ifndef ALP_BKRAM_LAYOUT_H
#define ALP_BKRAM_LAYOUT_H

/* The wake record of the power layer (som_power_record.c). The linker puts it at
 * the start of the region; it has to end below ALP_BKRAM_POWER_END. */
#define ALP_BKRAM_POWER_END 0xE00U

/* The record of tests/zephyr/aen_se_soc_reset; not used by the SDK itself. */
#define ALP_BKRAM_TEST_RECORD_OFF 0xE00U
#define ALP_BKRAM_TEST_RECORD_END 0xE80U

/* One word per core: why this core asked for a chip restart (reset_mark.h). */
#define ALP_BKRAM_RESET_MARK_HE_OFF 0xE80U
#define ALP_BKRAM_RESET_MARK_HP_OFF 0xE84U

/* 0xE88 to 0xEFF: free. */

/* The power layer writes test patterns here and puts the old contents back. */
#define ALP_BKRAM_SELFTEST_OFF   0xF00U
#define ALP_BKRAM_SELFTEST_WORDS 64U

#endif /* ALP_BKRAM_LAYOUT_H */
