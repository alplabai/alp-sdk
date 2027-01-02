/*
 * Copyright (c) 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Test stand-in for hal_alif's header of the same name. The test implements
 * local_to_global(): it records the pointer and returns a fixed address, so it
 * can tell a translated address from a raw one.
 */
#ifndef TEST_FAKE_SOC_MEMORY_MAP_H
#define TEST_FAKE_SOC_MEMORY_MAP_H

#include <stdint.h>

uint32_t local_to_global(const volatile void *local_addr);

#endif /* TEST_FAKE_SOC_MEMORY_MAP_H */
