/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Two fake watchdogs.  Both follow Zephyr's nrfx driver where it matters
 * here: several channels, no per-channel release, and wdt_disable() refused
 * with -EFAULT until wdt_setup() has succeeded.  The RZ/V2N one has a single
 * channel, which it releases itself when setup fails, like
 * zephyr/drivers/watchdog/wdt_renesas_rzv.c.
 */

#include <errno.h>

#include <zephyr/device.h>
#include <zephyr/drivers/watchdog.h>

#include "fake_wdt.h"

static struct fake_wdt _keeps;
static struct fake_wdt _frees = { .frees_on_failure = true };

struct fake_wdt *const fake_wdts[2] = { &_keeps, &_frees };

void fake_wdt_reset(struct fake_wdt *f)
{
	*f = (struct fake_wdt){ .frees_on_failure = f->frees_on_failure, .last_fed = -1 };
}

static int fake_install(const struct device *dev, const struct wdt_timeout_cfg *cfg)
{
	struct fake_wdt *f = dev->data;

	f->install_calls++;
	if (f->armed) return -EBUSY;
	if (f->installed == (f->frees_on_failure ? 1 : FAKE_WDT_CHANNELS)) return -ENOMEM;
	f->dev     = dev;
	f->timeout = *cfg;
	return f->installed++;
}

void fake_wdt_expire(struct fake_wdt *f)
{
	f->irq_pending = true;
	if (f->timeout.callback != NULL) f->timeout.callback(f->dev, f->installed - 1);
}

static int fake_setup(const struct device *dev, uint8_t options)
{
	struct fake_wdt *f = dev->data;

	ARG_UNUSED(options);
	f->setup_calls++;
	if (f->armed) return -EBUSY;
	if (f->installed == 0) return -EINVAL;
	if (f->setup_err != 0) {
		if (f->frees_on_failure) f->installed = 0;
		return f->setup_err;
	}
	f->armed = true;
	return 0;
}

static int fake_disable(const struct device *dev)
{
	struct fake_wdt *f = dev->data;

	f->disable_calls++;
	if (!f->armed) return -EFAULT;
	f->armed     = false;
	f->installed = 0;
	return 0;
}

static int fake_feed(const struct device *dev, int channel_id)
{
	struct fake_wdt *f = dev->data;

	if (!f->armed || channel_id < 0 || channel_id >= f->installed) return -EINVAL;
	f->last_fed    = channel_id;
	f->irq_pending = false;
	return 0;
}

static DEVICE_API(wdt, _api) = {
	.setup           = fake_setup,
	.disable         = fake_disable,
	.install_timeout = fake_install,
	.feed            = fake_feed,
};

DEVICE_DT_DEFINE(DT_NODELABEL(test_wdt0),
                 NULL,
                 NULL,
                 &_keeps,
                 NULL,
                 POST_KERNEL,
                 CONFIG_KERNEL_INIT_PRIORITY_DEVICE,
                 &_api);
DEVICE_DT_DEFINE(DT_NODELABEL(test_wdt1),
                 NULL,
                 NULL,
                 &_frees,
                 NULL,
                 POST_KERNEL,
                 CONFIG_KERNEL_INIT_PRIORITY_DEVICE,
                 &_api);
