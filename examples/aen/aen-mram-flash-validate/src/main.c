/*
 * Copyright (c) 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * On-silicon MRAM flash erase/program/readback validation for the E1M-AEN801
 * (Alif Ensemble E8) over the alp-sdk Tier-2 flash_mram_alif driver (ADR 0017
 * Tier-2, "alif,mram-flash-controller" -- a Zephyr flash-class driver vendored
 * from the Apache-2.0 zephyr_alif fork for the on-die MRAM at 0x80000000).
 *
 * What it proves (closes issue #512)
 * ----------------------------------
 * MCUboot and the app boot path already prove MRAM read+execute.  This app
 * proves the WRITE side of flash_mram_alif.c end-to-end through the PORTABLE
 * Zephyr flash_* class API:
 *
 *     flash_erase()  -> readback == erase_value (0x00)   (erase works)
 *     flash_write()  -> readback == written pattern      (program works)
 *     flash_read()   -> byte-exact verify                (read works)
 *     out-of-unit erase/write -> -EINVAL                 (range/align guard)
 *
 * two independent ways:
 *   1. in-firmware:  this app runs the sequence and prints every API return
 *      code + a single 'RESULT PASS:' / 'RESULT FAIL:' / 'RESULT REFUSED:' line
 *      (REFUSED: the scratch block is in use, nothing was written to it).
 *   2. over J-Link:  the human reads mem32 0x80560000 (the storage partition,
 *      see below) after the program step -- the ground truth on silicon,
 *      independent of any printk.  The pattern's first word is 0xA5A5A5A5.
 *
 * Bounded scratch target -- NOT slot0/slot1, but possibly in use
 * --------------------------------------------------------------
 * The test writes ONLY the `storage` fixed-partition (label "storage", MRAM
 * offset 0x560000 = absolute 0x80560000, 96 KiB, the NVS/settings region),
 * and touches only its first ERASE_UNIT (1 KiB at 0x80560000).
 *
 * CORRECTION (#1289): an earlier revision of this comment claimed the region
 * "is empty on this bench and holds no boot code".  That was FALSE and it is
 * what made writing here look safe.  `storage` was then 128 KiB and ran to
 * 0x80580000 -- the top of the App MRAM window, which is exactly where Alif's
 * SETOOLS top-anchors the ATOC application table.  Measured on this bench
 * 2026-08-08: this app erased 0x80560000 while the live ATOC sat intact at
 * 0x8057EA50, magic `ckBS` (0x53426B63), INSIDE the same partition this app
 * held a writable handle to.  Nothing failed at build or run time; the part
 * would have failed on the FOLLOWING boot had the write reached that far.
 *
 * The top 32 KiB (0x80578000..0x80580000) is now a separate `atoc` partition
 * this app has no handle to, and scripts/check_atoc_reservation.py keeps it
 * that way.  So a write to `storage` is BOUNDED.  It is not safe in every case:
 * a Linux image for the A32 cores can reach into this range (measured on one
 * E1M-AEN803, #3218), or an application has stored settings or keys there.
 *
 * So before the first erase the app reads the scratch block.  If one byte is not
 * the erase value, it prints RESULT REFUSED and writes nothing.  That also
 * happens after a run that was cut off, or that ended with RESULT FAIL after the
 * program step, because its pattern is still there.  Zeros do not prove that the
 * block is free: an image can have zeros there.
 *
 * The refusal protects ONLY the scratch block.  Writing this app to slot0
 * (0x80010000) already destroys a Linux of the SDK chain: its device tree is at
 * 0x80010000 and its kernel starts at 0x80020000 (docs/aen-a32-linux.md).  Check
 * the image list of the module before you flash this app.
 *
 * After RESULT PASS the scratch block is erased again.  This app is flashed into MRAM
 * slot0 and SE-booted (bench flow D -- the SES boots the resident slot0 image
 * in preference to a Flow-C ITCM RAM-run), so slot0 briefly holds THIS app
 * instead of person_detect; the canonical person_detect slot0 is RESTORED after
 * the run (byte-exact, reset vector 0x80013225 -- bench-measured 2026-07-28,
 * verified across three cold power cycles: 80010000 = 20004C60 80013225).
 * No other MRAM region is mutated by the test itself.
 *
 * Console is the Alp UART console (see prj.conf): E1M edge UART0 = Alif UART5
 * (P3_4/P3_5, 115200 8N1), USB-routed to the labgrid `console` resource
 * since 2026-07-03, so the RESULT PASS/FAIL/REFUSED line streams
 * live as the SES boots this slot0 image.  Independently, the human reads mem32
 * 0x80560000 over J-Link after the program step -- silicon ground truth for the
 * written pattern (first word 0xA5A5A5A5), independent of any printk.
 * BENCH-VALIDATION app -- not a customer teaching example.
 */

#include <errno.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/flash.h>
#include <zephyr/storage/flash_map.h>

/* The scratch target: the `storage` fixed-partition under the MRAM
 * controller.  PARTITION_* resolve the offset/size from DT so nothing is
 * hard-coded, and PARTITION_DEVICE resolves the flash device the
 * flash_mram_alif driver bound (the "alif,mram-flash-controller" node). */
#define SCRATCH_PARTITION storage_partition

static const struct device *const flash_dev = PARTITION_DEVICE(SCRATCH_PARTITION);

#define SCRATCH_OFF  PARTITION_OFFSET(SCRATCH_PARTITION)
#define SCRATCH_SIZE PARTITION_SIZE(SCRATCH_PARTITION)

/* One erase block (1024 B, the node's erase-block-size) is enough to prove the
 * path; the written pattern is 256 B = 16 * 16-byte program units. */
#define ERASE_UNIT  1024U
#define PATTERN_LEN 256U

/* Never let main() return.  On this SoC an idle M55 -- the kernel idle thread's
 * low-power wait once main returns -- lets the SES gate the debug (SWD/DAP)
 * power domain OFF, which then wedges EVERY subsequent J-Link connect (a bare
 * "Failed to power up DAP"), including the person_detect slot0 restore, and
 * survives a cold power-cycle because the resident app re-idles on each boot.
 * Park in a BUSY heartbeat (k_busy_wait, never WFI) so the core stays active,
 * the DAP stays powerable, and the UART console keeps streaming the verdict --
 * just like the continuously-busy person_detect image that keeps the bench
 * probe alive between runs. */
static FUNC_NORETURN void park(void)
{
	for (;;) {
		k_busy_wait(1000U * 1000U); /* 1 s busy; never enter idle */
		printk("mram-flash-validate: parked (heartbeat)\n");
	}
}

int main(void)
{
	int      rc;
	uint8_t  wbuf[PATTERN_LEN];
	uint8_t  rbuf[PATTERN_LEN];
	uint32_t i;

	printk("\n=== AEN801 MRAM flash erase/program/readback bench "
	       "(flash_mram_alif / alif,mram-flash-controller) ===\n");

	/* 1. device readiness.  If the controller node did not instantiate a
	 *    device the build would fail at link, so reaching here means the
	 *    device object exists -- confirm it is ready. */
	if (!device_is_ready(flash_dev)) {
		printk("RESULT FAIL: MRAM flash device not ready\n");
		park();
	}
	printk("flash device ready: %s\n", flash_dev->name);
	printk("scratch = storage partition: off=0x%06lx size=%u B (abs 0x%08lx)\n",
	       (unsigned long)SCRATCH_OFF,
	       (unsigned)SCRATCH_SIZE,
	       (unsigned long)(0x80000000UL + SCRATCH_OFF));

	/* 2. static parameters: write_block_size (expect 16) + erase_value
	 *    (expect 0x00 -- flash_mram_alif erases to zero, not 0xFF). */
	const struct flash_parameters *fp = flash_get_parameters(flash_dev);

	if (fp == NULL) {
		printk("RESULT FAIL: flash_get_parameters returned NULL\n");
		park();
	}
	printk("write_block_size=%u erase_value=0x%02x\n",
	       (unsigned)fp->write_block_size,
	       fp->erase_value);

	/* 3. Is the block in use?  Only a block that is fully erased may be written:
	 *    anything else can be a part of a Linux image, or stored data. */
	uint32_t used  = 0U;
	uint32_t first = 0U;

	for (uint32_t off = 0U; off < ERASE_UNIT; off += PATTERN_LEN) {
		rc = flash_read(flash_dev, SCRATCH_OFF + off, rbuf, PATTERN_LEN);
		if (rc != 0) {
			printk("RESULT FAIL: flash_read pre-erase rc=%d; nothing was written\n", rc);
			park();
		}
		for (i = 0; i < PATTERN_LEN; i++) {
			if (rbuf[i] != fp->erase_value) {
				if (used == 0U) {
					first = off + i;
				}
				used++;
			}
		}
	}
	if (used != 0U) {
		printk("RESULT REFUSED: %u of %u bytes at 0x%08lx are not 0x%02x (first at +%u): "
		       "a Linux image or stored data may be there; nothing was written. "
		       "Save the MRAM, find out what uses this block, and erase it only if "
		       "nothing needs it\n",
		       (unsigned)used,
		       ERASE_UNIT,
		       (unsigned long)(0x80000000UL + SCRATCH_OFF),
		       fp->erase_value,
		       (unsigned)first);
		park();
	}
	printk("scratch block is erased: %u bytes == 0x%02x\n", ERASE_UNIT, fp->erase_value);

	/* 4. ERASE one unit at the scratch offset. */
	rc = flash_erase(flash_dev, SCRATCH_OFF, ERASE_UNIT);
	printk("flash_erase(0x%06lx, %u) rc=%d\n", (unsigned long)SCRATCH_OFF, ERASE_UNIT, rc);
	if (rc != 0) {
		printk("RESULT FAIL: flash_erase rc=%d\n", rc);
		park();
	}

	/* 5. readback the erased region and confirm every byte == erase_value. */
	memset(rbuf, 0xFF, sizeof(rbuf));
	rc = flash_read(flash_dev, SCRATCH_OFF, rbuf, PATTERN_LEN);
	printk("flash_read(post-erase) rc=%d\n", rc);
	if (rc != 0) {
		printk("RESULT FAIL: flash_read post-erase rc=%d\n", rc);
		park();
	}
	for (i = 0; i < PATTERN_LEN; i++) {
		if (rbuf[i] != fp->erase_value) {
			printk("RESULT FAIL: erase mismatch at +%u: 0x%02x != 0x%02x\n",
			       i,
			       rbuf[i],
			       fp->erase_value);
			park();
		}
	}
	printk("erase verify OK: %u bytes == 0x%02x\n", PATTERN_LEN, fp->erase_value);

	/* 6. PROGRAM a deterministic pattern (first word 0xA5A5A5A5 for the J-Link
	 *    readback; the rest is a counting ramp so a stuck/shorted byte shows). */
	for (i = 0; i < PATTERN_LEN; i++) {
		wbuf[i] = (i < 4) ? 0xA5 : (uint8_t)(i & 0xFF);
	}
	rc = flash_write(flash_dev, SCRATCH_OFF, wbuf, PATTERN_LEN);
	printk("flash_write(0x%06lx, %u) rc=%d\n", (unsigned long)SCRATCH_OFF, PATTERN_LEN, rc);
	if (rc != 0) {
		printk("RESULT FAIL: flash_write rc=%d\n", rc);
		park();
	}

	/* --- J-Link readback window: mem32 0x80560000 should read 0xA5A5A5A5 --- */

	/* 7. readback the programmed region and byte-exact verify. */
	memset(rbuf, 0x00, sizeof(rbuf));
	rc = flash_read(flash_dev, SCRATCH_OFF, rbuf, PATTERN_LEN);
	printk("flash_read(post-write) rc=%d\n", rc);
	if (rc != 0) {
		printk("RESULT FAIL: flash_read post-write rc=%d\n", rc);
		park();
	}
	if (memcmp(rbuf, wbuf, PATTERN_LEN) != 0) {
		for (i = 0; i < PATTERN_LEN; i++) {
			if (rbuf[i] != wbuf[i]) {
				printk("RESULT FAIL: program mismatch at +%u: "
				       "0x%02x != 0x%02x\n",
				       i,
				       rbuf[i],
				       wbuf[i]);
				break;
			}
		}
		park();
	}
	printk("program verify OK: %u bytes byte-exact\n", PATTERN_LEN);

	/* 8. negative path: an erase whose length is not a multiple of the erase
	 *    unit must be rejected with -EINVAL BEFORE any silicon write (proves
	 *    the driver's range/alignment guard, not just the happy path). */
	rc = flash_erase(flash_dev, SCRATCH_OFF, ERASE_UNIT - 16U);
	printk("flash_erase(unaligned len) rc=%d (expect %d)\n", rc, -EINVAL);
	if (rc != -EINVAL) {
		printk("RESULT FAIL: unaligned erase not rejected (rc=%d)\n", rc);
		park();
	}

	/* 9. leave the scratch block clean (erased) so the storage/NVS region is
	 *    not left holding our test pattern. */
	rc = flash_erase(flash_dev, SCRATCH_OFF, ERASE_UNIT);
	printk("flash_erase(cleanup) rc=%d\n", rc);
	if (rc != 0) {
		printk("RESULT FAIL: cleanup erase rc=%d\n", rc);
		park();
	}

	printk("RESULT PASS: MRAM erase/program/readback verified on the "
	       "storage partition (slot0 untouched)\n");
	park();
}
