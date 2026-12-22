/*
 * Copyright (c) 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * usb-host-storage -- open the USB host role via the portable <alp/usb.h>
 * surface and enumerate an attached USB mass-storage device on the
 * E1M-AEN401 M55-HP.
 *
 * Build:
 *   west build -b alp_e1m_aen401_m55_hp/ae402fa0e5597le0/rtss_hp \
 *       examples/peripheral-io/usb-host-storage -d /tmp/usb_host
 *
 * Bring-up status:
 *   The xHCI driver (uhc_xhci) is tested on native_sim with Zephyr's host
 *   stack and a model of the controller, not yet on silicon.  Zephyr has no
 *   mass-storage host class, so this example ends at the enumerated device.
 */
#include <stdio.h>

#include <zephyr/kernel.h>

#include <alp/usb.h>

int main(void)
{
	printf("== usb-host-storage (E1M-AEN401 M55) ==\n");

	alp_usb_host_t *host = alp_usb_host_open();
	if (host == NULL) {
		printf("alp_usb_host_open: no host backend available "
		       "(check CONFIG_USB_HOST_STACK + alif,xhci-uhc DT node)\n");
		return 1;
	}

	if (alp_usb_host_enable(host) != ALP_OK) {
		printf("alp_usb_host_enable failed\n");
		alp_usb_host_close(host);
		return 1;
	}

	printf("USB host enabled -- attach a mass-storage device\n");
	printf("(not yet verified on silicon)\n");

	/*
	 * The host stack enumerates in its own threads.  With a mass-storage
	 * class driver, this is where an application mounts the disk.
	 */
	k_sleep(K_SECONDS(2));

	alp_usb_host_disable(host);
	alp_usb_host_close(host);

	printf("USB host closed.\n");
	return 0;
}
