/*
 * Copyright (c) 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Included in front of the backend's source file (CMakeLists.txt), so that a
 * register can change between two reads.
 */

#ifndef FAKE_SYS_READ_H
#define FAKE_SYS_READ_H

#include <zephyr/arch/cpu.h>
#include <zephyr/sys/sys_io.h>

uint32_t fake_wdt_sys_read32(mem_addr_t addr);

#define sys_read32(addr) fake_wdt_sys_read32(addr)

#endif /* FAKE_SYS_READ_H */
