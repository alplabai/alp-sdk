/*
 * Copyright (c) 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * aen-core-microbench -- core micro-benchmarks for the E1M-AEN803 (Alif
 * Ensemble E8) M55-HE and M55-HP, the fixed app the #3205 configuration matrix
 * runs against.
 *
 * WHAT IT DOES
 *   Times a handful of small, well-understood workloads with the Cortex-M55
 *   DWT cycle counter and prints one machine-readable line per result:
 *
 *     memcpy / memset   64 B, 1 KiB, 64 KiB; aligned and misaligned
 *     CRC-32            64 KiB, table-driven and bitwise (same answer)
 *     multiply-add      1024 elements, f32 and the q15 integer twin
 *     k_sem ping-pong   two threads, cycles per give/take round trip
 *
 *   Each workload runs once to warm the caches, then RUNS (20) more times.
 *   The line reports the minimum and the median of those 20, in CPU cycles.
 *
 * WHY THE APP IS "FIXED"
 *   #3205 asks which build settings are worth changing: D-cache on or off,
 *   -Os / -O2 / -O2 + LTO, GCC or Clang, code in ITCM or executed in place
 *   (XIP) from MRAM.  To compare settings, the code being measured must not
 *   change between runs -- only the configuration may.  So this file takes no
 *   runtime input; every setting comes from Kconfig or the CMake knobs in
 *   CMakeLists.txt, and the first lines of the output (BENCH-CFG / BENCH-HW)
 *   record which settings the image was built and is running with.  A capture
 *   is therefore self-describing: two captures can be compared without
 *   knowing how they were built.
 *
 * HOW TO TELL TWO CONFIGURATIONS COMPUTED THE SAME THING
 *   Every BENCH line carries `sum=0x........`, a checksum of the result (the
 *   CRC value, or an FNV-1a hash of the output buffer).  The inputs come from
 *   a fixed seed, so `sum` must be identical in every configuration.  A
 *   different `sum` means the build changed the answer, not just the speed,
 *   and that configuration's timings are not a fair comparison.  `ok=1` is a
 *   separate self-check inside one run (e.g. the copy matches its source).
 *
 * TARGET / RUN
 *   Board targets (no board.yaml; build with `tan build --board`):
 *     alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he  RAM console, ITCM RAM-run
 *     alp_e1m_aen803_m55_hp/ae822fa0e5597ls0/rtss_hp  UART5 console, HP ATOC
 *   The README gives the build, run and capture commands for both cores.
 *
 * PORTABILITY NOTE
 *   This is a bench app, so it reads the Arm DWT and SCB registers directly
 *   through CMSIS-Core (<cmsis_core.h>).  That is the architectural Cortex-M
 *   interface, not an Alif one: no vendor header is used, and the same file
 *   would build for any Armv8-M core that has a DWT cycle counter.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/linker/devicetree_regions.h>
#include <zephyr/sys/printk.h>
#include <zephyr/version.h>

/* CMSIS-Core: the DWT, DCB/CoreDebug and SCB register blocks. */
#include <cmsis_core.h>

#include "kernels.h"

/* ------------------------------------------------------------------------ */
/* Knobs (set from CMakeLists.txt; see the README "Knobs" section)           */
/* ------------------------------------------------------------------------ */

/* Timed runs per workload.  The sample array lives on the stack, so the cap
 * keeps a mistyped -DAEN_MICROBENCH_RUNS=100000 from overflowing it. */
#ifndef AEN_MICROBENCH_RUNS
#define AEN_MICROBENCH_RUNS 20
#endif
#define RUNS AEN_MICROBENCH_RUNS
BUILD_ASSERT(RUNS >= 2 && RUNS <= 64, "AEN_MICROBENCH_RUNS must be 2..64");

/*
 * Where the memcpy / memset / CRC buffers live.
 *
 * By default they are ordinary globals, which the linker puts in the core's
 * `zephyr,sram` -- the DTCM on both M55 cores.  A TCM is not behind the data
 * cache, so with the default placement turning CONFIG_DCACHE on or off cannot
 * change these numbers.  -DAEN_MICROBENCH_BUF_SRAM0=1 moves the buffers into
 * the global SRAM0 bank (0x02000000, 4 MiB), which sits behind the D-cache;
 * use it for the D-cache rows of the matrix.  Whether an access there is
 * actually cached also depends on the MPU attributes for that address (see
 * mpu_ctrl in BENCH-HW).  The SRAM0 output section is NOLOAD, so a
 * RAM-run image does not grow by the buffer size.
 *
 * Only these two buffers move.  The CRC lookup table (crc_lut in kernels.c)
 * and the f_* / q_* multiply-add arrays below stay in the DTCM in every
 * setting, so they are never cached and the D-cache cannot change the
 * multiply-add lines or the table-lookup half of the CRC line.
 */
#if defined(AEN_MICROBENCH_BUF_SRAM0) && AEN_MICROBENCH_BUF_SRAM0
#if !DT_NODE_EXISTS(DT_NODELABEL(sram0))
#error "AEN_MICROBENCH_BUF_SRAM0=1 needs an sram0 devicetree node"
#endif
#define BUF_SECTION Z_GENERIC_SECTION(LINKER_DT_NODE_REGION_NAME(DT_NODELABEL(sram0)))
#define BUF_REGION  "sram0"
#else
#define BUF_SECTION
#define BUF_REGION "zephyr_sram"
#endif

/* ------------------------------------------------------------------------ */
/* Sizes                                                                    */
/* ------------------------------------------------------------------------ */

#define BIG_LEN      65536u /* largest copy, and the CRC-32 input length    */
#define GUARD_LEN    64u    /* bytes past the end, to catch an over-write    */
#define MAC_LEN      1024u  /* elements in the multiply-add loops            */
#define ROUND_TRIPS  1000u  /* k_sem round trips per timed run               */
#define GUARD_BYTE   0xEEu  /* fills dst before a copy, must survive outside */
#define MEMSET_VALUE 0x5Au

/* The misaligned cases offset the source by 1 byte and the destination by 3.
 * Those two phases differ, so no copy loop can work in whole words on both
 * sides at once -- the worst case for a word-copy memcpy. */
#define MIS_SRC 1u
#define MIS_DST 3u

/* 32-byte alignment = one M55 D-cache line, so the "aligned" cases start on
 * a line boundary whatever the cache setting. */
static uint8_t BUF_SECTION __aligned(32) src_buf[BIG_LEN + GUARD_LEN];
static uint8_t BUF_SECTION __aligned(32) dst_buf[BIG_LEN + GUARD_LEN];

static float   f_a[MAC_LEN], f_b[MAC_LEN], f_c[MAC_LEN], f_out[MAC_LEN];
static int16_t q_a[MAC_LEN], q_b[MAC_LEN], q_c[MAC_LEN], q_out[MAC_LEN];

/* ------------------------------------------------------------------------ */
/* Build description                                                        */
/* ------------------------------------------------------------------------ */

/* Compiler identity from its own predefined macros.  Clang also defines
 * __GNUC__, so it must be tested first. */
#if defined(__clang__)
#define CC_ID    "clang"
#define CC_MAJOR __clang_major__
#define CC_MINOR __clang_minor__
#define CC_PATCH __clang_patchlevel__
#elif defined(__GNUC__)
#define CC_ID    "gcc"
#define CC_MAJOR __GNUC__
#define CC_MINOR __GNUC_MINOR__
#define CC_PATCH __GNUC_PATCHLEVEL__
#else
#define CC_ID    "unknown"
#define CC_MAJOR 0
#define CC_MINOR 0
#define CC_PATCH 0
#endif

/* Zephyr's optimisation choice is a Kconfig `choice`, so exactly one of
 * these is set.  "speed" is -O2, "size" is -Os, "debug" is -Og. */
#if defined(CONFIG_SPEED_OPTIMIZATIONS)
#define OPT_LEVEL "speed"
#elif defined(CONFIG_SIZE_OPTIMIZATIONS_AGGRESSIVE)
#define OPT_LEVEL "size_aggressive"
#elif defined(CONFIG_SIZE_OPTIMIZATIONS)
#define OPT_LEVEL "size"
#elif defined(CONFIG_DEBUG_OPTIMIZATIONS)
#define OPT_LEVEL "debug"
#elif defined(CONFIG_NO_OPTIMIZATIONS)
#define OPT_LEVEL "none"
#else
#define OPT_LEVEL "other"
#endif

/* ------------------------------------------------------------------------ */
/* Cycle counter                                                            */
/* ------------------------------------------------------------------------ */

/*
 * Turn the DWT cycle counter on.  Two enables are needed: TRCENA in the
 * Debug Exception and Monitor Control Register powers the DWT block, and
 * CYCCNTENA starts the counter.  CMSIS 6 names that register block DCB;
 * older CMSIS calls it CoreDebug -- same register, 0xE000EDFC.
 *
 * This is called before EVERY workload, not once.  On this bench the DWT
 * counter has been seen to stop when a J-Link session detaches mid-run
 * (examples/aen/aen-inference-latency README, "Clocks"), so re-arming it
 * costs nothing and limits the damage to one workload.  The kernel cycle
 * counter is read as well (`kmin`) as a cross-check that does not depend on
 * the DWT at all.
 */
static void dwt_arm(void)
{
#if defined(DCB)
	DCB->DEMCR |= DCB_DEMCR_TRCENA_Msk;
#else
	CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
#endif
	DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
}

/* ------------------------------------------------------------------------ */
/* Measurement harness                                                      */
/* ------------------------------------------------------------------------ */

/*
 * One workload: does its work once and returns a value the caller may use
 * as (part of) the checksum.
 *
 * The call boundary must be the same in every configuration of the matrix,
 * or the -Os and -O2 rows would time different code.  measure() is always
 * passed a constant function, so at -O2 the compiler could clone measure()
 * for each workload and inline the workload into the timed loop -- something
 * -Os does not do.  Three things prevent that: measure() and every bench_*
 * function are __noinline, and measure() calls through a `volatile` copy of
 * the pointer, which the compiler must read back at run time and so cannot
 * resolve to a known function.  Every timed run is therefore one real
 * indirect call; the `overhead` line reports what that call costs.
 */
typedef uint32_t (*bench_fn)(void);

struct stats {
	uint32_t min;  /* fastest run, DWT cycles (divided by `per`)        */
	uint32_t med;  /* median run, DWT cycles (divided by `per`)         */
	uint32_t kmin; /* fastest run on the kernel cycle counter, the check */
	uint32_t last; /* return value of the last run                      */
};

static unsigned int n_results;
static unsigned int n_fails;
static unsigned int n_dwt_stalls;
static unsigned int n_kdisagree;

/*
 * The kernel-counter cross-check.
 *
 * k_cycle_get_32() is driven by the Cortex-M SysTick on these boards.  When
 * SysTick counts the processor clock (SYST_CSR.CLKSOURCE = 1, read from the
 * register at boot), one kernel cycle IS one CPU cycle, the same unit as the
 * DWT, so `min` and `kmin` must agree -- apart from a fixed offset: `kmin`
 * also includes part of the two k_cycle_get_32() calls around the DWT reads.
 * That offset is measured once on the empty workload (`overhead` line).
 *
 * When SysTick is not on the CPU clock (or is not the kernel timer), the
 * ratio between the two counters is not known here, so the check is skipped
 * and BENCH-HW says `kratio=unknown`.  The check catches a DWT counter that
 * stopped or ran slow for part of a workload, which a zero minimum alone
 * (the `dwt_stalls` count) does not.
 */
static bool     kratio_known;
static uint32_t k_offset; /* kmin - min of the empty workload, CPU cycles */

/* Agreement tolerance: 3 % of the DWT figure plus 64 cycles of slack for
 * the timer-read jitter, which matters only for the shortest workloads. */
static bool kmin_agrees(const struct stats *st, uint32_t per)
{
	const int64_t expect = (int64_t)st->min + (int64_t)(k_offset / per);
	const int64_t diff   = (int64_t)st->kmin - expect;
	const int64_t tol    = (int64_t)st->min * 3 / 100 + 64;

	return diff <= tol && diff >= -tol;
}

/* Insertion sort: RUNS is at most 64, and this runs outside the timing. */
static void sort_u32(uint32_t *v, int n)
{
	for (int i = 1; i < n; i++) {
		uint32_t x = v[i];
		int      j = i - 1;

		while (j >= 0 && v[j] > x) {
			v[j + 1] = v[j];
			j--;
		}
		v[j + 1] = x;
	}
}

/*
 * Run `fn` once untimed, then RUNS timed, and fill `st`.  `per` divides every
 * sample (1 for a whole call; ROUND_TRIPS for the k_sem loop).
 *
 * Interrupts stay enabled.  The k_sem workload needs the scheduler, and
 * locking them would hide SysTick wraps from k_cycle_get_32().  A tick
 * interrupt that lands inside a run only makes that run slower, and the
 * minimum discards it; the median shows how often it happens.
 *
 * The DWT reads sit INSIDE the kernel-counter reads, so the DWT figure does
 * not include the cost of k_cycle_get_32() itself.  The compiler barriers
 * next to the DWT reads stop the optimiser (LTO in particular, which can see
 * that a workload has no side effects) from moving the call or the store of
 * its result across a counter read.
 */
static __noinline void measure(bench_fn fn, uint32_t per, struct stats *st)
{
	bench_fn volatile call = fn; /* see the bench_fn comment above */
	uint32_t samples[RUNS];
	uint32_t kbest = UINT32_MAX;

	dwt_arm();
	st->last = call(); /* warm-up: fills the I-cache, faults in nothing else */

	for (int r = 0; r < RUNS; r++) {
		const uint32_t k0 = k_cycle_get_32();
		const uint32_t d0 = DWT->CYCCNT;

		compiler_barrier();
		st->last = call();
		compiler_barrier();

		const uint32_t d1 = DWT->CYCCNT;
		const uint32_t k1 = k_cycle_get_32();

		/* Unsigned subtraction is wrap-safe for any run shorter than
		 * one counter period (2^32 cycles, 26.8 s at 160 MHz). */
		samples[r] = (d1 - d0) / per;
		if ((k1 - k0) / per < kbest) {
			kbest = (k1 - k0) / per;
		}
	}

	sort_u32(samples, RUNS);
	st->min = samples[0];
	/* Median: the middle sample for an odd RUNS, the mean of the middle two
	 * for an even RUNS. */
	if ((RUNS % 2) != 0) {
		st->med = samples[RUNS / 2];
	} else {
		st->med = (uint32_t)(((uint64_t)samples[RUNS / 2 - 1] + samples[RUNS / 2]) / 2u);
	}
	st->kmin = kbest;
}

/*
 * The output contract, one line per result:
 *
 *   BENCH name=<id> n=<count> unit=<call|roundtrip> min=<cyc> med=<cyc>
 *         kmin=<cyc> sum=0x<8 hex> ok=<0|1>
 *
 * `n` is how much work one unit is (bytes, elements, or round trips per
 * timed call); `unit` says what min/med are cycles OF; `per` is n for a
 * round-trip line and 1 otherwise (what the samples were divided by).  `ok`
 * is the caller's self-check AND the kernel-counter agreement check, when
 * the counter ratio is known.  Keep this format stable: the matrix tooling
 * parses it.
 */
static void report(const char         *name,
                   uint32_t            n,
                   const char         *unit,
                   uint32_t            per,
                   const struct stats *st,
                   uint32_t            sum,
                   bool                ok)
{
	if (kratio_known && !kmin_agrees(st, per)) {
		n_kdisagree++;
		ok = false;
	}

	printk("BENCH name=%s n=%u unit=%s min=%u med=%u kmin=%u sum=0x%08x ok=%d\n",
	       name,
	       (unsigned int)n,
	       unit,
	       (unsigned int)st->min,
	       (unsigned int)st->med,
	       (unsigned int)st->kmin,
	       (unsigned int)sum,
	       ok ? 1 : 0);

	n_results++;
	if (!ok) {
		n_fails++;
	}
	/* A zero DWT minimum next to a non-zero kernel minimum means the DWT
	 * counter stopped for a whole run; its min/med are not usable.  A counter
	 * that stopped for PART of a run is caught by the kmin check above. */
	if (st->min == 0u && st->kmin > 0u) {
		n_dwt_stalls++;
	}
}

/* FNV-1a, 32-bit: a tiny, well-known hash -- enough to tell two output
 * buffers apart, not a security function. */
static uint32_t fnv1a(const void *data, size_t len)
{
	const uint8_t *p = data;
	uint32_t       h = 0x811C9DC5u;

	for (size_t i = 0; i < len; i++) {
		h ^= p[i];
		h *= 0x01000193u;
	}
	return h;
}

/* xorshift32 with a fixed seed: the same "random" bytes on every build. */
static uint32_t rng_state = 0x12345678u;

static uint32_t rng_next(void)
{
	rng_state ^= rng_state << 13;
	rng_state ^= rng_state >> 17;
	rng_state ^= rng_state << 5;
	return rng_state;
}

/* ------------------------------------------------------------------------ */
/* Workload 0: harness overhead                                             */
/* ------------------------------------------------------------------------ */

static __noinline uint32_t bench_empty(void)
{
	return 0u;
}

/* ------------------------------------------------------------------------ */
/* Workload 1: memcpy / memset                                              */
/* ------------------------------------------------------------------------ */

/*
 * Call the C library through a `volatile` function pointer.  With a direct
 * call and a constant size, GCC and Clang are allowed to replace memcpy()
 * with inline loads and stores (they treat it as a builtin) -- the matrix
 * would then measure the compiler's inline expansion, not the library.  The
 * volatile read forces a real call to whatever `memcpy` the image links:
 * picolibc's, or the SDK's word-copy override when the image is built with
 * CONFIG_ALP_SDK_FAST_MEMCPY=y (that option replaces the memcpy symbol
 * itself; the SDK has no separately callable public copy function).  The
 * BENCH-CFG line says which one this image has.
 */
static void *(*volatile memcpy_fn)(void *, const void *, size_t) = memcpy;
static void *(*volatile memset_fn)(void *, int, size_t)          = memset;

/* Arguments for the current copy case.  Plain globals keep the bench_fn
 * signature argument-free. */
static uint8_t       *cur_dst;
static const uint8_t *cur_src;
static size_t         cur_len;

static __noinline uint32_t bench_memcpy(void)
{
	(void)memcpy_fn(cur_dst, cur_src, cur_len);
	return 0u;
}

static __noinline uint32_t bench_memset(void)
{
	(void)memset_fn(cur_dst, MEMSET_VALUE, cur_len);
	return 0u;
}

/* True when the bytes just before and just after [dst, dst+len) still hold
 * GUARD_BYTE, i.e. the copy or fill stayed inside its bounds. */
static bool guards_intact(const uint8_t *dst, size_t len)
{
	if (dst > dst_buf && dst[-1] != GUARD_BYTE) {
		return false;
	}
	return dst[len] == GUARD_BYTE;
}

static void run_mem_case(const char *op, const char *size_name, size_t len, bool misaligned)
{
	char         name[40];
	struct stats st;
	bool         ok;

	cur_dst = dst_buf + (misaligned ? MIS_DST : 0u);
	cur_src = src_buf + (misaligned ? MIS_SRC : 0u);
	cur_len = len;

	/* Prefill dst so the guard check and the checksum see only what this
	 * case wrote.  Every timed run writes the same bytes again, so the
	 * result after RUNS runs equals the result after one. */
	memset(dst_buf, GUARD_BYTE, sizeof(dst_buf));

	snprintk(name, sizeof(name), "%s_%s_%s", op, size_name, misaligned ? "misaligned" : "aligned");

	if (strcmp(op, "memcpy") == 0) {
		measure(bench_memcpy, 1u, &st);
		ok = memcmp(cur_dst, cur_src, len) == 0;
	} else {
		measure(bench_memset, 1u, &st);
		ok = true;
		for (size_t i = 0; i < len; i++) {
			if (cur_dst[i] != MEMSET_VALUE) {
				ok = false;
				break;
			}
		}
	}
	ok = ok && guards_intact(cur_dst, len);

	report(name, (uint32_t)len, "call", 1u, &st, fnv1a(cur_dst, len), ok);
}

static void run_mem_suite(void)
{
	static const struct {
		const char *name;
		size_t      len;
	} sizes[] = {
		{ "64", 64u },
		{ "1k", 1024u },
		{ "64k", BIG_LEN },
	};

	for (size_t i = 0; i < ARRAY_SIZE(sizes); i++) {
		run_mem_case("memcpy", sizes[i].name, sizes[i].len, false);
		run_mem_case("memcpy", sizes[i].name, sizes[i].len, true);
	}
	for (size_t i = 0; i < ARRAY_SIZE(sizes); i++) {
		run_mem_case("memset", sizes[i].name, sizes[i].len, false);
		run_mem_case("memset", sizes[i].name, sizes[i].len, true);
	}
}

/* ------------------------------------------------------------------------ */
/* Workload 2: CRC-32                                                       */
/* ------------------------------------------------------------------------ */

/*
 * 64 KiB, not the 512 KiB #3205 names: the input must fit in RAM next to the
 * copy buffers for the ITCM RAM-run (the HE DTCM is 256 KiB).  The 512 KiB
 * figure needs the input in MRAM, i.e. an XIP build that reads a const
 * array; that is a later configuration, not this one.
 */
static __noinline uint32_t bench_crc_table(void)
{
	return crc32_table(src_buf, BIG_LEN);
}

static __noinline uint32_t bench_crc_bitwise(void)
{
	return crc32_bitwise(src_buf, BIG_LEN);
}

static void run_crc_suite(void)
{
	/* The standard CRC-32 check: crc32("123456789") is 0xCBF43926 for this
	 * polynomial and these init/final values.  If either kernel disagrees,
	 * its timings measure the wrong algorithm, so both lines report ok=0. */
	static const uint8_t check[] = { '1', '2', '3', '4', '5', '6', '7', '8', '9' };
	const bool           tbl_ok  = crc32_table(check, sizeof(check)) == 0xCBF43926u;
	const bool           bit_ok  = crc32_bitwise(check, sizeof(check)) == 0xCBF43926u;
	struct stats         st_tbl, st_bit;

	measure(bench_crc_table, 1u, &st_tbl);
	measure(bench_crc_bitwise, 1u, &st_bit);

	/* The two methods must agree on the 64 KiB buffer as well. */
	const bool same = st_tbl.last == st_bit.last;

	report("crc32_table_64k", BIG_LEN, "call", 1u, &st_tbl, st_tbl.last, tbl_ok && same);
	report("crc32_bitwise_64k", BIG_LEN, "call", 1u, &st_bit, st_bit.last, bit_ok && same);
}

/* ------------------------------------------------------------------------ */
/* Workload 3: multiply-add, f32 and q15                                    */
/* ------------------------------------------------------------------------ */

/*
 * The float inputs are small multiples of 1/4, 1/2 and 1/8, so every product
 * and sum is exactly representable in a float.  That matters for the matrix:
 * a compiler may fuse a*b+c into one fused multiply-add (VFMA, a single
 * rounding) or keep two instructions (two roundings), and GCC and Clang
 * choose differently by default.  With exact inputs both give the same bits,
 * so `sum` stays identical and only the speed differs.  With arbitrary
 * floats, a changed `sum` could mean FMA contraction rather than a bug.
 */
static int f_ia(uint32_t i)
{
	return (int)(i % 17u) - 8; /* a = ia / 4, in [-2, 2] */
}

static int f_ib(uint32_t i)
{
	return (int)(i % 13u) - 6; /* b = ib / 2, in [-3, 3] */
}

static int f_ic(uint32_t i)
{
	return (int)(i % 7u) - 3; /* c = ic / 8, in [-0.375, 0.375] */
}

static __noinline uint32_t bench_fmac(void)
{
	fmac_f32(f_a, f_b, f_c, f_out, MAC_LEN);
	return 0u;
}

static __noinline uint32_t bench_q15(void)
{
	mac_q15(q_a, q_b, q_c, q_out, MAC_LEN);
	return 0u;
}

static void run_mac_suite(void)
{
	struct stats st;
	bool         ok;

	for (uint32_t i = 0; i < MAC_LEN; i++) {
		f_a[i] = (float)f_ia(i) * 0.25f;
		f_b[i] = (float)f_ib(i) * 0.5f;
		f_c[i] = (float)f_ic(i) * 0.125f;
	}
	measure(bench_fmac, 1u, &st);

	/* a*b + c = (ia*ib + ic) / 8 exactly, computed here in integers. */
	ok = true;
	for (uint32_t i = 0; i < MAC_LEN; i++) {
		const float want = (float)(f_ia(i) * f_ib(i) + f_ic(i)) / 8.0f;

		if (f_out[i] != want) {
			ok = false;
			break;
		}
	}
	report("fmac_f32_1024", MAC_LEN, "call", 1u, &st, fnv1a(f_out, sizeof(f_out)), ok);

	/* q15 inputs: full-range pseudo-random values, so the saturation path
	 * in mac_q15() is taken for some elements. */
	for (uint32_t i = 0; i < MAC_LEN; i++) {
		q_a[i] = (int16_t)rng_next();
		q_b[i] = (int16_t)rng_next();
		q_c[i] = (int16_t)rng_next();
	}
	measure(bench_q15, 1u, &st);

	/* Re-derive each element from the definition in kernels.h, so a
	 * mis-vectorised kernel shows up as ok=0 and not only as a new sum. */
	ok = true;
	for (uint32_t i = 0; i < MAC_LEN; i++) {
		int32_t v = (((int32_t)q_a[i] * q_b[i]) >> 15) + q_c[i];

		v = CLAMP(v, INT16_MIN, INT16_MAX);
		if (q_out[i] != (int16_t)v) {
			ok = false;
			break;
		}
	}
	report("mac_q15_1024", MAC_LEN, "call", 1u, &st, fnv1a(q_out, sizeof(q_out)), ok);
}

/* ------------------------------------------------------------------------ */
/* Workload 4: k_sem ping-pong between two threads                          */
/* ------------------------------------------------------------------------ */

/*
 * main gives `ping` and waits on `pong`; the partner thread waits on `ping`
 * and gives `pong`.  The partner runs at main's priority, so giving `ping`
 * does not preempt main -- main runs on until it blocks in k_sem_take(), and
 * the partner then runs until it blocks again.  One round trip is therefore
 * two k_sem_give() calls, two k_sem_take() calls and two context switches.
 * That is the number to compare across configurations (it moves with
 * CONFIG_FPU_SHARING, which adds FP registers to every switch, and with
 * where the kernel code sits: ITCM or XIP).
 */
#define PARTNER_STACK_SIZE 1024
#define PARTNER_PRIORITY   CONFIG_MAIN_THREAD_PRIORITY

K_SEM_DEFINE(ping, 0, 1);
K_SEM_DEFINE(pong, 0, 1);

/* Round trips the partner has completed.  Written only by the partner. */
static volatile uint32_t partner_round_trips;

static void partner_entry(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	for (;;) {
		k_sem_take(&ping, K_FOREVER);
		partner_round_trips++;
		k_sem_give(&pong);
	}
}

/* Starts at boot and blocks on `ping` straight away, so it costs nothing
 * until the k_sem workload runs. */
K_THREAD_DEFINE(partner_tid,
                PARTNER_STACK_SIZE,
                partner_entry,
                NULL,
                NULL,
                NULL,
                PARTNER_PRIORITY,
                0,
                0);

static __noinline uint32_t bench_ksem(void)
{
	for (uint32_t i = 0; i < ROUND_TRIPS; i++) {
		k_sem_give(&ping);
		k_sem_take(&pong, K_FOREVER);
	}
	return partner_round_trips;
}

static void run_ksem_suite(void)
{
	struct stats st;

	measure(bench_ksem, ROUND_TRIPS, &st);

	/* Warm-up plus RUNS timed runs, ROUND_TRIPS each: any other count means
	 * a give or take was lost. */
	const uint32_t want = (uint32_t)(RUNS + 1) * ROUND_TRIPS;

	report("ksem_pingpong", ROUND_TRIPS, "roundtrip", ROUND_TRIPS, &st, st.last, st.last == want);
}

/* ------------------------------------------------------------------------ */
/* Header lines                                                             */
/* ------------------------------------------------------------------------ */

/* Where the running code is, from the address of a function in this file:
 * ITCM is at local address 0 on both M55 cores; MRAM (XIP) is at
 * 0x80000000. */
static const char *code_region(uintptr_t addr)
{
	if (addr < 0x00100000u) {
		return "itcm";
	}
	if (addr >= 0x80000000u && addr < 0x90000000u) {
		return "mram";
	}
	return "other";
}

static void print_header(void)
{
	/* BENCH-CFG: how the image was BUILT (compile-time facts only). */
	printk("BENCH-CFG fmt=1 app=aen-core-microbench board=%s zephyr=%s cc=%s cc_ver=%d.%d.%d "
	       "opt=%s lto=%d dcache=%d icache=%d fpu=%d fpu_sharing=%d fast_memcpy=%d buf=%s "
	       "runs=%d\n",
	       CONFIG_BOARD_TARGET,
	       KERNEL_VERSION_STRING,
	       CC_ID,
	       CC_MAJOR,
	       CC_MINOR,
	       CC_PATCH,
	       OPT_LEVEL,
	       IS_ENABLED(CONFIG_LTO),
	       IS_ENABLED(CONFIG_DCACHE),
	       IS_ENABLED(CONFIG_ICACHE),
	       IS_ENABLED(CONFIG_FPU),
	       IS_ENABLED(CONFIG_FPU_SHARING),
	       IS_ENABLED(CONFIG_ALP_SDK_FAST_MEMCPY),
	       BUF_REGION,
	       RUNS);

	/*
	 * BENCH-HW: the run-time state.  Most fields are read back from the
	 * core's registers, because Kconfig says what was asked for and the
	 * registers say what happened (a boot stage could have left a cache on
	 * or off):
	 *   SCB->CCR bit 16 (DC) / bit 17 (IC): data / instruction cache enabled
	 *   SCB->CPACR bits 20-23: CP10/CP11 (the FPU and MVE) access granted
	 *   DWT->CTRL NOCYCCNT (bit 25): set if this core has no cycle counter
	 *   MPU->CTRL: bit 0 MPU enabled, bit 2 PRIVDEFENA (addresses no region
	 *     covers fall back to the architectural default memory map).
	 *     ccr_dc=1 alone does not say whether buf_addr is cacheable: that is
	 *     decided by the MPU region (and its MAIR attribute) covering it, or
	 *     by the default map when none does.  This app only reads MPU->CTRL;
	 *     it does not walk the regions, which would mean writing MPU->RNR.
	 * Two fields are NOT hardware reads:
	 *   ktimer_hz: sys_clock_hw_cycles_per_sec(), the kernel timer rate from
	 *     Kconfig/devicetree -- the CPU clock only if the timer runs on it.
	 *   kratio: `1` when the kmin cross-check is armed (SysTick on the CPU
	 *     clock, see kratio_known), `unknown` otherwise.
	 */
	const uintptr_t code = (uintptr_t)&print_header;

	printk("BENCH-HW ktimer_hz=%u kratio=%s code=%s code_addr=0x%08x buf_addr=0x%08x ccr_dc=%d "
	       "ccr_ic=%d cpacr_fpu=%d dwt_cyccnt=%d mpu_ctrl=0x%08x\n",
	       (unsigned int)sys_clock_hw_cycles_per_sec(),
	       kratio_known ? "1" : "unknown",
	       code_region(code),
	       (unsigned int)code,
	       (unsigned int)(uintptr_t)src_buf,
	       (SCB->CCR & SCB_CCR_DC_Msk) ? 1 : 0,
	       (SCB->CCR & SCB_CCR_IC_Msk) ? 1 : 0,
	       ((SCB->CPACR >> 20) & 0xFu) == 0xFu ? 1 : 0,
	       (DWT->CTRL & DWT_CTRL_NOCYCCNT_Msk) ? 0 : 1,
	       (unsigned int)MPU->CTRL);
}

int main(void)
{
	/* Fixed-seed input for the copies and the CRC, and the CRC lookup
	 * table.  Both are set up once, outside every timed region. */
	for (size_t i = 0; i < sizeof(src_buf); i++) {
		src_buf[i] = (uint8_t)rng_next();
	}
	crc32_table_init();

	/* Arm the kernel-counter cross-check only when the kernel timer is the
	 * SysTick AND the SysTick counts the processor clock (SYST_CSR bit 2,
	 * CLKSOURCE).  Zephyr has started the SysTick before main() runs. */
	kratio_known =
	    IS_ENABLED(CONFIG_CORTEX_M_SYSTICK) && (SysTick->CTRL & SysTick_CTRL_CLKSOURCE_Msk) != 0u;

	print_header();

	/* What a timed call costs with an empty body: subtract it mentally from
	 * the 64-byte cases, where it is a visible fraction of the total.  The
	 * same run fixes the offset between the two counters (k_offset) that
	 * every later line's kmin check allows for; this line itself therefore
	 * agrees by construction. */
	struct stats st;

	measure(bench_empty, 1u, &st);
	k_offset = st.kmin > st.min ? st.kmin - st.min : 0u;
	report("overhead", 0u, "call", 1u, &st, 0u, true);

	run_mem_suite();
	run_crc_suite();
	run_mac_suite();
	run_ksem_suite();

	printk("BENCH-DONE results=%u fails=%u dwt_stalls=%u kdisagree=%u\n",
	       n_results,
	       n_fails,
	       n_dwt_stalls,
	       n_kdisagree);
	if (n_fails == 0u && n_dwt_stalls == 0u) {
		printk("RESULT PASS: aen-core-microbench %u results\n", n_results);
	} else {
		printk("RESULT FAIL: %u failed line(s) (%u kmin disagreement(s)), %u DWT stall(s)\n",
		       n_fails,
		       n_kdisagree,
		       n_dwt_stalls);
	}

	/*
	 * Stay busy instead of returning.  When main() returns, the idle thread
	 * executes WFI, and on the Ensemble an idle M55 lets the Secure Enclave
	 * power down the debug port -- the RAM console could then no longer be
	 * read over SWD (docs/debugging-aen.md section 4).  k_busy_wait() spins
	 * without yielding; with CONFIG_LOG=n nothing else needs this thread's
	 * CPU time.
	 */
	for (;;) {
		k_busy_wait(1000);
	}
	return 0;
}
