/*
 * Copyright (c) 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * alp-sdk#3273: the reset-cause driver of the E1M-AEN must not change how secure
 * storage encrypts its entries.
 *
 * Secure storage switches CONFIG_HWINFO on by itself, so the driver is in the image
 * without the application asking for it. Zephyr takes HWINFO_HAS_DRIVER for "there
 * is a device id" and then derives the keys from it. This driver has no device id:
 * every psa_its_set() would fail, and entries of an older build could not be read.
 *
 * Build-only: a wrong configuration fails the build.
 */
#include <psa/internal_trusted_storage.h>

#include <zephyr/sys/util.h>
#include <zephyr/toolchain.h>

BUILD_ASSERT(IS_ENABLED(CONFIG_HWINFO_ALIF_ENSEMBLE),
             "the driver is not in this build, so the build checks nothing");
BUILD_ASSERT(!IS_ENABLED(CONFIG_HWINFO_HAS_DRIVER),
             "HWINFO_ALIF_ENSEMBLE must not select HWINFO_HAS_DRIVER: it has no device id");
BUILD_ASSERT(IS_ENABLED(CONFIG_SECURE_STORAGE_ITS_TRANSFORM_AEAD_KEY_PROVIDER_ENTRY_UID_HASH),
             "the key provider of secure storage has changed");

int main(void)
{
	static const uint8_t value = 1U;

	return (int)psa_its_set(1U, sizeof(value), &value, PSA_STORAGE_FLAG_NONE);
}
