/*
 * Copyright (c) 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * xHCI USB host enumeration on the E1M-AEN801, driving the board USB2_SELECT mux.
 *
 * The E8 has one USB (USB2); its D+/D- pass through mux U47 to the USB-C
 * connector (CON_USB2 = J13).  U47's select `USB2_SELECT` = E1M IO11 = CC3501E
 * GPIO pad 2 (a coprocessor GPIO).  So before the E8 xHCI can see a device on
 * J13, the CC3501E must drive that GPIO to route the mux.  We bring up the
 * CC3501E bridge, drive GPIO pad 2 over the SPI GPIO-proxy, then start Zephyr's
 * USB host stack.  The stack enumerates whatever is on J13 and offers every
 * interface of it to the class drivers.  The one below only reports it: the
 * result is on the console and, for a bench without a UART, in g_usbdev.
 * USB_ID = 0 (P2 jumper) sets host role.
 */
#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/usb/uhc.h>
#include <zephyr/sys/printk.h>
#include <zephyr/usb/usb_ch9.h>
#include <zephyr/usb/usbh.h>

#include <alp/chips/cc3501e.h>
#include "cc3501e_bridge.h"

/* EVK_USB2_CONNECTOR.  1 routes to the M.2 slot (EVK_USB2_M2E_KEY). */
#ifndef USB2_SEL_LVL
#define USB2_SEL_LVL 0
#endif
#define CC3501E_USB2_SELECT_PAD 2u

/* SWD-readable witness for the CC3501E mux-drive (magic "USMX"): lets a bench
 * engineer confirm the mux was actually routed by reading this struct out of
 * RAM over the debug probe, without needing a UART attached. bringup is the
 * cc3501e_bridge_bringup() alp_status_t; gpio_cfg/gpio_wr are the GPIO-proxy
 * configure/write return codes for the mux-select pad; level is the drive
 * level requested (USB2_SEL_LVL). __attribute__((used)) keeps it in the
 * image even though nothing but SWD reads it. */
volatile struct {
	uint32_t magic;
	int32_t  bringup;
	int32_t  gpio_cfg;
	int32_t  gpio_wr;
	int32_t  level;
} g_usbmux __attribute__((used)) = { .magic = 0x55534d58u, .level = USB2_SEL_LVL };

/* The same for the USB side (magic "USDV"): result of usbh_init() and
 * usbh_enable(), then what the device said about itself. */
volatile struct {
	uint32_t magic;
	int32_t  init;
	int32_t  enable;
	uint32_t interfaces; /* offered to the class driver so far */
	uint32_t speed;      /* enum usb_device_speed */
	uint16_t vid;
	uint16_t pid;
	uint32_t portsc; /* root port at the end: bit 0 device, bit 1 enabled, 13:10 speed */
} g_usbdev __attribute__((used)) = { .magic = 0x55534456u, .init = -1, .enable = -1 };

USBH_CONTROLLER_DEFINE(usb_host, DEVICE_DT_GET(DT_NODELABEL(zephyr_uhc0)));
static K_SEM_DEFINE(device_found, 0, 1);

static int
fl_probe(struct usbh_class_data *const c_data, struct usb_device *const udev, const uint8_t iface)
{
	ARG_UNUSED(c_data);

	g_usbdev.vid   = udev->dev_desc.idVendor;
	g_usbdev.pid   = udev->dev_desc.idProduct;
	g_usbdev.speed = udev->speed;
	g_usbdev.interfaces++;
	printk("USB device %04x:%04x, class 0x%02x, speed %d, interface %u\n",
	       udev->dev_desc.idVendor,
	       udev->dev_desc.idProduct,
	       udev->dev_desc.bDeviceClass,
	       (int)udev->speed,
	       iface);
	k_sem_give(&device_found);

	return -ENOTSUP; /* only look: leave the interface to a real class driver */
}

/* The host stack ignores a class without init() */
static int fl_init(struct usbh_class_data *const c_data)
{
	ARG_UNUSED(c_data);
	return 0;
}

static struct usbh_class_api fl_api = { .init = fl_init, .probe = fl_probe };

USBH_DEFINE_CLASS(first_light, &fl_api, NULL, NULL); /* no filter: every device */

int main(void)
{
	static cc3501e_t fw;

	printk("=== AEN801 xHCI USB host: CC3501E USB2_SELECT mux + enumerate ===\n");

	/* 1. Bring up the CC3501E bridge and route the USB2_SELECT mux to J13. */
	alp_status_t bs = cc3501e_bridge_bringup(&fw);

	g_usbmux.bringup = (int32_t)bs;
	if (bs == ALP_OK) {
		g_usbmux.gpio_cfg = (int32_t)cc3501e_gpio_configure(&fw,
		                                                    CC3501E_USB2_SELECT_PAD,
		                                                    ALP_CC3501E_GPIO_DIR_OUTPUT,
		                                                    ALP_CC3501E_GPIO_PULL_NONE,
		                                                    200u);
		g_usbmux.gpio_wr =
		    (int32_t)cc3501e_gpio_write(&fw, CC3501E_USB2_SELECT_PAD, (USB2_SEL_LVL != 0), 200u);
		printk("USB2_SELECT (CC35 GPIO2) cfg=%d wr=%d level=%d\n",
		       g_usbmux.gpio_cfg,
		       g_usbmux.gpio_wr,
		       USB2_SEL_LVL);
		k_busy_wait(200000); /* mux + connect debounce */
	} else {
		printk("WARN: CC3501E link down (%d) -> mux not set\n", (int)bs);
	}

	/* 2. usbh_init(): DWC3 core reset, PHY bring-up and the xHCI registers.  A
	 * failure here is a clock, power or PHY problem; no device is needed yet. */
	g_usbdev.init = usbh_init(&usb_host);
	if (g_usbdev.init != 0) {
		printk("RESULT FAIL: usbh_init rc=%d\n", (int)g_usbdev.init);
		return 0;
	}

	/* 3. usbh_enable(): starts the controller.  Enumeration runs in the threads
	 * of the host stack from now on.  If the port reports no connection, the driver
	 * assumes a device and tries it once, so it has to be there already. */
	printk("The device has to be plugged into J13 before this point\n");
	g_usbdev.enable = usbh_enable(&usb_host);
	if (g_usbdev.enable != 0) {
		printk("RESULT FAIL: usbh_enable rc=%d\n", (int)g_usbdev.enable);
		return 0;
	}

	int found = k_sem_take(&device_found, K_SECONDS(10));

	/* The operational registers start behind the capability registers */
	const uintptr_t base = DT_REG_ADDR(DT_NODELABEL(zephyr_uhc0));

	g_usbdev.portsc = sys_read32(base + (sys_read32(base) & 0xFFu) + 0x400u);
	printk("PORTSC 0x%08x\n", g_usbdev.portsc);
	/* PHY supply and clock: VBAT PWR_CTRL bits 16 and 17 have to be 0, CLK_ENA bit 22 1 */
	printk("PWR_CTRL 0x%08x CLK_ENA 0x%08x\n",
	       sys_read32(DT_REG_ADDR_BY_NAME(DT_NODELABEL(clockctrl), vbat) + 0x08u),
	       sys_read32(DT_REG_ADDR_BY_NAME(DT_NODELABEL(clockctrl), cgu) + 0x14u));
	if (found == 0) {
		printk("RESULT PASS: device enumerated on J13\n");
	} else {
		printk("RESULT FAIL: no device enumerated on J13 in 10 s\n");
	}
	return 0;
}
