/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Model of an xHCI controller, see fake_xhci.h.  Section numbers refer to the
 * xHCI specification, revision 1.2.
 */
#define DT_DRV_COMPAT alp_fake_xhci

#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/usb/usb_ch9.h>
#include "fake_io.h"
#include "fake_xhci.h"
#include "uhc_xhci.h"

#define FAKE_NODE DT_DRV_INST(0)
#define FAKE_IRQ  DT_IRQN(FAKE_NODE)

/* Bus addresses are CPU addresses plus this, so a forgotten translation shows. */
#define DMA_OFFSET BIT64(40)

#define CAPLENGTH 0x20u
#define DBOFF     0x1000u
#define RTSOFF    0x2000u
#define CTX_SIZE  (IS_ENABLED(CONFIG_TEST_XHCI_CTX_64) ? 64u : 32u)

#define PORTSC_CCS      BIT(0)
#define PORTSC_PED      BIT(1)
#define PORTSC_PR       BIT(4)
#define PORTSC_PLS(p)   ((uint32_t)(p) << 5)
#define PORTSC_PLS_MASK PORTSC_PLS(0xF)
#define PORTSC_PP       BIT(9)
#define PORTSC_SPEED(s) ((uint32_t)(s) << 10)
#define PORTSC_LWS      BIT(16)
#define PORTSC_CSC      BIT(17)
#define PORTSC_PRC      BIT(21)
#define PORTSC_PLC      BIT(22)
#define PORTSC_CHANGES  GENMASK(23, 17)

#define PORT_RESET_MS  2
#define PACKET_TIMEOUT K_MSEC(5)
#define TICK           K_USEC(125)

#define USBSTS_HCH  BIT(0)
#define USBSTS_EINT BIT(3)
#define USBCMD_RS   BIT(0)
#define USBCMD_INTE BIT(2)
#define ERDP_EHB    BIT(3)

/* Completion codes the driver has no name for */
#define CC_TRANSACTION   4u
#define CC_SLOT_DISABLED 11u
#define CC_PARAMETER     17u
#define CC_CONTEXT_STATE 19u
#define CC_RING_STOPPED  24u

enum ep_state { EP_DISABLED, EP_RUNNING, EP_HALTED, EP_STOPPED, EP_ERROR };

struct ring_pos {
	uint64_t addr;
	uint32_t dcs;
};

struct fake_ep {
	enum ep_state   state;
	struct ring_pos deq;
	uint32_t        done; /* bytes moved of the transfer at deq */
	uint32_t        ctx[5];
	bool            armed; /* doorbell rung since the ring was last empty */
};

struct fake_slot {
	bool           enabled;
	uint8_t        usb_addr;
	bool           addressed;
	uint32_t       ctx[4];
	struct fake_ep ep[32];
};

static struct {
	uint32_t        usbcmd, usbsts, config, portsc, iman, erstsz;
	uint64_t        crcr, dcbaap, erstba, erdp;
	bool            cmd_running;
	struct ring_pos cmd;
	uint64_t        event_enq;
	uint32_t        event_pcs, event_idx;
	int64_t         reset_done;
	uint8_t         speed;

	struct fake_slot       slot[FAKE_XHCI_SLOTS + 1];
	atomic_t               doorbell[FAKE_XHCI_SLOTS + 1];
	struct k_sem           work, reply;
	struct uvb_packet     *pkt;
	bool                   ignore_command;
	bool                   hung; /* since the last ignored command */
	bool                   ignore_halt;
	bool                   hide_connection;
	bool                   fail_port_resets;
	fake_xhci_responder_t  responder;
	struct fake_xhci_stats stats;
	uint32_t               errors;
} hc;

#define VIOLATION(fmt, ...) \
	do { \
		hc.errors++; \
		printk("xHCI violation: " fmt "\n", ##__VA_ARGS__); \
	} while (0)

uint32_t fake_xhci_errors(void)
{
	return hc.errors;
}

const struct fake_xhci_stats *fake_xhci_stats(void)
{
	return &hc.stats;
}

uint8_t fake_xhci_first_slot(void)
{
	for (uint8_t i = 1; i <= FAKE_XHCI_SLOTS; i++) {
		if (hc.slot[i].enabled) return i;
	}
	return 0;
}

struct fake_xhci_slot_info fake_xhci_slot(uint8_t slot_id)
{
	const struct fake_slot    *slot = &hc.slot[slot_id];
	struct fake_xhci_slot_info info = { .enabled = slot->enabled, .usb_addr = slot->usb_addr };

	memcpy(info.slot_ctx, slot->ctx, sizeof(info.slot_ctx));
	for (int i = 0; i < 32; i++) {
		memcpy(info.ep_ctx[i], slot->ep[i].ctx, sizeof(info.ep_ctx[i]));
		info.ep_state[i] = slot->ep[i].state;
	}
	return info;
}

void fake_xhci_set_responder(fake_xhci_responder_t responder)
{
	hc.responder = responder;
}

void fake_xhci_ignore_next_command(void)
{
	hc.ignore_command = true;
	hc.hung           = true;
}

void fake_xhci_ignore_halt(void)
{
	hc.ignore_halt = true;
}

void fake_xhci_hide_connection(bool hide)
{
	hc.hide_connection = hide;
}

void fake_xhci_fail_port_resets(bool fail)
{
	hc.fail_port_resets = fail;
}

/* --- Memory and events --------------------------------------------------- */

static uint64_t to_bus(const void *ptr)
{
	return (uint64_t)(uintptr_t)ptr + DMA_OFFSET;
}

static void *from_bus(uint64_t addr)
{
	__ASSERT(addr >= DMA_OFFSET, "0x%llx is not a bus address", (unsigned long long)addr);
	return (void *)(uintptr_t)(addr - DMA_OFFSET);
}

static struct xhci_trb read_trb(uint64_t addr)
{
	return *(volatile struct xhci_trb *)from_bus(addr);
}

/* The next interrupt has to wait until the driver cleared Event Handler Busy. */
static void update_interrupt(void)
{
	if (hc.event_enq == (hc.erdp & ~0xFull) || (hc.erdp & ERDP_EHB)) return;

	hc.erdp |= ERDP_EHB;
	hc.iman |= BIT(0);
	hc.usbsts |= USBSTS_EINT;
	if ((hc.iman & BIT(1)) && (hc.usbcmd & USBCMD_INTE)) {
		posix_sw_set_pending_IRQ(FAKE_IRQ);
	}
}

static void post_event(uint64_t param, uint32_t status, uint32_t control)
{
	unsigned int     key  = irq_lock();
	const uint64_t  *erst = from_bus(hc.erstba);
	struct xhci_trb *trb  = from_bus(hc.event_enq);

	trb->param_lo = (uint32_t)param;
	trb->param_hi = (uint32_t)(param >> 32);
	trb->status   = status;
	trb->control  = control | hc.event_pcs;

	if (++hc.event_idx == (uint32_t)erst[1]) {
		hc.event_idx = 0;
		hc.event_pcs ^= 1;
	}
	hc.event_enq = erst[0] + hc.event_idx * sizeof(struct xhci_trb);
	__ASSERT(hc.event_enq != (hc.erdp & ~0xFull), "event ring full");
	update_interrupt();
	irq_unlock(key);
}

static void
post_xfer_event(uint8_t slot_id, uint8_t dci, uint64_t trb, uint32_t cc, uint32_t residual)
{
	post_event(trb,
	           (cc << 24) | residual,
	           XHCI_TRB_TYPE(XHCI_TRB_TYPE_TRANSFER_EVENT) | XHCI_SLOT_ID(slot_id) |
	               XHCI_EP_ID(dci));
}

static void post_port_event(void)
{
	if (hc.usbcmd & USBCMD_RS) {
		post_event(
		    BIT(24), (uint32_t)XHCI_CC_SUCCESS << 24, XHCI_TRB_TYPE(XHCI_TRB_TYPE_PORT_STATUS));
	}
}

/* Move past a TRB and any Link TRB behind it. */
static void advance(struct ring_pos *pos)
{
	struct xhci_trb trb;

	pos->addr += sizeof(struct xhci_trb);
	trb = read_trb(pos->addr);
	if (XHCI_TRB_GET_TYPE(trb.control) == XHCI_TRB_TYPE_LINK &&
	    (trb.control & XHCI_TRB_CYCLE) == pos->dcs) {
		pos->addr = ((uint64_t)trb.param_hi << 32) | (trb.param_lo & ~0xFu);
		if (trb.control & XHCI_TRB_LINK_TC) pos->dcs ^= 1;
	}
}

/* --- Packets on the virtual bus ------------------------------------------ */

static void bus_notify(const void *const priv, const enum uvb_event_type type, const void *data)
{
	ARG_UNUSED(priv);

	if (type == UVB_EVT_REPLY) {
		hc.pkt = (struct uvb_packet *)data;
		k_sem_give(&hc.reply);
		return;
	}
	if (type != UVB_EVT_DEVICE_ACT) return;

	switch (POINTER_TO_INT(data)) {
	case UVB_DEVICE_ACT_FS:
	case UVB_DEVICE_ACT_HS:
		hc.speed = (POINTER_TO_INT(data) == UVB_DEVICE_ACT_HS) ? 3 : 1;
		/* Every device looks like a full-speed one until it is reset. */
		hc.portsc = PORTSC_PP | PORTSC_CCS | PORTSC_CSC | PORTSC_SPEED(1) | PORTSC_PLS(7);
		break;
	case UVB_DEVICE_ACT_REMOVED:
		hc.portsc = PORTSC_PP | PORTSC_CSC | PORTSC_PLS(5);
		break;
	case UVB_DEVICE_ACT_RWUP:
		hc.portsc = (hc.portsc & ~PORTSC_PLS_MASK) | PORTSC_PLS(15) | PORTSC_PLC;
		break;
	default:
		return;
	}
	post_port_event();
}

UVB_HOST_NODE_DEFINE(fake_host, DT_NODE_FULL_NAME(FAKE_NODE), bus_notify);

static enum uvb_reply
transact(uint8_t slot_id, enum uvb_request request, uint8_t ep, uint8_t *data, size_t *len)
{
	enum uvb_reply     reply = UVB_REPLY_TIMEOUT;
	struct uvb_packet *pkt;

	if (hc.responder != NULL && hc.responder(slot_id, request, ep, data, len, &reply)) {
		return reply;
	}

	pkt = uvb_alloc_pkt(request, hc.slot[slot_id].usb_addr, ep, data, *len);
	__ASSERT_NO_MSG(pkt != NULL);
	k_sem_reset(&hc.reply);
	uvb_advert_pkt(&fake_host, pkt);
	if (k_sem_take(&hc.reply, PACKET_TIMEOUT) == 0) {
		reply = hc.pkt->reply;
		*len  = hc.pkt->length;
	}
	uvb_free_pkt(pkt);
	return reply;
}

/* --- Transfers ----------------------------------------------------------- */

static uint32_t ep_mps(const struct fake_ep *ep)
{
	return ep->ctx[1] >> 16;
}

/* 0 control, 1 isochronous, 2 bulk, 3 interrupt */
static uint32_t ep_type(const struct fake_ep *ep)
{
	return (ep->ctx[1] >> 3) & 0x3;
}

/* Copy a transfer's bytes [offset, offset + len) to or from buf.  Returns the
 * TRB with the last byte; *left is what remains of that TRB. */
static uint64_t td_copy(struct ring_pos pos,
                        uint32_t        offset,
                        uint8_t        *buf,
                        uint32_t        len,
                        bool            to_memory,
                        uint32_t       *left)
{
	uint32_t start = 0;

	while (true) {
		struct xhci_trb trb  = read_trb(pos.addr);
		uint32_t        size = trb.status & 0x1FFFF;
		uint32_t        from = MAX(offset, start);
		uint32_t        to   = MIN(offset + len, start + size);

		if (from < to) {
			uint64_t addr = (((uint64_t)trb.param_hi << 32) | trb.param_lo) + from - start;
			uint8_t *mem  = from_bus(addr);
			uint8_t *pkt  = &buf[from - offset];

			memcpy(to_memory ? mem : pkt, to_memory ? pkt : mem, to - from);
		}
		if (offset + len <= start + size || !(trb.control & XHCI_TRB_CHAIN)) {
			*left = start + size - (offset + len);
			return pos.addr;
		}
		start += size;
		advance(&pos);
	}
}

/* Length of the transfer at pos, or -1 if a TRB of it is not there yet. */
static int td_len(struct ring_pos pos, struct ring_pos *end, uint64_t *last)
{
	uint32_t len = 0, trbs = 0;

	while (true) {
		struct xhci_trb trb  = read_trb(pos.addr);
		uint64_t        addr = ((uint64_t)trb.param_hi << 32) | trb.param_lo;
		uint32_t        size = trb.status & 0x1FFFF;

		if ((trb.control & XHCI_TRB_CYCLE) != pos.dcs) {
			if (trbs != 0) VIOLATION("a transfer was made visible before it was complete");
			return -1;
		}
		if (size > KB(64) || (size != 0 && (addr >> 16) != ((addr + size - 1) >> 16))) {
			VIOLATION("TRB buffer crosses a 64 KiB boundary");
		}
		len += size;
		trbs++;
		*last = pos.addr;
		advance(&pos);
		if (!(trb.control & XHCI_TRB_CHAIN)) {
			*end = pos;
			return len;
		}
	}
}

static void ep_fail(uint8_t slot_id, uint8_t dci, uint32_t cc, uint64_t trb, uint32_t residual)
{
	hc.slot[slot_id].ep[dci].state = EP_HALTED;
	post_xfer_event(slot_id, dci, trb, cc, residual);
}

/* The transfer at ep->deq ended after ep->done bytes, in the TRB at. */
static void finish_data(uint8_t         slot_id,
                        uint8_t         dci,
                        uint32_t        total,
                        struct ring_pos end,
                        uint64_t        at,
                        uint64_t        last,
                        uint32_t        left)
{
	struct fake_ep *ep       = &hc.slot[slot_id].ep[dci];
	struct xhci_trb last_trb = read_trb(last);

	if (last != ep->deq.addr) hc.stats.chained_tds++;

	if (ep->done == total) {
		if (last_trb.control & XHCI_TRB_IOC) {
			post_xfer_event(slot_id, dci, last, XHCI_CC_SUCCESS, 0);
		}
	} else if (at == last) {
		if (last_trb.control & (XHCI_TRB_IOC | XHCI_TRB_ISP)) {
			post_xfer_event(slot_id, dci, last, XHCI_CC_SHORT_PACKET, left);
		}
	} else {
		if (read_trb(at).control & XHCI_TRB_ISP) {
			post_xfer_event(slot_id, dci, at, XHCI_CC_SHORT_PACKET, left);
		}
		/* The last TRB of a short transfer reports as well (4.10.1.1). */
		if (last_trb.control & XHCI_TRB_IOC) {
			post_xfer_event(slot_id, dci, last, XHCI_CC_SHORT_PACKET, last_trb.status & 0x1FFFF);
		}
	}
	ep->deq  = end;
	ep->done = 0;
}

/* One packet of a data transfer. */
static void run_data(uint8_t slot_id, uint8_t dci, uint8_t ep_addr)
{
	static uint8_t  packet[1024 * 3];
	struct fake_ep *ep    = &hc.slot[slot_id].ep[dci];
	bool            is_in = USB_EP_DIR_IS_IN(ep_addr);
	uint32_t        left  = 0;
	struct ring_pos end;
	uint64_t        last, at;
	size_t          size, len;
	enum uvb_reply  reply;
	int             total = td_len(ep->deq, &end, &last);

	if (total < 0) return;

	/* The virtual bus moves a whole service interval in one packet. */
	size = ep_mps(ep) * (((ep->ctx[1] >> 8) & 0xFF) + 1);
	size = MIN(size, (uint32_t)total - ep->done);
	len  = size;
	if (!is_in) td_copy(ep->deq, ep->done, packet, len, false, &left);

	reply = transact(slot_id, UVB_REQUEST_DATA, ep_addr, packet, &len);
	if (ep_type(ep) == USB_EP_TYPE_ISO && reply != UVB_REPLY_ACK) {
		/* Nobody acknowledges isochronous packets */
		len   = 0;
		reply = UVB_REPLY_ACK;
	}
	if (reply == UVB_REPLY_NACK) return;
	if (reply != UVB_REPLY_ACK) {
		at = td_copy(ep->deq, ep->done, packet, 0, false, &left);
		ep_fail(slot_id, dci, reply == UVB_REPLY_STALL ? XHCI_CC_STALL : CC_TRANSACTION, at, left);
		return;
	}

	if (!is_in) len = size;
	at = td_copy(ep->deq, ep->done, packet, len, is_in, &left);
	ep->done += len;
	if (ep->done < (uint32_t)total && len == size) return;

	finish_data(slot_id, dci, total, end, at, last, left);
}

static void run_setup(uint8_t slot_id, const struct xhci_trb *trb)
{
	struct fake_ep         *ep  = &hc.slot[slot_id].ep[1];
	uint32_t                trt = (trb->control >> 16) & 0x3, want = 0;
	size_t                  len = sizeof(struct usb_setup_packet);
	struct usb_setup_packet setup;

	sys_put_le32(trb->param_lo, (uint8_t *)&setup);
	sys_put_le32(trb->param_hi, (uint8_t *)&setup + 4);
	if (setup.wLength != 0) want = USB_REQTYPE_GET_DIR(setup.bmRequestType) ? 3 : 2;
	if (!(trb->control & XHCI_TRB_IDT) || (trb->status & 0x1FFFF) != 8 || trt != want) {
		VIOLATION("bad Setup Stage TRB");
	}
	if (setup.bmRequestType == 0 && setup.bRequest == USB_SREQ_SET_ADDRESS) {
		VIOLATION("SET_ADDRESS sent as a transfer");
	}

	switch (transact(slot_id, UVB_REQUEST_SETUP, USB_CONTROL_EP_OUT, (uint8_t *)&setup, &len)) {
	case UVB_REPLY_ACK:
		advance(&ep->deq);
		break;
	case UVB_REPLY_NACK:
		break;
	default:
		ep_fail(slot_id, 1, CC_TRANSACTION, ep->deq.addr, 8);
		break;
	}
}

static void run_status(uint8_t slot_id, const struct xhci_trb *trb)
{
	struct fake_ep *ep  = &hc.slot[slot_id].ep[1];
	uint8_t         dir = (trb->control & XHCI_TRB_DIR_IN) ? USB_CONTROL_EP_IN : USB_CONTROL_EP_OUT;
	uint64_t        at  = ep->deq.addr;
	size_t          len = 0;

	switch (transact(slot_id, UVB_REQUEST_DATA, dir, NULL, &len)) {
	case UVB_REPLY_ACK:
		advance(&ep->deq);
		if (trb->control & XHCI_TRB_IOC) post_xfer_event(slot_id, 1, at, XHCI_CC_SUCCESS, 0);
		break;
	case UVB_REPLY_NACK:
		break;
	case UVB_REPLY_STALL:
		ep_fail(slot_id, 1, XHCI_CC_STALL, at, 0);
		break;
	default:
		ep_fail(slot_id, 1, CC_TRANSACTION, at, 0);
		break;
	}
}

static void run_ep(uint8_t slot_id, uint8_t dci)
{
	struct fake_ep *ep      = &hc.slot[slot_id].ep[dci];
	struct xhci_trb trb     = read_trb(ep->deq.addr);
	uint8_t         ep_addr = (dci >> 1) | ((dci & 1) ? USB_EP_DIR_IN : 0);
	uint32_t        type    = XHCI_TRB_GET_TYPE(trb.control);

	if ((trb.control & XHCI_TRB_CYCLE) != ep->deq.dcs) {
		ep->armed = false;
		if (ep_type(ep) == USB_EP_TYPE_ISO) {
			post_xfer_event(
			    slot_id, dci, 0, (dci & 1) ? XHCI_CC_RING_OVERRUN : XHCI_CC_RING_UNDERRUN, 0);
		}
		return;
	}

	if (type == XHCI_TRB_TYPE_NOOP) {
		advance(&ep->deq);
	} else if (dci == 1 && type == XHCI_TRB_TYPE_SETUP) {
		run_setup(slot_id, &trb);
	} else if (dci == 1 && type == XHCI_TRB_TYPE_DATA) {
		run_data(slot_id, dci, (trb.control & XHCI_TRB_DIR_IN) ? USB_EP_DIR_IN : 0);
	} else if (dci == 1 && type == XHCI_TRB_TYPE_STATUS) {
		run_status(slot_id, &trb);
	} else if (type == XHCI_TRB_TYPE_ISOCH && ep_type(ep) == USB_EP_TYPE_ISO &&
	           (trb.control & XHCI_TRB_SIA)) {
		hc.stats.isoch_tds++;
		run_data(slot_id, dci, ep_addr);
	} else if (type == XHCI_TRB_TYPE_NORMAL && ep_type(ep) >= USB_EP_TYPE_BULK) {
		run_data(slot_id, dci, ep_addr);
	} else {
		VIOLATION("TRB type %u on endpoint %u", type, dci);
		ep_fail(slot_id, dci, XHCI_CC_TRB_ERROR, ep->deq.addr, 0);
	}
}

/* --- Commands ------------------------------------------------------------ */

static uint32_t *in_ctx(uint64_t base, uint32_t entry)
{
	return (uint32_t *)((uint8_t *)from_bus(base) + entry * CTX_SIZE);
}

/* The controller writes slot and endpoint states to the output context. */
static void write_out_ctx(uint8_t slot_id)
{
	const uint64_t *dcbaa = from_bus(hc.dcbaap);
	uint8_t        *out;

	if (dcbaa[slot_id] == 0) return;

	out = from_bus(dcbaa[slot_id]);
	for (int dci = 1; dci < 32; dci++) {
		uint32_t *ctx = (uint32_t *)(out + dci * CTX_SIZE);

		memcpy(ctx, hc.slot[slot_id].ep[dci].ctx, sizeof(hc.slot[slot_id].ep[dci].ctx));
		ctx[0] = (ctx[0] & ~0x7u) | hc.slot[slot_id].ep[dci].state;
	}
}

static uint32_t set_slot_ctx(struct fake_slot *slot, const uint32_t *ctx)
{
	uint32_t entries = ctx[0] >> 27, port = (ctx[1] >> 16) & 0xFF;
	uint32_t highest = 0;

	for (int dci = 1; dci < 32; dci++) {
		if (slot->ep[dci].state != EP_DISABLED) highest = dci;
	}
	if (entries != highest || port != 1) {
		VIOLATION("slot context: %u entries for endpoint %u, port %u", entries, highest, port);
		return CC_PARAMETER;
	}
	memcpy(slot->ctx, ctx, sizeof(slot->ctx));
	return XHCI_CC_SUCCESS;
}

static uint32_t add_ep(struct fake_slot *slot, uint8_t dci, const uint32_t *ctx)
{
	uint32_t type     = (ctx[1] >> 3) & 0x7;
	uint32_t cerr     = (ctx[1] >> 1) & 0x3;
	uint32_t interval = (ctx[0] >> 16) & 0xFF;
	uint32_t mps      = ctx[1] >> 16;
	uint32_t esit     = mps * (((ctx[1] >> 8) & 0xFF) + 1);
	bool     periodic = (type & 1) != 0;
	bool     iso      = (type & 0x3) == USB_EP_TYPE_ISO;
	bool     type_ok  = (dci == 1) ? type == 4 : ((type & 0x3) != 0 && (type >> 2) == (dci & 1));

	if (!type_ok || cerr != (iso ? 0 : 3) || mps == 0 || (ctx[4] & 0xFFFF) == 0 || interval > 15 ||
	    (periodic && (ctx[4] >> 16) != esit)) {
		VIOLATION("endpoint context %u: %08x %08x %08x", dci, ctx[0], ctx[1], ctx[4]);
		return CC_PARAMETER;
	}
	slot->ep[dci] = (struct fake_ep){
		.state    = EP_RUNNING,
		.deq.addr = (((uint64_t)ctx[3] << 32) | ctx[2]) & ~0xFull,
		.deq.dcs  = ctx[2] & 1,
	};
	memcpy(slot->ep[dci].ctx, ctx, sizeof(slot->ep[dci].ctx));
	return XHCI_CC_SUCCESS;
}

/* The endpoint has a transfer that the controller could still work on. */
static bool ep_is_busy(const struct fake_ep *ep)
{
	return ep->state == EP_RUNNING &&
	       (read_trb(ep->deq.addr).control & XHCI_TRB_CYCLE) == ep->deq.dcs;
}

/* What an Address Device command puts on the bus. */
static bool bus_set_address(uint8_t slot_id, uint8_t addr)
{
	struct usb_setup_packet setup = {
		.bRequest = USB_SREQ_SET_ADDRESS,
		.wValue   = sys_cpu_to_le16(addr),
	};
	size_t len = sizeof(setup);

	if (transact(slot_id, UVB_REQUEST_SETUP, USB_CONTROL_EP_OUT, (uint8_t *)&setup, &len) !=
	    UVB_REPLY_ACK) {
		return false;
	}
	for (int i = 0; i < 100; i++) {
		len = 0;
		switch (transact(slot_id, UVB_REQUEST_DATA, USB_CONTROL_EP_IN, NULL, &len)) {
		case UVB_REPLY_ACK:
			return true;
		case UVB_REPLY_NACK:
			k_sleep(TICK);
			break;
		default:
			return false;
		}
	}
	return false;
}

static uint32_t cmd_address(uint8_t slot_id, uint64_t input, bool bsr)
{
	const uint64_t   *dcbaa = from_bus(hc.dcbaap);
	struct fake_slot *slot  = &hc.slot[slot_id];
	uint32_t          cc;

	if (slot->addressed) return CC_CONTEXT_STATE;
	if (dcbaa[slot_id] == 0 || in_ctx(input, 0)[0] != 0 || in_ctx(input, 0)[1] != 3) {
		VIOLATION("Address Device without contexts");
		return CC_PARAMETER;
	}
	cc = add_ep(slot, 1, in_ctx(input, 2));
	if (cc == XHCI_CC_SUCCESS) cc = set_slot_ctx(slot, in_ctx(input, 1));
	if (cc != XHCI_CC_SUCCESS || bsr) return cc;

	/* Not the number that the host stack uses for the device */
	if (!bus_set_address(slot_id, slot_id + 100)) return CC_TRANSACTION;
	slot->usb_addr  = slot_id + 100;
	slot->addressed = true;
	return XHCI_CC_SUCCESS;
}

static uint32_t cmd_configure(uint8_t slot_id, uint64_t input)
{
	struct fake_slot *slot = &hc.slot[slot_id];
	uint32_t          drop = in_ctx(input, 0)[0], add = in_ctx(input, 0)[1];

	if (!slot->addressed) return CC_CONTEXT_STATE;
	if ((drop & 3) != 0 || (add & 3) != 1) {
		VIOLATION("Configure Endpoint flags drop %08x add %08x", drop, add);
		return CC_PARAMETER;
	}
	for (int dci = 2; dci < 32; dci++) {
		struct fake_ep *ep = &slot->ep[dci];

		if (drop & BIT(dci)) {
			if (ep->state == EP_DISABLED || ep_is_busy(ep)) {
				VIOLATION("endpoint %d dropped in state %d", dci, ep->state);
			}
			memset(ep, 0, sizeof(*ep));
		}
		if (add & BIT(dci)) {
			if (ep->state != EP_DISABLED) VIOLATION("endpoint %d added twice", dci);
			if (add_ep(slot, dci, in_ctx(input, 1 + dci)) != XHCI_CC_SUCCESS) return CC_PARAMETER;
		}
	}
	return set_slot_ctx(slot, in_ctx(input, 1));
}

static uint32_t cmd_ep(uint8_t slot_id, uint8_t dci, uint32_t type, uint64_t param)
{
	struct fake_ep *ep = &hc.slot[slot_id].ep[dci];

	switch (type) {
	case XHCI_TRB_TYPE_STOP_ENDPOINT:
		if (ep->state != EP_RUNNING) return CC_CONTEXT_STATE;
		if (ep_is_busy(ep)) post_xfer_event(slot_id, dci, ep->deq.addr, XHCI_CC_STOPPED, 0);
		break;
	case XHCI_TRB_TYPE_RESET_ENDPOINT:
		if (ep->state != EP_HALTED) return CC_CONTEXT_STATE;
		break;
	default: /* Set TR Dequeue Pointer */
		if (ep->state == EP_RUNNING) VIOLATION("endpoint %u moved while it runs", dci);
		if (ep->state != EP_STOPPED && ep->state != EP_ERROR) return CC_CONTEXT_STATE;
		ep->deq  = (struct ring_pos){ .addr = param & ~0xFull, .dcs = param & 1 };
		ep->done = 0;
		break;
	}
	ep->state = EP_STOPPED;
	ep->armed = false;
	return XHCI_CC_SUCCESS;
}

static uint32_t cmd_enable_slot(uint8_t *slot_id)
{
	for (uint8_t i = 1; i <= hc.config; i++) {
		if (!hc.slot[i].enabled) {
			hc.slot[i] = (struct fake_slot){ .enabled = true };
			*slot_id   = i;
			return XHCI_CC_SUCCESS;
		}
	}
	return XHCI_CC_NO_SLOTS;
}

static uint32_t run_command(const struct xhci_trb *trb, uint8_t *slot_id)
{
	uint32_t        type  = XHCI_TRB_GET_TYPE(trb->control);
	uint64_t        param = ((uint64_t)trb->param_hi << 32) | trb->param_lo;
	uint8_t         dci   = (trb->control >> 16) & 0x1F;
	struct fake_ep *ep0;

	if (type == XHCI_TRB_TYPE_ENABLE_SLOT) return cmd_enable_slot(slot_id);
	if (*slot_id == 0 || *slot_id > hc.config || !hc.slot[*slot_id].enabled) {
		VIOLATION("command %u for slot %u", type, *slot_id);
		return CC_SLOT_DISABLED;
	}

	switch (type) {
	case XHCI_TRB_TYPE_DISABLE_SLOT:
		for (dci = 1; dci < 32; dci++) {
			if (ep_is_busy(&hc.slot[*slot_id].ep[dci]))
				VIOLATION("slot disabled with endpoint %u busy", dci);
		}
		memset(&hc.slot[*slot_id], 0, sizeof(hc.slot[0]));
		return XHCI_CC_SUCCESS;
	case XHCI_TRB_TYPE_ADDRESS_DEVICE:
		return cmd_address(*slot_id, param, (trb->control & XHCI_TRB_BSR) != 0);
	case XHCI_TRB_TYPE_CONFIGURE_ENDPOINT:
		return cmd_configure(*slot_id, param);
	case XHCI_TRB_TYPE_EVALUATE_CONTEXT:
		if (in_ctx(param, 0)[1] != BIT(1)) VIOLATION("unexpected Evaluate Context flags");
		ep0         = &hc.slot[*slot_id].ep[1];
		ep0->ctx[1] = (ep0->ctx[1] & 0xFFFF) | (in_ctx(param, 2)[1] & 0xFFFF0000);
		return XHCI_CC_SUCCESS;
	case XHCI_TRB_TYPE_STOP_ENDPOINT:
	case XHCI_TRB_TYPE_RESET_ENDPOINT:
	case XHCI_TRB_TYPE_SET_TR_DEQUEUE:
		return cmd_ep(*slot_id, dci, type, param);
	default:
		VIOLATION("unknown command %u", type);
		return XHCI_CC_TRB_ERROR;
	}
}

static void run_commands(void)
{
	while (hc.cmd_running && !hc.ignore_command) {
		struct xhci_trb trb     = read_trb(hc.cmd.addr);
		uint64_t        at      = hc.cmd.addr;
		uint8_t         slot_id = XHCI_TRB_GET_SLOT(trb.control);
		uint32_t        cc;

		if ((trb.control & XHCI_TRB_CYCLE) != hc.cmd.dcs) return;

		cc = run_command(&trb, &slot_id);
		hc.stats.commands[XHCI_TRB_GET_TYPE(trb.control)]++;
		if (slot_id != 0 && slot_id <= FAKE_XHCI_SLOTS) write_out_ctx(slot_id);
		advance(&hc.cmd);
		post_event(
		    at, cc << 24, XHCI_TRB_TYPE(XHCI_TRB_TYPE_CMD_COMPLETION) | XHCI_SLOT_ID(slot_id));
	}
}

/* --- Registers ----------------------------------------------------------- */

static void check_all_stopped(void)
{
	for (int s = 1; s <= FAKE_XHCI_SLOTS; s++) {
		for (int dci = 1; dci < 32; dci++) {
			if (hc.slot[s].ep[dci].state == EP_RUNNING) {
				VIOLATION("suspended with endpoint %d running", dci);
			}
		}
	}
}

static void portsc_write(uint32_t val)
{
	uint32_t pls = val & PORTSC_PLS_MASK;

	if ((val & PORTSC_PED) && (hc.portsc & PORTSC_PED)) {
		VIOLATION("the driver disabled the port");
		hc.portsc &= ~PORTSC_PED;
	}
	hc.portsc &= ~(val & PORTSC_CHANGES);

	if (val & PORTSC_PR) {
		if (!(hc.portsc & PORTSC_CCS)) {
			VIOLATION("port reset without a device");
			return;
		}
		hc.portsc     = (hc.portsc | PORTSC_PR) & ~PORTSC_PED;
		hc.reset_done = k_uptime_get() + PORT_RESET_MS;
		hc.stats.port_resets++;
		uvb_advert(&fake_host, UVB_EVT_RESET, NULL);
	}
	if (!(val & PORTSC_LWS)) return;

	if (!(hc.portsc & PORTSC_PED)) {
		VIOLATION("link state change on a disabled port");
		return;
	}
	hc.portsc = (hc.portsc & ~PORTSC_PLS_MASK) | pls;
	if (pls == PORTSC_PLS(3)) {
		check_all_stopped();
		uvb_advert(&fake_host, UVB_EVT_SUSPEND, NULL);
	} else if (pls == PORTSC_PLS(0)) {
		hc.portsc |= PORTSC_PLC;
		uvb_advert(&fake_host, UVB_EVT_RESUME, NULL);
		post_port_event();
	}
}

static void set_lo(uint64_t *reg, uint32_t val)
{
	*reg = (*reg & 0xFFFFFFFF00000000ull) | val;
}

static void set_hi(uint64_t *reg, uint32_t val)
{
	*reg = (*reg & 0xFFFFFFFFull) | ((uint64_t)val << 32);
}

static void usbcmd_write(uint32_t val)
{
	if (val & USBCMD_RS) {
		hc.usbsts &= ~USBSTS_HCH;
	} else if (hc.ignore_halt) {
		return;
	} else {
		if (!hc.hung && fake_xhci_first_slot() != 0) VIOLATION("stopped with a slot enabled");
		hc.usbsts |= USBSTS_HCH;
		hc.cmd_running = false;
	}
	hc.usbcmd = val;
}

/* Registers that may be written while the controller runs.  False for others. */
static bool write_runtime_reg(uint32_t offset, uint32_t val)
{
	switch (offset) {
	case CAPLENGTH + 0x00:
		usbcmd_write(val);
		return true;
	case CAPLENGTH + 0x04:
		hc.usbsts &= ~(val & (BIT(2) | BIT(3) | BIT(4) | BIT(10)));
		return true;
	case CAPLENGTH + 0x18:
		if (!hc.cmd_running) {
			set_lo(&hc.crcr, val);
		} else if (val & BIT(2)) {
			/* Command Abort ends the command that was swallowed */
			hc.cmd_running    = false;
			hc.ignore_command = false;
			post_event(
			    hc.cmd.addr, CC_RING_STOPPED << 24, XHCI_TRB_TYPE(XHCI_TRB_TYPE_CMD_COMPLETION));
		}
		return true;
	case CAPLENGTH + 0x1C:
		if (!hc.cmd_running) {
			set_hi(&hc.crcr, val);
			hc.cmd = (struct ring_pos){ .addr = hc.crcr & ~0x3Full, .dcs = hc.crcr & 1 };
		}
		return true;
	case CAPLENGTH + 0x400:
		portsc_write(val);
		return true;
	case RTSOFF + 0x20:
		hc.iman = (hc.iman & ~(val & BIT(0)) & ~BIT(1)) | (val & BIT(1));
		return true;
	case RTSOFF + 0x24:
		return true;
	case RTSOFF + 0x38:
		set_lo(&hc.erdp, (val & ~ERDP_EHB) | ((val & ERDP_EHB) ? 0 : (hc.erdp & ERDP_EHB)));
		return true;
	case RTSOFF + 0x3C:
		set_hi(&hc.erdp, val);
		if (hc.usbcmd & USBCMD_RS) update_interrupt();
		return true;
	default:
		return false;
	}
}

static void write_setup_reg(uint32_t offset, uint32_t val)
{
	if (hc.usbcmd & USBCMD_RS) {
		VIOLATION("write to register 0x%x while running", offset);
		return;
	}
	switch (offset) {
	case CAPLENGTH + 0x30:
		set_lo(&hc.dcbaap, val);
		break;
	case CAPLENGTH + 0x34:
		set_hi(&hc.dcbaap, val);
		break;
	case CAPLENGTH + 0x38:
		hc.config = val;
		break;
	case RTSOFF + 0x28:
		hc.erstsz = val;
		break;
	case RTSOFF + 0x30:
		set_lo(&hc.erstba, val);
		break;
	case RTSOFF + 0x34:
		set_hi(&hc.erstba, val);
		if (hc.erstsz != 1) VIOLATION("event ring segment table size is not set");
		hc.event_enq = *(const uint64_t *)from_bus(hc.erstba);
		hc.event_idx = 0;
		hc.event_pcs = 1;
		break;
	default:
		VIOLATION("write to register 0x%x", offset);
		break;
	}
}

static void ring_doorbell(uint32_t slot, uint32_t target)
{
	if (!(hc.usbcmd & USBCMD_RS)) {
		VIOLATION("doorbell while stopped");
	} else if (slot == 0) {
		hc.cmd_running = true;
	} else if (target == 0 || target > 31 || hc.slot[slot].ep[target].state == EP_DISABLED) {
		VIOLATION("doorbell for slot %u endpoint %u", slot, target);
	} else {
		atomic_or(&hc.doorbell[slot], BIT(target));
	}
	k_sem_give(&hc.work);
}

void fake_xhci_write32(uint32_t val, uintptr_t addr)
{
	uint32_t     offset = addr - DT_REG_ADDR(FAKE_NODE);
	unsigned int key    = irq_lock();

	if (offset >= DBOFF && offset <= DBOFF + 4 * FAKE_XHCI_SLOTS) {
		ring_doorbell((offset - DBOFF) / 4, val);
	} else if (!write_runtime_reg(offset, val)) {
		write_setup_reg(offset, val);
	}
	irq_unlock(key);
}

uint32_t fake_xhci_read32(uintptr_t addr)
{
	uint32_t offset = addr - DT_REG_ADDR(FAKE_NODE);

	switch (offset) {
	case 0x00:
		return CAPLENGTH | (0x0110u << 16);
	case 0x04:
		return FAKE_XHCI_SLOTS | BIT(8) | BIT(24);
	case 0x08:
		return BIT(27); /* one scratchpad page */
	case 0x10:
		return CTX_SIZE == 64 ? BIT(2) : 0;
	case 0x14:
		return DBOFF;
	case 0x18:
		return RTSOFF;
	case CAPLENGTH + 0x00:
		return hc.usbcmd;
	case CAPLENGTH + 0x04:
		return hc.usbsts;
	case CAPLENGTH + 0x18:
		return hc.cmd_running ? BIT(3) : 0;
	case CAPLENGTH + 0x400:
		if (hc.hide_connection) {
			return hc.portsc & ~(PORTSC_CCS | PORTSC_CSC | PORTSC_PED | GENMASK(13, 10));
		}
		return hc.portsc;
	default:
		VIOLATION("read of register 0x%x", offset);
		return 0;
	}
}

/* --- The controller itself ----------------------------------------------- */

static void run_port(void)
{
	if ((hc.portsc & PORTSC_PR) && k_uptime_get() >= hc.reset_done) {
		hc.portsc &= ~(PORTSC_PR | PORTSC_PLS_MASK | GENMASK(13, 10));
		hc.portsc |= (hc.fail_port_resets ? 0 : PORTSC_PED) | PORTSC_PRC | PORTSC_SPEED(hc.speed);
		post_port_event();
	}
}

static void run_slots(void)
{
	bool active = (hc.portsc & PORTSC_PED) && (hc.portsc & PORTSC_PLS_MASK) == PORTSC_PLS(0);

	for (uint8_t s = 1; s <= FAKE_XHCI_SLOTS; s++) {
		uint32_t rung = atomic_clear(&hc.doorbell[s]);

		for (uint8_t dci = 1; dci < 32; dci++) {
			struct fake_ep *ep = &hc.slot[s].ep[dci];

			/* A halted endpoint ignores its doorbell */
			if ((rung & BIT(dci)) && (ep->state == EP_STOPPED || ep->state == EP_RUNNING)) {
				ep->state = EP_RUNNING;
				ep->armed = true;
			}
			if (ep->state == EP_RUNNING && ep->armed && active) run_ep(s, dci);
		}
		if (hc.slot[s].enabled) write_out_ctx(s);
	}
}

static void fake_xhci_thread(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	while (true) {
		k_sem_take(&hc.work, TICK);
		if (!(hc.usbcmd & USBCMD_RS)) continue;

		run_port();
		run_commands();
		run_slots();
	}
}

K_THREAD_DEFINE(fake_xhci_tid, 4096, fake_xhci_thread, NULL, NULL, NULL, 5, 0, 0);

/* --- Glue, in the place of uhc_xhci_alif.c -------------------------------- */

static int fake_init(const struct device *dev)
{
	ARG_UNUSED(dev);
	/* A core reset forgets everything but the state of the port */
	memset(hc.slot, 0, sizeof(hc.slot));
	hc.erdp           = 0;
	hc.usbcmd         = 0;
	hc.usbsts         = USBSTS_HCH;
	hc.ignore_halt    = false;
	hc.cmd_running    = false;
	hc.ignore_command = false;
	hc.hung           = false;
	return 0;
}

static int fake_shutdown(const struct device *dev)
{
	ARG_UNUSED(dev);
	return 0;
}

static const struct uhc_xhci_quirks fake_quirks = {
	.no_connect_detect = true,
	.init              = fake_init,
	.shutdown          = fake_shutdown,
	.dma_addr          = to_bus,
};

static int fake_reset(void)
{
	k_sem_init(&hc.work, 0, 1);
	k_sem_init(&hc.reply, 0, 1);
	hc.usbsts = USBSTS_HCH;
	hc.portsc = PORTSC_PP | PORTSC_PLS(5);
	return 0;
}
SYS_INIT(fake_reset, PRE_KERNEL_1, 0);

UHC_XHCI_DEVICE_DEFINE(FAKE_NODE, fake, &fake_quirks);
