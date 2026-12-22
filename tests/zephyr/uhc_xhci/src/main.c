/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * The xHCI UHC driver below Zephyr's USB host stack.  A model of the controller
 * (fake_xhci.c) connects it to a real USB device stack with the loopback class.
 */
#include <string.h>
#include <sample_usbd.h>
#include <zephyr/net_buf.h>
#include <zephyr/usb/usbd.h>
#include <zephyr/usb/usbh.h>
#include <zephyr/ztest.h>
#include "fake_xhci.h"
#include "usbh_ch9.h"
#include "usbh_device.h"
#include "xhci_core.h"

#define ENUMERATION K_MSEC(500)
#define LOOPBACK    1024 /* bytes the loopback class buffers */
#define BIG         (60 * 1024)

USBH_CONTROLLER_DEFINE(host, DEVICE_DT_GET(DT_NODELABEL(zephyr_uhc0)));
NET_BUF_POOL_FIXED_DEFINE(big_pool, 1, 0, 0, NULL);
/* A BIG buffer that starts at big_mem[64 KiB - BIG_FIRST] takes two TRBs */
#define BIG_FIRST 20000
static __aligned(KB(64)) uint8_t big_mem[KB(128)];
static K_SEM_DEFINE(completed, 0, 64);

static struct usbd_context *device;
static struct usb_device   *udev;
static uintptr_t            order[64]; /* tags in the order of completion */
static uint32_t             order_len;

/* What the responder saw and does */
static uint8_t  bus_ep;
static uint32_t bus_bytes, bus_limit, bus_first[64], bus_packets;

/* --- Helpers ------------------------------------------------------------- */

static uint8_t pattern(uint32_t offset)
{
	return (uint8_t)(offset ^ (offset >> 8) ^ (offset >> 16));
}

static uint8_t find_ep(uint8_t type, bool is_in)
{
	for (uint8_t i = 1; i < 16; i++) {
		const struct usb_ep_descriptor *desc = is_in ? udev->ep_in[i].desc : udev->ep_out[i].desc;

		if (desc != NULL && (desc->bmAttributes & 0x3) == type) return desc->bEndpointAddress;
	}
	zassert_unreachable("no endpoint of type %u", type);
	return 0;
}

static struct fake_xhci_slot_info slot_info(void)
{
	return fake_xhci_slot(fake_xhci_first_slot());
}

static int on_completed(struct usb_device *const dev, struct uhc_transfer *const xfer)
{
	ARG_UNUSED(dev);
	order[order_len++ % ARRAY_SIZE(order)] = (uintptr_t)xfer->priv;
	k_sem_give(&completed);
	return 0;
}

static struct uhc_transfer *submit(uint8_t ep, uint32_t len, uintptr_t tag)
{
	struct uhc_transfer *xfer = usbh_xfer_alloc(udev, ep, on_completed, (void *)tag);
	struct net_buf      *buf;

	if (len > LOOPBACK) {
		buf = net_buf_alloc_with_data(&big_pool, &big_mem[KB(64) - BIG_FIRST], len, K_NO_WAIT);
	} else {
		buf = usbh_xfer_buf_alloc(udev, len);
	}
	zassert_not_null(xfer);
	zassert_not_null(buf);
	net_buf_reset(buf);
	buf->size = len;
	if (USB_EP_DIR_IS_OUT(ep)) {
		for (uint32_t i = 0; i < len; i++) {
			net_buf_add_u8(buf, pattern(i + tag));
		}
	}
	zassert_ok(usbh_xfer_buf_add(udev, xfer, buf));
	zassert_ok(usbh_xfer_enqueue(udev, xfer));
	return xfer;
}

static void wait_completion(void)
{
	zassert_ok(k_sem_take(&completed, K_SECONDS(10)), "transfer never completed");
}

static void release(struct uhc_transfer *xfer)
{
	net_buf_unref(xfer->buf);
	uhc_xfer_free(host.dev, xfer);
}

/* Run one transfer.  Returns the bytes that an IN transfer received. */
static uint32_t transfer(uint8_t ep, uint32_t len, uintptr_t tag, int expected, uint8_t *data)
{
	struct uhc_transfer *xfer = submit(ep, len, tag);
	uint32_t             got;

	wait_completion();
	zassert_equal(xfer->err, expected, "ep 0x%02x: %d", ep, xfer->err);
	got = xfer->buf->len;
	if (data != NULL) memcpy(data, xfer->buf->data, got);
	release(xfer);
	return got;
}

/* What goes out on the bulk endpoint has to come back. */
static void check_loopback(uintptr_t tag)
{
	static uint8_t data[LOOPBACK];
	uint8_t        in = find_ep(USB_EP_TYPE_BULK, true);

	transfer(find_ep(USB_EP_TYPE_BULK, false), LOOPBACK, tag, 0, NULL);
	/* The device prepared the first answer before it got the data */
	zassert_equal(transfer(in, LOOPBACK, 0, 0, NULL), LOOPBACK);
	zassert_equal(transfer(in, LOOPBACK, 0, 0, data), LOOPBACK);
	for (uint32_t i = 0; i < LOOPBACK; i++) {
		zassert_equal(data[i], pattern(i + tag), "byte %u", i);
	}
}

/* Takes or gives bus_limit bytes on bus_ep, and has no more after that. */
static bool responder(uint8_t          slot_id,
                      enum uvb_request request,
                      uint8_t          ep,
                      uint8_t         *data,
                      size_t          *len,
                      enum uvb_reply  *reply)
{
	ARG_UNUSED(slot_id);
	if (request != UVB_REQUEST_DATA || ep != bus_ep) return false;

	if (bus_bytes >= bus_limit) {
		*reply = UVB_REPLY_NACK;
		return true;
	}
	*reply = UVB_REPLY_ACK;
	*len   = MIN(*len, bus_limit - bus_bytes);
	if (USB_EP_DIR_IS_IN(ep)) {
		for (uint32_t i = 0; i < *len; i++) {
			data[i] = pattern(bus_bytes + i);
		}
	} else {
		if (bus_packets < ARRAY_SIZE(bus_first)) bus_first[bus_packets] = data[0];
		for (uint32_t i = 0; bus_limit >= BIG && i < *len; i++) {
			if (data[i] != pattern(bus_bytes + i)) *reply = UVB_REPLY_STALL;
		}
	}
	bus_packets++;
	bus_bytes += *len;
	return true;
}

static void respond_on(uint8_t ep, uint32_t limit)
{
	bus_ep      = ep;
	bus_bytes   = 0;
	bus_packets = 0;
	bus_limit   = limit;
	fake_xhci_set_responder(responder);
}

/* Disable the host, bring it back and find the device again. */
static void restart_host(bool shutdown)
{
	zassert_ok(usbh_disable(&host));
	k_msleep(5);
	zassert_is_null(usbh_device_get_any(&host), "the host stack kept the device");
	if (shutdown) {
		zassert_ok(usbh_shutdown(&host));
		zassert_ok(usbh_init(&host));
	}
	zassert_ok(usbh_enable(&host));
	k_sleep(ENUMERATION);
	udev = usbh_device_get_any(&host);
	zassert_not_null(udev, "not enumerated again");
	zassert_ok(usbh_device_interface_set(udev, 0, 1, false));
}

/* --- Fixture ------------------------------------------------------------- */

static void *setup(void)
{
	zassert_ok(usbh_init(&host));
	zassert_ok(usbh_enable(&host));
	device = sample_usbd_setup_device(NULL);
	zassert_not_null(device);
	zassert_ok(usbd_init(device));
	zassert_ok(usbd_enable(device));
	k_sleep(ENUMERATION);
	return NULL;
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	udev = usbh_device_get_any(&host);
	zassert_not_null(udev, "no device enumerated");
	zassert_ok(usbh_device_interface_set(udev, 0, 0, false));
	zassert_ok(usbh_device_interface_set(udev, 0, 1, false));
	k_sem_reset(&completed);
	order_len = 0;
}

static void after(void *fixture)
{
	ARG_UNUSED(fixture);
	fake_xhci_set_responder(NULL);
	zassert_equal(fake_xhci_errors(), 0, "the driver broke the xHCI specification");
}

static void teardown(void *fixture)
{
	ARG_UNUSED(fixture);
	zassert_ok(usbd_disable(device));
	zassert_ok(usbd_shutdown(device));
	zassert_ok(usbh_disable(&host));
	zassert_ok(usbh_shutdown(&host));
	zassert_equal(fake_xhci_first_slot(), 0, "a slot was not released");
	zassert_equal(fake_xhci_errors(), 0);
}

ZTEST_SUITE(uhc_xhci, NULL, setup, before, after, teardown);

/* --- Tests --------------------------------------------------------------- */

ZTEST(uhc_xhci, test_enumeration)
{
	bool                       is_hs = !IS_ENABLED(CONFIG_TEST_FULL_SPEED);
	struct fake_xhci_slot_info slot  = slot_info();
	uint8_t                    config;

	zassert_equal(udev->speed, is_hs ? USB_SPEED_SPEED_HS : USB_SPEED_SPEED_FS);
	zassert_equal((slot.slot_ctx[0] >> 20) & 0xF, is_hs ? 3 : 1, "speed in the slot context");
	/* The controller chooses the address on the wire */
	zassert_not_equal(udev->addr, 0);
	zassert_not_equal(slot.usb_addr, udev->addr);
	/* A full-speed device starts with 8 until its descriptor says 64 */
	zassert_equal(slot.ep_ctx[1][1] >> 16, 64, "max packet size of EP0");
	zassert_ok(usbh_req_get_cfg(udev, &config));
	zassert_equal(config, 1);
}

ZTEST(uhc_xhci, test_ep0_packet_size_change)
{
	uint32_t *evaluated = (uint32_t *)&fake_xhci_stats()->commands[XHCI_TRB_TYPE_EVALUATE_CONTEXT];
	uint32_t  before    = *evaluated;
	uint8_t   config;

	udev->dev_desc.bMaxPacketSize0 = 32;
	zassert_ok(usbh_req_get_cfg(udev, &config));
	udev->dev_desc.bMaxPacketSize0 = 64;
	zassert_ok(usbh_req_get_cfg(udev, &config));
	/* High-speed devices always have 64 */
	zassert_equal(*evaluated - before, IS_ENABLED(CONFIG_TEST_FULL_SPEED) ? 2 : 0);
}

ZTEST(uhc_xhci, test_bulk_loopback)
{
	check_loopback(1);
	check_loopback(2);
}

ZTEST(uhc_xhci, test_transfer_over_several_trbs)
{
	uint8_t  in = find_ep(USB_EP_TYPE_BULK, true), out = find_ep(USB_EP_TYPE_BULK, false);
	uint32_t chained = fake_xhci_stats()->chained_tds;
	struct uhc_transfer *xfer;

	respond_on(out, BIG);
	transfer(out, BIG, 0, 0, NULL);
	zassert_equal(bus_bytes, BIG);

	/* 15000 bytes end in a short packet, before the last TRB */
	respond_on(in, 15000);
	xfer = submit(in, BIG, 0);
	wait_completion();
	zassert_ok(xfer->err);
	zassert_equal(xfer->buf->len, 15000, "got %u", xfer->buf->len);
	for (uint32_t i = 0; i < 15000; i++) {
		zassert_equal(xfer->buf->data[i], pattern(i), "byte %u", i);
	}
	release(xfer);
	zassert_equal(fake_xhci_stats()->chained_tds, chained + 2);

	fake_xhci_set_responder(NULL);
	check_loopback(3);
}

ZTEST(uhc_xhci, test_more_transfers_than_the_ring_holds)
{
	struct uhc_transfer *xfer[CONFIG_UHC_XHCI_EP_RING_SIZE + 8];
	uint8_t              out = find_ep(USB_EP_TYPE_BULK, false);

	respond_on(out, 0); /* let them pile up */
	for (uint32_t i = 0; i < ARRAY_SIZE(xfer); i++) {
		xfer[i] = submit(out, 8, i);
	}
	k_msleep(5);
	bus_limit = 8 * ARRAY_SIZE(xfer);
	for (uint32_t i = 0; i < ARRAY_SIZE(xfer); i++) {
		wait_completion();
	}
	for (uint32_t i = 0; i < ARRAY_SIZE(xfer); i++) {
		zassert_ok(xfer[i]->err);
		zassert_equal(order[i], i, "completed out of order");
		zassert_equal(bus_first[i], pattern(i), "sent out of order");
		release(xfer[i]);
	}
}

ZTEST(uhc_xhci, test_interrupt_endpoints)
{
	uint8_t ep[] = { find_ep(USB_EP_TYPE_INTERRUPT, false), find_ep(USB_EP_TYPE_INTERRUPT, true) };
	const struct usb_ep_descriptor *desc = udev->ep_in[USB_EP_GET_IDX(ep[1])].desc;
	uint32_t                        exponent, unit = 125;

	transfer(ep[0], 64, 0, 0, NULL);
	zassert_equal(transfer(ep[1], 64, 0, 0, NULL), 64);

	/* The context has the interval as 125 us * 2^exponent */
	exponent = (slot_info().ep_ctx[xhci_dci_for_ep(ep[1])][0] >> 16) & 0xFF;
	if (udev->speed == USB_SPEED_SPEED_HS) {
		zassert_equal(exponent, desc->bInterval - 1);
	} else {
		zassert_true(unit << exponent <= desc->bInterval * 1000U);
		zassert_true(unit << (exponent + 1) > desc->bInterval * 1000U);
	}
}

ZTEST(uhc_xhci, test_isochronous_endpoints)
{
	uint8_t  out = find_ep(USB_EP_TYPE_ISO, false), in = find_ep(USB_EP_TYPE_ISO, true);
	uint32_t before_tds = fake_xhci_stats()->isoch_tds;

	for (int i = 0; i < 4; i++) {
		struct uhc_transfer *xfer[] = { submit(out, 256, 0), submit(in, 256, 0) };

		for (int n = 0; n < 2; n++) {
			wait_completion();
		}
		for (int n = 0; n < 2; n++) {
			zassert_ok(xfer[n]->err);
			release(xfer[n]);
		}
	}
	zassert_equal(fake_xhci_stats()->isoch_tds, before_tds + 8);
}

ZTEST(uhc_xhci, test_control_stall)
{
	uint8_t config;

	zassert_equal(usbh_req_setup(udev, 0xC0, 0xEE, 0, 0, 0, NULL), -EPIPE);
	zassert_ok(usbh_req_get_cfg(udev, &config), "EP0 did not recover");
}

ZTEST(uhc_xhci, test_bulk_stall_and_clear_halt)
{
	uint8_t              in = find_ep(USB_EP_TYPE_BULK, true);
	struct uhc_transfer *xfer[2];

	zassert_ok(usbh_req_set_sfs_halt(udev, in));
	xfer[0] = submit(in, LOOPBACK, 0);
	xfer[1] = submit(in, LOOPBACK, 1);
	for (int i = 0; i < 2; i++) {
		wait_completion();
	}
	for (int i = 0; i < 2; i++) {
		zassert_equal(xfer[i]->err, -EPIPE);
		release(xfer[i]);
	}
	zassert_ok(usbh_req_clear_sfs_halt(udev, in));
	check_loopback(4);
}

ZTEST(uhc_xhci, test_cancel)
{
	uint8_t              in = find_ep(USB_EP_TYPE_BULK, true);
	struct uhc_transfer *xfer[3];

	respond_on(in, 0);
	for (int i = 0; i < 3; i++) {
		xfer[i] = submit(in, 64, i);
	}
	k_msleep(2);

	/* From the middle of the ring, then the one the controller works on */
	zassert_ok(usbh_xfer_dequeue(udev, xfer[1]));
	wait_completion();
	zassert_ok(usbh_xfer_dequeue(udev, xfer[0]));
	wait_completion();
	k_msleep(2);
	zassert_equal(order_len, 2);
	zassert_equal(order[0], 1);
	zassert_equal(order[1], 0);
	zassert_equal(xfer[0]->err, -ECONNRESET);
	zassert_equal(xfer[1]->err, -ECONNRESET);

	bus_limit = 64;
	wait_completion();
	zassert_ok(xfer[2]->err);
	zassert_equal(xfer[2]->buf->len, 64);
	zassert_equal(xfer[2]->buf->data[63], pattern(63));
	for (int i = 0; i < 3; i++) {
		release(xfer[i]);
	}
}

ZTEST(uhc_xhci, test_cancel_in_the_middle_of_a_transfer)
{
	uint8_t              in = find_ep(USB_EP_TYPE_BULK, true);
	struct uhc_transfer *xfer;

	respond_on(in, 50 * 512); /* past the first TRB, and then nothing more */
	xfer = submit(in, BIG, 0);
	k_msleep(200);
	zassert_equal(bus_bytes, bus_limit);
	zassert_ok(usbh_xfer_dequeue(udev, xfer));
	wait_completion();
	zassert_equal(xfer->err, -ECONNRESET);
	release(xfer);

	fake_xhci_set_responder(NULL);
	check_loopback(5);
}

ZTEST(uhc_xhci, test_suspend_and_resume)
{
	uint8_t              in = find_ep(USB_EP_TYPE_BULK, true);
	struct uhc_transfer *xfer;

	respond_on(in, 0);
	xfer = submit(in, 64, 0);
	k_msleep(2);
	zassert_ok(uhc_bus_suspend(host.dev));
	k_msleep(20);
	zassert_true(usbd_is_suspended(device));

	bus_limit = 64;
	k_msleep(20);
	zassert_equal(order_len, 0, "a transfer completed on a suspended bus");

	zassert_ok(uhc_bus_resume(host.dev));
	wait_completion();
	zassert_ok(xfer->err);
	release(xfer);
	zassert_false(usbd_is_suspended(device));

	fake_xhci_set_responder(NULL);
	check_loopback(6);
}

ZTEST(uhc_xhci, test_controller_that_ignores_a_command)
{
	/* The first transfer configures its endpoint */
	fake_xhci_ignore_next_command();
	transfer(find_ep(USB_EP_TYPE_BULK, false), 64, 0, -ETIMEDOUT, NULL);
	check_loopback(7);
}

static void check_hung_controller(bool ignore_halt)
{
	uint8_t              in = find_ep(USB_EP_TYPE_BULK, true);
	struct uhc_transfer *xfer[2];

	respond_on(in, 0);
	for (int i = 0; i < 2; i++) {
		xfer[i] = submit(in, 64, i);
	}
	k_msleep(2);

	/* The cancelled transfer finishes while the driver waits for Stop Endpoint */
	fake_xhci_ignore_next_command();
	if (ignore_halt) fake_xhci_ignore_halt();
	zassert_ok(usbh_xfer_dequeue(udev, xfer[0]));
	bus_limit = 64;
	wait_completion();
	zassert_equal(xfer[0]->err, -ECONNRESET, "got %d", xfer[0]->err);

	/* The other one comes back only after the controller was halted */
	wait_completion();
	zassert_equal(xfer[1]->err, -ENODEV, "got %d", xfer[1]->err);
	bus_limit = 128;
	k_msleep(20);
	zassert_equal(bus_bytes, 64, "the controller still uses the buffer");
	zassert_is_null(usbh_device_get_any(&host));
	for (int i = 0; i < 2; i++) {
		release(xfer[i]);
	}

	/* A new initialization revives it */
	fake_xhci_set_responder(NULL);
	zassert_ok(usbh_disable(&host));
	zassert_equal(usbh_enable(&host), -EIO);
	zassert_ok(usbh_shutdown(&host));
	zassert_ok(usbh_init(&host));
	zassert_ok(usbh_enable(&host));
	k_sleep(ENUMERATION);
	udev = usbh_device_get_any(&host);
	zassert_not_null(udev, "not enumerated again");
	zassert_ok(usbh_device_interface_set(udev, 0, 1, false));
	check_loopback(9);
}

ZTEST(uhc_xhci, test_controller_that_does_not_stop_an_endpoint)
{
	check_hung_controller(false);
}

ZTEST(uhc_xhci, test_controller_that_does_not_halt)
{
	check_hung_controller(true);
}

ZTEST(uhc_xhci, test_cancel_right_after_a_cancel)
{
	uint8_t              in = find_ep(USB_EP_TYPE_BULK, true);
	struct uhc_transfer *xfer[3];

	respond_on(in, 0);
	for (int i = 0; i < 3; i++) {
		xfer[i] = submit(in, 64, i);
	}
	k_msleep(2);
	/* The endpoint may not run again yet when the second one arrives */
	for (int i = 0; i < 2; i++) {
		zassert_ok(usbh_xfer_dequeue(udev, xfer[i]));
		wait_completion();
		zassert_equal(xfer[i]->err, -ECONNRESET);
	}
	bus_limit = 64;
	wait_completion();
	zassert_ok(xfer[2]->err);
	zassert_equal(xfer[2]->buf->len, 64);
	for (int i = 0; i < 3; i++) {
		release(xfer[i]);
	}
}

ZTEST(uhc_xhci, test_disable_with_a_device)
{
	uint8_t              in   = find_ep(USB_EP_TYPE_BULK, true);
	struct uhc_transfer *xfer = submit(in, 64, 0);

	/* Finish the answers that the device has ready, then leave one waiting */
	wait_completion();
	release(xfer);
	for (int i = 0; i <= CONFIG_USBH_USB_DEVICE_MAX; i++) {
		respond_on(in, 0);
		xfer = submit(in, 64, 0);
		k_msleep(2);
		restart_host(i % 2 != 0);
		wait_completion();
		zassert_equal(xfer->err, -ENODEV);
		release(xfer);
	}
	fake_xhci_set_responder(NULL);
	check_loopback(10);
}

ZTEST(uhc_xhci, test_port_that_reports_no_device)
{
	/* Without a speed from the port, the driver can only assume full speed */
	Z_TEST_SKIP_IFNDEF(CONFIG_TEST_FULL_SPEED);
	fake_xhci_hide_connection(true);
	restart_host(false);
	check_loopback(11);
	fake_xhci_hide_connection(false);
	restart_host(false);
}

ZTEST(uhc_xhci, test_port_reset_that_fails)
{
	uint32_t resets;

	zassert_ok(usbh_disable(&host));
	resets = fake_xhci_stats()->port_resets;
	fake_xhci_fail_port_resets(true);
	zassert_ok(usbh_enable(&host));
	k_sleep(K_SECONDS(2));
	fake_xhci_fail_port_resets(false);
	zassert_equal(fake_xhci_stats()->port_resets, resets + 1, "the driver keeps trying");
	restart_host(false);
}

ZTEST(uhc_xhci, test_unplug_and_plug_in_again)
{
	uint8_t              in     = find_ep(USB_EP_TYPE_BULK, true);
	uint32_t             resets = fake_xhci_stats()->port_resets;
	struct uhc_transfer *xfer;

	for (int i = 0; i < 2 * CONFIG_USBH_USB_DEVICE_MAX; i++) {
		respond_on(in, 0);
		xfer = submit(in, 64, 0);
		k_msleep(2);
		zassert_ok(usbd_disable(device));
		wait_completion();
		zassert_equal(xfer->err, -ENODEV);
		zassert_equal(uhc_ep_enqueue(host.dev, xfer), -ENODEV, "accepted without a device");
		release(xfer);
		k_msleep(20);
		zassert_is_null(usbh_device_get_any(&host));
		zassert_equal(fake_xhci_first_slot(), 0);

		fake_xhci_set_responder(NULL);
		zassert_ok(usbd_enable(device));
		k_sleep(ENUMERATION);
		udev = usbh_device_get_any(&host);
		zassert_not_null(udev, "not enumerated again");
		zassert_ok(usbh_device_interface_set(udev, 0, 1, false));
	}
	zassert_true(fake_xhci_stats()->port_resets > resets);
	check_loopback(8);
}
