/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef FAKE_WDT_H
#define FAKE_WDT_H

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/drivers/watchdog.h>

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
	bool irq_pending; /* set by an expiry, cleared by wdt_feed() only */

	const struct device   *dev;     /* from the last good install, with ... */
	struct wdt_timeout_cfg timeout; /* ... what it asked for */
};

/* Indexed by wdt_id. */
extern struct fake_wdt *const fake_wdts[2];

/* Return the device to its power-on state. */
void fake_wdt_reset(struct fake_wdt *f);

/* Miss the deadline once: raise the interrupt and run the driver's handler,
 * which only calls the callback, as wdt_cmsdk_apb does.  irq_pending still set
 * afterwards means that real hardware would enter the handler again at once. */
void fake_wdt_expire(struct fake_wdt *f);

#endif /* FAKE_WDT_H */
