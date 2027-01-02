/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief xHCI USB host controller (UHC) driver, SoC-independent part
 *
 * Section numbers refer to the xHCI specification, revision 1.2.
 *
 * Who does what:
 *
 * - ep_enqueue() and ep_dequeue() only change a list and post an event. They
 *   never wait for the controller.
 * - The ISR empties the event ring: it returns finished transfers and wakes
 *   the thread when a command completes.
 * - The driver thread does everything that needs a controller command (device
 *   slots, endpoint configuration, error recovery, cancellation) and puts
 *   waiting transfers on the rings.
 *
 * How the host stack's model maps to xHCI:
 *
 * - The stack enumerates a device with ordinary control transfers. The first one
 *   for a new struct usb_device gets it a slot, addressed with BSR = 1 so that
 *   the device still answers at address 0. SET_ADDRESS is not sent as is; it
 *   becomes an Address Device command. The controller picks the address on the
 *   wire, usb_device.addr is only the stack's name for the device.
 * - The stack does not tell the driver which endpoints are in use, nor when a
 *   struct usb_device is freed. An endpoint is configured when its first
 *   transfer arrives, and a slot is recognised as stale when the device it was
 *   made for changed its address, speed or position.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/cache.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net_buf.h>
#include <zephyr/sys/barrier.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/sys_io.h>
#include <zephyr/usb/class/usb_hub.h>
#include <zephyr/usb/usb_ch9.h>
#include <zephyr/usb/usbh.h>

#include "uhc_common.h"
#include "uhc_xhci.h"

LOG_MODULE_REGISTER(uhc_xhci, CONFIG_UHC_DRIVER_LOG_LEVEL);

/* Capability registers (5.3), from the controller base */
#define XHCI_CAPLENGTH			0x00
#define XHCI_HCSPARAMS1			0x04
#define XHCI_HCSPARAMS1_MAXSLOTS(v)	((v) & 0xFF)
#define XHCI_HCSPARAMS2			0x08
#define XHCI_HCSPARAMS2_SCRATCHPADS(v)	((((v) >> 16) & 0x3E0) | (((v) >> 27) & 0x1F))
#define XHCI_HCCPARAMS1			0x10
#define XHCI_HCCPARAMS1_CSZ		BIT(2)
#define XHCI_DBOFF			0x14
#define XHCI_RTSOFF			0x18

/* Operational registers (5.4), from base + CAPLENGTH. USBCMD.R/S and CRCR.RCS
 * are in xhci_core.h.
 */
#define XHCI_USBCMD			0x00
#define XHCI_USBCMD_INTE		BIT(2)
#define XHCI_USBCMD_HSEE		BIT(3)
#define XHCI_USBSTS			0x04
#define XHCI_USBSTS_HCH			BIT(0)
#define XHCI_USBSTS_HSE			BIT(2)
#define XHCI_USBSTS_EINT		BIT(3)
#define XHCI_CRCR			0x18
#define XHCI_CRCR_CA			BIT(2)
#define XHCI_CRCR_CRR			BIT(3)
#define XHCI_DCBAAP			0x30
#define XHCI_CONFIG			0x38
/* shortcut: only root port 1 is used, the Alif controller has no other. Loop over
 * HCSPARAMS1.MaxPorts for a controller with more.
 */
#define XHCI_PORTSC			0x400

#define XHCI_PORTSC_CCS			BIT(0)
#define XHCI_PORTSC_PED			BIT(1)
#define XHCI_PORTSC_PR			BIT(4)
#define XHCI_PORTSC_PLS_MASK		GENMASK(8, 5)
#define XHCI_PORTSC_PLS_U0		(0 << 5)
#define XHCI_PORTSC_PLS_U3		(3 << 5)
#define XHCI_PORTSC_PLS_RESUME		(15 << 5)
#define XHCI_PORTSC_PP			BIT(9)
#define XHCI_PORTSC_SPEED(v)		(((v) >> 10) & 0xF)
#define XHCI_PORTSC_LWS			BIT(16)
#define XHCI_PORTSC_CSC			BIT(17)
#define XHCI_PORTSC_OCC			BIT(20)
#define XHCI_PORTSC_PLC			BIT(22)
/* Change bits: write 1 to clear */
#define XHCI_PORTSC_CHANGES		GENMASK(23, 17)
/* Bits a read-modify-write must not carry over: writing 1 clears a change bit,
 * PED = 1 disables the port, PR = 1 resets it and LWS = 1 changes the link state.
 */
#define XHCI_PORTSC_RW1			(XHCI_PORTSC_CHANGES | XHCI_PORTSC_PED | \
					 XHCI_PORTSC_PR | XHCI_PORTSC_LWS)

/* Runtime registers of interrupter 0 (5.5.2), from base + RTSOFF */
#define XHCI_IMAN			0x20
#define XHCI_IMAN_IP			BIT(0)
#define XHCI_IMAN_IE			BIT(1)
#define XHCI_IMOD			0x24
#define XHCI_ERSTSZ			0x28
#define XHCI_ERSTBA			0x30
#define XHCI_ERDP			0x38
#define XHCI_ERDP_EHB			BIT(3)

/* Port speed IDs (Table 7-13) */
#define XHCI_SPEED_FS			1
#define XHCI_SPEED_LS			2
#define XHCI_SPEED_HS			3

#define XHCI_DCI_EP0			1
#define XHCI_EP_TYPE_CONTROL		4

#define XHCI_TRB_LEN(status)		((status) & 0x1FFFF)
/* A TRB's buffer must not cross a 64 KiB boundary (6.4.1) */
#define XHCI_TRB_BOUNDARY		KB(64)

/* An Address Device command waits for the device. USB 2.0 allows 5 s per request */
#define CMD_TIMEOUT			K_SECONDS(5)
#define HALT_TIMEOUT_MS			100
#define PORT_RESET_TIMEOUT_MS		200
#define PORT_RESET_RECOVERY_MS		10	/* USB 2.0, 7.1.7.5: TRSTRCY */
#define PORT_RESUME_MS			30	/* USB 2.0, 7.1.7.7: at least 20 ms */
#define PORT_LINK_TIMEOUT_MS		20

#define SET_ADDRESS_RECOVERY_MS		2	/* USB 2.0, 9.2.6.3 */
#define STOP_RETRIES			3
#define EP_STATE_MASK			0x7
#define EP_STATE_RUNNING		1
#define EP_STATE_STOPPED		3

/* All transfers can be returned at once, and the host stack drops what does not fit */
BUILD_ASSERT(CONFIG_USBH_MAX_UHC_MSG > CONFIG_UHC_XFER_COUNT,
	     "CONFIG_USBH_MAX_UHC_MSG has to be larger than CONFIG_UHC_XFER_COUNT");

#define EVT_PORT			BIT(0)
#define EVT_XFER			BIT(1)
#define EVT_CANCEL			BIT(2)
#define EVT_RECOVER			BIT(3)
#define EVT_SUSPEND			BIT(4)
#define EVT_RESUME			BIT(5)
#define EVT_TEARDOWN			BIT(6)
#define EVT_DEAD			BIT(7)

static uint64_t dma_addr(const struct device *dev, const void *ptr)
{
	const struct uhc_xhci_config *config = dev->config;

	return config->quirks->dma_addr(ptr);
}

static uint32_t op_read(const struct uhc_xhci_data *priv, uint32_t reg)
{
	return sys_read32(priv->op + reg);
}

static void op_write(const struct uhc_xhci_data *priv, uint32_t reg, uint32_t val)
{
	sys_write32(val, priv->op + reg);
}

static void write64(uintptr_t reg, uint64_t val)
{
	sys_write32((uint32_t)val, reg);
	sys_write32((uint32_t)(val >> 32), reg + 4);
}

static void portsc_write(const struct uhc_xhci_data *priv, uint32_t clear, uint32_t set)
{
	uint32_t portsc = op_read(priv, XHCI_PORTSC) & ~XHCI_PORTSC_RW1;

	op_write(priv, XHCI_PORTSC, (portsc & ~clear) | set);
}

static int wait_halted(const struct uhc_xhci_data *priv, bool halted)
{
	for (int i = 0; i < HALT_TIMEOUT_MS; i++) {
		if (((op_read(priv, XHCI_USBSTS) & XHCI_USBSTS_HCH) != 0) == halted) {
			return 0;
		}

		k_msleep(1);
	}

	return -ETIMEDOUT;
}

static void ring_doorbell(const struct uhc_xhci_data *priv, uint8_t slot_id, uint8_t dci)
{
	if (priv->dead) {
		return;
	}

	/* The TRBs have to be in memory before the controller looks for them */
	barrier_dmem_fence_full();
	sys_write32(dci, priv->db + slot_id * 4U);
}

static void ring_setup(const struct device *dev, struct xhci_ring *ring, struct xhci_trb *trb,
		       uint32_t count)
{
	uint64_t addr = dma_addr(dev, trb);

	xhci_ring_init(ring, trb, count);
	trb[count - 1].param_lo = (uint32_t)addr;
	trb[count - 1].param_hi = (uint32_t)(addr >> 32);
	sys_cache_data_flush_range(trb, count * sizeof(*trb));
}

static int cc_to_errno(uint8_t cc)
{
	switch (cc) {
	case XHCI_CC_SUCCESS:
	case XHCI_CC_SHORT_PACKET:
		return 0;
	case XHCI_CC_STALL:
		return -EPIPE;
	case XHCI_CC_RESOURCE:
	case XHCI_CC_NO_SLOTS:
		return -ENOMEM;
	case XHCI_CC_BANDWIDTH:
		return -ENOSPC;
	case XHCI_CC_CONTEXT_STATE:
		return -EALREADY;
	default:
		return -EIO;
	}
}

/*
 * Commands. Only the driver thread issues them, so there is one at a time.
 */

static void cmd_ring_start(const struct device *dev)
{
	struct uhc_xhci_data *priv = uhc_get_private(dev);

	ring_setup(dev, &priv->cmd_ring, priv->cmd_trb, ARRAY_SIZE(priv->cmd_trb));
	write64(priv->op + XHCI_CRCR, dma_addr(dev, priv->cmd_trb) | XHCI_CRCR_RCS);
}

/* The controller cannot be trusted any more. Stop it, so that it does not write to
 * buffers that go back to their owners. Only uhc_shutdown() and uhc_init() revive it.
 */
static void controller_died(const struct device *dev)
{
	const struct uhc_xhci_config *config = dev->config;
	struct uhc_xhci_data *priv = uhc_get_private(dev);

	priv->dead = true;
	op_write(priv, XHCI_USBCMD, 0);
	if (wait_halted(priv, true) != 0) {
		LOG_ERR("Controller does not halt, resetting it");
		if (config->quirks->init(dev) != 0) {
			LOG_ERR("Failed to reset the controller");
		}
	}

	k_event_post(&priv->events, EVT_DEAD);
}

static int cmd_abort(const struct device *dev)
{
	struct uhc_xhci_data *priv = uhc_get_private(dev);
	k_timepoint_t end = sys_timepoint_calc(CMD_TIMEOUT);

	write64(priv->op + XHCI_CRCR, XHCI_CRCR_CA);
	while (op_read(priv, XHCI_CRCR) & XHCI_CRCR_CRR) {
		if (sys_timepoint_expired(end)) {
			LOG_ERR("Command ring does not stop");
			return -EIO;
		}

		k_msleep(1);
	}

	cmd_ring_start(dev);

	return 0;
}

/* Run a command: param is its first two words, control its type and flags */
static int cmd_run(const struct device *dev, uint64_t param, uint32_t control)
{
	struct uhc_xhci_data *priv = uhc_get_private(dev);
	struct xhci_trb trb = {
		.param_lo = (uint32_t)param,
		.param_hi = (uint32_t)(param >> 32),
		.control = control,
	};
	uint8_t type = XHCI_TRB_GET_TYPE(control);
	k_spinlock_key_t key;

	if (priv->dead) {
		return -ENODEV;
	}

	key = k_spin_lock(&priv->lock);
	k_sem_reset(&priv->cmd_done);
	priv->cmd_addr = dma_addr(dev, &priv->cmd_trb[priv->cmd_ring.enqueue]);
	xhci_ring_enqueue(&priv->cmd_ring, &trb);
	sys_cache_data_flush_range(priv->cmd_trb, sizeof(priv->cmd_trb));
	ring_doorbell(priv, 0, 0);
	k_spin_unlock(&priv->lock, key);

	if (k_sem_take(&priv->cmd_done, CMD_TIMEOUT) != 0) {
		LOG_ERR("Command %u timed out", type);
		/* After the last two, the caller gives buffers back */
		if (cmd_abort(dev) != 0 || type == XHCI_TRB_TYPE_STOP_ENDPOINT ||
		    type == XHCI_TRB_TYPE_DISABLE_SLOT) {
			controller_died(dev);
		}

		return -ETIMEDOUT;
	}

	if (priv->cmd_cc != XHCI_CC_SUCCESS) {
		LOG_DBG("Command %u failed, completion code %u", type, priv->cmd_cc);
	}

	return cc_to_errno(priv->cmd_cc);
}

static int cmd_ep(const struct device *dev, const struct uhc_xhci_dev *xdev,
		  const struct uhc_xhci_ep *ep, uint32_t type)
{
	uint64_t param = 0;

	if (type == XHCI_TRB_TYPE_SET_TR_DEQUEUE) {
		/* Where the controller continues on a stopped ring */
		param = dma_addr(dev, &ep->trb[ep->deq]) | xhci_ring_cycle_at(&ep->ring, ep->deq);
	}

	return cmd_run(dev, param, XHCI_TRB_TYPE(type) | XHCI_SLOT_ID(xdev->slot_id) |
		       XHCI_EP_ID(ep->dci));
}

/*
 * Transfers on a ring. Everything here runs with priv->lock held.
 */

static struct uhc_xhci_dev *dev_find(struct uhc_xhci_data *priv, const struct usb_device *udev)
{
	ARRAY_FOR_EACH_PTR(priv->devs, xdev) {
		if (xdev->udev != NULL && xdev->udev == udev) {
			return xdev;
		}
	}

	return NULL;
}

static uint32_t ep_free_trbs(const struct uhc_xhci_ep *ep)
{
	uint32_t usable = UHC_XHCI_EP_TRBS - 1;
	uint32_t used = (ep->ring.enqueue + usable - ep->deq) % usable;

	/* One stays free, otherwise a full ring looks like an empty one */
	return usable - 1 - used;
}

/* A cancelled transfer stays cancelled, even if it finished in the meantime */
static void xfer_return(const struct device *dev, struct uhc_transfer *const xfer, int err)
{
	uhc_xfer_return(dev, xfer, xfer->err == -ECONNRESET ? -ECONNRESET : err);
}

/* Return a transfer and release its TRBs. Transfers in front of it that never
 * completed were skipped by the controller, which happens to isochronous ones.
 */
static void ep_return(const struct device *dev, struct uhc_xhci_ep *ep,
		      struct uhc_transfer *const xfer, int err)
{
	struct uhc_transfer *skipped = NULL;
	bool found = false;

	while (ep->deq != ep->ring.enqueue) {
		struct uhc_transfer *owner = ep->owner[ep->deq];

		/* TRBs without an owner were cancelled, they go with their predecessor */
		if (found && owner != NULL && owner != xfer) {
			break;
		}

		if (owner == xfer) {
			found = true;
		} else if (owner != NULL && owner != skipped) {
			skipped = owner;
			xfer_return(dev, owner, -EIO);
		}

		ep->owner[ep->deq] = NULL;
		ep->deq = xhci_ring_next_index(&ep->ring, ep->deq);
	}

	ep->is_short = false;
	ep->full = false;
	xfer_return(dev, xfer, err);
}

static void ep_return_all(const struct device *dev, struct uhc_xhci_ep *ep, int err)
{
	while (ep->deq != ep->ring.enqueue) {
		struct uhc_transfer *owner = ep->owner[ep->deq];

		if (owner != NULL) {
			ep_return(dev, ep, owner, err);
		} else {
			ep->deq = xhci_ring_next_index(&ep->ring, ep->deq);
		}
	}
}

/* Bytes moved by a transfer that ended at TRB idx with residual bytes left */
static uint32_t ep_actual_len(const struct uhc_xhci_ep *ep, const struct uhc_transfer *xfer,
			      uint32_t idx, uint32_t residual)
{
	uint32_t len = 0;

	for (uint32_t i = ep->deq;; i = xhci_ring_next_index(&ep->ring, i)) {
		uint8_t type = XHCI_TRB_GET_TYPE(ep->trb[i].control);

		if (ep->owner[i] == xfer &&
		    (type == XHCI_TRB_TYPE_NORMAL || type == XHCI_TRB_TYPE_DATA ||
		     type == XHCI_TRB_TYPE_ISOCH)) {
			len += XHCI_TRB_LEN(ep->trb[i].status);
		}

		if (i == idx) {
			break;
		}
	}

	return len - MIN(len, residual);
}

/* The slot context of a hub needs its number of ports, which the host stack
 * keeps to the hub class. It is in the hub descriptor that passes through here.
 */
static void snoop_hub_descriptor(struct uhc_xhci_dev *xdev, const struct uhc_transfer *xfer,
				 const uint8_t *desc, uint32_t len)
{
	const struct usb_setup_packet *setup = (const void *)xfer->setup_pkt;

	if (USB_REQTYPE_GET_TYPE(setup->bmRequestType) == USB_REQTYPE_TYPE_CLASS &&
	    USB_REQTYPE_GET_RECIPIENT(setup->bmRequestType) == USB_REQTYPE_RECIPIENT_DEVICE &&
	    setup->bRequest == USB_SREQ_GET_DESCRIPTOR &&
	    (sys_le16_to_cpu(setup->wValue) >> 8) == USB_HUB_DESCRIPTOR_TYPE &&
	    len > offsetof(struct usb_hub_descriptor, bNbrPorts)) {
		xdev->nports = desc[offsetof(struct usb_hub_descriptor, bNbrPorts)];
		xdev->is_hub = true;
	}
}

static void ep_set_halted(struct uhc_xhci_data *priv, struct uhc_xhci_ep *ep)
{
	/* Isochronous endpoints do not halt (4.10.2) */
	if (ep->type != USB_EP_TYPE_ISO) {
		ep->halted = true;
		k_event_post(&priv->events, EVT_RECOVER);
	}
}

static void handle_xfer_event(const struct device *dev, const struct xhci_trb *evt)
{
	struct uhc_xhci_data *priv = uhc_get_private(dev);
	uint64_t addr = ((uint64_t)evt->param_hi << 32) | evt->param_lo;
	uint8_t slot_id = XHCI_TRB_GET_SLOT(evt->control);
	uint8_t dci = (evt->control >> 16) & 0x1F;
	uint8_t cc = XHCI_TRB_GET_CC(evt->status);
	struct uhc_xhci_dev *xdev = NULL;
	struct uhc_transfer *xfer;
	struct uhc_xhci_ep *ep;
	uint32_t len;
	uint64_t idx;

	ARRAY_FOR_EACH_PTR(priv->devs, it) {
		if (it->udev != NULL && it->slot_id == slot_id) {
			xdev = it;
			break;
		}
	}

	ep = (xdev != NULL) ? xdev->ep[dci] : NULL;
	if (ep == NULL) {
		LOG_DBG("Event for unknown slot %u endpoint %u", slot_id, dci);
		return;
	}

	switch (cc) {
	case XHCI_CC_RING_UNDERRUN:
	case XHCI_CC_RING_OVERRUN:
		/* An isochronous ring ran empty; the next doorbell restarts it.
		 * shortcut: transfers that the controller skipped at the end of the ring
		 * are returned only with a later one. Return them here before a class
		 * waits for the last transfer of a stream.
		 */
	case XHCI_CC_STOPPED:
	case XHCI_CC_STOPPED_LEN_INVALID:
	case XHCI_CC_STOPPED_SHORT:
		/* Whoever sent the Stop Endpoint command decides what happens */
		return;
	default:
		break;
	}

	idx = (addr - dma_addr(dev, ep->trb)) / sizeof(struct xhci_trb);
	xfer = (idx < ARRAY_SIZE(ep->owner)) ? ep->owner[idx] : NULL;
	if (xfer == NULL) {
		/* A short transfer of several TRBs can report its last TRB too (4.10.1.1) */
		LOG_DBG("Event for a finished transfer, slot %u endpoint %u", slot_id, dci);
		if (cc_to_errno(cc) != 0) {
			ep_set_halted(priv, ep);
		}

		return;
	}

	if (cc_to_errno(cc) != 0) {
		LOG_DBG("Slot %u endpoint %u completion code %u", slot_id, dci, cc);
		ep_set_halted(priv, ep);
		ep_return(dev, ep, xfer, cc_to_errno(cc));
		k_event_post(&priv->events, EVT_XFER);
		return;
	}

	len = ep_actual_len(ep, xfer, idx, XHCI_TRB_GET_RESIDUAL(evt->status));
	if (ep->type == USB_EP_TYPE_CONTROL) {
		if (XHCI_TRB_GET_TYPE(ep->trb[idx].control) != XHCI_TRB_TYPE_STATUS) {
			/* Short data stage, the status stage follows */
			ep->short_len = len;
			ep->is_short = true;
			return;
		}

		len = ep->is_short ? ep->short_len : len;
	}

	if (xfer->buf != NULL && USB_EP_DIR_IS_IN(xfer->ep)) {
		uint8_t *data = net_buf_tail(xfer->buf);

		sys_cache_data_invd_range(data, len);
		net_buf_add(xfer->buf, len);
		if (ep->type == USB_EP_TYPE_CONTROL) {
			snoop_hub_descriptor(xdev, xfer, data, len);
		}
	}

	ep_return(dev, ep, xfer, 0);
	k_event_post(&priv->events, EVT_XFER);
}

void uhc_xhci_isr(const void *arg)
{
	const struct device *const dev = arg;
	struct uhc_xhci_data *priv = uhc_get_private(dev);
	uint32_t usbsts = op_read(priv, XHCI_USBSTS);
	k_spinlock_key_t key;

	/* EINT goes first, IP second: the other order can lose an interrupt (5.4.2) */
	op_write(priv, XHCI_USBSTS, usbsts & (XHCI_USBSTS_EINT | XHCI_USBSTS_HSE));
	sys_write32(XHCI_IMAN_IP | XHCI_IMAN_IE, priv->rt + XHCI_IMAN);

	if (usbsts & XHCI_USBSTS_HSE) {
		LOG_ERR("Host system error, the controller stopped");
		k_event_post(&priv->events, EVT_DEAD);
	}

	key = k_spin_lock(&priv->lock);

	while (true) {
		struct xhci_trb *trb = &priv->event_trb[priv->event_deq];
		struct xhci_trb evt;

		sys_cache_data_invd_range(trb, sizeof(*trb));
		if ((*(volatile uint32_t *)&trb->control & XHCI_TRB_CYCLE) != priv->event_cycle) {
			break;
		}

		/* The cycle bit says that the rest is valid; do not read it earlier */
		barrier_dmem_fence_full();
		evt = *trb;

		if (++priv->event_deq == ARRAY_SIZE(priv->event_trb)) {
			priv->event_deq = 0;
			priv->event_cycle ^= 1;
		}

		switch (XHCI_TRB_GET_TYPE(evt.control)) {
		case XHCI_TRB_TYPE_TRANSFER_EVENT:
			handle_xfer_event(dev, &evt);
			break;
		case XHCI_TRB_TYPE_CMD_COMPLETION:
			/* A command that timed out can still complete; ignore it */
			if ((((uint64_t)evt.param_hi << 32) | evt.param_lo) == priv->cmd_addr) {
				priv->cmd_addr = 0;
				priv->cmd_cc = XHCI_TRB_GET_CC(evt.status);
				priv->cmd_slot = XHCI_TRB_GET_SLOT(evt.control);
				k_sem_give(&priv->cmd_done);
			}
			break;
		case XHCI_TRB_TYPE_PORT_STATUS:
			k_event_post(&priv->events, EVT_PORT);
			break;
		default:
			LOG_DBG("Event type %u ignored", XHCI_TRB_GET_TYPE(evt.control));
			break;
		}
	}

	write64(priv->rt + XHCI_ERDP,
		dma_addr(dev, &priv->event_trb[priv->event_deq]) | XHCI_ERDP_EHB);

	k_spin_unlock(&priv->lock, key);
}

/*
 * Contexts, slots and endpoints. Driver thread only.
 */

/* Entry in the input context: 0 is the control context, 1 the slot, 1 + dci an endpoint */
static uint32_t *input_ctx(struct uhc_xhci_data *priv, uint8_t entry)
{
	return (uint32_t *)&priv->input_ctx[entry * priv->ctx_size];
}

static uint8_t *output_ctx(struct uhc_xhci_data *priv, const struct uhc_xhci_dev *xdev)
{
	return priv->dev_ctx[ARRAY_INDEX(priv->devs, xdev)];
}

/* Make the controller let go of an endpoint's buffers. Events of transfers that
 * finished before are handled when this returns.
 */
static void ep_stop(const struct device *dev, const struct uhc_xhci_dev *xdev,
		    const struct uhc_xhci_ep *ep)
{
	struct uhc_xhci_data *priv = uhc_get_private(dev);
	uint32_t *ctx = (uint32_t *)&output_ctx(priv, xdev)[ep->dci * priv->ctx_size];
	uint32_t state = EP_STATE_STOPPED;

	/* The command is refused if the endpoint does not run. That includes an endpoint
	 * whose doorbell was just rung and which starts a moment later, so ask again.
	 */
	for (int i = 0; i < STOP_RETRIES; i++) {
		if (cmd_ep(dev, xdev, ep, XHCI_TRB_TYPE_STOP_ENDPOINT) != -EALREADY) {
			return;
		}

		sys_cache_data_invd_range(ctx, priv->ctx_size);
		state = *(volatile uint32_t *)ctx & EP_STATE_MASK;
		if (state != EP_STATE_RUNNING && state != EP_STATE_STOPPED) {
			return;
		}

		/* The last transfer finished in the meantime: nothing left to let go of */
		if (ep->deq == ep->ring.enqueue) {
			return;
		}

		k_msleep(1);
	}

	if (state == EP_STATE_RUNNING && ep->deq != ep->ring.enqueue) {
		LOG_ERR("Slot %u endpoint %u does not stop", xdev->slot_id, ep->dci);
		controller_died(dev);
	}
}

static uint8_t to_xhci_speed(uint8_t speed)
{
	switch (speed) {
	case USB_SPEED_SPEED_HS:
		return XHCI_SPEED_HS;
	case USB_SPEED_SPEED_LS:
		return XHCI_SPEED_LS;
	default:
		return XHCI_SPEED_FS;
	}
}

/* Slot context (6.2.2): how to reach the device. Leaves out the endpoints in drop */
static void build_slot_ctx(struct uhc_xhci_data *priv, const struct uhc_xhci_dev *xdev,
			   uint32_t drop)
{
	const struct usb_device *const udev = xdev->udev;
	const struct usb_device *it;
	uint32_t *ctx = input_ctx(priv, 1);
	uint8_t last_dci = XHCI_DCI_EP0;
	uint32_t route = 0;

	for (uint8_t dci = XHCI_DCI_EP0; dci < UHC_XHCI_DCI_MAX; dci++) {
		if (xdev->ep[dci] != NULL && !(drop & BIT(dci))) {
			last_dci = dci;
		}
	}

	/* One nibble per hub, the one next to the root port is the lowest */
	for (it = udev; it->hub != NULL; it = it->hub) {
		route = (route << 4) | MIN(it->hub_port, 15);
	}

	xhci_build_slot_context(ctx, route, to_xhci_speed(udev->speed), last_dci);
	ctx[1] = 1U << 16; /* Root hub port number */

	if (xdev->is_hub) {
		ctx[0] |= BIT(26);
		ctx[1] |= (uint32_t)xdev->nports << 24;
		if (udev->speed == USB_SPEED_SPEED_HS && udev->tt >= 8) {
			/* The stack keeps bit times (8, 16, 24, 32), xHCI wants 0 to 3 */
			ctx[2] |= (uint32_t)((udev->tt / 8) - 1) << 16;
		}
	}

	if (udev->speed == USB_SPEED_SPEED_HS) {
		return;
	}

	/* Behind a high-speed hub, its transaction translator is used */
	for (it = udev; it->hub != NULL; it = it->hub) {
		if (it->hub->speed == USB_SPEED_SPEED_HS) {
			const struct uhc_xhci_dev *tt = dev_find(priv, it->hub);

			if (tt != NULL) {
				ctx[2] |= tt->slot_id | ((uint32_t)it->hub_port << 8);
			}
			break;
		}
	}
}

/* Interval field of an endpoint context: an exponent, in units of 125 us (6.2.3.6) */
static uint32_t ep_interval(uint8_t speed, uint8_t type, uint16_t interval)
{
	if (type != USB_EP_TYPE_INTERRUPT && type != USB_EP_TYPE_ISO) {
		return 0;
	}

	if (speed == USB_SPEED_SPEED_HS) {
		return CLAMP(interval, 1, 16) - 1;
	}

	if (type == USB_EP_TYPE_ISO) {
		return CLAMP(interval, 1, 16) + 2;
	}

	/* Full- and low-speed interrupt endpoints give 1 ms frames, round down */
	return CLAMP((int)find_msb_set(interval * 8U) - 1, 3, 10);
}

static void build_ep_ctx(const struct device *dev, const struct uhc_xhci_dev *xdev,
			 const struct uhc_xhci_ep *ep, uint16_t wMaxPacketSize, uint16_t interval)
{
	struct uhc_xhci_data *priv = uhc_get_private(dev);
	bool periodic = ep->type == USB_EP_TYPE_INTERRUPT || ep->type == USB_EP_TYPE_ISO;
	uint16_t mps = USB_MPS_EP_SIZE(wMaxPacketSize);
	uint32_t *ctx = input_ctx(priv, 1 + ep->dci);
	uint32_t type;

	if (ep->type == USB_EP_TYPE_CONTROL) {
		type = XHCI_EP_TYPE_CONTROL;
	} else {
		/* Odd indexes are IN endpoints (Table 6-9) */
		type = ep->type + ((ep->dci & 1) ? 4 : 0);
	}

	xhci_build_ep_context(ctx, type, mps, dma_addr(dev, &ep->trb[ep->deq]),
			      xhci_ring_cycle_at(&ep->ring, ep->deq),
			      ep_interval(xdev->speed, ep->type, interval),
			      ep->type == USB_EP_TYPE_CONTROL ? 8 : mps);

	if (ep->type == USB_EP_TYPE_ISO) {
		/* No retries, a late packet is useless */
		ctx[1] &= ~(3U << 1);
	}

	if (periodic) {
		uint8_t burst = 0;

		if (xdev->speed == USB_SPEED_SPEED_HS) {
			burst = USB_MPS_ADDITIONAL_TRANSACTIONS(wMaxPacketSize);
		}

		ctx[1] |= (uint32_t)burst << 8;
		ctx[4] |= ((uint32_t)mps * (burst + 1)) << 16; /* Max ESIT Payload */
	}
}

static void input_ctx_begin(struct uhc_xhci_data *priv, const struct uhc_xhci_dev *xdev,
			    uint32_t drop, uint32_t add)
{
	memset(priv->input_ctx, 0, sizeof(priv->input_ctx));
	input_ctx(priv, 0)[0] = drop;
	input_ctx(priv, 0)[1] = add;
	build_slot_ctx(priv, xdev, drop);
}

static int input_ctx_run(const struct device *dev, const struct uhc_xhci_dev *xdev, uint32_t type,
			 uint32_t flags)
{
	struct uhc_xhci_data *priv = uhc_get_private(dev);

	sys_cache_data_flush_range(priv->input_ctx, sizeof(priv->input_ctx));

	return cmd_run(dev, dma_addr(dev, priv->input_ctx),
		       XHCI_TRB_TYPE(type) | XHCI_SLOT_ID(xdev->slot_id) | flags);
}

static struct uhc_xhci_ep *ep_alloc(const struct device *dev, struct uhc_xhci_dev *xdev,
				    uint8_t dci, uint8_t type)
{
	struct uhc_xhci_data *priv = uhc_get_private(dev);

	ARRAY_FOR_EACH_PTR(priv->eps, ep) {
		if (!ep->used) {
			memset(ep, 0, sizeof(*ep));
			ring_setup(dev, &ep->ring, ep->trb, ARRAY_SIZE(ep->trb));
			ep->used = true;
			ep->dci = dci;
			ep->type = type;
			xdev->ep[dci] = ep;
			return ep;
		}
	}

	LOG_ERR("No free endpoint, increase CONFIG_UHC_XHCI_EP_COUNT");

	return NULL;
}

static void ep_free(const struct device *dev, struct uhc_xhci_dev *xdev, uint8_t dci, int err)
{
	struct uhc_xhci_data *priv = uhc_get_private(dev);
	k_spinlock_key_t key;

	key = k_spin_lock(&priv->lock);
	ep_return_all(dev, xdev->ep[dci], err);
	xdev->ep[dci]->used = false;
	xdev->ep[dci] = NULL;
	k_spin_unlock(&priv->lock, key);
}

/* Remove endpoints from the controller. Their next transfer configures them again,
 * with the data toggle at DATA0.
 */
static int ep_drop(const struct device *dev, struct uhc_xhci_dev *xdev, uint32_t mask)
{
	struct uhc_xhci_data *priv = uhc_get_private(dev);
	uint32_t drop = 0;
	int err;

	for (uint8_t dci = XHCI_DCI_EP0 + 1; dci < UHC_XHCI_DCI_MAX; dci++) {
		struct uhc_xhci_ep *ep = xdev->ep[dci];

		if (!(mask & BIT(dci)) || ep == NULL) {
			continue;
		}

		drop |= BIT(dci);
		ep_stop(dev, xdev, ep);
	}

	if (drop == 0) {
		return 0;
	}

	/* The controller must not touch the buffers when their transfers are returned */
	input_ctx_begin(priv, xdev, drop, BIT(0));
	err = input_ctx_run(dev, xdev, XHCI_TRB_TYPE_CONFIGURE_ENDPOINT, 0);
	if (err != 0) {
		LOG_ERR("Failed to drop endpoints 0x%08x: %d", drop, err);
		return err;
	}

	for (uint8_t dci = XHCI_DCI_EP0 + 1; dci < UHC_XHCI_DCI_MAX; dci++) {
		if (drop & BIT(dci)) {
			ep_free(dev, xdev, dci, -ECONNRESET);
		}
	}

	return 0;
}

static int ep_configure(const struct device *dev, struct uhc_xhci_dev *xdev,
			const struct uhc_transfer *const xfer, const struct usb_ep_descriptor *desc)
{
	struct uhc_xhci_data *priv = uhc_get_private(dev);
	uint8_t dci = xhci_dci_for_ep(xfer->ep);
	struct uhc_xhci_ep *ep;
	int err;

	err = ep_drop(dev, xdev, BIT(dci));
	if (err != 0) {
		return err;
	}

	ep = ep_alloc(dev, xdev, dci, xfer->type);
	if (ep == NULL) {
		return -ENOMEM;
	}

	ep->desc = desc;
	input_ctx_begin(priv, xdev, 0, BIT(0) | BIT(dci));
	build_ep_ctx(dev, xdev, ep, xfer->mps, xfer->interval);
	err = input_ctx_run(dev, xdev, XHCI_TRB_TYPE_CONFIGURE_ENDPOINT, 0);
	if (err != 0) {
		LOG_ERR("Failed to configure endpoint 0x%02x: %d", xfer->ep, err);
		ep_free(dev, xdev, dci, err);
	}

	return err;
}

static void dev_release(const struct device *dev, struct uhc_xhci_dev *xdev, int err)
{
	struct uhc_xhci_data *priv = uhc_get_private(dev);
	k_spinlock_key_t key;

	for (uint8_t dci = XHCI_DCI_EP0; dci < UHC_XHCI_DCI_MAX; dci++) {
		if (xdev->ep[dci] != NULL) {
			ep_stop(dev, xdev, xdev->ep[dci]);
		}
	}

	/* After this the controller does not use the slot's rings and contexts */
	(void)cmd_run(dev, 0, XHCI_TRB_TYPE(XHCI_TRB_TYPE_DISABLE_SLOT) |
		      XHCI_SLOT_ID(xdev->slot_id));
	priv->dcbaa[xdev->slot_id] = 0;
	sys_cache_data_flush_range(priv->dcbaa, sizeof(priv->dcbaa));

	for (uint8_t dci = XHCI_DCI_EP0; dci < UHC_XHCI_DCI_MAX; dci++) {
		if (xdev->ep[dci] != NULL) {
			ep_free(dev, xdev, dci, err);
		}
	}

	key = k_spin_lock(&priv->lock);
	memset(xdev, 0, sizeof(*xdev));
	k_spin_unlock(&priv->lock, key);
}

static int dev_address(const struct device *dev, struct uhc_xhci_dev *xdev, uint16_t mps0,
		       uint32_t flags)
{
	struct uhc_xhci_data *priv = uhc_get_private(dev);
	int err;

	input_ctx_begin(priv, xdev, 0, BIT(0) | BIT(XHCI_DCI_EP0));
	build_ep_ctx(dev, xdev, xdev->ep[XHCI_DCI_EP0], mps0, 0);
	err = input_ctx_run(dev, xdev, XHCI_TRB_TYPE_ADDRESS_DEVICE, flags);
	if (err == 0) {
		xdev->mps0 = mps0;
	}

	return err;
}

/* Tell the controller that a device is a hub, before anything behind it is used */
static int dev_configure_hub(const struct device *dev, struct uhc_xhci_dev *xdev)
{
	struct uhc_xhci_data *priv = uhc_get_private(dev);
	int err;

	if (xdev->hub_configured) {
		return 0;
	}

	input_ctx_begin(priv, xdev, 0, BIT(0));
	err = input_ctx_run(dev, xdev, XHCI_TRB_TYPE_CONFIGURE_ENDPOINT, 0);
	xdev->hub_configured = (err == 0);

	return err;
}

static int dev_alloc(const struct device *dev, struct usb_device *const udev, uint16_t mps0,
		     struct uhc_xhci_dev **out)
{
	struct uhc_xhci_data *priv = uhc_get_private(dev);
	struct uhc_xhci_dev *xdev = NULL;
	uint8_t slot_id;
	int err;

	if (udev->hub != NULL) {
		struct uhc_xhci_dev *hub = dev_find(priv, udev->hub);

		if (hub == NULL) {
			return -ENODEV;
		}

		err = dev_configure_hub(dev, hub);
		if (err != 0) {
			return err;
		}
	}

	/* There are as many slots as the stack has devices, so a new device either
	 * finds a free one or reuses the memory of a stale one, see dev_get().
	 */
	ARRAY_FOR_EACH_PTR(priv->devs, it) {
		if (it->udev == NULL) {
			xdev = it;
			break;
		}
	}

	if (xdev == NULL) {
		return -ENOMEM;
	}

	err = cmd_run(dev, 0, XHCI_TRB_TYPE(XHCI_TRB_TYPE_ENABLE_SLOT));
	if (err != 0) {
		LOG_ERR("No device slot: %d", err);
		return err;
	}

	slot_id = priv->cmd_slot;
	*xdev = (struct uhc_xhci_dev){
		.udev = udev,
		.hub = udev->hub,
		.hub_port = udev->hub_port,
		.speed = udev->speed,
		.slot_id = slot_id,
	};

	if (ep_alloc(dev, xdev, XHCI_DCI_EP0, USB_EP_TYPE_CONTROL) == NULL) {
		dev_release(dev, xdev, -ENOMEM);
		return -ENOMEM;
	}

	memset(output_ctx(priv, xdev), 0, sizeof(priv->dev_ctx[0]));
	sys_cache_data_flush_range(output_ctx(priv, xdev), sizeof(priv->dev_ctx[0]));
	priv->dcbaa[slot_id] = dma_addr(dev, output_ctx(priv, xdev));
	sys_cache_data_flush_range(priv->dcbaa, sizeof(priv->dcbaa));

	err = dev_address(dev, xdev, mps0, XHCI_TRB_BSR);
	if (err != 0) {
		LOG_ERR("Failed to set up slot %u: %d", slot_id, err);
		dev_release(dev, xdev, err);
		return err;
	}

	*out = xdev;

	return 0;
}

/* Get the slot of a transfer's device, making one for a new device */
static int dev_get(const struct device *dev, const struct uhc_transfer *const xfer, uint16_t mps0,
		   struct uhc_xhci_dev **out)
{
	struct uhc_xhci_data *priv = uhc_get_private(dev);
	struct usb_device *const udev = xfer->udev;
	struct uhc_xhci_dev *xdev = dev_find(priv, udev);

	if (!priv->connected) {
		return -ENODEV;
	}

	if (xdev != NULL && (xdev->addr != udev->addr || xdev->speed != udev->speed ||
			     xdev->hub != udev->hub || xdev->hub_port != udev->hub_port)) {
		LOG_DBG("Slot %u belongs to a device that is gone", xdev->slot_id);
		dev_release(dev, xdev, -ENODEV);
		xdev = NULL;
	}

	if (xdev != NULL) {
		*out = xdev;
		return 0;
	}

	/* A device that already has an address and no slot was disconnected */
	if (udev->addr != 0 || xhci_dci_for_ep(xfer->ep) != XHCI_DCI_EP0) {
		return -ENODEV;
	}

	return dev_alloc(dev, udev, mps0, out);
}

/*
 * Putting transfers on a ring. Driver thread only.
 */

struct td {
	struct uhc_transfer *xfer;
	struct uhc_xhci_ep *ep;
	uint32_t first;
	bool started;
};

static void td_put(struct td *td, const struct xhci_trb *trb)
{
	struct xhci_ring *ring = &td->ep->ring;

	td->ep->owner[ring->enqueue] = td->xfer;
	if (!td->started) {
		td->first = xhci_ring_enqueue_held(ring, trb);
		td->started = true;
	} else {
		xhci_ring_enqueue(ring, trb);
	}
}

/* Data TRBs of a transfer, split at 64 KiB boundaries and chained together */
static void td_put_data(const struct device *dev, struct td *td, const uint8_t *data, uint32_t len,
			uint16_t mps, uint32_t first_control, uint32_t last_control)
{
	uint64_t addr = (len != 0) ? dma_addr(dev, data) : 0;
	uint32_t control = first_control;

	do {
		uint32_t chunk = MIN(len, XHCI_TRB_BOUNDARY - (addr & (XHCI_TRB_BOUNDARY - 1)));
		uint32_t left = len - chunk;
		struct xhci_trb trb = {
			.param_lo = (uint32_t)addr,
			.param_hi = (uint32_t)(addr >> 32),
			.status = chunk | XHCI_TRB_TD_SIZE(MIN(DIV_ROUND_UP(left, mps), 31)),
			.control = control | XHCI_TRB_ISP |
				   (left != 0 ? XHCI_TRB_CHAIN : last_control),
		};

		td_put(td, &trb);
		control = XHCI_TRB_TYPE(XHCI_TRB_TYPE_NORMAL);
		addr += chunk;
		len = left;
	} while (len != 0);
}

static uint32_t data_trbs(const struct device *dev, const uint8_t *data, uint32_t len)
{
	uint32_t offset = (len != 0) ? dma_addr(dev, data) & (XHCI_TRB_BOUNDARY - 1) : 0;

	return MAX(DIV_ROUND_UP(offset + len, XHCI_TRB_BOUNDARY), 1);
}

/* Data of a transfer: where it is, how much, and how many TRBs the transfer needs */
static int xfer_data(const struct device *dev, const struct uhc_xhci_ep *ep,
		     const struct uhc_transfer *const xfer, uint8_t **data, uint32_t *len,
		     uint32_t *trbs)
{
	bool is_in = USB_EP_DIR_IS_IN(xfer->ep);

	*data = NULL;
	*len = 0;

	if (xfer->buf != NULL) {
		*data = is_in ? net_buf_tail(xfer->buf) : xfer->buf->data;
		*len = is_in ? net_buf_tailroom(xfer->buf) : xfer->buf->len;
	}

	if (ep->type == USB_EP_TYPE_CONTROL) {
		const struct usb_setup_packet *setup = (const void *)xfer->setup_pkt;
		uint16_t wLength = sys_le16_to_cpu(setup->wLength);

		if (wLength > *len) {
			return -EINVAL;
		}

		*len = wLength;
		/* Setup and status stage, and the data stage if there is one */
		*trbs = 2 + (wLength != 0 ? data_trbs(dev, *data, wLength) : 0);
	} else {
		if (xfer->buf == NULL) {
			return -EINVAL;
		}

		if (ep->type == USB_EP_TYPE_ISO) {
			uint32_t max = USB_MPS_TO_TPL(xfer->mps);

			/* One transfer is one service interval */
			if (!is_in && *len > max) {
				return -EINVAL;
			}

			*len = MIN(*len, max);
		}

		*trbs = data_trbs(dev, *data, *len);
	}

	if (*trbs > UHC_XHCI_EP_TRBS - 2) {
		LOG_ERR("%u bytes do not fit, increase CONFIG_UHC_XHCI_EP_RING_SIZE", *len);
		return -ENOMEM;
	}

	return 0;
}

static void td_put_control(const struct device *dev, struct td *td, const uint8_t *data,
			   uint32_t len, uint16_t mps)
{
	bool is_in = USB_EP_DIR_IS_IN(td->xfer->ep);
	struct xhci_trb setup = {
		.param_lo = sys_get_le32(&td->xfer->setup_pkt[0]),
		.param_hi = sys_get_le32(&td->xfer->setup_pkt[4]),
		.status = 8,
		.control = XHCI_TRB_TYPE(XHCI_TRB_TYPE_SETUP) | XHCI_TRB_IDT,
	};
	struct xhci_trb status = {
		.control = XHCI_TRB_TYPE(XHCI_TRB_TYPE_STATUS) | XHCI_TRB_IOC,
	};

	if (len != 0) {
		setup.control |= is_in ? XHCI_TRB_TRT_IN : XHCI_TRB_TRT_OUT;
	}

	/* The status stage goes the other way, or IN without a data stage */
	if (len == 0 || !is_in) {
		status.control |= XHCI_TRB_DIR_IN;
	}

	td_put(td, &setup);
	if (len != 0) {
		td_put_data(dev, td, data, len, mps,
			    XHCI_TRB_TYPE(XHCI_TRB_TYPE_DATA) | (is_in ? XHCI_TRB_DIR_IN : 0), 0);
	}

	td_put(td, &status);
}

static int xfer_start(const struct device *dev, const struct uhc_xhci_dev *xdev,
		      struct uhc_xhci_ep *ep, struct uhc_transfer *const xfer)
{
	struct uhc_xhci_data *priv = uhc_get_private(dev);
	uint16_t mps = MAX(USB_MPS_EP_SIZE(xfer->mps), 1);
	struct td td = {.xfer = xfer, .ep = ep};
	k_spinlock_key_t key;
	uint8_t *data;
	uint32_t trbs;
	uint32_t len;
	int err;

	err = xfer_data(dev, ep, xfer, &data, &len, &trbs);
	if (err != 0) {
		return err;
	}

	/* IN buffers too: a dirty line written back later would destroy received data */
	sys_cache_data_flush_range(data, len);

	key = k_spin_lock(&priv->lock);

	if (ep_free_trbs(ep) < trbs) {
		ep->full = true;
		k_spin_unlock(&priv->lock, key);
		return -EAGAIN;
	}

	if (ep->type == USB_EP_TYPE_CONTROL) {
		td_put_control(dev, &td, data, len, mps);
	} else if (ep->type == USB_EP_TYPE_ISO) {
		uint32_t packets = MAX(DIV_ROUND_UP(len, mps), 1);

		td_put_data(dev, &td, data, len, mps,
			    XHCI_TRB_TYPE(XHCI_TRB_TYPE_ISOCH) | XHCI_TRB_SIA |
			    XHCI_TRB_TLBPC(packets - 1), XHCI_TRB_IOC);
	} else {
		td_put_data(dev, &td, data, len, mps, XHCI_TRB_TYPE(XHCI_TRB_TYPE_NORMAL),
			    XHCI_TRB_IOC);
	}

	sys_dlist_remove(&xfer->node);
	sys_dlist_append(&priv->active, &xfer->node);

	/* Hand over the whole transfer at once: the first TRB becomes valid after the
	 * others are in memory.
	 */
	sys_cache_data_flush_range(ep->trb, sizeof(ep->trb));
	barrier_dmem_fence_full();
	xhci_ring_commit(&ep->ring, td.first);
	sys_cache_data_flush_range(&ep->trb[td.first], sizeof(ep->trb[0]));

	if (!ep->halted && !priv->suspended) {
		ring_doorbell(priv, xdev->slot_id, ep->dci);
	}

	k_spin_unlock(&priv->lock, key);

	return 0;
}

/* Endpoints of all alternate settings of an interface */
static uint32_t iface_ep_mask(const struct usb_device *const udev, uint8_t iface)
{
	const struct usb_cfg_descriptor *const cfg = udev->cfg_desc;
	const struct usb_desc_header *dhp;
	const uint8_t *end;
	uint32_t mask = 0;

	if (iface >= ARRAY_SIZE(udev->ifaces) || cfg == NULL) {
		return 0;
	}

	end = (const uint8_t *)cfg + sys_le16_to_cpu(cfg->wTotalLength);

	/* The host stack checked the descriptor lengths */
	for (dhp = (const void *)udev->ifaces[iface].dhp;
	     dhp != NULL && (const uint8_t *)dhp < end;
	     dhp = (const void *)((const uint8_t *)dhp + dhp->bLength)) {
		if (dhp->bDescriptorType == USB_DESC_INTERFACE &&
		    ((const struct usb_if_descriptor *)dhp)->bInterfaceNumber != iface) {
			break;
		}

		if (dhp->bDescriptorType == USB_DESC_ENDPOINT) {
			mask |= BIT(xhci_dci_for_ep(
				((const struct usb_ep_descriptor *)dhp)->bEndpointAddress));
		}
	}

	return mask;
}

/* Standard requests that change what the controller has to know. Returns true if
 * the request was handled here and must not go to the device.
 */
static bool ctrl_intercept(const struct device *dev, struct uhc_xhci_dev *xdev,
			   const struct uhc_transfer *const xfer, uint16_t mps0, int *err)
{
	const struct usb_setup_packet *setup = (const void *)xfer->setup_pkt;
	uint16_t wValue = sys_le16_to_cpu(setup->wValue);
	uint16_t wIndex = sys_le16_to_cpu(setup->wIndex);

	*err = 0;

	if (USB_REQTYPE_GET_TYPE(setup->bmRequestType) != USB_REQTYPE_TYPE_STANDARD) {
		return false;
	}

	switch (setup->bRequest) {
	case USB_SREQ_SET_ADDRESS:
		*err = dev_address(dev, xdev, mps0, 0);
		if (*err == 0) {
			xdev->addr = wValue;
			k_msleep(SET_ADDRESS_RECOVERY_MS);
		}
		return true;
	case USB_SREQ_SET_CONFIGURATION:
		*err = ep_drop(dev, xdev, UINT32_MAX);
		break;
	case USB_SREQ_SET_INTERFACE:
		*err = ep_drop(dev, xdev, iface_ep_mask(xfer->udev, wIndex));
		break;
	case USB_SREQ_CLEAR_FEATURE:
		/* The device restarts at DATA0, so the controller has to as well */
		if (USB_REQTYPE_GET_RECIPIENT(setup->bmRequestType) ==
		    USB_REQTYPE_RECIPIENT_ENDPOINT && wValue == USB_SFS_ENDPOINT_HALT &&
		    USB_EP_GET_IDX(wIndex) != 0) {
			*err = ep_drop(dev, xdev, BIT(xhci_dci_for_ep(wIndex)));
		}
		break;
	default:
		break;
	}

	return *err != 0;
}

static int submit_control(const struct device *dev, struct uhc_transfer *const xfer, bool *done)
{
	struct uhc_xhci_data *priv = uhc_get_private(dev);
	struct uhc_xhci_dev *xdev;
	uint16_t mps0 = xfer->mps;
	int err;

	if (xfer->udev->speed == USB_SPEED_SPEED_HS) {
		/* The stack asks for 8 until it knows better, high speed is always 64 */
		mps0 = 64;
	}

	err = dev_get(dev, xfer, mps0, &xdev);
	if (err != 0) {
		return err;
	}

	*done = ctrl_intercept(dev, xdev, xfer, mps0, &err);
	if (*done) {
		return err;
	}

	if (xdev->mps0 != mps0) {
		input_ctx_begin(priv, xdev, 0, BIT(XHCI_DCI_EP0));
		build_ep_ctx(dev, xdev, xdev->ep[XHCI_DCI_EP0], mps0, 0);
		err = input_ctx_run(dev, xdev, XHCI_TRB_TYPE_EVALUATE_CONTEXT, 0);
		if (err != 0) {
			return err;
		}

		xdev->mps0 = mps0;
	}

	return xfer_start(dev, xdev, xdev->ep[XHCI_DCI_EP0], xfer);
}

static int submit_data(const struct device *dev, struct uhc_transfer *const xfer)
{
	struct usb_device *const udev = xfer->udev;
	uint8_t dci = xhci_dci_for_ep(xfer->ep);
	uint8_t idx = USB_EP_GET_IDX(xfer->ep);
	const struct usb_ep_descriptor *desc;
	struct uhc_xhci_dev *xdev;
	int err;

	err = dev_get(dev, xfer, 0, &xdev);
	if (err != 0) {
		return err;
	}

	desc = USB_EP_DIR_IS_IN(xfer->ep) ? udev->ep_in[idx].desc : udev->ep_out[idx].desc;
	if (desc == NULL) {
		return -ENODEV;
	}

	/* Another descriptor means another alternate setting */
	if (xdev->ep[dci] == NULL || xdev->ep[dci]->desc != desc) {
		err = ep_configure(dev, xdev, xfer, desc);
		if (err != 0) {
			return err;
		}
	}

	return xfer_start(dev, xdev, xdev->ep[dci], xfer);
}

/* Next waiting transfer whose endpoint has room */
static struct uhc_transfer *next_waiting(const struct device *dev)
{
	struct uhc_xhci_data *priv = uhc_get_private(dev);
	struct uhc_data *const data = dev->data;
	struct uhc_transfer *next = NULL;
	struct uhc_transfer *xfer;
	k_spinlock_key_t key;

	key = k_spin_lock(&priv->lock);

	SYS_DLIST_FOR_EACH_CONTAINER(&data->ctrl_xfers, xfer, node) {
		struct uhc_xhci_dev *xdev = dev_find(priv, xfer->udev);
		struct uhc_xhci_ep *ep = NULL;

		if (xdev != NULL) {
			ep = xdev->ep[xhci_dci_for_ep(xfer->ep)];
		}

		if (xfer->err != -ECONNRESET && (ep == NULL || !ep->full)) {
			next = xfer;
			break;
		}
	}

	k_spin_unlock(&priv->lock, key);

	return next;
}

static void submit_waiting(const struct device *dev)
{
	struct uhc_xhci_data *priv = uhc_get_private(dev);
	struct uhc_transfer *xfer;

	while ((xfer = next_waiting(dev)) != NULL) {
		bool done = false;
		int err;

		if (xhci_dci_for_ep(xfer->ep) == XHCI_DCI_EP0) {
			err = submit_control(dev, xfer, &done);
		} else {
			err = submit_data(dev, xfer);
		}

		if (err == -EAGAIN) {
			continue;
		}

		if (err != 0 || done) {
			k_spinlock_key_t key = k_spin_lock(&priv->lock);

			xfer_return(dev, xfer, err);
			k_spin_unlock(&priv->lock, key);
		}
	}
}

/*
 * Cancellation and error recovery. Driver thread only.
 */

static bool ep_has_cancelled(struct uhc_xhci_data *priv, const struct uhc_xhci_ep *ep)
{
	k_spinlock_key_t key = k_spin_lock(&priv->lock);
	bool found = false;

	ARRAY_FOR_EACH(ep->owner, i) {
		if (ep->owner[i] != NULL && ep->owner[i]->err == -ECONNRESET) {
			found = true;
			break;
		}
	}

	k_spin_unlock(&priv->lock, key);

	return found;
}

static void ep_restart(struct uhc_xhci_data *priv, const struct uhc_xhci_dev *xdev,
		       struct uhc_xhci_ep *ep)
{
	k_spinlock_key_t key = k_spin_lock(&priv->lock);

	if (ep->deq != ep->ring.enqueue && !ep->halted && !priv->suspended) {
		ring_doorbell(priv, xdev->slot_id, ep->dci);
	}

	k_spin_unlock(&priv->lock, key);
}

/* Turn a TRB of a cancelled transfer into one the controller passes over */
static void ep_trb_to_noop(struct uhc_xhci_ep *ep, uint32_t idx)
{
	ep->trb[idx].param_lo = 0;
	ep->trb[idx].param_hi = 0;
	ep->trb[idx].status = 0;
	ep->trb[idx].control = XHCI_TRB_TYPE(XHCI_TRB_TYPE_NOOP) |
			       (ep->trb[idx].control & XHCI_TRB_CYCLE);
	ep->owner[idx] = NULL;

	if (idx == UHC_XHCI_EP_TRBS - 2) {
		/* The Link TRB is not part of a transfer any more */
		ep->trb[UHC_XHCI_EP_TRBS - 1].control &= ~XHCI_TRB_CHAIN;
	}
}

static void ep_cancel(const struct device *dev, struct uhc_xhci_dev *xdev, struct uhc_xhci_ep *ep)
{
	struct uhc_xhci_data *priv = uhc_get_private(dev);
	struct uhc_transfer *last = NULL;
	bool head_cancelled = false;
	bool at_head = true;
	k_spinlock_key_t key;

	ep_stop(dev, xdev, ep);

	key = k_spin_lock(&priv->lock);

	for (uint32_t i = ep->deq; i != ep->ring.enqueue; i = xhci_ring_next_index(&ep->ring, i)) {
		struct uhc_transfer *owner = ep->owner[i];

		if (owner == NULL) {
			continue;
		}

		if (owner == last) {
			ep_trb_to_noop(ep, i);
		} else if (owner->err == -ECONNRESET) {
			ep_trb_to_noop(ep, i);
			head_cancelled |= at_head;
			last = owner;
		} else {
			at_head = false;
			last = NULL;
			continue;
		}

		/* Return it after its last TRB, xfer_return() may let go of it */
		if (ep->owner[xhci_ring_next_index(&ep->ring, i)] != owner) {
			xfer_return(dev, owner, -ECONNRESET);
			last = NULL;
		}
	}

	while (ep->deq != ep->ring.enqueue && ep->owner[ep->deq] == NULL) {
		ep->deq = xhci_ring_next_index(&ep->ring, ep->deq);
	}

	ep->full = false;
	if (head_cancelled) {
		ep->is_short = false;
	}

	sys_cache_data_flush_range(ep->trb, sizeof(ep->trb));
	k_spin_unlock(&priv->lock, key);

	/* The controller remembers where it stopped, which can be inside the cancelled
	 * transfer. If another transfer was in progress it continues with that one.
	 */
	if (head_cancelled && !ep->halted) {
		(void)cmd_ep(dev, xdev, ep, XHCI_TRB_TYPE_SET_TR_DEQUEUE);
	}

	ep_restart(priv, xdev, ep);
}

static void handle_cancel(const struct device *dev)
{
	struct uhc_xhci_data *priv = uhc_get_private(dev);
	struct uhc_data *const data = dev->data;
	struct uhc_transfer *xfer, *tmp;
	k_spinlock_key_t key;

	key = k_spin_lock(&priv->lock);
	SYS_DLIST_FOR_EACH_CONTAINER_SAFE(&data->ctrl_xfers, xfer, tmp, node) {
		if (xfer->err == -ECONNRESET) {
			xfer_return(dev, xfer, -ECONNRESET);
		}
	}
	k_spin_unlock(&priv->lock, key);

	ARRAY_FOR_EACH_PTR(priv->devs, xdev) {
		ARRAY_FOR_EACH(xdev->ep, dci) {
			if (xdev->ep[dci] != NULL && ep_has_cancelled(priv, xdev->ep[dci])) {
				ep_cancel(dev, xdev, xdev->ep[dci]);
			}
		}
	}
}

static void ep_recover(const struct device *dev, struct uhc_xhci_dev *xdev, struct uhc_xhci_ep *ep)
{
	struct uhc_xhci_data *priv = uhc_get_private(dev);

	/* The state in the output context can be older than the event, so do not ask it.
	 * shortcut: this resets the data toggle too (TSP = 0), also after a transaction
	 * error, where the device keeps its own. Use TSP = 1 there when a class
	 * continues after an error without clearing the halt.
	 */
	if (cmd_ep(dev, xdev, ep, XHCI_TRB_TYPE_RESET_ENDPOINT) == -EALREADY) {
		/* The error did not halt the endpoint */
		ep_stop(dev, xdev, ep);
	}

	if (cmd_ep(dev, xdev, ep, XHCI_TRB_TYPE_SET_TR_DEQUEUE) != 0) {
		if (!priv->dead) {
			LOG_ERR("Slot %u endpoint %u stays halted", xdev->slot_id, ep->dci);
			controller_died(dev);
		}

		return;
	}

	ep->halted = false;
	ep_restart(priv, xdev, ep);
}

static void handle_recover(const struct device *dev)
{
	struct uhc_xhci_data *priv = uhc_get_private(dev);

	ARRAY_FOR_EACH_PTR(priv->devs, xdev) {
		ARRAY_FOR_EACH(xdev->ep, dci) {
			if (xdev->ep[dci] != NULL && xdev->ep[dci]->halted) {
				ep_recover(dev, xdev, xdev->ep[dci]);
			}
		}
	}
}

/*
 * Root port
 */

static int port_reset(const struct device *dev)
{
	struct uhc_xhci_data *priv = uhc_get_private(dev);
	k_timepoint_t end = sys_timepoint_calc(K_MSEC(PORT_RESET_TIMEOUT_MS));
	uint32_t portsc;

	portsc_write(priv, 0, XHCI_PORTSC_PR);

	do {
		k_msleep(1);
		portsc = op_read(priv, XHCI_PORTSC);
		if (!(portsc & XHCI_PORTSC_CCS) && !priv->assumed) {
			return -ENODEV;
		}

		if (!(portsc & XHCI_PORTSC_PR) &&
		    ((portsc & XHCI_PORTSC_PED) || priv->assumed)) {
			k_msleep(PORT_RESET_RECOVERY_MS);
			return 0;
		}
	} while (!sys_timepoint_expired(end));

	return -ETIMEDOUT;
}

static void teardown(const struct device *dev)
{
	struct uhc_xhci_data *priv = uhc_get_private(dev);
	struct uhc_data *const data = dev->data;
	struct uhc_transfer *xfer, *tmp;
	k_spinlock_key_t key;

	/* From here on enqueue() refuses transfers, so none outlives its device */
	key = k_spin_lock(&priv->lock);
	priv->connected = false;
	priv->suspended = false;
	k_spin_unlock(&priv->lock, key);

	ARRAY_FOR_EACH_PTR(priv->devs, xdev) {
		if (xdev->udev != NULL) {
			dev_release(dev, xdev, -ENODEV);
		}
	}

	key = k_spin_lock(&priv->lock);
	SYS_DLIST_FOR_EACH_CONTAINER_SAFE(&data->ctrl_xfers, xfer, tmp, node) {
		xfer_return(dev, xfer, -ENODEV);
	}
	k_spin_unlock(&priv->lock, key);
}

/* Return the transfers first, their callbacks use the device */
static void device_gone(const struct device *dev)
{
	struct uhc_xhci_data *priv = uhc_get_private(dev);
	bool was_connected = priv->connected;

	teardown(dev);
	if (was_connected) {
		uhc_submit_event(dev, UHC_EVT_DEV_REMOVED, 0);
	}
}

static void port_connect(const struct device *dev)
{
	struct uhc_xhci_data *priv = uhc_get_private(dev);
	enum uhc_event_type type;
	bool is_reported;
	int err;

	/* USB 2.0, 7.1.7.3: the connection has to be stable for 100 ms */
	k_msleep(CONFIG_UHC_XHCI_DEBOUNCE_DELAY_MS);
	/* Contact bounce is over, a later change means that the device was removed */
	portsc_write(priv, 0, XHCI_PORTSC_CSC);
	is_reported = (op_read(priv, XHCI_PORTSC) & XHCI_PORTSC_CCS) != 0;
	if (!is_reported && !priv->assume_device) {
		return;
	}

	priv->assume_device = false;
	priv->assumed = !is_reported;

	/* The speed of a USB 2.0 device is known only after a reset (5.4.8) */
	err = port_reset(dev);
	/* The end of the reset is a port change too, do not take it for another device */
	priv->port_failed = (err != 0);
	if (err != 0) {
		LOG_ERR("Failed to reset the root port: %d", err);
		uhc_submit_event(dev, UHC_EVT_ERROR, err);
		return;
	}

	switch (XHCI_PORTSC_SPEED(op_read(priv, XHCI_PORTSC))) {
	case XHCI_SPEED_HS:
		type = UHC_EVT_DEV_CONNECTED_HS;
		break;
	case XHCI_SPEED_FS:
		type = UHC_EVT_DEV_CONNECTED_FS;
		break;
	case XHCI_SPEED_LS:
		type = UHC_EVT_DEV_CONNECTED_LS;
		break;
	default:
		if (priv->assumed) {
			LOG_WRN("Port reports no device, trying a full-speed one");
			type = UHC_EVT_DEV_CONNECTED_FS;
			break;
		}

		LOG_ERR("Unknown port speed");
		priv->port_failed = true;
		uhc_submit_event(dev, UHC_EVT_ERROR, -ENOTSUP);
		return;
	}

	priv->connected = true;
	uhc_submit_event(dev, type, 0);
}

static void handle_dead(const struct device *dev)
{
	struct uhc_xhci_data *priv = uhc_get_private(dev);

	if (!priv->dead) {
		/* A host system error, reported by the interrupt handler */
		controller_died(dev);
	}

	device_gone(dev);
	uhc_submit_event(dev, UHC_EVT_ERROR, -EIO);
}

/* For disable(). In this thread, so that nothing in it uses a register afterwards */
static void stop_controller(const struct device *dev)
{
	const struct uhc_xhci_config *config = dev->config;
	struct uhc_xhci_data *priv = uhc_get_private(dev);

	device_gone(dev);
	op_write(priv, XHCI_USBCMD, 0);
	(void)wait_halted(priv, true);
	config->irq_disable_func(dev);
	k_event_clear(&priv->events, UINT32_MAX);
}

static void handle_port(const struct device *dev)
{
	struct uhc_xhci_data *priv = uhc_get_private(dev);
	uint32_t portsc = op_read(priv, XHCI_PORTSC);
	bool is_reported = (portsc & XHCI_PORTSC_CCS) != 0;
	bool has_changed = (portsc & XHCI_PORTSC_CSC) != 0;

	if (priv->dead) {
		return;
	}

	portsc_write(priv, 0, portsc & XHCI_PORTSC_CHANGES);

	if (portsc & XHCI_PORTSC_OCC) {
		LOG_WRN("Root port over-current change");
	}

	/* A connect change on a connected port is a device that was swapped */
	if (priv->connected && (has_changed || (!is_reported && !priv->assumed))) {
		device_gone(dev);
	}

	if (!priv->connected && (is_reported || priv->assume_device) &&
	    (has_changed || !priv->port_failed)) {
		port_connect(dev);
		return;
	}

	if ((portsc & XHCI_PORTSC_PLC) &&
	    (portsc & XHCI_PORTSC_PLS_MASK) == XHCI_PORTSC_PLS_RESUME && priv->suspended) {
		uhc_submit_event(dev, UHC_EVT_RWUP, 0);
	}
}

static int port_wait_link(const struct uhc_xhci_data *priv, uint32_t pls)
{
	for (int i = 0; i < PORT_LINK_TIMEOUT_MS; i++) {
		if ((op_read(priv, XHCI_PORTSC) & XHCI_PORTSC_PLS_MASK) == pls) {
			return 0;
		}

		k_msleep(1);
	}

	return -ETIMEDOUT;
}

static void set_suspended(struct uhc_xhci_data *priv, bool suspended)
{
	k_spinlock_key_t key = k_spin_lock(&priv->lock);

	priv->suspended = suspended;
	k_spin_unlock(&priv->lock, key);
}

static void restart_all(struct uhc_xhci_data *priv)
{
	ARRAY_FOR_EACH_PTR(priv->devs, xdev) {
		ARRAY_FOR_EACH(xdev->ep, dci) {
			if (xdev->ep[dci] != NULL) {
				ep_restart(priv, xdev, xdev->ep[dci]);
			}
		}
	}
}

static void handle_suspend(const struct device *dev)
{
	struct uhc_xhci_data *priv = uhc_get_private(dev);
	int err;

	if (!priv->connected || priv->suspended) {
		return;
	}

	set_suspended(priv, true);

	/* Endpoints have to be stopped before the port goes to U3 (4.15.1) */
	ARRAY_FOR_EACH_PTR(priv->devs, xdev) {
		ARRAY_FOR_EACH(xdev->ep, dci) {
			struct uhc_xhci_ep *ep = xdev->ep[dci];

			if (ep == NULL || ep->halted) {
				continue;
			}

			ep_stop(dev, xdev, ep);
		}
	}

	portsc_write(priv, XHCI_PORTSC_PLS_MASK, XHCI_PORTSC_PLS_U3 | XHCI_PORTSC_LWS);
	err = port_wait_link(priv, XHCI_PORTSC_PLS_U3);
	if (err != 0) {
		LOG_ERR("Root port does not suspend");
		set_suspended(priv, false);
		restart_all(priv);
		uhc_submit_event(dev, UHC_EVT_ERROR, err);
		return;
	}

	uhc_submit_event(dev, UHC_EVT_SUSPENDED, 0);
}

static void handle_resume(const struct device *dev)
{
	struct uhc_xhci_data *priv = uhc_get_private(dev);
	int err;

	if (!priv->suspended) {
		return;
	}

	portsc_write(priv, XHCI_PORTSC_PLS_MASK, XHCI_PORTSC_PLS_RESUME | XHCI_PORTSC_LWS);
	k_msleep(PORT_RESUME_MS);
	portsc_write(priv, XHCI_PORTSC_PLS_MASK, XHCI_PORTSC_PLS_U0 | XHCI_PORTSC_LWS);
	err = port_wait_link(priv, XHCI_PORTSC_PLS_U0);
	if (err != 0) {
		/* Stay suspended, so that the caller can try again */
		LOG_ERR("Root port does not resume");
		uhc_submit_event(dev, UHC_EVT_ERROR, err);
		return;
	}

	set_suspended(priv, false);
	restart_all(priv);
	uhc_submit_event(dev, UHC_EVT_RESUMED, 0);
}

static void uhc_xhci_thread(void *arg0, void *arg1, void *arg2)
{
	const struct device *const dev = arg0;
	struct uhc_xhci_data *priv = uhc_get_private(dev);

	ARG_UNUSED(arg1);
	ARG_UNUSED(arg2);

	while (true) {
		uint32_t events = k_event_wait_safe(&priv->events, UINT32_MAX, false, K_FOREVER);

		if (events & EVT_TEARDOWN) {
			stop_controller(dev);
			k_sem_give(&priv->teardown_done);
			continue;
		}

		if (events & EVT_DEAD) {
			handle_dead(dev);
		}

		if (events & EVT_PORT) {
			handle_port(dev);
		}

		if (events & EVT_RECOVER) {
			handle_recover(dev);
		}

		if (events & EVT_CANCEL) {
			handle_cancel(dev);
		}

		if (events & EVT_SUSPEND) {
			handle_suspend(dev);
		}

		if (events & EVT_RESUME) {
			handle_resume(dev);
		}

		submit_waiting(dev);
	}
}

/*
 * UHC API
 */

static int uhc_xhci_lock(const struct device *dev)
{
	return uhc_lock_internal(dev, K_FOREVER);
}

static int uhc_xhci_unlock(const struct device *dev)
{
	return uhc_unlock_internal(dev);
}

static int uhc_xhci_init(const struct device *dev)
{
	const struct uhc_xhci_config *config = dev->config;
	struct uhc_xhci_data *priv = uhc_get_private(dev);
	uint32_t scratchpads;
	uint32_t caps;
	int err;

	err = config->quirks->init(dev);
	if (err != 0) {
		LOG_ERR("Failed to start the controller: %d", err);
		return err;
	}

	priv->dead = false;

	caps = sys_read32(config->base + XHCI_CAPLENGTH);
	priv->op = config->base + (caps & 0xFF);
	priv->rt = config->base + (sys_read32(config->base + XHCI_RTSOFF) & ~0x1FU);
	priv->db = config->base + (sys_read32(config->base + XHCI_DBOFF) & ~0x3U);
	priv->ctx_size = (sys_read32(config->base + XHCI_HCCPARAMS1) & XHCI_HCCPARAMS1_CSZ) ?
			 64 : 32;

	scratchpads = XHCI_HCSPARAMS2_SCRATCHPADS(sys_read32(config->base + XHCI_HCSPARAMS2));
	if (scratchpads > ARRAY_SIZE(priv->scratchpad_array)) {
		LOG_ERR("Controller wants %u scratchpad pages", scratchpads);
		(void)config->quirks->shutdown(dev);
		return -ENOTSUP;
	}

	LOG_INF("xHCI %x.%02x, %u-byte contexts, %u scratchpad pages", caps >> 24,
		(caps >> 16) & 0xFF, priv->ctx_size, scratchpads);

	return 0;
}

static int uhc_xhci_enable(const struct device *dev)
{
	const struct uhc_xhci_config *config = dev->config;
	struct uhc_xhci_data *priv = uhc_get_private(dev);
	uint32_t maxslots;
	int err;

	if (priv->dead) {
		return -EIO;
	}

	memset(priv->devs, 0, sizeof(priv->devs));
	memset(priv->eps, 0, sizeof(priv->eps));
	memset(priv->dcbaa, 0, sizeof(priv->dcbaa));
	memset(priv->event_trb, 0, sizeof(priv->event_trb));
	memset(priv->scratchpad, 0, sizeof(priv->scratchpad));
	k_event_clear(&priv->events, UINT32_MAX);
	priv->connected = false;
	priv->suspended = false;
	priv->assume_device = config->quirks->no_connect_detect;
	priv->assumed = false;
	priv->port_failed = false;
	priv->event_deq = 0;
	priv->event_cycle = 1;
	priv->cmd_addr = 0;

	priv->scratchpad_array[0] = dma_addr(dev, priv->scratchpad);
	priv->dcbaa[0] = dma_addr(dev, priv->scratchpad_array);
	priv->erst[0] = dma_addr(dev, priv->event_trb);
	priv->erst[1] = ARRAY_SIZE(priv->event_trb);
	sys_cache_data_flush_range(priv->scratchpad, sizeof(priv->scratchpad));
	sys_cache_data_flush_range(priv->scratchpad_array, sizeof(priv->scratchpad_array));
	sys_cache_data_flush_range(priv->dcbaa, sizeof(priv->dcbaa));
	sys_cache_data_flush_range(priv->erst, sizeof(priv->erst));
	sys_cache_data_flush_range(priv->event_trb, sizeof(priv->event_trb));

	maxslots = XHCI_HCSPARAMS1_MAXSLOTS(sys_read32(config->base + XHCI_HCSPARAMS1));
	op_write(priv, XHCI_CONFIG, MIN(maxslots, UHC_XHCI_DEVICES));
	write64(priv->op + XHCI_DCBAAP, dma_addr(dev, priv->dcbaa));
	cmd_ring_start(dev);

	/* ERSTBA goes last, it makes the controller read the table (4.9.4) */
	sys_write32(1, priv->rt + XHCI_ERSTSZ);
	write64(priv->rt + XHCI_ERDP, dma_addr(dev, priv->event_trb));
	write64(priv->rt + XHCI_ERSTBA, dma_addr(dev, priv->erst));
	sys_write32(CONFIG_UHC_XHCI_IRQ_INTERVAL, priv->rt + XHCI_IMOD);
	sys_write32(XHCI_IMAN_IP | XHCI_IMAN_IE, priv->rt + XHCI_IMAN);
	barrier_dmem_fence_full();

	config->irq_enable_func(dev);
	op_write(priv, XHCI_USBCMD, XHCI_USBCMD_RS | XHCI_USBCMD_INTE | XHCI_USBCMD_HSEE);
	err = wait_halted(priv, false);
	if (err != 0) {
		LOG_ERR("Controller does not start");
		op_write(priv, XHCI_USBCMD, 0);
		config->irq_disable_func(dev);
		return err;
	}

	portsc_write(priv, 0, XHCI_PORTSC_PP);
	/* A device that is plugged in already may not cause a port change */
	k_event_post(&priv->events, EVT_PORT);

	return 0;
}

static int uhc_xhci_disable(const struct device *dev)
{
	struct uhc_xhci_data *priv = uhc_get_private(dev);

	k_event_post(&priv->events, EVT_TEARDOWN);
	k_sem_take(&priv->teardown_done, K_FOREVER);

	return wait_halted(priv, true);
}

static int uhc_xhci_shutdown(const struct device *dev)
{
	const struct uhc_xhci_config *config = dev->config;

	return config->quirks->shutdown(dev);
}

static int uhc_xhci_bus_reset(const struct device *dev)
{
	struct uhc_xhci_data *priv = uhc_get_private(dev);
	int err;

	/* The registers have no clock before init and after shutdown */
	if (!uhc_is_enabled(dev)) {
		return -EPERM;
	}

	/* xHCI cannot reset a port without a device; there is nothing to reset then */
	if (priv->assumed || (op_read(priv, XHCI_PORTSC) & XHCI_PORTSC_CCS)) {
		err = port_reset(dev);
		if (err != 0) {
			LOG_ERR("Failed to reset the root port: %d", err);
			return err;
		}
	}

	return uhc_submit_event(dev, UHC_EVT_RESETED, 0);
}

static int uhc_xhci_sof_enable(const struct device *dev)
{
	/* The controller sends SOFs whenever the port is active */
	ARG_UNUSED(dev);

	return 0;
}

static int uhc_xhci_bus_suspend(const struct device *dev)
{
	struct uhc_xhci_data *priv = uhc_get_private(dev);

	if (priv->suspended) {
		return -EALREADY;
	}

	if (!priv->connected) {
		return -ENODEV;
	}

	k_event_post(&priv->events, EVT_SUSPEND);

	return 0;
}

static int uhc_xhci_bus_resume(const struct device *dev)
{
	struct uhc_xhci_data *priv = uhc_get_private(dev);

	k_event_post(&priv->events, EVT_RESUME);

	return 0;
}

static int uhc_xhci_enqueue(const struct device *dev, struct uhc_transfer *const xfer)
{
	struct uhc_xhci_data *priv = uhc_get_private(dev);
	k_spinlock_key_t key;

	/* The common code only checks that the driver is initialized */
	if (!uhc_is_enabled(dev)) {
		return -EPERM;
	}

	if (xfer->no_status) {
		/* An xHCI control transfer always has a status stage */
		return -ENOTSUP;
	}

	key = k_spin_lock(&priv->lock);
	if (!priv->connected) {
		k_spin_unlock(&priv->lock, key);
		return -ENODEV;
	}

	xfer->err = 0;
	(void)uhc_xfer_append(dev, xfer);
	k_spin_unlock(&priv->lock, key);
	k_event_post(&priv->events, EVT_XFER);

	return 0;
}

static int uhc_xhci_dequeue(const struct device *dev, struct uhc_transfer *const xfer)
{
	struct uhc_xhci_data *priv = uhc_get_private(dev);
	k_spinlock_key_t key;

	/* Mark it, the thread returns it once the controller let go of the buffer */
	key = k_spin_lock(&priv->lock);
	if (xfer->queued) {
		xfer->err = -ECONNRESET;
	}
	k_spin_unlock(&priv->lock, key);
	k_event_post(&priv->events, EVT_CANCEL);

	return 0;
}

int uhc_xhci_preinit(const struct device *dev)
{
	const struct uhc_xhci_config *config = dev->config;
	struct uhc_xhci_data *priv = uhc_get_private(dev);

	k_event_init(&priv->events);
	k_sem_init(&priv->cmd_done, 0, 1);
	k_sem_init(&priv->teardown_done, 0, 1);
	sys_dlist_init(&priv->active);

	k_thread_create(&priv->thread, config->stack, config->stack_size, uhc_xhci_thread,
			(void *)dev, NULL, NULL, K_PRIO_COOP(CONFIG_UHC_XHCI_THREAD_PRIORITY),
			K_ESSENTIAL, K_NO_WAIT);
	k_thread_name_set(&priv->thread, dev->name);

	return 0;
}

DEVICE_API(uhc, uhc_xhci_api) = {
	.lock = uhc_xhci_lock,
	.unlock = uhc_xhci_unlock,
	.init = uhc_xhci_init,
	.enable = uhc_xhci_enable,
	.disable = uhc_xhci_disable,
	.shutdown = uhc_xhci_shutdown,

	.bus_reset = uhc_xhci_bus_reset,
	.sof_enable = uhc_xhci_sof_enable,
	.bus_suspend = uhc_xhci_bus_suspend,
	.bus_resume = uhc_xhci_bus_resume,

	.ep_enqueue = uhc_xhci_enqueue,
	.ep_dequeue = uhc_xhci_dequeue,
};
