/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * v2n-display-bars -- put a known frame on the screen through the portable
 * <alp/display.h> surface.
 *
 * What this example shows
 * =======================
 *
 *   1. Opening a display on Linux is a deliberate act.  The SDK becomes the
 *      DRM master and reprograms the output, so alp_display_open() refuses
 *      unless the config says allow_modeset = true.
 *   2. Ask the display for its size.  The same program runs on a 720x1280
 *      MIPI-DSI panel and on a 1280x800 LVDS one; nothing is hard-coded.
 *   3. Draw into a buffer of your own, then hand it over with one
 *      alp_display_blit().
 *
 * The frame is eight vertical bars, left to right: white, yellow, cyan,
 * green, magenta, red, blue, black.  The order makes a wrong channel order
 * or a mirrored scan visible at a glance.
 *
 * What PASS means: KMS accepted the mode and the frame.  It does NOT mean a
 * panel shows it.  A MIPI-DSI connector can report "connected" with no panel
 * fitted (the panel is declared in the devicetree and there is no hotplug
 * detect), so only a person or a camera can confirm the glass.
 *
 * Usage:  v2n-display-bars [-t seconds]      (default hold: 20 s)
 *
 * Output (stdout) ends in one "[display] PASS ..." or "[display] FAIL ..."
 * line with a matching exit status; the HIL spec
 * tests/hil/v2m103-x-evk/v2n-display-bars.yaml looks for it.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <alp/display.h>
#include <alp/peripheral.h>

/* Long enough to walk to the panel and read the bar order. */
#define DEFAULT_HOLD_S 20u
/* One hour: a typing slip must not keep the screen for days. */
#define MAX_HOLD_S 3600u

/* ARGB8888 as a uint32 reads 0xAARRGGBB; alpha stays opaque. */
static const uint32_t BARS[] = {
	0xFFFFFFFFu, /* white */
	0xFFFFFF00u, /* yellow */
	0xFF00FFFFu, /* cyan */
	0xFF00FF00u, /* green */
	0xFFFF00FFu, /* magenta */
	0xFFFF0000u, /* red */
	0xFF0000FFu, /* blue */
	0xFF000000u, /* black */
};
#define NUM_BARS (sizeof(BARS) / sizeof(BARS[0]))

/* Parse "[-t seconds]".  Returns 0 and fills *hold_s, or -1 on anything else. */
static int parse_args(int argc, char **argv, unsigned *hold_s)
{
	*hold_s = DEFAULT_HOLD_S;
	if (argc == 1) return 0;
	if (argc != 3 || strcmp(argv[1], "-t") != 0) return -1;

	char *end = NULL;
	/* strtoul accepts "-1" and wraps it; the range check rejects that. */
	const unsigned long v = strtoul(argv[2], &end, 10);
	if (end == argv[2] || *end != '\0' || v > MAX_HOLD_S) return -1;
	*hold_s = (unsigned)v;
	return 0;
}

/* Fill a tightly packed w x h frame with the vertical bars.  Scaling x by the
 * bar count (instead of using a fixed bar width) keeps the last bar flush with
 * the right edge when the width is not a multiple of eight. */
static void draw_bars(uint32_t *px, uint32_t w, uint32_t h)
{
	for (uint32_t x = 0; x < w; ++x) {
		px[x] = BARS[(size_t)x * NUM_BARS / w];
	}
	/* Every row is the same, so copy the first one down. */
	for (uint32_t y = 1; y < h; ++y) {
		memcpy(&px[(size_t)y * w], px, (size_t)w * sizeof(*px));
	}
}

int main(int argc, char **argv)
{
	unsigned hold_s;
	if (parse_args(argc, argv, &hold_s) != 0) {
		printf("[display] FAIL usage: v2n-display-bars [-t seconds, 0..%u]\n", MAX_HOLD_S);
		return 2;
	}

	/* Display 0 is /dev/dri/card0.  allow_modeset is the opt-in that lets
	 * this program take the screen; ALP_DISPLAY_CONFIG_DEFAULT leaves it
	 * false, so it is set here by hand. */
	alp_display_config_t cfg = ALP_DISPLAY_CONFIG_DEFAULT(0);
	cfg.allow_modeset        = true;

	alp_display_t *display = alp_display_open(&cfg);
	if (display == NULL) {
		/* Typical causes: a compositor holds the display (ALP_ERR_BUSY), or
		 * no connector is connected with a mode (ALP_ERR_NOT_READY). */
		printf("[display] FAIL open returned NULL (alp_last_error=%d)\n", (int)alp_last_error());
		return 1;
	}

	int       result = 1;
	uint32_t *frame  = NULL;

	alp_display_caps_t caps = { 0 };
	alp_status_t       rc   = alp_display_get_caps(display, &caps);
	if (rc != ALP_OK) {
		printf("[display] FAIL get_caps status=%d\n", (int)rc);
		goto close_display;
	}
	printf("[display] %ux%u format=%d\n",
	       (unsigned)caps.width,
	       (unsigned)caps.height,
	       (int)caps.format);
	/* The frame below is written as ARGB8888; refuse to push it as anything
	 * else.  A zero size would make the drawing loop meaningless. */
	if (caps.format != ALP_PIXFMT_ARGB8888 || caps.width == 0u || caps.height == 0u) {
		printf("[display] FAIL unexpected format or size\n");
		goto close_display;
	}

	frame = malloc((size_t)caps.width * caps.height * sizeof(*frame));
	if (frame == NULL) {
		printf("[display] FAIL out of memory\n");
		goto close_display;
	}
	draw_bars(frame, caps.width, caps.height);

	rc = alp_display_blit(display, 0, 0, caps.width, caps.height, frame);
	if (rc != ALP_OK) {
		printf("[display] FAIL blit status=%d\n", (int)rc);
		goto close_display;
	}

	/* Now is the time to look at the panel.  Flush first so the line shows up
	 * before the wait even when stdout is a pipe. */
	printf("[display] holding the frame for %u s: white, yellow, cyan, green, "
	       "magenta, red, blue, black from left to right\n",
	       hold_s);
	fflush(stdout);
	/* sleep() returns early, with the time left, if a signal arrives. */
	for (unsigned left = hold_s; left > 0u;) {
		left = sleep(left);
	}
	result = 0;

close_display:
	/* Closing removes the framebuffer being scanned out, so the bars go away
	 * here (a text console, if the image has one, comes back). */
	alp_display_close(display);
	free(frame);
	/* Printed after close so the verdict is the last line. */
	if (result == 0) {
		printf("[display] PASS frame accepted by KMS, check the panel by eye\n");
	}
	return result;
}
