/* SPDX-License-Identifier: Apache-2.0 */
/* Stand-in for the hal_alif header, which writes to real addresses. */
#ifndef ANALOG_CTRL_H
#define ANALOG_CTRL_H

#include <stdint.h>

static inline void enable_analog_peripherals(uintptr_t vbat_reg2_addr)
{
	(void)vbat_reg2_addr;
}

static inline void enable_adc_ref_voltage(uintptr_t cmp_reg2)
{
	(void)cmp_reg2;
}

#endif /* ANALOG_CTRL_H */
