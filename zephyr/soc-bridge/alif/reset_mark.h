/*
 * Copyright (c) 2026 Alp Lab AB
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Alif Ensemble: note in the backup RAM why this core is about to ask for a chip
 * restart, so that hwinfo_get_reset_cause() can report it after the restart
 * (alp-sdk#3273). The driver is zephyr/drivers/hwinfo/hwinfo_alif_ensemble.c.
 */
#ifndef ALP_RESET_MARK_H
#define ALP_RESET_MARK_H

#include <stdint.h>

/* Any other value means "unknown". */
#define ALP_RESET_MARK_SOFTWARE 0x9D3AC65EU /* sys_reboot() */
#define ALP_RESET_MARK_WATCHDOG 0x62B1395CU /* missed deadline, ALP_WDT_RESET_SOC */

#if defined(CONFIG_HWINFO_ALIF_ENSEMBLE)
/*
 * Call it directly before the first request. The first mark of a boot stays; a
 * later one changes nothing. Works in an NMI and with interrupts locked.
 */
void alp_reset_mark_set(uint32_t mark);
#else
static inline void alp_reset_mark_set(uint32_t mark)
{
	(void)mark;
}
#endif

#endif /* ALP_RESET_MARK_H */
