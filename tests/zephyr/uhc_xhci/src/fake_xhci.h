/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Model of an xHCI controller with one USB 2.0 root port, for native_sim.
 *
 * The driver's register accesses arrive in fake_xhci_read32()/write32() (see
 * fake_io.h).  The model walks the driver's rings and contexts and turns their
 * transfers into packets on Zephyr's virtual USB bus, where a real USB device
 * stack answers them.  Whatever the driver does against the xHCI specification
 * is printed and counted in fake_xhci_errors().
 */
#ifndef FAKE_XHCI_H
#define FAKE_XHCI_H

#include <stdbool.h>
#include <stdint.h>
#include <zephyr/drivers/usb/uhc.h>
#include "uvb.h"

#define FAKE_XHCI_SLOTS 8

/* What the controller knows about a slot, from the contexts of the driver. */
struct fake_xhci_slot_info {
	bool     enabled;
	uint8_t  usb_addr; /* on the wire */
	uint32_t slot_ctx[4];
	uint32_t ep_ctx[32][5]; /* by Device Context Index */
	uint8_t  ep_state[32];
};

struct fake_xhci_stats {
	uint32_t commands[64]; /* completed commands by TRB type */
	uint32_t port_resets;
	uint32_t chained_tds; /* transfers that took more than one TRB */
	uint32_t isoch_tds;
};

/* Answers a packet instead of the virtual bus.  Returns false to pass it on. */
typedef bool (*fake_xhci_responder_t)(uint8_t          slot_id,
                                      enum uvb_request request,
                                      uint8_t          ep,
                                      uint8_t         *data,
                                      size_t          *len,
                                      enum uvb_reply  *reply);

uint32_t                      fake_xhci_errors(void);
const struct fake_xhci_stats *fake_xhci_stats(void);
/* Slot of the first enabled device, 0 if there is none. */
uint8_t                    fake_xhci_first_slot(void);
struct fake_xhci_slot_info fake_xhci_slot(uint8_t slot_id);
void                       fake_xhci_set_responder(fake_xhci_responder_t responder);
/* Swallow the next command, as a hung controller would. */
void fake_xhci_ignore_next_command(void);
/* Keep running when the driver stops the controller, until a core reset. */
void fake_xhci_ignore_halt(void);
/* Do not report the device in PORTSC, as a PHY that does not see VBUS. */
void fake_xhci_hide_connection(bool hide);
/* End port resets without an enabled port. */
void fake_xhci_fail_port_resets(bool fail);

#endif /* FAKE_XHCI_H */
