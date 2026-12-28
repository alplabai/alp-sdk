/*
 * Copyright (c) 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * alp-sdk#3273: the reason of the last restart on E1M-AEN
 * (zephyr/drivers/hwinfo/hwinfo_alif_ensemble.c) over a fake backup RAM and a
 * fake clock gate.
 *
 * NOT covered here: that the backup RAM keeps the mark over a real restart, and
 * that the accesses cannot fault (tests/zephyr/aen_se_soc_reset on a board;
 * results in docs/aen-se-services.md). The calls of the driver are tested in
 * alif_se_sys_reboot and wdt_setup_failure.
 */
#include <setjmp.h>
#include <string.h>

#include <zephyr/drivers/hwinfo.h>
#include <zephyr/init.h>
#include <zephyr/sys/barrier.h>
#include <zephyr/sys/sys_io.h>
#include <zephyr/ztest.h>

/* The real TU, with its register accesses caught. */
static uint32_t fake_read32(mem_addr_t addr);
static void     fake_write32(uint32_t data, mem_addr_t addr);
#define sys_read32  fake_read32
#define sys_write32 fake_write32
#include "../../../../zephyr/drivers/hwinfo/hwinfo_alif_ensemble.c"
#undef sys_read32
#undef sys_write32

/* Written out here, so that a wrong constant in the driver is seen. */
#define BKRAM       0x4902C000U
#define CLOCK_REG   0x4902F000U
#define CLOCK_BIT   0x10U
#define OTHER_CLOCK 0x03000001U /* bits of other blocks in the same register */
#define HE_WORD     (0xE80U / 4U)
#define HP_WORD     (0xE84U / 4U)

#if defined(CONFIG_SOC_AE822FA0E5597LS0_RTSS_HP)
#define OWN   HP_WORD
#define OTHER HE_WORD
#else
#define OWN   HE_WORD
#define OTHER HP_WORD
#endif

#define JUNK 0xA5000000U

static struct {
	uint32_t mem[1024];
	uint32_t clock;
	bool     too_early; /* the clock was switched on by the last access */
	int      accesses;
	int      clock_writes;
	bool     bad_address;
	int      nmi_at; /* the watchdog NMI comes before this access; 0 = never */
} hw = {
	/* What the boot of this test image finds. */
	.mem[OWN] = ALP_RESET_MARK_SOFTWARE,
	.clock    = OTHER_CLOCK,
};

static bool    ready;
static jmp_buf chip_restarts;

bool alp_se_soc_reset_ready(void)
{
	return ready;
}

/* The NMI never returns to the code it has interrupted. */
static void maybe_nmi(void)
{
	if (++hw.accesses == hw.nmi_at) {
		alp_reset_mark_set(ALP_RESET_MARK_WATCHDOG);
		longjmp(chip_restarts, 1);
	}
}

static uint32_t fake_read32(mem_addr_t addr)
{
	uint32_t value;

	maybe_nmi();
	if (addr == CLOCK_REG) {
		hw.too_early = false;
		return hw.clock;
	}
	if (addr % 4U != 0U || (addr != BKRAM + OWN * 4U)) {
		hw.bad_address = true;
		return 0U;
	}
	/* Without the clock, and directly after it was switched on, the chip reads 0. */
	value        = (hw.clock & CLOCK_BIT) == 0U || hw.too_early ? 0U : hw.mem[OWN];
	hw.too_early = false;
	return value;
}

static void fake_write32(uint32_t data, mem_addr_t addr)
{
	maybe_nmi();
	if (addr == CLOCK_REG) {
		hw.too_early = (hw.clock & CLOCK_BIT) == 0U && (data & CLOCK_BIT) != 0U;
		hw.clock     = data;
		hw.clock_writes++;
		return;
	}
	if (addr != BKRAM + OWN * 4U) {
		hw.bad_address = true;
		return;
	}
	if ((hw.clock & CLOCK_BIT) != 0U && !hw.too_early) {
		hw.mem[OWN] = data;
	}
	hw.too_early = false;
}

/* The restart switches the clock off and clears the RAM of the core. */
static void boot(void)
{
	hw.clock        = OTHER_CLOCK;
	hw.accesses     = 0;
	hw.nmi_at       = 0;
	hw.clock_writes = 0;
	(void)hwinfo_clear_reset_cause();
	(void)reset_mark_consume();
}

static uint32_t cause(void)
{
	uint32_t value = 0xDEADBEEFU;

	zassert_ok(hwinfo_get_reset_cause(&value));
	return value;
}

static uint32_t cause_of_boot_with(uint32_t word)
{
	hw.mem[OWN] = word;
	boot();
	return cause();
}

/* Priority 46 is the clock restore of the power layer, which can make the backup
 * RAM unusable. */
static uint32_t word_at_46 = JUNK;

static int look_at_46(void)
{
	word_at_46 = hw.mem[OWN];
	return 0;
}
SYS_INIT(look_at_46, PRE_KERNEL_1, 46);

static uint32_t cause_of_this_boot = JUNK;

static void *setup(void)
{
	(void)hwinfo_get_reset_cause(&cause_of_this_boot);
	return NULL;
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	memset(&hw, 0, sizeof(hw));
	for (size_t i = 0; i < ARRAY_SIZE(hw.mem); i++) {
		hw.mem[i] = JUNK + i;
	}
	hw.mem[OTHER] = ALP_RESET_MARK_WATCHDOG;
	hw.mem[OWN]   = 0U;
	ready         = true;
	boot();
}

/* Every test: only the word of this core has changed. */
static void after(void *fixture)
{
	ARG_UNUSED(fixture);
	zassert_false(hw.bad_address, "an access outside the word and the clock gate");
	zassert_equal(hw.mem[OTHER], ALP_RESET_MARK_WATCHDOG, "the other core's word");
	zassert_equal(hw.clock & ~CLOCK_BIT, OTHER_CLOCK, "another block's clock");
}

ZTEST_SUITE(hwinfo_alif_ensemble, NULL, setup, before, after, NULL);

ZTEST(hwinfo_alif_ensemble, test_the_real_boot_reads_the_mark_before_the_clock_restore)
{
	zassert_equal(word_at_46, 0U, "not consumed at PRE_KERNEL_1 priority 46");
	zassert_equal(cause_of_this_boot, RESET_SOFTWARE);
}

ZTEST(hwinfo_alif_ensemble, test_exact_match)
{
	zassert_equal(cause_of_boot_with(ALP_RESET_MARK_SOFTWARE), RESET_SOFTWARE);
	zassert_equal(cause_of_boot_with(ALP_RESET_MARK_WATCHDOG), RESET_WATCHDOG);
}

ZTEST(hwinfo_alif_ensemble, test_anything_else_is_unknown)
{
	static const uint32_t words[] = { 0U, UINT32_MAX, RESET_SOFTWARE, RESET_WATCHDOG, 0x4B455054U };

	for (size_t i = 0; i < ARRAY_SIZE(words); i++) {
		zassert_equal(cause_of_boot_with(words[i]), 0U, "0x%08x", words[i]);
		zassert_equal(hw.mem[OWN], 0U, "not cleared");
	}
	for (int bit = 0; bit < 32; bit++) {
		zassert_equal(cause_of_boot_with(ALP_RESET_MARK_SOFTWARE ^ BIT(bit)), 0U, "bit %d", bit);
		zassert_equal(cause_of_boot_with(ALP_RESET_MARK_WATCHDOG ^ BIT(bit)), 0U, "bit %d", bit);
	}
}

ZTEST(hwinfo_alif_ensemble, test_consumed_at_boot)
{
	zassert_equal(cause_of_boot_with(ALP_RESET_MARK_WATCHDOG), RESET_WATCHDOG);
	zassert_equal(hw.mem[OWN], 0U, "the mark is still there");
	zassert_equal(cause(), RESET_WATCHDOG, "a second call gives the same");

	boot(); /* for example the reset button */
	zassert_equal(cause(), 0U, "reported twice");
}

ZTEST(hwinfo_alif_ensemble, test_clear)
{
	zassert_equal(cause_of_boot_with(ALP_RESET_MARK_SOFTWARE), RESET_SOFTWARE);
	zassert_ok(hwinfo_clear_reset_cause());
	zassert_equal(cause(), 0U);
}

/* A mark is for the next boot, so clear does not take it away. */
ZTEST(hwinfo_alif_ensemble, test_mark_and_restart)
{
	static const struct {
		uint32_t mark;
		uint32_t cause;
	} cases[] = {
		{ ALP_RESET_MARK_SOFTWARE, RESET_SOFTWARE },
		{ ALP_RESET_MARK_WATCHDOG, RESET_WATCHDOG },
	};

	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		alp_reset_mark_set(cases[i].mark);
		zassert_equal(hw.mem[OWN], cases[i].mark);
		zassert_equal(cause(), 0U, "the cause of this boot has changed");
		zassert_ok(hwinfo_clear_reset_cause());
		boot();
		zassert_equal(cause(), cases[i].cause);
		boot();
		zassert_equal(cause(), 0U);
	}
}

ZTEST(hwinfo_alif_ensemble, test_first_mark_wins)
{
	alp_reset_mark_set(ALP_RESET_MARK_SOFTWARE);
	alp_reset_mark_set(ALP_RESET_MARK_WATCHDOG);
	boot();
	zassert_equal(cause(), RESET_SOFTWARE);

	alp_reset_mark_set(ALP_RESET_MARK_WATCHDOG);
	alp_reset_mark_set(ALP_RESET_MARK_SOFTWARE);
	boot();
	zassert_equal(cause(), RESET_WATCHDOG);
}

/* The watchdog NMI hits sys_reboot() between any two accesses of its mark: one of
 * the two causes is reported, and never none. */
ZTEST(hwinfo_alif_ensemble, test_nmi_during_the_first_mark)
{
	volatile int  nmis = 0;
	volatile bool done = false;

	for (volatile int at = 1; !done; at++) {
		zassert_true(at < 20, "the mark takes too many accesses");
		boot();
		hw.accesses = 0;
		hw.nmi_at   = at;
		if (setjmp(chip_restarts) == 0) {
			alp_reset_mark_set(ALP_RESET_MARK_SOFTWARE);
			done = true; /* the NMI did not come any more */
			zassert_equal(hw.mem[OWN], ALP_RESET_MARK_SOFTWARE);
		} else {
			nmis++;
			boot();
			zassert_equal(cause(), RESET_WATCHDOG, "NMI before access %d", at);
		}
	}
	zassert_true(nmis >= 2, "the NMI never came");
	boot();
	zassert_equal(cause(), RESET_SOFTWARE);
}

/* The restart cannot be requested, so there is nothing to note. */
ZTEST(hwinfo_alif_ensemble, test_no_mark_if_not_ready)
{
	hw.accesses = 0;
	ready       = false;
	alp_reset_mark_set(ALP_RESET_MARK_SOFTWARE);
	alp_reset_mark_set(ALP_RESET_MARK_WATCHDOG);
	zassert_equal(hw.accesses, 0);
	zassert_equal(hw.mem[OWN], 0U);
}

ZTEST(hwinfo_alif_ensemble, test_clock)
{
	/* The reader: boot() has switched the clock off. */
	zassert_equal(cause_of_boot_with(ALP_RESET_MARK_SOFTWARE), RESET_SOFTWARE);
	zassert_equal(hw.clock_writes, 1);

	/* The writer, with the clock on: the register is left alone. */
	alp_reset_mark_set(ALP_RESET_MARK_SOFTWARE);
	zassert_equal(hw.mem[OWN], ALP_RESET_MARK_SOFTWARE);
	zassert_equal(hw.clock_writes, 1);

	/* The writer, with the clock off again, for example by Linux. */
	hw.mem[OWN] = 0U;
	hw.clock    = OTHER_CLOCK;
	alp_reset_mark_set(ALP_RESET_MARK_WATCHDOG);
	zassert_equal(hw.mem[OWN], ALP_RESET_MARK_WATCHDOG);
	zassert_equal(hw.clock_writes, 2);

	/* And a mark that is there already is seen, not taken for 0. */
	hw.clock = OTHER_CLOCK;
	alp_reset_mark_set(ALP_RESET_MARK_SOFTWARE);
	zassert_equal(hw.mem[OWN], ALP_RESET_MARK_WATCHDOG);
}

ZTEST(hwinfo_alif_ensemble, test_supported_causes)
{
	uint32_t supported = JUNK;
	uint32_t expected  = 0U;

	if (IS_ENABLED(CONFIG_ALP_SDK_ALIF_SE_SYS_REBOOT)) {
		expected |= RESET_SOFTWARE;
	}
	if (IS_ENABLED(CONFIG_ALP_SDK_ALIF_SE_SOC_RESET)) {
		expected |= RESET_WATCHDOG;
	}
	zassert_ok(hwinfo_get_supported_reset_cause(&supported));
	zassert_equal(supported, expected, "0x%x", supported);
}

ZTEST(hwinfo_alif_ensemble, test_no_device_id)
{
	uint8_t id[8];

	zassert_equal(hwinfo_get_device_id(id, sizeof(id)), -ENOSYS);
}
