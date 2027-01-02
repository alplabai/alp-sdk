/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * can-loopback — bring up the CAN bus in loopback mode, send a
 * classic frame and a CAN-FD frame, and check that both come back
 * unchanged.
 *
 * Loopback mode is the canonical bring-up test for a CAN node:
 * the controller routes its own TX back to its own RX without
 * needing the bus to be wired or a partner on the line.  Once
 * loopback works, you've validated:
 *   - The controller is clocked and brought out of reset.
 *   - The TX path encodes frames and the RX path decodes them.
 *   - Filters / callbacks dispatch.
 * It says nothing about the pins, the transceiver, the bus wiring,
 * or whether the bit rate on the wire is right: sender and receiver
 * share one clock, so a wrong rate still matches itself.
 * CONFIG_CAN_EXAMPLE_NORMAL_MODE=y runs the same app on a real bus.
 *
 * What it prints at the end of a loopback run:
 *   [can] RESULT PASS   every frame came back with the same content
 *   [can] RESULT FAIL   a call failed, or a frame was lost or changed
 *   [can] RESULT SKIP   this build has no usable CAN controller
 *
 * Runs on both EVKs: BOARD_CAN0 (from <alp/board.h>) resolves to
 * ALP_E1M_CAN0 on E1M EVK and ALP_E1M_X_CAN0 on E1M-X EVK.
 */

#include <stdio.h>
#include <string.h>

#include <zephyr/kernel.h>

#include "alp/can.h"

/* alp_has() / ALP_HAS() -- gate on what the silicon offers, never on
 * a board name (#ifdef CONFIG_BOARD_* forks don't port to new SoMs). */
#include "alp/cap.h"

/* BOARD_CAN0 is the portable alias from <alp/board.h>
 * (ALP_E1M_CAN0 on E1M EVK; ALP_E1M_X_CAN0 on E1M-X EVK). */
#include "alp/board.h"
#include "alp/peripheral.h"

/* 500 kbps is the most common automotive default; bump to 1 Mbps for
 * industrial buses or down to 125 kbps for long cable runs.  Every node
 * on one bus must use the same rates. */
#define NOMINAL_HZ 500000u

/* CAN-FD sends the arbitration phase at NOMINAL_HZ and then, for a frame
 * with the bit-rate switch (BRS) flag, the payload at this faster rate. */
#define DATA_HZ 2000000u

#define SEND_TIMEOUT_MS 100 /* wait for a free TX mailbox */
#define SEND_DONE_MS    300 /* wait for the whole send, mailbox wait included */
#define RX_TIMEOUT_MS   200 /* far longer than one frame takes at 500 kbps */

/* Received frames travel from the callback to main() through this queue. */
K_MSGQ_DEFINE(rx_queue, sizeof(alp_can_frame_t), 8, 4);

/* Frames that arrived while rx_queue was full. */
static atomic_t rx_dropped;

/* Receive callback.  The context depends on the CAN driver: a thread on
 * native_sim, an interrupt on the E1M-AEN modules.  So do as little as
 * possible and never block.  The frame belongs to the SDK and is reused
 * after the callback returns; k_msgq_put() copies it. */
static void on_rx(const alp_can_frame_t *f, void *user)
{
	(void)user;
	if (k_msgq_put(&rx_queue, f, K_NO_WAIT) != 0) {
		atomic_inc(&rx_dropped);
	}
}

static void print_rx(const alp_can_frame_t *f)
{
	/* The driver decodes the length field for us: payload_len is bytes, not
	 * the 4-bit code on the wire.  A frame may carry fewer than 4 bytes;
	 * the SDK leaves the rest of data[] at zero. */
	printf("[can] rx id=0x%03x len=%u fd=%d brs=%d data[0..3]=%02x %02x %02x %02x\n",
	       (unsigned int)f->id,
	       (unsigned int)f->payload_len,
	       (int)f->fd,
	       (int)f->brs,
	       f->data[0],
	       f->data[1],
	       f->data[2],
	       f->data[3]);
}

/* Send watchdog.  The timeout argument of alp_can_send() covers only the wait
 * for a free TX mailbox.  On the Zephyr backend the call then blocks until the
 * controller has finished the frame, with no limit.  A frame that never
 * finishes (a controller without its clock, or a bus where no node
 * acknowledges) would hang the app without a word.  Stopping the bus from
 * another thread discards the frame and makes alp_can_send() return. */
static alp_can_t         *watched_bus;
static atomic_t           watchdog_fired;
static struct k_work_sync watchdog_sync;

static void send_watchdog(struct k_work *work)
{
	(void)work;
	atomic_set(&watchdog_fired, 1);
	(void)alp_can_stop(watched_bus);
}
static K_WORK_DELAYABLE_DEFINE(watchdog_work, send_watchdog);

/* ALP_OK means the controller has finished sending the frame.  On a real bus
 * that needs an acknowledge, so at least one other node has seen it.  In
 * internal loopback no other node is involved. */
static alp_status_t send_frame(alp_can_t *bus, const alp_can_frame_t *tx)
{
	watched_bus = bus;
	atomic_set(&watchdog_fired, 0);
	(void)k_work_schedule(&watchdog_work, K_MSEC(SEND_DONE_MS));

	alp_status_t s = alp_can_send(bus, tx, SEND_TIMEOUT_MS);

	/* The _sync variant also waits for a watchdog that is already running,
	 * so the flag and the bus state are settled after this line. */
	(void)k_work_cancel_delayable_sync(&watchdog_work, &watchdog_sync);
	printf("[can] send id=0x%03x -> %d\n", (unsigned int)tx->id, (int)s);

	if (atomic_get(&watchdog_fired) != 0) {
		if (s != ALP_OK) {
			printf("[can] send did not finish within %d ms\n", SEND_DONE_MS);
		}
		/* The watchdog stopped the bus; the next frame needs it again. */
		printf("[can] restart -> %d\n", (int)alp_can_start(bus));
	}
	return s;
}

/* Compare field by field: memcmp() on the whole struct would also compare
 * padding and the unused tail of data[]. */
static bool frames_equal(const alp_can_frame_t *a, const alp_can_frame_t *b)
{
	return a->id == b->id && a->ext_id == b->ext_id && a->rtr == b->rtr && a->fd == b->fd &&
	       a->brs == b->brs && a->payload_len == b->payload_len &&
	       memcmp(a->data, b->data, a->payload_len) == 0;
}

/* Send one frame and expect exactly that frame back. */
static bool loopback_one(alp_can_t *bus, const char *name, const alp_can_frame_t *tx)
{
	alp_can_frame_t rx;

	if (send_frame(bus, tx) != ALP_OK) {
		printf("[can] %s: send failed\n", name);
		return false;
	}
	if (k_msgq_get(&rx_queue, &rx, K_MSEC(RX_TIMEOUT_MS)) != 0) {
		printf("[can] %s: no frame received within %d ms\n", name, RX_TIMEOUT_MS);
		return false;
	}
	print_rx(&rx);
	if (!frames_equal(tx, &rx)) {
		printf("[can] %s: received frame differs from the sent one\n", name);
		return false;
	}
	printf("[can] %s: match\n", name);
	return true;
}

static bool run_loopback(alp_can_t *bus, bool use_fd)
{
	/* One classic-CAN frame: 11-bit ID 0x123, 8 byte payload, the
	 * classic maximum.  A handle opened for CAN-FD can send these too. */
	const alp_can_frame_t classic = {
		.id          = 0x123,
		.payload_len = 8,
		.data        = { 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08 },
	};
	bool ok = loopback_one(bus, "classic", &classic);

	if (!use_fd) {
		printf("[can] fd: not in this build -- classic frame only\n");
		return ok;
	}

	/* One CAN-FD frame: 64 bytes, the FD maximum, with the bit-rate
	 * switch.  Every byte differs, so a shifted or repeated word shows. */
	alp_can_frame_t fd = {
		.id          = 0x124,
		.fd          = true,
		.brs         = true,
		.payload_len = ALP_CAN_MAX_PAYLOAD_BYTES_FD,
	};
	for (size_t i = 0; i < sizeof(fd.data); i++) {
		fd.data[i] = (uint8_t)(0xA0u + i);
	}
	return loopback_one(bus, "fd", &fd) && ok;
}

/* Real bus: a node does not receive its own frames, so there is nothing to
 * compare.  Send once per second and count what the other nodes send. */
static void run_normal(alp_can_t *bus, bool use_fd)
{
	unsigned int sent = 0;
	unsigned int rx   = 0;

	for (int sec = 0; sec < CONFIG_CAN_EXAMPLE_NORMAL_SECONDS; sec++) {
		alp_can_frame_t tx = {
			.id          = 0x123,
			.fd          = use_fd,
			.brs         = use_fd,
			.payload_len = 8,
			.data        = { (uint8_t)sec },
		};
		alp_can_frame_t f;
		k_timepoint_t   end = sys_timepoint_calc(K_SECONDS(1));

		/* With no other node to acknowledge it, the controller keeps
		 * repeating the frame until the watchdog stops the bus.  So
		 * "sent" counts only frames that some node acknowledged. */
		if (send_frame(bus, &tx) == ALP_OK) {
			sent++;
		}
		while (k_msgq_get(&rx_queue, &f, sys_timepoint_timeout(end)) == 0) {
			print_rx(&f);
			rx++;
		}
	}
	/* Deliberately no PASS or FAIL: only you know what the other node sent. */
	printf("[can] normal mode: sent=%u rx=%u dropped=%d (no verdict)\n",
	       sent,
	       rx,
	       (int)atomic_get(&rx_dropped));
}

int main(void)
{
	/* Bring up the SDK runtime before anything else -- thin today,
	 * but future backends rely on it (see <alp/peripheral.h>). */
	(void)alp_init();

	/* Capability gate: skip cleanly on CAN-less silicon.  On a SoC
	 * with no CAN controller (e.g. an NPU-only part) this prints a
	 * diagnostic instead of a confusing open() failure. */
	if (!alp_has(ALP_CAP_ID_HW_CAN)) {
		printf("[can] no CAN controller on this SoC (%s) -- skipping\n", ALP_SOC_REF_STR);
		printf("[can] RESULT SKIP\n");
		printf("[can] done\n");
		return 0;
	}

	/* CAN-FD needs both: a controller that can do it, and a build with the
	 * driver's FD code (CONFIG_CAN_FD_MODE=y, see boards/).  Without either
	 * one the example still runs its classic frame. */
	const bool use_fd   = IS_ENABLED(CONFIG_CAN_FD_MODE) && alp_has(ALP_CAP_ID_HW_CAN_FD);
	const bool loopback = !IS_ENABLED(CONFIG_CAN_EXAMPLE_NORMAL_MODE);

	printf("[can] open BOARD_CAN0 @ 500 kbps %s\n", loopback ? "loopback" : "normal mode");
	printf("[can] CAN-FD: %s\n", use_fd ? "on, data phase 2000 kbps" : "off");

	alp_can_t *bus = alp_can_open(&(alp_can_config_t){
	    .bus_id             = BOARD_CAN0,
	    .bitrate_nominal_hz = NOMINAL_HZ,
	    /* CLASSIC mode = ISO 11898-1, ≤ 8 byte payload; FD mode adds
	     * ≤ 64 byte payloads and needs the data-phase rate as well. */
	    .bitrate_data_hz = use_fd ? DATA_HZ : 0u,
	    .mode            = use_fd ? ALP_CAN_MODE_FD : ALP_CAN_MODE_CLASSIC,
	    /* true = off the wire, self-test only. */
	    .loopback = loopback,
	});
	if (bus == NULL) {
		alp_status_t err = alp_last_error();

		printf("[can] open failed: alp_last_error=%d\n", (int)err);
		/* NOT_READY: the board's devicetree has no alp-can0 alias, or that
		 * controller did not come up.  Nothing was tested, so this is a
		 * skip.  Any other error (e.g. a refused bit rate) is a failure. */
		printf("[can] RESULT %s\n",
		       (err == ALP_ERR_NOT_READY || err == ALP_ERR_NOT_PRESENT_ON_THIS_SOC) ? "SKIP"
		                                                                            : "FAIL");
		printf("[can] done\n");
		return 0;
	}

	/* Install a permissive filter (mask=0 matches every 11-bit ID).
	 * Real apps use mask/id pairs to filter to specific node
	 * groups -- e.g. (id=0x100, mask=0xF80) accepts 0x100..0x17F. */
	alp_can_filter_t filt      = { .id = 0, .mask = 0, .ext_id = false };
	int32_t          fid       = -1; /* opaque id for alp_can_remove_filter() */
	alp_status_t     filter_rc = alp_can_add_filter(bus, &filt, on_rx, NULL, &fid);
	printf("[can] add_filter -> status=%d fid=%d\n", (int)filter_rc, (int)fid);

	if (!loopback && filter_rc == ALP_OK) {
		/* Other nodes may use 29-bit IDs; those need their own filter. */
		filt.ext_id = true;
		filter_rc   = alp_can_add_filter(bus, &filt, on_rx, NULL, &fid);
		printf("[can] add_filter (29-bit) -> status=%d fid=%d\n", (int)filter_rc, (int)fid);
	}

	/* Move the controller from "configured" to "started" -- this is
	 * when frames actually start flowing.  Filter must be installed
	 * before start() to avoid losing the first frame. */
	alp_status_t start_rc = alp_can_start(bus);
	printf("[can] start -> %d\n", (int)start_rc);

	if (filter_rc != ALP_OK || start_rc != ALP_OK) {
		printf("[can] RESULT FAIL\n");
	} else if (loopback) {
		printf("[can] RESULT %s\n", run_loopback(bus, use_fd) ? "PASS" : "FAIL");
	} else {
		run_normal(bus, use_fd);
	}

	/* Tear down: stop first (halts TX and RX), then close (releases
	 * the handle and its filters). */
	(void)alp_can_stop(bus);
	alp_can_close(bus);
	printf("[can] done\n");
	return 0;
}
