/*
 * Copyright (c) 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * native_sim has no <pinctrl_soc.h>, but <zephyr/drivers/pinctrl.h> includes
 * it always.  The test has no pins, so the type is all that is needed.
 */
#ifndef PINCTRL_SOC_H_
#define PINCTRL_SOC_H_

typedef int pinctrl_soc_pin_t;

#endif /* PINCTRL_SOC_H_ */
