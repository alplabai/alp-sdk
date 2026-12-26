/*
 * Copyright (c) 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * aen-wdt-feed -- install + feed the Ensemble E4 / E8 CMSDK watchdog on the
 * E1M-AEN801/803 (M55-HE) or E1M-AEN401 (M55-HP), via the UPSTREAM Zephyr
 * wdt_cmsdk_apb driver (Tier-1, no vendoring -- "arm,cmsdk-watchdog").  Drives
 * the standard Zephyr watchdog API (wdt_install_timeout / wdt_setup / wdt_feed /
 * wdt_disable) on DT_ALIAS(alp_wdt0) = &wdog0.
 *
 * A watchdog should reset the SoC when the main loop hangs.  This hardware did not
 * on the M55-HE, and on the M55-HP it is not confirmed.  Used directly, as here,
 * the core stops in the watchdog's interrupt handler at a missed deadline
 * (alp-sdk#3273).  A product uses <alp/wdt.h> with
 * CONFIG_ALP_SDK_ALIF_SE_SOC_RESET=y, which restarts the whole chip through the
 * Secure Enclave (docs/aen-se-services.md).  This example only installs a
 * timeout, feeds it a few times, then DISABLES it -- it never lets the timeout
 * actually fire.
 *
 * PASS gate: device ready, wdt_install_timeout + wdt_setup + every wdt_feed
 * return 0, and wdt_disable returns 0 (the WDT was running and got stopped
 * cleanly).  NOTE: the exact timeout duration depends on the watchdog clock
 * rate, which is a TRM placeholder here -- the API path is what this proves.
 */

#include <stdio.h>

#include <alp/peripheral.h>
#include <zephyr/device.h>
#include <zephyr/drivers/watchdog.h>

#define WDT_NODE       DT_ALIAS(alp_wdt0)
#define WDT_TIMEOUT_MS 8000
#define FEEDS          5
#define FEED_PERIOD_MS 300

int main(void)
{
	const struct device *wdt = DEVICE_DT_GET(WDT_NODE);

	printf("[wdt] open %s (CMSDK watchdog, timeout=%u ms)\n", wdt->name, WDT_TIMEOUT_MS);
	if (!device_is_ready(wdt)) {
		printf("[wdt] RESULT FAIL: device not ready\n[wdt] done\n");
		return 0;
	}

	struct wdt_timeout_cfg cfg = {
		.window   = { .min = 0, .max = WDT_TIMEOUT_MS },
		.callback = NULL,
		.flags    = WDT_FLAG_RESET_SOC,
	};
	int ch = wdt_install_timeout(wdt, &cfg);
	printf("[wdt] wdt_install_timeout -> %d\n", ch);
	if (ch < 0) {
		printf("[wdt] RESULT FAIL: install rc=%d\n[wdt] done\n", ch);
		return 0;
	}

	/* No pause options: this driver accepts them but ignores them (#3271).
	 * The watchdog keeps counting while the CPU sleeps.  It stands still while a
	 * debugger halts the CPU through DHCSR (docs/bench/aen-wdt-expiry.md). */
	int rc = wdt_setup(wdt, 0);
	printf("[wdt] wdt_setup -> %d\n", rc);
	if (rc != 0) {
		printf("[wdt] RESULT FAIL: setup rc=%d\n[wdt] done\n", rc);
		return 0;
	}

	int fed = 0;
	for (int i = 0; i < FEEDS; i++) {
		alp_delay_ms(FEED_PERIOD_MS);
		rc = wdt_feed(wdt, ch);
		if (rc != 0) {
			printf("[wdt] wdt_feed[%d] -> %d\n", i, rc);
			break;
		}
		fed++;
		printf("[wdt] fed %d/%d\n", fed, FEEDS);
	}

	/* Stop the watchdog before main() returns: nobody feeds it after that. */
	rc = wdt_disable(wdt);
	printf("[wdt] wdt_disable -> %d\n", rc);

	bool ok = (fed == FEEDS) && (rc == 0);
	printf("[wdt] RESULT %s: %s\n",
	       ok ? "PASS" : "PARTIAL",
	       ok ? "install + setup + feed x5 + disable all clean (exact timeout pends WDT clock rate)"
	          : "WDT path incomplete (see rc above)");
	printf("[wdt] done\n");
	return 0;
}
