/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Tests for <alp/usb.h> under native_sim.  Without a USB controller: the
 * NOSUPPORT contract and every NULL-arg branch.  With device.conf and
 * device.overlay: a virtual host enumerates the device.
 */

#include <zephyr/ztest.h>

#include "alp/peripheral.h"
#include "alp/usb.h"

ZTEST_SUITE(alp_usb, NULL, NULL, NULL, NULL, NULL);

#if !defined(CONFIG_ALP_SDK_USB)
ZTEST(alp_usb, test_device_open_no_backend_returns_null)
{
	alp_usb_device_config_t cfg = { .device_class = ALP_USB_DEVICE_CDC_ACM,
		                            .vendor_id    = 0x1234,
		                            .product_id   = 0x5678 };
	alp_usb_dev_t          *d   = alp_usb_device_open(&cfg);
	zassert_is_null(d);
	zassert_equal(alp_last_error(), ALP_ERR_NOSUPPORT);
}
#else
#include <zephyr/usb/usbh.h>
#include <usbh_device.h>

USBH_CONTROLLER_DEFINE(test_usbh, DEVICE_DT_GET(DT_NODELABEL(zephyr_uhc0)));

/* The virtual host's view: true once it has configured our device.  Stopping the
 * device before that would leave the host waiting in the middle of enumeration. */
static bool host_sees_device(void)
{
	const struct usb_device *udev = usbh_device_get_any(&test_usbh);

	return udev != NULL && udev->state == USB_STATE_CONFIGURED &&
	       udev->dev_desc.idVendor == CONFIG_ALP_SDK_USB_DEVICE_VID &&
	       udev->dev_desc.idProduct == CONFIG_ALP_SDK_USB_DEVICE_PID;
}

ZTEST(alp_usb, test_device_enumerates_and_restarts)
{
	alp_usb_device_config_t cfg = ALP_USB_DEVICE_CONFIG_DEFAULT(ALP_USB_DEVICE_CDC_ACM);

	zassert_ok(usbh_init(&test_usbh));
	zassert_ok(usbh_enable(&test_usbh));

	alp_usb_dev_t *a = alp_usb_device_open(&cfg);
	alp_usb_dev_t *b = alp_usb_device_open(&cfg);
	zassert_not_null(a);
	zassert_not_null(b);
	zassert_false(host_sees_device(), "enumerated before enable");

	zassert_equal(alp_usb_device_enable(a), ALP_OK);
	zassert_true(WAIT_FOR(host_sees_device(), 2000000, k_msleep(10)));

	/* A second handle shares the one device: either one stops it, and the
	 * other can start it again. */
	zassert_equal(alp_usb_device_enable(b), ALP_OK);
	zassert_equal(alp_usb_device_disable(b), ALP_OK);
	zassert_true(WAIT_FOR(!host_sees_device(), 2000000, k_msleep(10)));
	zassert_equal(alp_usb_device_enable(a), ALP_OK);
	zassert_true(WAIT_FOR(host_sees_device(), 2000000, k_msleep(10)));
	zassert_equal(alp_usb_device_disable(a), ALP_OK);
	zassert_true(WAIT_FOR(!host_sees_device(), 2000000, k_msleep(10)));

	/* Starting again must not add the descriptors a second time. */
	zassert_equal(alp_usb_device_enable(a), ALP_OK);
	zassert_true(WAIT_FOR(host_sees_device(), 2000000, k_msleep(10)));

	alp_usb_device_close(b);
	alp_usb_device_close(a);
	zassert_true(WAIT_FOR(!host_sees_device(), 2000000, k_msleep(10)));
	zassert_ok(usbh_disable(&test_usbh));
	zassert_ok(usbh_shutdown(&test_usbh));
}
#endif /* !CONFIG_ALP_SDK_USB */

ZTEST(alp_usb, test_device_open_null_invalid)
{
	zassert_is_null(alp_usb_device_open(NULL));
	zassert_equal(alp_last_error(), ALP_ERR_INVAL);
}

ZTEST(alp_usb, test_device_lifecycle_null_handle_safe)
{
	uint8_t buf[8] = { 0 };
	size_t  got    = 999;
	zassert_equal(alp_usb_device_enable(NULL), ALP_ERR_NOT_READY);
	zassert_equal(alp_usb_device_disable(NULL), ALP_ERR_NOT_READY);
	zassert_equal(alp_usb_device_write(NULL, buf, sizeof(buf), 100), ALP_ERR_NOT_READY);
	zassert_equal(alp_usb_device_read(NULL, buf, sizeof(buf), &got, 100), ALP_ERR_NOT_READY);
	zassert_equal(got, 0);
	alp_usb_device_close(NULL);
}

ZTEST(alp_usb, test_host_open_no_backend_returns_null)
{
	alp_usb_host_t *h = alp_usb_host_open();
	zassert_is_null(h);
	zassert_equal(alp_last_error(), ALP_ERR_NOSUPPORT);
}

ZTEST(alp_usb, test_host_lifecycle_null_handle_safe)
{
	zassert_equal(alp_usb_host_enable(NULL), ALP_ERR_NOT_READY);
	zassert_equal(alp_usb_host_disable(NULL), ALP_ERR_NOT_READY);
	alp_usb_host_close(NULL);
}
