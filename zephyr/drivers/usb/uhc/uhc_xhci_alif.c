/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Alif Ensemble glue for the xHCI UHC driver (uhc_xhci.c)
 *
 * The controller is a DWC3-family USB 2.0 dual-role core at 0x48200000. This
 * file clocks it, brings up its PHY, selects host mode and translates addresses
 * for its DMA. The sequence follows the Alif DFP USB driver
 * (usbd_initialize.c, usbd.h, sys_ctrl_usb.h), except where a comment says so.
 */

#define DT_DRV_COMPAT alif_xhci_uhc

#include <errno.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/usb/uhc.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/sys_io.h>

#include "uhc_common.h"
#include "uhc_xhci.h"

LOG_MODULE_REGISTER(uhc_xhci_alif, CONFIG_UHC_DRIVER_LOG_LEVEL);

/* DWC3 global registers, from the controller base */
#define DWC3_GSBUSCFG0			0xC100
#define DWC3_GSBUSCFG0_INCRBRSTENA	BIT(0)
#define DWC3_GSBUSCFG0_INCR16BRSTENA	BIT(3)
#define DWC3_GCTL			0xC110
#define DWC3_GCTL_DSBLCLKGTNG		BIT(0)
#define DWC3_GCTL_CORESOFTRESET		BIT(11)
#define DWC3_GCTL_PRTCAPDIR_MASK	GENMASK(13, 12)
#define DWC3_GCTL_PRTCAPDIR_HOST	BIT(12)
#define DWC3_GUCTL			0xC12C
#define DWC3_GUCTL_HSTINAUTORETRY	BIT(14)
#define DWC3_GUSB2PHYCFG0		0xC200
#define DWC3_GUSB2PHYCFG_PHYIF_16BIT	BIT(3)
#define DWC3_GUSB2PHYCFG_ULPI_UTMI	BIT(4)
#define DWC3_GUSB2PHYCFG_SUSPHY		BIT(6)
#define DWC3_GUSB2PHYCFG_USBTRDTIM_MASK	GENMASK(13, 10)
#define DWC3_GUSB2PHYCFG_USBTRDTIM_16BIT (5U << 10)
#define DWC3_GUSB2PHYCFG_ULPIAUTORES	BIT(15)
#define DWC3_GUSB2PHYCFG_PHYSOFTRST	BIT(31)
#define DWC3_GFLADJ			0xC630
#define DWC3_GFLADJ_30MHZ_MASK		GENMASK(5, 0)
#define DWC3_GFLADJ_30MHZ_DEFAULT	0x20
#define DWC3_GFLADJ_30MHZ_SDBND_SEL	BIT(7)

/* USB clock and PHY power-on reset are in CLKCTL_PER_MST, outside the controller */
#define CLKCTL_PER_MST_BASE		0x4903F000
#define CLKCTL_PERIPH_CLK_ENA		(CLKCTL_PER_MST_BASE + 0x0C)
#define CLKCTL_PERIPH_CLK_ENA_USB	BIT(20)
#define CLKCTL_USB_CTRL1		(CLKCTL_PER_MST_BASE + 0xA8)
#define CLKCTL_USB_CTRL1_PERM_ATTACH	BIT(1)
#define CLKCTL_USB_CTRL2		(CLKCTL_PER_MST_BASE + 0xAC)
#define CLKCTL_USB_CTRL2_FLADJ_MASK	GENMASK(5, 0)
#define CLKCTL_USB_CTRL2_FLADJ_30MHZ	0x20
#define CLKCTL_USB_CTRL2_PHY_POR	BIT(8)

/* xHCI registers that are read before the common driver takes over */
#define XHCI_HCSPARAMS1			0x04
#define XHCI_USBSTS			0x04
#define XHCI_USBSTS_CNR			BIT(11)

/* 20 MHz reference clock of the PHY. The SVD does not name this bit; it is the one that
 * Alif sets for ALIF_USB_CLK in clock_control_alif_ensemble.c of its Zephyr tree. The SVD
 * calls bit 9 the 20 MHz clock, do not use that one.
 *
 * The positions of this bit and of the two below come from sources for the E8. That they
 * are the same on the E4 (E1M-AEN401) is an assumption, see the comment about
 * mipi_display_e8.c in zephyr/CMakeLists.txt.
 */
#define CGU_CLK_ENA			(DT_REG_ADDR_BY_NAME(DT_NODELABEL(clockctrl), cgu) + 0x14)
#define CGU_CLK_ENA_20M			BIT(22)

/* Supply of the PHY, both bits are 1 after reset (AE822 SVD, VBAT PWR_CTRL) */
#define VBAT_PWR_CTRL			(DT_REG_ADDR_BY_NAME(DT_NODELABEL(clockctrl), vbat) + 0x08)
#define VBAT_PWR_CTRL_UPHY_PWR_MASK	BIT(16)
#define VBAT_PWR_CTRL_UPHY_ISO		BIT(17)

#define PHY_POR_SETTLE_MS		5
#define SOFT_RESET_HOLD_MS		50
#define READY_TIMEOUT_MS		200

/* The controller's DMA cannot use the core's local TCM addresses, it needs the
 * alias on the system bus. The alias differs between M55-HP and M55-HE, so it
 * comes from the global_base property of the active core's TCM nodes.
 */
static const struct xhci_tcm_map tcm_map = {
	.itcm_base = DT_REG_ADDR(DT_NODELABEL(itcm)),
	.itcm_size = DT_REG_SIZE(DT_NODELABEL(itcm)),
	.itcm_global_base = DT_PROP(DT_NODELABEL(itcm), global_base),
	.dtcm_base = DT_REG_ADDR(DT_NODELABEL(dtcm)),
	.dtcm_size = DT_REG_SIZE(DT_NODELABEL(dtcm)),
	.dtcm_global_base = DT_PROP(DT_NODELABEL(dtcm), global_base),
};

static uint64_t uhc_xhci_alif_dma_addr(const void *ptr)
{
	return xhci_local_to_global(&tcm_map, ptr);
}

static void update_reg(uintptr_t reg, uint32_t clear, uint32_t set)
{
	sys_write32((sys_read32(reg) & ~clear) | set, reg);
}

static void dwc3_soft_reset(uintptr_t base)
{
	/* The core and the PHY go into reset together, the PHY comes out first. With
	 * a hold time of 100 us instead of 50 ms the core never finished its reset
	 * (measured on Ensemble E8, 2026-07-04).
	 */
	update_reg(base + DWC3_GCTL, 0, DWC3_GCTL_CORESOFTRESET);
	update_reg(base + DWC3_GUSB2PHYCFG0, 0, DWC3_GUSB2PHYCFG_PHYSOFTRST);
	k_msleep(SOFT_RESET_HOLD_MS);
	update_reg(base + DWC3_GUSB2PHYCFG0, DWC3_GUSB2PHYCFG_PHYSOFTRST, 0);
	k_msleep(SOFT_RESET_HOLD_MS);
	update_reg(base + DWC3_GCTL, DWC3_GCTL_CORESOFTRESET, 0);
}

static int wait_ready(uintptr_t base)
{
	uintptr_t op = base + (sys_read32(base) & 0xFF);

	/* Do not use USBCMD.HCRST here: on this core it never clears, and while it is
	 * set the operational registers read 0 and ignore writes (measured on
	 * Ensemble E8). The core reset above resets the xHCI block too.
	 */
	for (int i = 0; i < READY_TIMEOUT_MS; i++) {
		if (!(sys_read32(op + XHCI_USBSTS) & XHCI_USBSTS_CNR) &&
		    sys_read32(base + XHCI_HCSPARAMS1) != 0) {
			return 0;
		}

		k_msleep(1);
	}

	return -ETIMEDOUT;
}

static int uhc_xhci_alif_init(const struct device *dev)
{
	const struct uhc_xhci_config *config = dev->config;
	const uintptr_t base = config->base;
	uint32_t caps;
	int err;

	/* The rings are in dev->data. The controller's DMA did not reach DTCM (measured on
	 * Ensemble E8), and every command would time out.
	 */
	if (IN_RANGE((uintptr_t)uhc_get_private(dev), tcm_map.dtcm_base,
		     tcm_map.dtcm_base + tcm_map.dtcm_size - 1)) {
		LOG_ERR("USB needs its memory in SRAM0: set zephyr,sram = &sram0 in an overlay");
		return -ENOTSUP;
	}

	/* Supply first, then the isolation, as in vbat_init() of the Alif DevKit-E8. Nothing
	 * else turns the PHY on. A later Secure Enclave run profile without USB_PHY_MASK can
	 * turn it off again; alp_power_profile_set() writes such a profile.
	 */
	update_reg(CGU_CLK_ENA, 0, CGU_CLK_ENA_20M);
	update_reg(VBAT_PWR_CTRL, VBAT_PWR_CTRL_UPHY_PWR_MASK, 0);
	update_reg(VBAT_PWR_CTRL, VBAT_PWR_CTRL_UPHY_ISO, 0);

	/* An access to the controller without its clock is a bus fault */
	update_reg(CLKCTL_PERIPH_CLK_ENA, 0, CLKCTL_PERIPH_CLK_ENA_USB);

	/* The E1M EVK does not connect VBUS of the USB connector to the PHY. This bit
	 * declares the device as attached, but the port has not reported a connection
	 * with it either (measured on E1M-AEN803), see no_connect_detect below.
	 */
	update_reg(CLKCTL_USB_CTRL1, 0, CLKCTL_USB_CTRL1_PERM_ATTACH);

	/* The PHY is in power-on reset after boot. Only release it: a new reset pulse
	 * leaves it without a stable clock.
	 */
	update_reg(CLKCTL_USB_CTRL2, CLKCTL_USB_CTRL2_PHY_POR | CLKCTL_USB_CTRL2_FLADJ_MASK,
		   CLKCTL_USB_CTRL2_FLADJ_30MHZ);
	k_msleep(PHY_POR_SETTLE_MS);

	/* The host block only starts if host mode is selected before the core reset */
	update_reg(base + DWC3_GCTL, DWC3_GCTL_PRTCAPDIR_MASK, DWC3_GCTL_PRTCAPDIR_HOST);
	dwc3_soft_reset(base);

	/* 16-bit UTMI+ PHY. Unlike in the DFP, SUSPHY stays clear: it would let the
	 * PHY stop its clock while the controller is halted.
	 */
	update_reg(base + DWC3_GUSB2PHYCFG0,
		   DWC3_GUSB2PHYCFG_ULPIAUTORES | DWC3_GUSB2PHYCFG_ULPI_UTMI |
		   DWC3_GUSB2PHYCFG_USBTRDTIM_MASK | DWC3_GUSB2PHYCFG_SUSPHY,
		   DWC3_GUSB2PHYCFG_PHYIF_16BIT | DWC3_GUSB2PHYCFG_USBTRDTIM_16BIT);

	update_reg(base + DWC3_GCTL, 0, DWC3_GCTL_DSBLCLKGTNG);
	update_reg(base + DWC3_GUCTL, 0, DWC3_GUCTL_HSTINAUTORETRY);
	update_reg(base + DWC3_GFLADJ, DWC3_GFLADJ_30MHZ_MASK,
		   DWC3_GFLADJ_30MHZ_SDBND_SEL | DWC3_GFLADJ_30MHZ_DEFAULT);
	update_reg(base + DWC3_GSBUSCFG0, 0,
		   DWC3_GSBUSCFG0_INCRBRSTENA | DWC3_GSBUSCFG0_INCR16BRSTENA);
	update_reg(base + DWC3_GCTL, DWC3_GCTL_PRTCAPDIR_MASK, DWC3_GCTL_PRTCAPDIR_HOST);
	k_msleep(1);

	caps = sys_read32(base);
	if ((caps & 0xFF) == 0 || (caps & 0xFF) == 0xFF || (caps >> 16) < 0x0100) {
		LOG_ERR("No xHCI controller, first register is 0x%08x", caps);
		return -ENODEV;
	}

	err = wait_ready(base);
	if (err != 0) {
		LOG_ERR("The controller does not get ready");
	}

	return err;
}

static int uhc_xhci_alif_shutdown(const struct device *dev)
{
	ARG_UNUSED(dev);

	/* Leave the PHY out of power-on reset, see uhc_xhci_alif_init(). Its supply stays on
	 * for the same reason, and the 20 MHz clock because others can use it.
	 */
	update_reg(CLKCTL_PERIPH_CLK_ENA, CLKCTL_PERIPH_CLK_ENA_USB, 0);

	return 0;
}

static const struct uhc_xhci_quirks uhc_xhci_alif_quirks = {
	.init = uhc_xhci_alif_init,
	.shutdown = uhc_xhci_alif_shutdown,
	.no_connect_detect = true,
	.dma_addr = uhc_xhci_alif_dma_addr,
};

#define UHC_XHCI_ALIF_DEFINE(n)								\
	UHC_XHCI_DEVICE_DEFINE(DT_DRV_INST(n), alif_##n, &uhc_xhci_alif_quirks);

DT_INST_FOREACH_STATUS_OKAY(UHC_XHCI_ALIF_DEFINE)
