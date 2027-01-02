/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Host side of the .cmsdk scenario: memory at the address of a fake register
 * block, so that the backend can read it there.  Fails if the range is taken.
 */

#define _GNU_SOURCE
#include <sys/mman.h>

int host_map_regs(unsigned long addr, unsigned long size)
{
	void *p = mmap((void *)addr,
	               size,
	               PROT_READ | PROT_WRITE,
	               MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE,
	               -1,
	               0);

	return (p == (void *)addr) ? 0 : -1;
}
