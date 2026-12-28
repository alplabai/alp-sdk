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

#define FAKE_WDT_CHANNELS    3
#define FAKE_WDT_MAX_ENTRIES 10

struct fake_wdt {
	bool frees_on_failure; /* set by the device, not by the test */
	int  setup_err;        /* wdt_setup() answer until the test clears it */
	int  installed;        /* channels in use */
	int  install_calls;
	int  setup_calls;
	int  disable_calls;
	int  last_fed;
	bool armed;

	/* The interrupt of the CMSDK fake. */
	bool clear_fails;       /* set by the test: wdt_feed() does not clear the status */
	bool expire_in_setup;   /* set by the test: the deadline passes in wdt_setup() */
	bool nmi_in_disable;    /* set by the test: wdt_disable() meets the deadline */
	int  clear_shows_after; /* set by the test: a clear that is on its way shows after
	                         * this many reads of the status; needs fake_sys_read.h */
	bool stopped;           /* two deadlines missed with the reset request on */
	bool nmi_latched;
	bool in_isr;
	int  isr_entries;
	int  reboots; /* the ISR found the status 0 and called sys_reboot() */

	/* Set by the test: during the next wdt_feed() or wdt_disable() of this one,
	 * an interrupt lets the given watchdog miss its deadline that many times. */
	struct fake_wdt *interrupted_by;
	int              interrupts;

	const struct device   *dev;     /* from the last good install, with ... */
	struct wdt_timeout_cfg timeout; /* ... what it asked for */
};

/* Indexed by wdt_id. */
extern struct fake_wdt *const fake_wdts[2];

/* Return the device to its power-on state. */
void fake_wdt_reset(struct fake_wdt *f);

/* Miss the deadline once.  A plain fake calls the callback.  The CMSDK one
 * raises its NMI and runs the handler until the NMI is gone, as the core does;
 * called from the callback, it only latches the next NMI.  It gives up after
 * FAKE_WDT_MAX_ENTRIES, where real hardware would never leave the handler. */
void fake_wdt_expire(struct fake_wdt *f);

/* The NMI of an expiry whose status a feed or a disable has cleared in the last
 * moment: the handler runs and finds 0. */
void fake_wdt_nmi_after_clear(struct fake_wdt *f);

/* The NMI still goes to the driver's own handler. */
bool fake_wdt_has_driver_handler(void);

/* The status the CMSDK driver's ISR checks; false for the other fakes. */
bool fake_wdt_irq_pending(const struct fake_wdt *f);

/* The two control bits of the CMSDK one: bit 0 = interrupt, bit 1 = reset
 * request; 0 for the other fakes. */
uint32_t fake_wdt_ctrl(const struct fake_wdt *f);

#endif /* FAKE_WDT_H */
