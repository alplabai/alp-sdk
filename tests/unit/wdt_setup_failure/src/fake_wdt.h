/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef FAKE_WDT_H
#define FAKE_WDT_H

#include <stdbool.h>
#include <stdint.h>

#define FAKE_WDT_CHANNELS 3

struct fake_wdt {
	bool frees_on_failure; /* set by the device, not by the test */
	int  setup_err;        /* wdt_setup() answer until the test clears it */
	int  installed;        /* channels in use */
	int  install_calls;
	int  setup_calls;
	int  disable_calls;
	int  last_fed;
	bool armed;
};

/* Indexed by wdt_id. */
extern struct fake_wdt *const fake_wdts[2];

/* Return the device to its power-on state. */
void fake_wdt_reset(struct fake_wdt *f);

#endif /* FAKE_WDT_H */
