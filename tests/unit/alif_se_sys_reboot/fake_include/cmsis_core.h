/*
 * Copyright (c) 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Test-only stand-in for the CMSIS core header: the cycle counter and its two
 * enable bits, as se_sys_reboot.c uses them. The test moves the counter.
 */
#ifndef FAKE_CMSIS_CORE_H
#define FAKE_CMSIS_CORE_H

#include <stdint.h>

struct fake_dcb {
	volatile uint32_t DEMCR;
};

struct fake_dwt {
	volatile uint32_t CTRL;
	volatile uint32_t CYCCNT;
};

extern struct fake_dcb fake_dcb;
extern struct fake_dwt fake_dwt;

#define DCB (&fake_dcb)
#define DWT (&fake_dwt)

#define DCB_DEMCR_TRCENA_Msk   (1UL << 24)
#define DWT_CTRL_CYCCNTENA_Msk (1UL << 0)

#endif /* FAKE_CMSIS_CORE_H */
