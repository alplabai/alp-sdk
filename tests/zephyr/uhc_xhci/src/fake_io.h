/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Force-included into uhc_xhci.c by CMakeLists.txt: sends the driver's register
 * accesses to the controller model.
 */
#ifndef FAKE_IO_H
#define FAKE_IO_H

#include <stdint.h>
#include <zephyr/kernel.h> /* defines the real sys_read32() and sys_write32() */

uint32_t fake_xhci_read32(uintptr_t addr);
void     fake_xhci_write32(uint32_t val, uintptr_t addr);

#define sys_read32(addr)       fake_xhci_read32(addr)
#define sys_write32(val, addr) fake_xhci_write32(val, addr)

#endif /* FAKE_IO_H */
