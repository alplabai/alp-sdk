/*
 * Copyright (c) 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Board test of docs/persistent-psa-keys.md on an E1M-AEN module (#3218): does
 * a persistent PSA key survive a reset, with Zephyr's own options only?
 *
 * One step per start of the program:
 *
 *   1  creates a persistent HMAC key, uses it and saves the MAC of a message
 *   2  finds the key, and the saved MAC verifies with it
 *   3  the same check again, then deletes the key and erases the partition
 *
 * A key, or a part of it, is never printed.
 *
 * The program writes only the 96 KiB test partition of its overlay.  Before the
 * first write it checks that the partition is erased, or that it is exactly as
 * the step before left it.  Otherwise it writes nothing and stops.  The check
 * runs before the settings subsystem starts, because that one writes on its own.
 *
 * One exception: if the record says that the start before did not end, the
 * program erases the whole partition and does not check the other 95 KiB.  So
 * after an interrupted run, start this program again before you write any other
 * image.
 *
 * Steps and expected output: docs/bench/aen-persistent-psa-keys.md.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <psa/crypto.h>

#include <zephyr/devicetree.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/psa/key_ids.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/crc.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/util.h>

#define PART_SIZE   (96u * 1024u)
#define SECTOR_SIZE 1024u
#define STORE_SIZE  (CONFIG_SETTINGS_ZMS_SECTOR_COUNT * SECTOR_SIZE)
#define RECORD_OFF  STORE_SIZE /* the last sector: the record of this program */

#define PART_ID PARTITION_ID(storage_partition)

BUILD_ASSERT(STORE_SIZE + SECTOR_SIZE == PART_SIZE, "the store and the record fill the partition");
BUILD_ASSERT(!DT_HAS_CHOSEN(zephyr_settings_partition), "settings must use storage_partition");
BUILD_ASSERT(!IS_ENABLED(CONFIG_SETTINGS_ZMS_FORCE_MOUNT), "a failed mount must not wipe");

#if defined(CONFIG_SOC_FAMILY_ENSEMBLE)
/* The conditions that make this program safe beside Linux in the same MRAM. */
#define PART_ADDR 0x80300000u
#define PART_OFF  0x300000u

BUILD_ASSERT(DT_FIXED_PARTITION_ADDR(DT_NODELABEL(storage_partition)) == PART_ADDR,
             "the test partition must start at 0x80300000");
BUILD_ASSERT(DT_REG_SIZE(DT_NODELABEL(storage_partition)) == PART_SIZE,
             "the test partition must have 96 KiB");
BUILD_ASSERT(DT_SAME_NODE(DT_CHOSEN(zephyr_flash), DT_NODELABEL(itcm)), "code must be in ITCM");
BUILD_ASSERT(DT_SAME_NODE(DT_CHOSEN(zephyr_sram), DT_NODELABEL(dtcm)), "data must be in DTCM");
/* With these, mpu_regions_e8.c maps only storage_partition as writable MRAM. */
BUILD_ASSERT(IS_ENABLED(CONFIG_ARM_MPU) && IS_ENABLED(CONFIG_CPU_HAS_CUSTOM_FIXED_SOC_MPU_REGIONS),
             "the MPU must protect the rest of the MRAM");
BUILD_ASSERT(!IS_ENABLED(CONFIG_MPU_ALLOW_FLASH_WRITE) && !IS_ENABLED(CONFIG_BOOTLOADER_MCUBOOT),
             "these options make more of the MRAM writable");
BUILD_ASSERT(!IS_ENABLED(CONFIG_ALP_SDK_SOM_POWER), "the SoM power layer sets pads at boot");
BUILD_ASSERT(!IS_ENABLED(CONFIG_SERIAL), "Linux uses UART5");
BUILD_ASSERT(!IS_ENABLED(CONFIG_WATCHDOG), "no watchdog beside Linux");
#else
#define PART_OFF DT_REG_ADDR(DT_NODELABEL(storage_partition))
#endif

/* ---- The record in the last sector ---- */

#define RECORD_MAGIC "alp-sdk 3218 v1" /* 16 bytes with the terminator */
#define MAC_SIZE     32u

#define STATE_RUNNING 1u /* the step has started; the store may be half-written */
#define STATE_DONE    2u /* the step has passed; store_crc is valid */

struct record {
	char     magic[16];
	uint32_t step;
	uint32_t state;
	uint32_t store_crc;
	uint8_t  mac[MAC_SIZE];
	uint32_t crc; /* of all fields above */
};

BUILD_ASSERT(sizeof(struct record) == 64u, "the MRAM is written in words of 16 bytes");

static const struct flash_area *part;
static struct record            rec;
static uint8_t                  buf[SECTOR_SIZE];

/* A busy loop: the debug port of an idle core can switch off. */
static FUNC_NORETURN void park(void)
{
	for (;;) {
		k_busy_wait(100000);
	}
}

/* Reads `len` bytes from `off`.  Counts those that are not 0 and gives their CRC. */
static bool scan(uint32_t off, uint32_t len, uint32_t *used, uint32_t *crc)
{
	*used = 0u;
	*crc  = 0u;
	for (uint32_t done = 0u; done < len; done += SECTOR_SIZE) {
		if (flash_area_read(part, off + done, buf, SECTOR_SIZE) != 0) return false;
		for (uint32_t i = 0u; i < SECTOR_SIZE; ++i) {
			if (buf[i] != 0u) ++*used;
		}
		*crc = crc32_ieee_update(*crc, buf, SECTOR_SIZE);
	}
	return true;
}

static bool record_write(uint32_t step, uint32_t state, uint32_t store_crc)
{
	struct record back;

	memcpy(rec.magic, RECORD_MAGIC, sizeof(rec.magic));
	rec.step      = step;
	rec.state     = state;
	rec.store_crc = store_crc;
	rec.crc       = crc32_ieee((const uint8_t *)&rec, offsetof(struct record, crc));

	/* The MRAM needs no erase before a write. */
	return flash_area_write(part, RECORD_OFF, &rec, sizeof(rec)) == 0 &&
	       flash_area_read(part, RECORD_OFF, &back, sizeof(back)) == 0 &&
	       memcmp(&back, &rec, sizeof(rec)) == 0;
}

/* Reads the record.  True if this program wrote it. */
static bool record_read(void)
{
	if (flash_area_read(part, RECORD_OFF, buf, SECTOR_SIZE) != 0) return false;
	memcpy(&rec, buf, sizeof(rec));
	for (uint32_t i = sizeof(rec); i < SECTOR_SIZE; ++i) {
		if (buf[i] != 0u) return false;
	}
	return memcmp(rec.magic, RECORD_MAGIC, sizeof(rec.magic)) == 0 &&
	       rec.crc == crc32_ieee((const uint8_t *)&rec, offsetof(struct record, crc)) &&
	       rec.step >= 1u && rec.step <= 3u &&
	       (rec.state == STATE_RUNNING || rec.state == STATE_DONE);
}

/* Puts the partition back as step 1 found it: all bytes 0. */
static bool partition_erase(void)
{
	uint32_t used;
	uint32_t crc;

	return flash_area_erase(part, 0, PART_SIZE) == 0 && scan(0u, PART_SIZE, &used, &crc) &&
	       used == 0u;
}

/* ---- Before the first write ---- */

/* Does the flash map give exactly the test partition, on the right device? */
static bool range_is_right(void)
{
	if (flash_area_open(PART_ID, &part) != 0) return false;
	printk("partition: offset 0x%lx, %lu bytes, on %s\n",
	       (unsigned long)part->fa_off,
	       (unsigned long)part->fa_size,
	       part->fa_dev->name);
	return part->fa_off == PART_OFF && part->fa_size == PART_SIZE &&
	       part->fa_dev == PARTITION_DEVICE(storage_partition) && device_is_ready(part->fa_dev);
}

static FUNC_NORETURN void refuse(const char *why)
{
	printk("RESULT REFUSED: %s; nothing was written\n", why);
	park();
}

static int guard(void)
{
	uint32_t used;
	uint32_t crc;
	uint32_t step = 1u;

	printk("aen_persistent_psa_keys (#3218)\n");
	if (!range_is_right()) refuse("wrong partition");
	if (!scan(0u, PART_SIZE, &used, &crc)) refuse("the partition cannot be read");

	if (used != 0u) {
		if (!record_read()) refuse("the partition holds data of something else");
		/* The store of a step that did not end has no known content, so only the
		 * record shows that the partition is ours.  All 96 KiB are erased. */
		if (rec.state == STATE_RUNNING) {
			printk("step %u did not end; erasing the test partition\n", rec.step);
			printk("RESULT INTERRUPTED, partition %s\n",
			       partition_erase() ? "erased" : "NOT erased");
			park();
		}
		if (!scan(0u, STORE_SIZE, &used, &crc)) refuse("the partition cannot be read");
		if (crc != rec.store_crc) refuse("the store has changed since the last step");
		if (rec.step == 3u) refuse("step 3 is done but the partition is not erased");
		step = rec.step + 1u;
	}
	printk("step %u of 3\n", step);
	if (!record_write(step, STATE_RUNNING, 0u)) {
		printk("RESULT FAIL: the record cannot be written\n");
		park();
	}
	return 0;
}

/* Ahead of the settings subsystem, which writes when it mounts the partition. */
BUILD_ASSERT(CONFIG_SECURE_STORAGE_INIT_PRIORITY > 0, "guard() must run first");
SYS_INIT(guard, APPLICATION, 0);

/* ---- The steps ---- */

#define KEY_ID  ZEPHYR_PSA_APPLICATION_KEY_ID_RANGE_BEGIN
#define KEY_ALG PSA_ALG_HMAC(PSA_ALG_SHA_256)

static const uint8_t message[] = "persistent PSA key test";

/* Prints one line and clears *ok if the condition is false. */
static void check(bool *ok, bool good, const char *what)
{
	printk("  %s: %s\n", good ? "ok  " : "FAIL", what);
	if (!good) *ok = false;
}

static void check_psa(bool *ok, psa_status_t got, psa_status_t want, const char *what)
{
	printk("  %s: %s: %d (want %d)\n", got == want ? "ok  " : "FAIL", what, (int)got, (int)want);
	if (got != want) *ok = false;
}

static psa_status_t key_lookup(psa_key_lifetime_t *lifetime)
{
	psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
	const psa_status_t   rc   = psa_get_key_attributes(KEY_ID, &attr);

	*lifetime = psa_get_key_lifetime(&attr);
	psa_reset_key_attributes(&attr);
	return rc;
}

static psa_status_t key_create(void)
{
	psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
	psa_key_id_t         id;

	psa_set_key_lifetime(&attr, PSA_KEY_LIFETIME_PERSISTENT);
	psa_set_key_id(&attr, KEY_ID);
	psa_set_key_type(&attr, PSA_KEY_TYPE_HMAC);
	psa_set_key_bits(&attr, 256);
	psa_set_key_algorithm(&attr, KEY_ALG);
	psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_SIGN_MESSAGE | PSA_KEY_USAGE_VERIFY_MESSAGE);
	return psa_generate_key(&attr, &id);
}

static psa_status_t mac_verify(const uint8_t *mac)
{
	return psa_mac_verify(KEY_ID, KEY_ALG, message, sizeof(message), mac, MAC_SIZE);
}

static bool step_create(void)
{
	psa_key_lifetime_t lifetime;
	size_t             len = 0u;
	bool               ok  = true;

	check_psa(&ok, key_lookup(&lifetime), PSA_ERROR_INVALID_HANDLE, "there is no key yet");
	if (!ok) return false;
	check_psa(&ok, key_create(), PSA_SUCCESS, "create the key");
	if (!ok) return false;
	check_psa(
	    &ok,
	    psa_mac_compute(KEY_ID, KEY_ALG, message, sizeof(message), rec.mac, sizeof(rec.mac), &len),
	    PSA_SUCCESS,
	    "make a MAC with it");
	check(&ok, len == MAC_SIZE, "the MAC has 32 bytes");
	/* Drops the copy in RAM, so the next call reads the key from the flash. */
	check_psa(&ok, psa_purge_key(KEY_ID), PSA_SUCCESS, "drop the copy in RAM");
	check_psa(&ok, mac_verify(rec.mac), PSA_SUCCESS, "the key from the flash verifies the MAC");
	return ok;
}

/* This start of the program has not created a key.  If the MAC of step 1
 * verifies, the key in the flash is the one of step 1. */
static bool step_find(void)
{
	psa_key_lifetime_t lifetime;
	uint8_t            wrong[MAC_SIZE];
	bool               ok = true;

	check_psa(&ok, key_lookup(&lifetime), PSA_SUCCESS, "the key is there");
	check(&ok, lifetime == PSA_KEY_LIFETIME_PERSISTENT, "it is a persistent key");
	check_psa(&ok, mac_verify(rec.mac), PSA_SUCCESS, "it verifies the MAC of step 1");
	memcpy(wrong, rec.mac, sizeof(wrong));
	wrong[0] ^= 1u;
	check_psa(&ok, mac_verify(wrong), PSA_ERROR_INVALID_SIGNATURE, "a wrong MAC is refused");
	return ok;
}

static bool step_delete(void)
{
	psa_key_lifetime_t lifetime;
	uint32_t           before = 0u;
	uint32_t           after  = 0u;
	uint32_t           crc;
	bool               ok = step_find();

	check(&ok, scan(0u, STORE_SIZE, &before, &crc), "read the store");
	check_psa(&ok, psa_destroy_key(KEY_ID), PSA_SUCCESS, "delete the key");
	check_psa(&ok, key_lookup(&lifetime), PSA_ERROR_INVALID_HANDLE, "the key is gone");
	check_psa(&ok, mac_verify(rec.mac), PSA_ERROR_INVALID_HANDLE, "it cannot be used any more");
	check(&ok, scan(0u, STORE_SIZE, &after, &crc), "read the store");
	/* For the guide: deleting a key does not remove its old bytes. */
	printk("  bytes in use: %u before the delete, %u after\n", before, after);
	return ok;
}

int main(void)
{
	const uint32_t step = rec.step;
	uint32_t       used = 0u;
	uint32_t       crc  = 0u;
	bool           ok   = false;

	switch (step) {
	case 1u:
		ok = step_create();
		break;
	case 2u:
		ok = step_find();
		break;
	case 3u:
		ok = step_delete();
		break;
	default:
		break;
	}

	if (ok && step < 3u) {
		check(&ok, scan(0u, STORE_SIZE, &used, &crc), "read the store");
		printk("  bytes in use: %u\n", used);
		check(&ok, record_write(step, STATE_DONE, crc), "save the record");
		if (ok) {
			printk("RESULT step %u of 3 PASS\n", step);
			park();
		}
	}
	/* The end of the test, or a failure: leave the partition as step 1 found it. */
	const bool erased = partition_erase();

	printk("RESULT step %u of 3 %s, partition %s\n",
	       step,
	       (ok && erased) ? "PASS" : "FAIL",
	       erased ? "erased" : "NOT erased");
	park();
}
