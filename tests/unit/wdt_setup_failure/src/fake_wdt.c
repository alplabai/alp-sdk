/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Two fake watchdogs.  Both follow Zephyr's nrfx driver where it matters
 * here: several channels, no per-channel release, and wdt_disable() refused
 * with -EFAULT until wdt_setup() has succeeded.  The RZ/V2N one has a single
 * channel, which it releases itself when setup fails, like
 * zephyr/drivers/watchdog/wdt_renesas_rzv.c.
 *
 * In the .cmsdk scenario the first one also has the interrupt of Zephyr's
 * wdt_cmsdk_apb.c: its status is in a register that the backend reads, so that
 * register is mapped at its devicetree address.
 */

#include <errno.h>

#include <zephyr/arch/cpu.h>
#include <zephyr/device.h>
#include <zephyr/drivers/watchdog.h>
#include <zephyr/init.h>
#include <zephyr/irq_offload.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/sys_io.h>

#include "fake_wdt.h"

static struct fake_wdt _keeps;
static struct fake_wdt _frees = { .frees_on_failure = true };

struct fake_wdt *const fake_wdts[2] = { &_keeps, &_frees };

#ifdef FAKE_WDT_CMSDK
#define CMSDK_BASE    DT_REG_ADDR(DT_NODELABEL(test_wdt0))
#define CMSDK_SIZE    DT_REG_SIZE(DT_NODELABEL(test_wdt0))
#define HAS_STATUS(f) ((f) == &_keeps)

/* host_regs.c, built for the host side of native_sim. */
int host_map_regs(unsigned long addr, unsigned long size);

static volatile uint32_t *const _ctrl        = (volatile uint32_t *)(uintptr_t)(CMSDK_BASE + 0x08u);
static volatile uint32_t *const _maskintstat = (volatile uint32_t *)(uintptr_t)(CMSDK_BASE + 0x14u);

static int _map_regs(void)
{
	return host_map_regs(CMSDK_BASE, CMSDK_SIZE);
}
SYS_INIT(_map_regs, PRE_KERNEL_1, 0);
#else
#define HAS_STATUS(f) false
static uint32_t        _no_register;
static uint32_t *const _ctrl        = &_no_register;
static uint32_t *const _maskintstat = &_no_register;
#endif

static void _set_ctrl(struct fake_wdt *f, uint32_t value)
{
	if (HAS_STATUS(f)) *_ctrl = value;
}

uint32_t fake_wdt_ctrl(const struct fake_wdt *f)
{
	return HAS_STATUS(f) ? (*_ctrl & 3u) : 0u;
}

static void _set_status(struct fake_wdt *f, uint32_t value)
{
	if (HAS_STATUS(f)) *_maskintstat = value;
}

bool fake_wdt_irq_pending(const struct fake_wdt *f)
{
	return HAS_STATUS(f) && *_maskintstat != 0u;
}

#ifdef FAKE_WDT_SYS_READ
/* The backend's sys_read32(), see fake_sys_read.h. */
uint32_t fake_wdt_sys_read32(mem_addr_t addr)
{
	const uint32_t value = sys_read32(addr);

	if (addr == (mem_addr_t)(CMSDK_BASE + 0x14u) && _keeps.clear_shows_after > 0 &&
	    --_keeps.clear_shows_after == 0) {
		_set_status(&_keeps, 0u);
	}
	return value;
}
#endif

/* What runs at an NMI.  NULL = the driver's own handler, _cmsdk_isr(). */
static void (*_nmi_handler)(void);

bool fake_wdt_has_driver_handler(void)
{
	return _nmi_handler == NULL;
}

#ifdef FAKE_WDT_CMSDK
void z_arm_nmi_set_handler(void (*handler)(void))
{
	_nmi_handler = handler;
}
#endif

void fake_wdt_reset(struct fake_wdt *f)
{
	if (HAS_STATUS(f)) _nmi_handler = NULL;
	*f = (struct fake_wdt){ .frees_on_failure = f->frees_on_failure, .last_fed = -1 };
	_set_status(f, 0u);
	_set_ctrl(f, 0u);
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

static void _call_back(struct fake_wdt *f)
{
	if (f->timeout.callback != NULL) f->timeout.callback(f->dev, f->installed - 1);
}

/* wdog_cmsdk_apb_isr() */
static void _cmsdk_isr(struct fake_wdt *f)
{
	if (!fake_wdt_irq_pending(f)) {
		f->reboots++; /* "NMI received! Rebooting...", sys_reboot(0) */
	} else {
		_call_back(f);
	}
}

static void _nmi(struct fake_wdt *f)
{
	f->isr_entries++;
	if (_nmi_handler != NULL) {
		_nmi_handler();
	} else {
		_cmsdk_isr(f);
	}
}

void fake_wdt_nmi_after_clear(struct fake_wdt *f)
{
	_nmi(f);
}

void fake_wdt_expire(struct fake_wdt *f)
{
	if (!HAS_STATUS(f)) {
		_call_back(f);
		return;
	}

	if (f->stopped) return;
	if (fake_wdt_irq_pending(f) && fake_wdt_ctrl(f) == 3u) {
		f->stopped = true; /* the reset request; wdt_feed() does not undo it */
		return;
	}
	_set_status(f, 1u);
	f->nmi_latched = true;
	if (f->in_isr) return; /* an NMI cannot interrupt its own handler */

	f->in_isr = true;
	for (int n = 0; f->nmi_latched && n < FAKE_WDT_MAX_ENTRIES; n++) {
		f->nmi_latched = false;
		_nmi(f);
		/* The line is still high: the core takes the NMI again. */
		if (fake_wdt_irq_pending(f)) f->nmi_latched = true;
	}
	f->in_isr = false;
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
	_set_ctrl(f, 3u); /* the interrupt and the reset request, whatever the flags say */
	if (f->expire_in_setup) fake_wdt_expire(f);
	return 0;
}

static void _expire_in_irq(const void *f)
{
	fake_wdt_expire((struct fake_wdt *)f);
}

/* The interrupt comes while the thread is inside the driver's function. */
static void _maybe_interrupt(struct fake_wdt *f)
{
	for (; f->interrupts > 0 && !k_is_in_isr(); f->interrupts--) {
		irq_offload(_expire_in_irq, f->interrupted_by);
	}
}

static int fake_disable(const struct device *dev)
{
	struct fake_wdt *f = dev->data;

	_maybe_interrupt(f);
	f->disable_calls++;
	if (!f->armed) return -EFAULT;
	f->armed     = false;
	f->installed = 0;
	_set_ctrl(f, ~3u);
	_set_status(f, 0u); /* masked */
	if (f->nmi_in_disable) fake_wdt_nmi_after_clear(f);
	return 0;
}

static int fake_feed(const struct device *dev, int channel_id)
{
	struct fake_wdt *f = dev->data;

	_maybe_interrupt(f);
	if (!f->armed || channel_id < 0 || channel_id >= f->installed) return -EINVAL;
	f->last_fed = channel_id;
	if (!f->clear_fails) _set_status(f, 0u);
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
