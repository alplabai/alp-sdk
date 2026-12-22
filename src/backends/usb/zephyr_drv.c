/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Portable Zephyr USBD-stack backend for the <alp/usb.h> surface.
 * Registers as silicon_ref="*" at priority 100 -- mirrors the
 * design spec Section 2 backend matrix (zephyr_drv wins on every
 * SoC unless a more specific backend registers).
 *
 * Device side: usbd_enable / usbd_disable lifecycle on top of
 * Zephyr's USB device stack (CONFIG_USB_DEVICE_STACK_NEXT), on the
 * controller labelled zephyr_udc0.  Per-class endpoint read/write
 * (CDC-ACM / MSC / HID) lands once the per-class wrappers are
 * wired.
 *
 * Host side: wired to Zephyr's usbh_* host stack behind
 * CONFIG_USB_HOST_STACK + an alif,xhci-uhc node (label zephyr_uhc0).
 * When either is absent the ops return NOSUPPORT so device-only
 * and native_sim builds are unaffected.  Live bring-up paths inside
 * the uhc_xhci_alif driver are bench-gated (TODO(aen401-bench)).
 *
 * Gated on CONFIG_ALP_SDK_USB -- when OFF the I/O ops return
 * NOSUPPORT but the registry entry still links so the dispatcher
 * picks it ahead of sw_fallback on real silicon builds.
 */

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>

#include <alp/backend.h>
#include <alp/cap_instance.h>
#include <alp/peripheral.h>
#include <alp/usb.h>

#include "alp_errno.h"
#include "alp_slot_claim.h"
#include "usb_ops.h"

#if defined(CONFIG_ALP_SDK_USB)
#include <zephyr/usb/usbd.h>
#endif

/* ------------------------------------------------------------------ */
/* Backend-owned per-handle state                                      */
/* ------------------------------------------------------------------ */

struct usb_dev_be {
	alp_usb_device_class_t cls;
	bool                   enabled;
};

#ifndef CONFIG_ALP_SDK_MAX_USB_DEV_HANDLES
#define CONFIG_ALP_SDK_MAX_USB_DEV_HANDLES 2
#endif

#if defined(CONFIG_ALP_SDK_USB)

static struct usb_dev_be _be_pool[CONFIG_ALP_SDK_MAX_USB_DEV_HANDLES];
static bool              _be_pool_in_use[CONFIG_ALP_SDK_MAX_USB_DEV_HANDLES];

static struct usb_dev_be *_be_alloc(void)
{
	for (size_t i = 0; i < ARRAY_SIZE(_be_pool); ++i) {
		/* Atomic claim (src/common/alp_slot_claim.h, issue #1115):
		 * a compare-exchange, so exactly one concurrent opener wins the
		 * slot.  in_use lives in a parallel array rather than inside the
		 * slot struct, so the winner may zero the whole slot afterwards --
		 * no offsetof form is needed here. */
		if (alp_slot_try_claim(&_be_pool_in_use[i])) {
			memset(&_be_pool[i], 0, sizeof(_be_pool[i]));
			return &_be_pool[i];
		}
	}
	return NULL;
}

static void _be_free(struct usb_dev_be *p)
{
	if (p == NULL) return;
	for (size_t i = 0; i < ARRAY_SIZE(_be_pool); ++i) {
		if (&_be_pool[i] == p) {
			alp_slot_release(&_be_pool_in_use[i]);
			return;
		}
	}
}

static alp_status_t errno_to_alp(int err)
{
	/* Delegates to the shared negative-errno baseline (issue #1638).
	 * This switch was one of 27 hand-copied copies that had drifted; the
	 * arms it carried all agreed with the baseline, so the mapping it
	 * produced for them is unchanged. */
	return alp_status_from_zephyr_errno(err);
}

/* The one USB device of the image: identity from Kconfig, classes from
 * whatever USBD_*_CLASS options the application enables. */
USBD_DEVICE_DEFINE(alp_usbd,
                   DEVICE_DT_GET(DT_NODELABEL(zephyr_udc0)),
                   CONFIG_ALP_SDK_USB_DEVICE_VID,
                   CONFIG_ALP_SDK_USB_DEVICE_PID);
USBD_DESC_LANG_DEFINE(alp_usbd_lang);
USBD_DESC_MANUFACTURER_DEFINE(alp_usbd_mfr, CONFIG_ALP_SDK_USB_DEVICE_MANUFACTURER);
USBD_DESC_PRODUCT_DEFINE(alp_usbd_product, CONFIG_ALP_SDK_USB_DEVICE_PRODUCT);
IF_ENABLED(CONFIG_HWINFO, (USBD_DESC_SERIAL_NUMBER_DEFINE(alp_usbd_serial);))

/* bMaxPower is in units of 2 mA: 100 mA, what a device may draw before the
 * host has configured it. */
#define ALP_USBD_MAX_POWER 50
USBD_CONFIGURATION_DEFINE(alp_usbd_fs_cfg, USB_SCD_SELF_POWERED, ALP_USBD_MAX_POWER, NULL);
USBD_CONFIGURATION_DEFINE(alp_usbd_hs_cfg, USB_SCD_SELF_POWERED, ALP_USBD_MAX_POWER, NULL);

static int _usbd_add_speed(enum usbd_speed speed, struct usbd_config_node *cfg)
{
	int err = usbd_add_configuration(&alp_usbd, speed, cfg);
	if (err != 0) return err;
	err = usbd_register_all_classes(&alp_usbd, speed, 1, NULL);
	if (err != 0) return err;
	/* These classes have several interfaces, so the device must announce that
	 * it uses an interface association; the others name their class in the
	 * interface.  Same list as Zephyr's sample_usbd_init.c. */
	if (IS_ENABLED(CONFIG_USBD_CDC_ACM_CLASS) || IS_ENABLED(CONFIG_USBD_CDC_ECM_CLASS) ||
	    IS_ENABLED(CONFIG_USBD_CDC_NCM_CLASS) || IS_ENABLED(CONFIG_USBD_MIDI2_CLASS) ||
	    IS_ENABLED(CONFIG_USBD_AUDIO2_CLASS) || IS_ENABLED(CONFIG_USBD_VIDEO_CLASS)) {
		return usbd_device_set_code_triple(&alp_usbd, speed, USB_BCC_MISCELLANEOUS, 0x02, 0x01);
	}
	return usbd_device_set_code_triple(&alp_usbd, speed, 0, 0, 0);
}

static int _usbd_setup(void)
{
	struct usbd_desc_node *const descs[] = { &alp_usbd_lang,
		                                     &alp_usbd_mfr,
		                                     &alp_usbd_product,
		                                     IF_ENABLED(CONFIG_HWINFO, (&alp_usbd_serial, )) };

	for (size_t i = 0; i < ARRAY_SIZE(descs); ++i) {
		int err = usbd_add_descriptor(&alp_usbd, descs[i]);
		if (err != 0) return err;
	}
	if (USBD_SUPPORTS_HIGH_SPEED && usbd_caps_speed(&alp_usbd) == USBD_SPEED_HS) {
		int err = _usbd_add_speed(USBD_SPEED_HS, &alp_usbd_hs_cfg);
		if (err != 0) return err;
	}
	int err = _usbd_add_speed(USBD_SPEED_FS, &alp_usbd_fs_cfg);
	if (err != 0) return err;
	usbd_self_powered(&alp_usbd, true);
	return usbd_init(&alp_usbd);
}

/* The setup runs once per boot.  A failure is one of the build's descriptors
 * or classes, or a controller that is not ready; a second try cannot fix it
 * and would add the descriptors twice, so the first result is kept. */
static int _usbd_setup_once(void)
{
	static K_MUTEX_DEFINE(lock);
	static bool done;
	static int  result;

	(void)k_mutex_lock(&lock, K_FOREVER);
	if (!done) {
		result = _usbd_setup();
		done   = true;
	}
	int err = result;
	(void)k_mutex_unlock(&lock);
	return err;
}
#endif /* CONFIG_ALP_SDK_USB */

/* ================================================================== */
/* Device-side ops                                                     */
/* ================================================================== */

static alp_status_t z_dev_open(const alp_usb_device_config_t *cfg,
                               alp_usb_dev_state_t           *st,
                               alp_capabilities_t            *caps_out)
{
	(void)caps_out;
	if (cfg == NULL) return ALP_ERR_INVAL;
#if defined(CONFIG_ALP_SDK_USB)
	if (cfg->device_class > ALP_USB_DEVICE_HID) return ALP_ERR_INVAL;
	/* The stack enumerates with Zephyr's compile-time descriptors; no runtime
	 * overlay of VID/PID/strings exists yet.  Refuse a request for non-default
	 * descriptors instead of returning OK and enumerating with the wrong IDs.
	 * Defaults (ALP_USB_DEVICE_CONFIG_DEFAULT): VID/PID 0, bcd 0x0100 (0 also
	 * accepted as unset), NULL strings. */
	if (cfg->vendor_id != 0u || cfg->product_id != 0u ||
	    (cfg->bcd_device != 0u && cfg->bcd_device != 0x0100u) || cfg->manufacturer != NULL ||
	    cfg->product != NULL || cfg->serial != NULL) {
		return ALP_ERR_NOSUPPORT;
	}
	struct usb_dev_be *be = _be_alloc();
	if (be == NULL) return ALP_ERR_NOMEM;
	be->cls     = cfg->device_class;
	be->enabled = false;
	st->be_data = be;
	/* enable() drives the stack with the compile-time descriptors. */
	return ALP_OK;
#else
	(void)st;
	return ALP_ERR_NOSUPPORT;
#endif
}

static alp_status_t z_dev_enable(alp_usb_dev_state_t *st)
{
#if defined(CONFIG_ALP_SDK_USB)
	struct usb_dev_be *be = (struct usb_dev_be *)st->be_data;
	if (be == NULL) return ALP_ERR_NOT_READY;
	/* be->enabled is not checked: another handle may have stopped the device. */
	int err = _usbd_setup_once();
	if (err != 0) return errno_to_alp(err);
	err = usbd_enable(&alp_usbd);
	if (err == 0 || err == -EALREADY) {
		be->enabled = true;
		return ALP_OK;
	}
	return errno_to_alp(err);
#else
	(void)st;
	return ALP_ERR_NOSUPPORT;
#endif
}

static alp_status_t z_dev_disable(alp_usb_dev_state_t *st)
{
#if defined(CONFIG_ALP_SDK_USB)
	struct usb_dev_be *be = (struct usb_dev_be *)st->be_data;
	if (be == NULL) return ALP_ERR_NOT_READY;
	if (!be->enabled) return ALP_OK;
	int err = usbd_disable(&alp_usbd);
	if (err == -EALREADY) err = 0; /* another handle has stopped the device */
	if (err == 0) be->enabled = false;
	return errno_to_alp(err);
#else
	(void)st;
	return ALP_ERR_NOSUPPORT;
#endif
}

static alp_status_t
z_dev_write(alp_usb_dev_state_t *st, const uint8_t *data, size_t len, uint32_t timeout_ms)
{
	(void)st;
	(void)data;
	(void)len;
	(void)timeout_ms;
	/* Per-class endpoint write -- CDC-ACM via uart_*; MSC via the
     * mass-storage stack; HID via hid_int_ep_write.  v0.3.x lands
     * the routing once the per-class wrappers are wired. */
	return ALP_ERR_NOSUPPORT;
}

static alp_status_t
z_dev_read(alp_usb_dev_state_t *st, uint8_t *data, size_t len, size_t *out_len, uint32_t timeout_ms)
{
	(void)st;
	(void)data;
	(void)len;
	(void)timeout_ms;
	if (out_len != NULL) *out_len = 0;
	return ALP_ERR_NOSUPPORT;
}

static void z_dev_close(alp_usb_dev_state_t *st)
{
#if defined(CONFIG_ALP_SDK_USB)
	struct usb_dev_be *be = (struct usb_dev_be *)st->be_data;
	if (be == NULL) return;
	if (be->enabled) {
		(void)usbd_disable(&alp_usbd);
		be->enabled = false;
	}
	_be_free(be);
	st->be_data = NULL;
#else
	(void)st;
#endif
}

/* ================================================================== */
/* Host-side ops                                                       */
/* ================================================================== */

/*
 * Wire the alp_usb_host_* surface to Zephyr's usbh_* host stack when
 * CONFIG_USB_HOST_STACK is set and the board carries an alif,xhci-uhc
 * node (label zephyr_uhc0 by Zephyr convention, established in the
 * board DTS or overlay).  The USBH_CONTROLLER_DEFINE macro places a
 * struct usbh_context in the usbh_context iterable section so the host
 * core can discover it.
 *
 * When either guard is absent (device-only board, native_sim, boards
 * without the Alif xHCI controller) the ops fall through to the
 * NOSUPPORT stubs below, preserving backwards compatibility.
 */
#if defined(CONFIG_USB_HOST_STACK) && DT_HAS_COMPAT_STATUS_OKAY(alif_xhci_uhc)
#include <zephyr/usb/usbh.h>

USBH_CONTROLLER_DEFINE(alp_usbh, DEVICE_DT_GET(DT_NODELABEL(zephyr_uhc0)));

static alp_status_t z_host_open(alp_usb_host_state_t *st, alp_capabilities_t *caps_out)
{
	(void)caps_out;
	if (usbh_init(&alp_usbh) != 0) {
		return ALP_ERR_IO;
	}
	st->be_data = &alp_usbh;
	return ALP_OK;
}

static alp_status_t z_host_enable(alp_usb_host_state_t *st)
{
	struct usbh_context *uhs = st->be_data;

	return (uhs != NULL && usbh_enable(uhs) == 0) ? ALP_OK : ALP_ERR_IO;
}

static alp_status_t z_host_disable(alp_usb_host_state_t *st)
{
	struct usbh_context *uhs = st->be_data;

	return (uhs != NULL && usbh_disable(uhs) == 0) ? ALP_OK : ALP_ERR_IO;
}

static void z_host_close(alp_usb_host_state_t *st)
{
	struct usbh_context *uhs = st->be_data;

	if (uhs != NULL) {
		usbh_shutdown(uhs);
		st->be_data = NULL;
	}
}

#else /* !(CONFIG_USB_HOST_STACK && DT_HAS_COMPAT_STATUS_OKAY(alif_xhci_uhc)) */

static alp_status_t z_host_open(alp_usb_host_state_t *st, alp_capabilities_t *caps_out)
{
	(void)caps_out;
	(void)st;
	/* USB host ops require CONFIG_USB_HOST_STACK and an alif,xhci-uhc
	 * node (label zephyr_uhc0) in the board DTS.  See the AEN401
	 * bring-up plan for the bench-gated activation path. */
	return ALP_ERR_NOSUPPORT;
}

static alp_status_t z_host_enable(alp_usb_host_state_t *st)
{
	(void)st;
	return ALP_ERR_NOSUPPORT;
}

static alp_status_t z_host_disable(alp_usb_host_state_t *st)
{
	(void)st;
	return ALP_ERR_NOSUPPORT;
}

static void z_host_close(alp_usb_host_state_t *st)
{
	(void)st;
}

#endif /* CONFIG_USB_HOST_STACK && DT_HAS_COMPAT_STATUS_OKAY(alif_xhci_uhc) */

/* ------------------------------------------------------------------ */
/* Registration                                                        */
/* ------------------------------------------------------------------ */

static const alp_usb_ops_t _ops = {
	.dev_open    = z_dev_open,
	.dev_enable  = z_dev_enable,
	.dev_disable = z_dev_disable,
	.dev_write   = z_dev_write,
	.dev_read    = z_dev_read,
	.dev_close   = z_dev_close,

	.host_open    = z_host_open,
	.host_enable  = z_host_enable,
	.host_disable = z_host_disable,
	.host_close   = z_host_close,
};

ALP_BACKEND_REGISTER(usb,
                     zephyr_drv,
                     {
                         .silicon_ref = "*",
                         .vendor      = "zephyr",
                         .base_caps   = 0u,
                         .priority    = 100,
                         .ops         = &_ops,
                         .probe       = NULL,
                     });
