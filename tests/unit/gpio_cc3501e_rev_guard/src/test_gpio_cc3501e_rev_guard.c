/* SPDX-License-Identifier: Apache-2.0
 *
 * Regression tests for issue #2144: the CC3501E GPIO proxy must refuse a
 * REVISION-DEPENDENT E1M pin (IO8/IO10/IO21) PER PIN, failing CLOSED,
 * instead of the old all-or-nothing hw_rev guard (#1859) that dropped
 * every proxied pin -- including revision-INDEPENDENT ones -- on a
 * mismatch, and stayed silent (fail-open) when the identity manifest
 * could not be read at all.
 *
 * This file covers cc3501e_proxy_select_rev_table(), the pure decision
 * src/backends/gpio/cc3501e_proxy.c splits out of alp_gpio_cc3501e_attach() so
 * it is testable without an EEPROM.  Driven both with hand-crafted
 * alp_status_t/alp_hw_info_t inputs AND with alp_hw_info_eeprom_t buffers
 * routed through the real alp_hw_info_classify_manifest() and
 * alp_hw_info_crc32().  test_gpio_cc3501e_rev_routes.c covers attach(),
 * alp_gpio_open() and the pins that are really driven.
 *
 * Backends visible on this test build:
 *   cc3501e_proxy (priority 200, "*" wildcard -- wins the selector)
 *   zephyr_drv     (priority 100, "*" wildcard, reached via delegation)
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <alp/backend.h>
#include <alp/hw_info.h>
#include <alp/peripheral.h>
#include <alp/soc_caps.h>

#include "cc3501e_proxy_internal.h"
#include "hw_info_manifest.h" /* alp_hw_info_crc32(), alp_hw_info_classify_manifest() */

ZTEST_SUITE(alp_gpio_cc3501e_rev_guard, NULL, NULL, NULL, NULL, NULL);

static alp_hw_info_t make_info(const char *hw_rev)
{
	alp_hw_info_t info;

	memset(&info, 0, sizeof(info));
	if (hw_rev != NULL) {
		memcpy(info.som_hw_rev, hw_rev, MIN(strlen(hw_rev), sizeof(info.som_hw_rev) - 1u));
	}
	return info;
}

/* ------------------------------------------------------------------ */
/* cc3501e_proxy_select_rev_table(): the pure decision.                 */
/* ------------------------------------------------------------------ */

static const cc3501e_rev_table_t *select_table(alp_status_t rc, const alp_hw_info_t *info)
{
	return cc3501e_proxy_select_rev_table(rc, info, CONFIG_ALP_SDK_SOM_HW_REV);
}

static void expect_table(const cc3501e_rev_table_t *t, const char *hw_rev)
{
	zassert_not_null(t);
	zassert_equal(strcmp(t->som_hw_rev, hw_rev), 0, "got \"%s\"", t->som_hw_rev);
}

ZTEST(alp_gpio_cc3501e_rev_guard, test_module_decides_not_the_build)
{
	static const char *const revs[] = { "2626-r1", "2626-r2" };

	ARRAY_FOR_EACH(revs, module)
	{
		alp_hw_info_t info = make_info(revs[module]);

		ARRAY_FOR_EACH(revs, built)
		{
			expect_table(cc3501e_proxy_select_rev_table(ALP_OK, &info, revs[built]), revs[module]);
		}
	}
}

ZTEST(alp_gpio_cc3501e_rev_guard, test_build_without_a_known_hw_rev_selects_nothing)
{
	/* As before #3162: such a build refuses the pins on every module. */
	alp_hw_info_t info = make_info("2626-r2");

	zassert_is_null(cc3501e_proxy_select_rev_table(ALP_OK, &info, ""));
	zassert_is_null(cc3501e_proxy_select_rev_table(ALP_OK, &info, "unknown"));
	zassert_is_null(cc3501e_proxy_select_rev_table(ALP_OK, &info, NULL));
}

ZTEST(alp_gpio_cc3501e_rev_guard, test_nothing_selected_on_corrupt_manifest)
{
	/* alp_hw_info_read() reports ALP_ERR_IO for a magic-ok,
	 * schema_version/CRC32-bad manifest (alp_hw_info_classify_manifest(),
	 * src/zephyr/hw_info_zephyr.c) -- even if info->som_hw_rev happens to
	 * read back looking correct, the CRC failure means it cannot be
	 * trusted, so the status code alone must refuse it. */
	alp_hw_info_t info = make_info(CONFIG_ALP_SDK_SOM_HW_REV);

	zassert_is_null(select_table(ALP_ERR_IO, &info));
}

ZTEST(alp_gpio_cc3501e_rev_guard, test_nothing_selected_on_missing_manifest)
{
	/* ALP_ERR_NOT_PROVISIONED (blank/erased EEPROM) and ALP_ERR_NOSUPPORT
	 * (no EEPROM bus configured) both leave alp_hw_info_read()'s out-param
	 * zero-filled per its documented contract. */
	alp_hw_info_t info = make_info(NULL);

	zassert_is_null(select_table(ALP_ERR_NOT_PROVISIONED, &info));
	zassert_is_null(select_table(ALP_ERR_NOSUPPORT, &info));
	zassert_is_null(select_table(ALP_OK, &info));
}

ZTEST(alp_gpio_cc3501e_rev_guard, test_unterminated_hw_rev_selects_nothing)
{
	/* A full-width field without a NUL is not "2626-r2". */
	alp_hw_info_t info = make_info(NULL);

	memcpy(info.som_hw_rev, "2626-r2X", sizeof(info.som_hw_rev));
	zassert_is_null(select_table(ALP_OK, &info));
}

/* ------------------------------------------------------------------ */
/* Same pure decision, but through the REAL manifest classifier + the  */
/* REAL CRC routine -- not a hand-set alp_status_t/alp_hw_info_t.       */
/* Mirrors tests/zephyr/hw_info's make_valid_manifest() helper.         */
/* ------------------------------------------------------------------ */

static void make_valid_eeprom(alp_hw_info_eeprom_t *m, const char *hw_rev)
{
	memset(m, 0, sizeof(*m));
	m->magic          = ALP_HW_INFO_MAGIC;
	m->schema_version = ALP_HW_INFO_SCHEMA_VERSION;
	strcpy(m->family, "aen");
	strcpy(m->sku, "E1M-AEN801");
	strncpy(m->hw_rev, hw_rev, sizeof(m->hw_rev) - 1u);
	strcpy(m->serial, "ALP-AEN801-26W36-00003");
	m->mfg_year  = 2026;
	m->mfg_month = 6;
	m->mfg_day   = 23;
	m->crc32     = alp_hw_info_crc32((const uint8_t *)m, sizeof(*m) - sizeof(m->crc32));
}

static void check_valid_eeprom_selects(const char *hw_rev)
{
	alp_hw_info_eeprom_t m;
	make_valid_eeprom(&m, hw_rev);
	alp_hw_info_t info;
	memset(&info, 0, sizeof(info));

	alp_status_t rc = alp_hw_info_classify_manifest(&m, &info);
	zassert_equal(rc, ALP_OK);
	expect_table(select_table(rc, &info), hw_rev);
}

ZTEST(alp_gpio_cc3501e_rev_guard, test_classify_valid_manifest_selects_its_table)
{
	check_valid_eeprom_selects("2626-r2");
	check_valid_eeprom_selects("2626-r1");
}

ZTEST(alp_gpio_cc3501e_rev_guard, test_classify_bad_crc_selects_nothing)
{
	/* Otherwise-valid "2626-r2" manifest, one flipped CRC32 word -- the
	 * bit-for-bit corruption case, not a hand-typed ALP_ERR_IO. */
	alp_hw_info_eeprom_t m;
	make_valid_eeprom(&m, "2626-r2");
	m.crc32 ^= 0xFFFFFFFFu;
	alp_hw_info_t info;
	memset(&info, 0, sizeof(info));

	alp_status_t rc = alp_hw_info_classify_manifest(&m, &info);
	zassert_equal(rc, ALP_ERR_IO);
	zassert_is_null(select_table(rc, &info));
}

ZTEST(alp_gpio_cc3501e_rev_guard, test_classify_blank_eeprom_selects_nothing)
{
	/* Factory-erased EEPROM: every byte 0xFF, no ALPH magic. */
	alp_hw_info_eeprom_t m;
	memset(&m, 0xFF, sizeof(m));
	alp_hw_info_t info;
	memset(&info, 0, sizeof(info));

	alp_status_t rc = alp_hw_info_classify_manifest(&m, &info);
	zassert_equal(rc, ALP_ERR_NOT_PROVISIONED);
	zassert_is_null(select_table(rc, &info));
}

ZTEST(alp_gpio_cc3501e_rev_guard, test_selector_picks_cc3501e_proxy)
{
	/* The proxy (priority 200) must be the single backend every
	 * alp_gpio_open() call on this target funnels through -- otherwise
	 * test_gpio_cc3501e_rev_routes.c wouldn't be exercising the shared
	 * chokepoint. */
	const alp_backend_t *be = alp_backend_select("gpio", ALP_SOC_REF_STR);
	zassert_not_null(be);
	zassert_equal(strcmp(be->vendor, "ti-cc3501e"), 0);
	zassert_equal(be->priority, 200);
}
