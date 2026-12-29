/*
 * Copyright (c) 2026 Alp Lab AB
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * ===== ADR-0017-ADJACENT (no upstream or hal_alif reset-cause driver), PARTIALLY BENCH-VERIFIED =====
 *
 * Alif Ensemble E8, M55-HE and M55-HP: hwinfo reset cause (alp-sdk#3273).
 *
 * It reports what this core itself asked for: sys_reboot() and a missed watchdog
 * deadline leave a mark in the backup RAM (BKRAM) directly before they ask the
 * Secure Enclave for the restart, and the next boot reads and clears it.
 * Everything else is cause 0, "unknown". Tested with the program in RAM only; see
 * docs/aen-se-services.md.
 *
 * RTSS_HE_RESET and RTSS_HP_RESET are not used: the values seen on the board do
 * not fit the SVD, and the power layer clears them. There is no device id either.
 */
#include <stdbool.h>
#include <stdint.h>

#include <zephyr/devicetree.h>
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/init.h>
#include <zephyr/sys/barrier.h>
#include <zephyr/sys/sys_io.h>
#include <zephyr/sys/util.h>
#include <zephyr/toolchain.h>

#include "bkram_layout.h"
#include "reset_mark.h"
#include "se_soc_reset.h"

/* Each core uses only its own word, so the marks need no lock. */
#if defined(CONFIG_SOC_AE822FA0E5597LS0_RTSS_HE) || defined(CONFIG_SOC_AE822FA0E5597BS0_RTSS_HE)
#define MARK_OFF ALP_BKRAM_RESET_MARK_HE_OFF
#elif defined(CONFIG_SOC_AE822FA0E5597LS0_RTSS_HP) || defined(CONFIG_SOC_AE822FA0E5597BS0_RTSS_HP)
#define MARK_OFF ALP_BKRAM_RESET_MARK_HP_OFF
#else
#error "unknown core"
#endif
#define MARK_ADDR (DT_REG_ADDR(DT_NODELABEL(bkram)) + MARK_OFF)

BUILD_ASSERT(MARK_OFF % 4U == 0U && MARK_OFF >= ALP_BKRAM_TEST_RECORD_END &&
                 MARK_OFF + 4U <= ALP_BKRAM_SELFTEST_OFF,
             "the mark must not share its place in the BKRAM");

/* BKRAM_CKEN, the clock gate of the BKRAM. It is off after a chip restart through
 * the Secure Enclave, and Linux on the A32 can leave it off too.
 *
 * Both cores share the register, and its other bits belong to other drivers: 31
 * IPCLK_FORCE (set by spi_dw_alif.c), 30 PCLK_FORCE, 9 PDM_SEL, 8 PDM_CKEN. The
 * read and the write in bkram_clock_on() are not locked against the other core or
 * Linux, so a change they make in between is lost. The write happens only while
 * the clock is off, so normally once, early in the boot. */
#define BKRAM_CLOCK_REG 0x4902F000U
#define BKRAM_CLOCK_BIT BIT(4)

static uint32_t reset_cause;

static void bkram_clock_on(void)
{
	uint32_t value = sys_read32(BKRAM_CLOCK_REG);

	if ((value & BKRAM_CLOCK_BIT) == 0U) {
		sys_write32(value | BKRAM_CLOCK_BIT, BKRAM_CLOCK_REG);
		/* A BKRAM read directly after the write returns 0 (#3287). */
		(void)sys_read32(BKRAM_CLOCK_REG);
		barrier_dsync_fence_full();
	}
}

static uint32_t cause_of(uint32_t mark)
{
	switch (mark) {
	case ALP_RESET_MARK_SOFTWARE:
		return RESET_SOFTWARE;
	case ALP_RESET_MARK_WATCHDOG:
		return RESET_WATCHDOG;
	default:
		return 0U;
	}
}

/*
 * This runs in the watchdog NMI, or in sys_reboot() with the interrupts locked.
 * A fault here would prevent the restart, and nothing may wait: so only aligned
 * 32-bit accesses, no loop, no lock and no log.
 *
 * They cannot fault:
 *  - Both addresses are always there, in the peripheral range, and this core has
 *    accessed them in the same way at boot (reset_mark_consume()).
 *  - The MPU is off in an NMI and in a HardFault: Zephyr does not set
 *    MPU_CTRL.HFNMIENA. Elsewhere privileged code may read and write both, by the
 *    `bkram` region or by the background map, as it does with the mailbox
 *    registers that the request itself needs.
 *  - The clock is switched on first. Even a BKRAM that has lost its supply after
 *    a clock restore reads as a constant and ignores writes; it does not fault
 *    (som_power_record.c). The mark is then lost, and the cause is "unknown".
 *
 * The word in the BKRAM is also the only record that a mark was made. So an NMI
 * between the read and the write below loses nothing: it writes its own mark and
 * never comes back here.
 */
void alp_reset_mark_set(uint32_t mark)
{
	if (!alp_se_soc_reset_ready()) {
		return; /* no restart will come from this */
	}
	bkram_clock_on();
	if (cause_of(sys_read32(MARK_ADDR)) != 0U) {
		return; /* the first one stays */
	}
	sys_write32(mark, MARK_ADDR);
	barrier_dsync_fence_full(); /* it has to be there before the chip restarts */
}

static int reset_mark_consume(void)
{
	bkram_clock_on();
	reset_cause = cause_of(sys_read32(MARK_ADDR));
	sys_write32(0U, MARK_ADDR);
	barrier_dsync_fence_full();
	return 0;
}

/* Before the clock restore of the power layer (alif_se_power.c, PRE_KERNEL_1
 * priority 46), which can make the BKRAM unusable. The mailboxes are not ready
 * yet, so no mark of this boot can be there already. */
SYS_INIT(reset_mark_consume, PRE_KERNEL_1, 0);

int z_impl_hwinfo_get_reset_cause(uint32_t *cause)
{
	*cause = reset_cause;
	return 0;
}

int z_impl_hwinfo_clear_reset_cause(void)
{
	reset_cause = 0U;
	return 0;
}

int z_impl_hwinfo_get_supported_reset_cause(uint32_t *supported)
{
	*supported = (IS_ENABLED(CONFIG_ALP_SDK_ALIF_SE_SYS_REBOOT) ? RESET_SOFTWARE : 0U) |
	             (IS_ENABLED(CONFIG_ALP_SDK_ALIF_SE_SOC_RESET) ? RESET_WATCHDOG : 0U);
	return 0;
}
