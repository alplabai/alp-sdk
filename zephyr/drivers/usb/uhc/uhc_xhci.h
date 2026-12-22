/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief xHCI USB host controller (UHC) driver, SoC-independent part
 *
 * A SoC glue file provides struct uhc_xhci_quirks and instantiates the driver
 * with UHC_XHCI_DEVICE_DEFINE().
 */

#ifndef ALP_UHC_XHCI_H
#define ALP_UHC_XHCI_H

#include <zephyr/device.h>
#include <zephyr/drivers/usb/uhc.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>

#include "xhci_core.h"

#define UHC_XHCI_EP_TRBS	CONFIG_UHC_XHCI_EP_RING_SIZE
#define UHC_XHCI_CMD_TRBS	16
#define UHC_XHCI_EVENT_TRBS	64
#define UHC_XHCI_PAGE_SIZE	4096
/* Endpoint contexts are indexed by Device Context Index: 1 is EP0, 31 is EP15 IN */
#define UHC_XHCI_DCI_MAX	32
/* Contexts take 32 or 64 bytes (HCCPARAMS1.CSZ); reserve the larger size */
#define UHC_XHCI_CTX_MAX_SIZE	64
#define UHC_XHCI_DEVICES	CONFIG_USBH_USB_DEVICE_MAX

BUILD_ASSERT(IS_POWER_OF_TWO(UHC_XHCI_EP_TRBS), "A ring must not cross a 64 KiB boundary");

/** What the driver needs from the SoC. */
struct uhc_xhci_quirks {
	/** Clock and reset the controller, leave it halted and ready (USBSTS.CNR = 0) */
	int (*init)(const struct device *dev);
	/** Undo init() */
	int (*shutdown)(const struct device *dev);
	/** The PHY may not see VBUS, so PORTSC.CCS can stay 0 with a device plugged in */
	bool no_connect_detect;
	/** Translate a CPU address to the address the controller's DMA has to use */
	uint64_t (*dma_addr)(const void *ptr);
};

struct uhc_xhci_config {
	uintptr_t base;
	const struct uhc_xhci_quirks *quirks;
	void (*irq_enable_func)(const struct device *dev);
	void (*irq_disable_func)(const struct device *dev);
	k_thread_stack_t *stack;
	size_t stack_size;
};

/* Endpoint: a transfer ring and the transfers that are on it */
struct uhc_xhci_ep {
	struct xhci_trb trb[UHC_XHCI_EP_TRBS]
		__aligned(UHC_XHCI_EP_TRBS * sizeof(struct xhci_trb));
	/* Transfer each TRB belongs to, NULL once it is returned */
	struct uhc_transfer *owner[UHC_XHCI_EP_TRBS];
	struct xhci_ring ring;
	/* Descriptor the endpoint was configured from, NULL for EP0 */
	const struct usb_ep_descriptor *desc;
	/* Oldest TRB not returned yet; equals ring.enqueue when empty */
	uint32_t deq;
	/* Data length of a control transfer that ended with a short packet */
	uint32_t short_len;
	uint8_t dci;
	uint8_t type;
	bool used;
	bool is_short;
	/* The controller stopped the ring after an error */
	bool halted;
	/* No room for the next transfer, wait until one is returned */
	bool full;
};

/* Device slot */
struct uhc_xhci_dev {
	/* Owner; NULL when the slot is free. Do not dereference outside of a
	 * transfer: the host stack frees it without telling the driver.
	 */
	struct usb_device *udev;
	struct usb_device *hub;
	struct uhc_xhci_ep *ep[UHC_XHCI_DCI_MAX];
	uint16_t mps0;
	uint8_t slot_id;
	uint8_t addr;
	uint8_t speed;
	uint8_t hub_port;
	/* Downstream ports, if this is a hub whose descriptor was read */
	uint8_t nports;
	bool is_hub;
	/* The slot context marks this device as a hub */
	bool hub_configured;
};

struct uhc_xhci_data {
	/* DMA memory. The order avoids padding between the page aligned members */
	uint8_t scratchpad[UHC_XHCI_PAGE_SIZE] __aligned(UHC_XHCI_PAGE_SIZE);
	/* A context must not cross a page */
	uint8_t input_ctx[(UHC_XHCI_DCI_MAX + 1) * UHC_XHCI_CTX_MAX_SIZE]
		__aligned(UHC_XHCI_PAGE_SIZE);
	uint8_t dev_ctx[UHC_XHCI_DEVICES][UHC_XHCI_DCI_MAX * UHC_XHCI_CTX_MAX_SIZE]
		__aligned(UHC_XHCI_DCI_MAX * UHC_XHCI_CTX_MAX_SIZE);
	struct xhci_trb event_trb[UHC_XHCI_EVENT_TRBS]
		__aligned(UHC_XHCI_EVENT_TRBS * sizeof(struct xhci_trb));
	struct xhci_trb cmd_trb[UHC_XHCI_CMD_TRBS]
		__aligned(UHC_XHCI_CMD_TRBS * sizeof(struct xhci_trb));
	uint64_t dcbaa[UHC_XHCI_DEVICES + 1] __aligned(64);
	uint64_t scratchpad_array[1] __aligned(64);
	/* Event Ring Segment Table, one entry: base address and size */
	uint64_t erst[2] __aligned(64);
	struct uhc_xhci_ep eps[CONFIG_UHC_XHCI_EP_COUNT];

	struct uhc_xhci_dev devs[UHC_XHCI_DEVICES];
	/* Transfers that are on a ring; waiting ones are in uhc_data.ctrl_xfers */
	sys_dlist_t active;
	/* Protects the rings, the transfer lists and the event consumer state */
	struct k_spinlock lock;
	struct k_event events;
	struct k_thread thread;

	struct xhci_ring cmd_ring;
	struct k_sem cmd_done;
	uint64_t cmd_addr;
	uint8_t cmd_cc;
	uint8_t cmd_slot;

	/* Given by the thread when it finished tearing down for disable() */
	struct k_sem teardown_done;

	uintptr_t op;
	uintptr_t rt;
	uintptr_t db;
	uint32_t event_deq;
	uint8_t event_cycle;
	uint8_t ctx_size;
	bool connected;
	bool suspended;
	/* Try to reach a device once although the port does not report one */
	bool assume_device;
	/* The connected device was assumed, so its removal is not reported either */
	bool assumed;
	/* The last port reset failed, wait for another device */
	bool port_failed;
	/* It did not answer or reported a bus error, see controller_died() */
	bool dead;
};

extern const struct uhc_driver_api uhc_xhci_api;

void uhc_xhci_isr(const void *arg);
int uhc_xhci_preinit(const struct device *dev);

#define UHC_XHCI_DEVICE_DEFINE(node, name, quirks_ptr)					\
	K_THREAD_STACK_DEFINE(uhc_xhci_stack_##name, CONFIG_UHC_XHCI_STACK_SIZE);	\
											\
	static void uhc_xhci_irq_enable_##name(const struct device *dev)		\
	{										\
		ARG_UNUSED(dev);							\
		IRQ_CONNECT(DT_IRQN(node), DT_IRQ(node, priority), uhc_xhci_isr,	\
			    DEVICE_DT_GET(node), 0);					\
		irq_enable(DT_IRQN(node));						\
	}										\
											\
	static void uhc_xhci_irq_disable_##name(const struct device *dev)		\
	{										\
		ARG_UNUSED(dev);							\
		irq_disable(DT_IRQN(node));						\
	}										\
											\
	static struct uhc_xhci_data uhc_xhci_priv_##name;				\
											\
	static struct uhc_data uhc_data_##name = {					\
		.caps = {.hs = 1},							\
		.mutex = Z_MUTEX_INITIALIZER(uhc_data_##name.mutex),			\
		.priv = &uhc_xhci_priv_##name,						\
	};										\
											\
	static const struct uhc_xhci_config uhc_xhci_config_##name = {			\
		.base = DT_REG_ADDR(node),						\
		.quirks = quirks_ptr,							\
		.irq_enable_func = uhc_xhci_irq_enable_##name,				\
		.irq_disable_func = uhc_xhci_irq_disable_##name,			\
		.stack = uhc_xhci_stack_##name,						\
		.stack_size = K_THREAD_STACK_SIZEOF(uhc_xhci_stack_##name),		\
	};										\
											\
	DEVICE_DT_DEFINE(node, uhc_xhci_preinit, NULL, &uhc_data_##name,		\
			 &uhc_xhci_config_##name, POST_KERNEL,				\
			 CONFIG_KERNEL_INIT_PRIORITY_DEVICE, &uhc_xhci_api)

#endif /* ALP_UHC_XHCI_H */
