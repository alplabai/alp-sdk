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
 *     copy candidates   8, 64, 256 B, 4 KiB at three alignments: memcpy(), the
 *                       SDK's word loop (GCC), an LDM/STM loop and, with the
 *                       FPU on, a Helium loop (#3227); all of them with the
 *                       loop and branch info cache (CCR.LOB) off, then on
 *     short memset      12 sizes, 1 to 256 B, at offsets 0, 1 and 3
 *     CRC-32            64 KiB, table-driven and bitwise (same answer)
 *     CRC-16            8 B to 4 KiB, the SDK's alp_crc16_ccitt_false(); the
 *                       Alif CRC engine too when built with crc-hw.conf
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
 *   separate correctness self-check inside one run (e.g. the copy matches its
 *   source); `kok=1` says the line's DWT cycle counts are usable.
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
#include <zephyr/sys/printk.h>
#include <zephyr/version.h>

/* CMSIS-Core: the DWT, DCB/CoreDebug and SCB register blocks. */
#include <cmsis_core.h>

#include <alp/protocol/crc16.h>

/* The CRC engine rows exist only in an image built with crc-hw.conf and
 * crc-hw.overlay (opt-in, see README): they need the SDK's crc_alif driver. */
#if defined(CONFIG_CRC_ALIF)
#include <zephyr/drivers/crc.h>
#endif

#include "copy_kernels.h"
#include "kernels.h"

/* CMakeLists.txt sets this for GCC, the only compiler the SDK's word loop
 * builds with. */
#if defined(AEN_MICROBENCH_COPY_WORD)
#include "alp_fast_memcpy_core.h"
#endif

/* The Helium copy needs the MVE registers, which Zephyr enables (CPACR) only
 * with CONFIG_FPU=y. */
#if defined(COPY_HAS_MVE) && defined(CONFIG_FPU)
#define RUN_COPY_MVE 1
#else
#define RUN_COPY_MVE 0
#endif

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
 * mpu_ctrl in BENCH-HW).
 *
 * SRAM0 IS NOT THIS CORE'S MEMORY.  It is a global bank, and on the
 * reference bench the A32 cluster (BL32 + Linux) and the HP image use it
 * too; the E1M-AEN803 metadata has no HE-owned SRAM0 carve-out big enough
 * for these 128 KiB (the only SRAM0 row, `sram_ipc`, is 64 KiB of IPC
 * space).  So -DAEN_MICROBENCH_BUF_SRAM0=1 is DESTRUCTIVE: it overwrites
 * 128 KiB of SRAM0 that another image may be using.  Use it only on a bench
 * image where nothing else runs from SRAM0, or power-cycle afterwards (see
 * the README).  The buffers go at SRAM0 base + AEN_MICROBENCH_SRAM0_OFFSET
 * (default 0x00200000, i.e. 0x02200000) -- an address chosen so it can be
 * moved, not one known to be free.  CMakeLists.txt writes a linker snippet
 * that places the `.aen_mb_sram0` section there, NOLOAD, so a RAM-run image
 * does not grow by the buffer size.  Both buffers live in ONE struct, so
 * their order and spacing are the same with GNU ld and lld.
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
#ifndef AEN_MICROBENCH_SRAM0_OFFSET
#error "AEN_MICROBENCH_SRAM0_OFFSET comes from CMakeLists.txt with the linker snippet"
#endif
#define BUF_SECTION __attribute__((section(".aen_mb_sram0")))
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

/* One struct for both buffers, so the linker cannot reorder them (lld put
 * dst before src where GNU ld put src first).  32-byte alignment = one M55
 * D-cache line, so the "aligned" cases start on a line boundary whatever
 * the cache setting. */
struct bench_bufs {
	uint8_t src[BIG_LEN + GUARD_LEN] __aligned(32);
	uint8_t dst[BIG_LEN + GUARD_LEN] __aligned(32);
};

static struct bench_bufs BUF_SECTION __aligned(32) bufs;

#define src_buf (bufs.src)
#define dst_buf (bufs.dst)

#if defined(AEN_MICROBENCH_BUF_SRAM0) && AEN_MICROBENCH_BUF_SRAM0
#define BUFS_START (DT_REG_ADDR(DT_NODELABEL(sram0)) + AEN_MICROBENCH_SRAM0_OFFSET)
#define BUFS_END   (BUFS_START + sizeof(struct bench_bufs))

/* The struct is 32-byte aligned; an unaligned offset would make the linker
 * pad it upward, and the range checks below would then be off by up to 31 B. */
BUILD_ASSERT((AEN_MICROBENCH_SRAM0_OFFSET % 32u) == 0u,
             "AEN_MICROBENCH_SRAM0_OFFSET must be a multiple of 32");

/* The buffers must end inside SRAM0. */
BUILD_ASSERT(BUFS_END <= DT_REG_ADDR(DT_NODELABEL(sram0)) + DT_REG_SIZE(DT_NODELABEL(sram0)),
             "AEN_MICROBENCH_SRAM0_OFFSET puts the buffers past the end of SRAM0");

/* Keep a custom offset off the ranges known to be in use: the two seen on
 * the reference bench (a foreign writer at 0x0200A070..0x0200A15F and the
 * shared page at 0x0237F000) and the SDK-declared sram_ipc window.  Clearing
 * these does NOT make the placement safe -- other images use SRAM0 too (see
 * above) -- it only refuses the known collisions. */
#define OVERLAPS(lo, hi) (BUFS_START < (hi) && BUFS_END > (lo))
BUILD_ASSERT(!OVERLAPS(0x0200A070u, 0x0200A160u),
             "SRAM0 buffers overlap the bench's foreign writer at 0x0200A070..0x0200A15F");
BUILD_ASSERT(!OVERLAPS(0x0237F000u, 0x02380000u),
             "SRAM0 buffers overlap the shared page at 0x0237F000");
/* sram_ipc in metadata/e1m_modules/E1M-AEN803.yaml: 64 KiB HE+HP IPC window. */
BUILD_ASSERT(!OVERLAPS(0x023E0000u, 0x023F0000u),
             "SRAM0 buffers overlap the sram_ipc window at 0x023E0000..0x023EFFFF");
#endif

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
 * these is set.  "speed" is -O2, "size" is -Os, "size_aggressive" is -Oz,
 * "debug" is -Og.  The default differs by compiler: GCC builds get
 * SIZE_OPTIMIZATIONS (-Os) and Clang builds SIZE_OPTIMIZATIONS_AGGRESSIVE
 * (-Oz), so a GCC-vs-Clang comparison must pin the level (README).
 * With CONFIG_ALP_SDK=y the SDK's own default, SPEED_OPTIMIZATIONS,
 * applies to both compilers instead (zephyr/Kconfig, #3205). */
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
 * This is called before EVERY workload, not once, and again inside
 * measure() whenever a sample finds the counter disabled.  A J-Link session
 * that detaches after starting the image clears DEMCR.TRCENA, which stops
 * the counter: tan 0.9.0-rc2 reports this as
 * `flash.ram-debugger-detach-clears-trcena`, and on the first silicon run
 * the detach (about 10 ms after start) landed inside memcpy_64k_aligned and
 * gave it min=0.  The kernel cycle counter is read as well (`kmin`) as a
 * cross-check that does not depend on the DWT at all.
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

/* True while both enables are set, i.e. CYCCNT is counting. */
static bool dwt_running(void)
{
#if defined(DCB)
	const bool trcena = (DCB->DEMCR & DCB_DEMCR_TRCENA_Msk) != 0u;
#else
	const bool trcena = (CoreDebug->DEMCR & CoreDebug_DEMCR_TRCENA_Msk) != 0u;
#endif
	return trcena && (DWT->CTRL & DWT_CTRL_CYCCNTENA_Msk) != 0u;
}

/* ------------------------------------------------------------------------ */
/* Loop and branch info cache (SCB->CCR.LOB)                                */
/* ------------------------------------------------------------------------ */

/*
 * Armv8.1-M caches the branch of a low-overhead loop (LE, LETP) when CCR.LOB
 * (bit 19) is set.  Who started the image decides how the bit is found here,
 * so the copy lines are timed with it off and again with it on.  A core
 * without the bit, such as the Cortex-M33, has one pass.
 *
 * WHAT A CHANGE NEEDS: privileged mode, the write, then DSB and ISB (Arm,
 * "Cortex-M55 Devices Generic User Guide", 101273 r1p1, "Enabling the branch
 * cache").  The ISB, being a context synchronization event, also empties the
 * cache (Arm, "Armv8-M Architecture Reference Manual", DDI0553 B.z, B3.28 and
 * B3.35), so switching it off leaves nothing behind.
 *
 * INTERRUPTS stay enabled, and one that lands inside a low-overhead loop does
 * no harm: exception entry and return are context synchronization events too,
 * which empty the cache, and an LE or LETP with nothing cached executes as an
 * instruction and fills it again (DDI0553 B3.28).  It only costs that run some
 * cycles, which the minimum discards.
 */
#if defined(SCB_CCR_LOB_Msk)
#define LOB_PASSES 2u
#else
#define LOB_PASSES 1u
#endif

static bool lob_is_on(void)
{
#if defined(SCB_CCR_LOB_Msk)
	return (SCB->CCR & SCB_CCR_LOB_Msk) != 0u;
#else
	return false;
#endif
}

/* Returns whether the bit now reads as asked. */
static bool lob_set(bool on)
{
#if defined(SCB_CCR_LOB_Msk)
	if (on) {
		SCB->CCR |= SCB_CCR_LOB_Msk;
	} else {
		SCB->CCR &= ~SCB_CCR_LOB_Msk;
	}
	__DSB();
	__ISB();
#endif
	return lob_is_on() == on;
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
 * -Os does not do.  Three things prevent that: measure() is noipa on GCC
 * (no inlining, no cloning) and noinline on Clang, every bench_* function is
 * __noinline, and measure() calls through a `volatile` copy of the pointer,
 * which the compiler must read back at run time and so cannot resolve to a
 * known function.  Even if a compiler did clone measure(), the clone would
 * still make that same indirect call, so the timed body cannot change.
 * Every timed run is one real indirect call; the `overhead` line reports
 * what that call costs.
 */
typedef uint32_t (*bench_fn)(void);

struct stats {
	uint32_t min;   /* fastest run, DWT cycles (divided by `per`)        */
	uint32_t med;   /* median run, DWT cycles (divided by `per`)         */
	uint32_t kmin;  /* fastest run on the kernel cycle counter, the check */
	uint32_t last;  /* return value of the last run                      */
	uint32_t calls; /* times fn ran, warm-up and redone samples included */
};

static unsigned int n_results;
static unsigned int n_fails;       /* lines with ok=0: wrong answer          */
static unsigned int n_timing_warn; /* lines with kok=0: DWT figure suspect   */
static unsigned int n_dwt_stalls;  /* of those, DWT stopped for a whole run  */
static unsigned int n_dwt_rearm;   /* samples redone after a DWT re-arm      */

/* Redone samples allowed per workload before a sample is kept as it is (and
 * then shows up as kok=0: a stall or a kmin disagreement). */
#define DWT_REARM_MAX 8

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

/* Agreement tolerance: 3 % of the DWT figure, plus 64 cycles per sample for
 * the timer-read jitter, which matters only for the shortest workloads, plus
 * 2 because min, kmin and the offset are each rounded down.  min and kmin are
 * already divided by `per`, so the jitter share is too. */
static bool kmin_agrees(const struct stats *st, uint32_t per)
{
	const int64_t expect = (int64_t)st->min + (int64_t)(k_offset / per);
	const int64_t diff   = (int64_t)st->kmin - expect;
	const int64_t tol    = (int64_t)st->min * 3 / 100 + (int64_t)(64u / per) + 2;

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
 * sample (1 for a whole call; ROUND_TRIPS for the k_sem loop; SMALL_CALLS
 * for the short memset() loop).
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
 *
 * Each sample checks that the DWT counter is enabled just before d0 and just
 * after d1.  If it was off at either point (a debugger detach cleared
 * TRCENA), the sample is thrown away, the counter re-armed and the sample
 * run again, up to DWT_REARM_MAX times per workload; each redo counts in
 * `dwt_rearm` on the BENCH-DONE line.  The two checks sit inside the
 * kernel-counter window but outside the DWT window, so they add a constant
 * to kmin that the overhead offset already covers.  Every workload repeats
 * the same work, so a redone sample is as valid as the one it replaces.
 */
/* GCC's noipa also forbids cloning measure() for a constant `fn`; Clang has
 * no noipa (it would warn and ignore it), so Clang gets plain noinline. */
#if defined(__GNUC__) && !defined(__clang__)
#define MEASURE_ATTR __attribute__((noipa))
#else
#define MEASURE_ATTR __noinline
#endif

static MEASURE_ATTR void measure(bench_fn fn, uint32_t per, struct stats *st)
{
	bench_fn volatile call = fn; /* see the bench_fn comment above */
	uint32_t     samples[RUNS];
	uint32_t     kbest  = UINT32_MAX;
	unsigned int rearms = 0u;

	dwt_arm();
	st->last  = call(); /* warm-up: fills the I-cache, faults in nothing else */
	st->calls = 1u;

	for (int r = 0; r < RUNS;) {
		const uint32_t k0     = k_cycle_get_32();
		const bool     on_pre = dwt_running();
		const uint32_t d0     = DWT->CYCCNT;

		compiler_barrier();
		st->last = call();
		compiler_barrier();

		const uint32_t d1      = DWT->CYCCNT;
		const bool     on_post = dwt_running();
		const uint32_t k1      = k_cycle_get_32();

		st->calls++;
		if ((!on_pre || !on_post) && rearms < DWT_REARM_MAX) {
			dwt_arm();
			rearms++;
			n_dwt_rearm++;
			continue; /* redo this sample */
		}

		/* Unsigned subtraction is wrap-safe for any run shorter than
		 * one counter period (2^32 cycles, 26.8 s at 160 MHz). */
		samples[r] = (d1 - d0) / per;
		if ((k1 - k0) / per < kbest) {
			kbest = (k1 - k0) / per;
		}
		r++;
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
 *         kmin=<cyc> sum=0x<8 hex> ok=<0|1> kok=<0|1>
 *
 * `n` is how much work one unit is (bytes, elements, or round trips per
 * timed call); `unit` says what min/med are cycles OF; `per` is what the
 * samples were divided by: n for a round-trip line, SMALL_CALLS for a short
 * memset() line, 1 otherwise.
 *
 * Two separate verdicts:
 *   ok  -- CORRECTNESS: the caller's self-check (right answer, in bounds).
 *   kok -- TIMING: the DWT figures are usable.  0 when the DWT counter
 *          stopped for a whole run (min == 0 while kmin > 0), or, when the
 *          counter ratio is known, when kmin disagrees with min.
 * A timing problem never sets ok=0: the work was still done right, only its
 * DWT cycle count is suspect.  Keep this format stable: the matrix tooling
 * parses it (fmt=2 in BENCH-CFG).
 */
static void report(const char         *name,
                   uint32_t            n,
                   const char         *unit,
                   uint32_t            per,
                   const struct stats *st,
                   uint32_t            sum,
                   bool                ok)
{
	/* A zero DWT minimum next to a non-zero kernel minimum means the DWT
	 * counter stopped for a whole run; its min/med are not usable.  A counter
	 * that stopped for PART of a run is caught by the kmin agreement check. */
	const bool stalled = st->min == 0u && st->kmin > 0u;
	const bool kok     = !stalled && (!kratio_known || kmin_agrees(st, per));

	printk("BENCH name=%s n=%u unit=%s min=%u med=%u kmin=%u sum=0x%08x ok=%d kok=%d\n",
	       name,
	       (unsigned int)n,
	       unit,
	       (unsigned int)st->min,
	       (unsigned int)st->med,
	       (unsigned int)st->kmin,
	       (unsigned int)sum,
	       ok ? 1 : 0,
	       kok ? 1 : 0);

	n_results++;
	if (!ok) {
		n_fails++;
	}
	if (!kok) {
		n_timing_warn++;
	}
	if (stalled) {
		n_dwt_stalls++; /* a subset of n_timing_warn, shown on its own */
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
typedef void *(*copy_impl)(void *, const void *, size_t);

/* The copy under test: the C library's memcpy, or one of the candidates of
 * #3227.  All go through this pointer and bench_copy(), so they pay the same
 * call. */
static copy_impl volatile copy_fn                       = memcpy;
static void *(*volatile memset_fn)(void *, int, size_t) = memset;

/* Arguments for the current copy case.  Plain globals keep the bench_fn
 * signature argument-free. */
static uint8_t       *cur_dst;
static const uint8_t *cur_src;
static size_t         cur_len;

static __noinline uint32_t bench_copy(void)
{
	(void)copy_fn(cur_dst, cur_src, cur_len);
	return 0u;
}

static __noinline uint32_t bench_memset(void)
{
	(void)memset_fn(cur_dst, MEMSET_VALUE, cur_len);
	return 0u;
}

/* A short fill takes a few dozen cycles, about what the harness itself costs
 * (`overhead`), so one timed run makes SMALL_CALLS of them and the line
 * reports cycles per call.  That figure includes this loop's own cost: a
 * branch, a counter and three volatile or global reads.  It is the same for
 * every size, so compare lines with each other and between builds of the
 * same compiler. */
#define SMALL_CALLS 100u

static __noinline uint32_t bench_memset_small(void)
{
	for (uint32_t i = 0; i < SMALL_CALLS; i++) {
		(void)memset_fn(cur_dst, MEMSET_VALUE, cur_len);
	}
	return 0u;
}

/* FNV-1a of the whole source buffer right after it was filled (main()).  A
 * different hash later means another bus master wrote the source. */
static uint32_t src_sum;

static bool src_intact(void)
{
	return fnv1a(src_buf, sizeof(src_buf)) == src_sum;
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

/* Every byte of [cur_dst, cur_dst+len) must be the fill value. */
static bool fill_intact(size_t len)
{
	for (size_t i = 0; i < len; i++) {
		if (cur_dst[i] != MEMSET_VALUE) {
			return false;
		}
	}
	return true;
}

static void run_memset_case(const char *size_name, size_t len, bool misaligned)
{
	char         name[40];
	struct stats st;

	cur_dst = dst_buf + (misaligned ? MIS_DST : 0u);
	cur_len = len;

	/* Prefill dst so the guard check and the checksum see only what this
	 * case wrote.  Every timed run writes the same bytes again, so the
	 * result after RUNS runs equals the result after one. */
	memset(dst_buf, GUARD_BYTE, sizeof(dst_buf));

	snprintk(name, sizeof(name), "memset_%s_%s", size_name, misaligned ? "misaligned" : "aligned");

	measure(bench_memset, 1u, &st);

	/*
	 * All checks run after the timed runs, outside every timed window.  The
	 * checksum is taken FIRST and taken again after the content checks: if
	 * something else wrote the buffer in between (SRAM0 is shared with other
	 * bus masters), the two hashes differ and the line is ok=0.  Checking
	 * before hashing alone is not enough -- a write that lands between the
	 * check and the hash gives ok=1 next to a wrong sum.
	 */
	const uint32_t sum = fnv1a(cur_dst, len);
	bool           ok  = fill_intact(len) && guards_intact(cur_dst, len);

	ok = ok && fnv1a(cur_dst, len) == sum;

	report(name, (uint32_t)len, "call", 1u, &st, sum, ok);
}

/* A copy's destination starts this far into dst_buf, so there are guard bytes
 * in front of it; 32 keeps the alignment phase of the buffer. */
#define COPY_DST_BASE 32u
/* Guard bytes checked behind a copy. */
#define COPY_TAIL_GUARD 16u
/* The self-test tries every length up to here at every offset pair. */
#define COPY_SELFTEST_LEN 96u

static bool all_guard(const uint8_t *p, size_t len)
{
	for (size_t i = 0; i < len; i++) {
		if (p[i] != GUARD_BYTE) {
			return false;
		}
	}
	return true;
}

/* The copy held against a plain byte compare, with every byte in front of it
 * and COPY_TAIL_GUARD bytes behind it still GUARD_BYTE. */
static bool copy_correct(const uint8_t *dst, const uint8_t *src, size_t len)
{
	for (size_t i = 0; i < len; i++) {
		if (dst[i] != src[i]) {
			return false;
		}
	}
	return all_guard(dst_buf, (size_t)(dst - dst_buf)) && all_guard(dst + len, COPY_TAIL_GUARD);
}

/* The timed sizes are all multiples of 8, so they never reach a candidate's
 * byte and word tails.  This does, untimed: lengths 0..COPY_SELFTEST_LEN at
 * source and destination offsets 0..3. */
static bool copy_selftest(const char *prefix, copy_impl impl)
{
	copy_fn = impl;

	for (size_t len = 0; len <= COPY_SELFTEST_LEN; len++) {
		for (size_t off = 0; off < 16u; off++) {
			const uint8_t *src = src_buf + (off & 3u);
			uint8_t       *dst = dst_buf + COPY_DST_BASE + (off >> 2);

			memset(dst_buf, GUARD_BYTE, COPY_DST_BASE + COPY_SELFTEST_LEN + 32u);
			if (copy_fn(dst, src, len) != dst || !copy_correct(dst, src, len)) {
				/* The first failing case.  Not a BENCH line, so the
				 * parsers of the matrix skip it. */
				printk("COPY-SELFTEST FAIL %s lob=%d len=%u src_off=%u dst_off=%u\n",
				       prefix,
				       lob_is_on() ? 1 : 0,
				       (unsigned int)len,
				       (unsigned int)(off & 3u),
				       (unsigned int)(off >> 2));
				return false;
			}
		}
	}
	return true;
}

static void run_copy_case(const char *prefix,
                          copy_impl   impl,
                          bool        impl_ok,
                          const char *size_name,
                          size_t      len,
                          const char *align_name,
                          size_t      src_off,
                          size_t      dst_off,
                          const char *suffix)
{
	char         name[40];
	struct stats st;

	copy_fn = impl;
	cur_dst = dst_buf + COPY_DST_BASE + dst_off;
	cur_src = src_buf + src_off;
	cur_len = len;

	memset(dst_buf, GUARD_BYTE, sizeof(dst_buf));
	snprintk(name, sizeof(name), "%s_%s_%s%s", prefix, size_name, align_name, suffix);

	measure(bench_copy, 1u, &st);

	/* Hash, check, hash again, as in run_memset_case().  The source must
	 * also still hold the fixed-seed bytes it was filled with. */
	const uint32_t sum = fnv1a(cur_dst, len);
	bool           ok  = impl_ok && copy_correct(cur_dst, cur_src, len) && src_intact();

	ok = ok && fnv1a(cur_dst, len) == sum;

	report(name, (uint32_t)len, "call", 1u, &st, sum, ok);
}

/* A "copy" that copies nothing: what bench_copy() and the call through
 * copy_fn cost by themselves. */
static __noinline void *copy_nothing(void *dst, const void *src, size_t n)
{
	ARG_UNUSED(src);
	ARG_UNUSED(n);
	return dst;
}

/*
 * The memcpy() candidates of #3227, one candidate after the other, so that a
 * fault in one loses no line of those before it (copy_mve is last).  Each is
 * timed with CCR.LOB off, under the plain names, then with it on, under the
 * same names ending in `_lob`; the bit is put back at the end.  With it off,
 * the C library's 64-byte aligned case is the memcpy_64_aligned line above,
 * which ran in the state the image started in, so it is not timed twice.
 * `off1`: source and destination both 1 byte past a 32-byte boundary (same
 * phase).  `srcoff1`: only the source (different phase).
 */
static void run_copy_suite(void)
{
	static const struct {
		const char *prefix;
		copy_impl   fn;
	} variants[] = {
		{ "memcpy", memcpy },
#if defined(AEN_MICROBENCH_COPY_WORD)
		{ "copy_word", alp_fast_memcpy_core },
#endif
		{ "copy_ldm", copy_ldm },
#if RUN_COPY_MVE
		{ "copy_mve", copy_mve },
#endif
	};
	static const struct {
		const char *name;
		size_t      len;
	} sizes[] = { { "8", 8u }, { "64", 64u }, { "256", 256u }, { "4k", 4096u } };
	static const struct {
		const char *name;
		size_t      src_off, dst_off;
	} aligns[] = { { "aligned", 0u, 0u }, { "off1", 1u, 1u }, { "srcoff1", 1u, 0u } };

	static const char *const suffixes[] = { "", "_lob" }; /* by pass: LOB off, on */

	const bool lob_before = lob_is_on();

	/* The baseline of the memcpy_* and copy_* lines of each pass. */
	for (size_t p = 0; p < LOB_PASSES; p++) {
		const bool   set_ok = lob_set(p != 0u);
		char         name[40];
		struct stats st;

		copy_fn = copy_nothing;
		cur_dst = dst_buf + COPY_DST_BASE;
		cur_src = src_buf;
		cur_len = 0u;
		snprintk(name, sizeof(name), "copy_overhead%s", suffixes[p]);
		measure(bench_copy, 1u, &st);
		report(name, 0u, "call", 1u, &st, 0u, set_ok);
	}

	for (size_t v = 0; v < ARRAY_SIZE(variants); v++) {
		for (size_t p = 0; p < LOB_PASSES; p++) {
			/* Directly before the first line of this candidate and pass.
			 * A bit that did not take makes the lines ok=0. */
			const bool set_ok  = lob_set(p != 0u);
			const bool impl_ok = copy_selftest(variants[v].prefix, variants[v].fn) && set_ok;

			for (size_t s = 0; s < ARRAY_SIZE(sizes); s++) {
				for (size_t a = 0; a < ARRAY_SIZE(aligns); a++) {
					if (p == 0u && variants[v].fn == memcpy && sizes[s].len == 64u &&
					    aligns[a].src_off == 0u) {
						continue;
					}
					run_copy_case(variants[v].prefix,
					              variants[v].fn,
					              impl_ok,
					              sizes[s].name,
					              sizes[s].len,
					              aligns[a].name,
					              aligns[a].src_off,
					              aligns[a].dst_off,
					              suffixes[p]);
				}
			}
		}
	}

	(void)lob_set(lob_before);
}

/* One short fill, `off` bytes past a 32-byte boundary.  Same checks, in the
 * same order, as run_memset_case(). */
static void run_small_memset_case(size_t len, size_t off)
{
	char         name[40];
	struct stats st;

	cur_dst = dst_buf + off;
	cur_len = len;
	memset(dst_buf, GUARD_BYTE, sizeof(dst_buf));
	snprintk(name, sizeof(name), "memset_%u_off%u", (unsigned int)len, (unsigned int)off);

	measure(bench_memset_small, SMALL_CALLS, &st);

	const uint32_t sum = fnv1a(cur_dst, len);
	bool           ok  = fill_intact(len) && guards_intact(cur_dst, len);

	ok = ok && fnv1a(cur_dst, len) == sum;

	report(name, (uint32_t)len, "call", SMALL_CALLS, &st, sum, ok);
}

/* The sizes where a memset()'s set-up and tail code, not its main loop,
 * decide the cost: either side of a word, of two and of four, then whole
 * blocks.  To reach an 8-byte boundary, offset 1 needs seven bytes (a byte, a
 * halfword and a word store) and offset 3 needs five (a byte and a word). */
static void run_small_memset_suite(void)
{
	static const uint16_t sizes[] = { 1, 4, 7, 8, 15, 16, 31, 32, 48, 64, 128, 256 };

	for (size_t i = 0; i < ARRAY_SIZE(sizes); i++) {
		run_small_memset_case(sizes[i], 0u);
		run_small_memset_case(sizes[i], 1u);
		run_small_memset_case(sizes[i], MIS_DST);
	}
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

	const bool libc_ok = copy_selftest("memcpy", memcpy);

	for (size_t i = 0; i < ARRAY_SIZE(sizes); i++) {
		run_copy_case(
		    "memcpy", memcpy, libc_ok, sizes[i].name, sizes[i].len, "aligned", 0u, 0u, "");
		run_copy_case("memcpy",
		              memcpy,
		              libc_ok,
		              sizes[i].name,
		              sizes[i].len,
		              "misaligned",
		              MIS_SRC,
		              MIS_DST,
		              "");
	}
	for (size_t i = 0; i < ARRAY_SIZE(sizes); i++) {
		run_memset_case(sizes[i].name, sizes[i].len, false);
		run_memset_case(sizes[i].name, sizes[i].len, true);
	}
	run_small_memset_suite();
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

	/* The two methods must agree on the 64 KiB buffer as well, and the
	 * buffer must still hold its fixed-seed bytes (two kernels agreeing on
	 * corrupted input would otherwise pass with a wrong sum). */
	const bool same = st_tbl.last == st_bit.last && src_intact();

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

	/* Every call measure() made (warm-up, RUNS timed runs and any redone
	 * samples) did ROUND_TRIPS round trips: any other count means a give or
	 * take was lost. */
	const uint32_t want = st.calls * ROUND_TRIPS;

	/* The checksum leaves out the round trips of redone samples, so it is
	 * (RUNS + 1) * ROUND_TRIPS = 0x5208 on every clean run whatever the
	 * number of DWT re-arms. */
	const uint32_t redone = st.calls - (uint32_t)(RUNS + 1);
	const uint32_t sum    = st.last - redone * ROUND_TRIPS;

	report("ksem_pingpong", ROUND_TRIPS, "roundtrip", ROUND_TRIPS, &st, sum, st.last == want);
}

/* ------------------------------------------------------------------------ */
/* Workload 5: CRC-16/CCITT-FALSE, at bridge frame sizes                    */
/* ------------------------------------------------------------------------ */

typedef uint16_t (*crc16_impl)(uint16_t seed, const uint8_t *buf, size_t len);

/* The implementation under test, called through a volatile pointer: the
 * compiler cannot lift a repeated CRC of unchanged input out of the loop,
 * not even under LTO, and both implementations pay the same call. */
static crc16_impl volatile crc16_fn;
static uint32_t cur_calls;

static __noinline uint32_t bench_crc16(void)
{
	uint16_t crc = 0u;

	for (uint32_t i = 0; i < cur_calls; i++) {
		crc = crc16_fn(ALP_CRC16_CCITT_FALSE_INIT, cur_src, cur_len);
	}
	return crc;
}

/* A running CRC that is not 0xFFFF, for the chained-call checks. */
#define CRC16_OTHER_SEED 0x1D0Fu

/* `impl` must agree with the C version and the bitwise oracle from the normal
 * seed, and from another seed when the buffer is folded in two calls. */
static bool crc16_agrees(crc16_impl impl, const uint8_t *buf, size_t len)
{
	const uint16_t init = ALP_CRC16_CCITT_FALSE_INIT;
	const uint16_t want = crc16_bitwise(init, buf, len);

	if (crc16_sdk(init, buf, len) != want || impl(init, buf, len) != want) {
		return false;
	}

	const uint16_t chained = crc16_bitwise(CRC16_OTHER_SEED, buf, len);
	const size_t   cuts[]  = { 1u, 4u, len / 2u, len - 1u };

	for (size_t i = 0; i < ARRAY_SIZE(cuts); i++) {
		const size_t   k    = cuts[i];
		const uint16_t head = impl(CRC16_OTHER_SEED, buf, k);

		if (impl(head, buf + k, len - k) != chained) {
			return false;
		}
	}
	return true;
}

/*
 * One line per size.  Up to 256 B one timed run makes SMALL_CALLS calls, as
 * the short memset() lines do, so those cycles are per call and include the
 * loop around the calls.  The 4 KiB runs are one call each.  `off1` starts
 * one byte past a 32-byte boundary.
 */
static void run_crc16_cases(const char *prefix, crc16_impl impl, bool impl_ok)
{
	static const struct {
		const char *name;
		uint16_t    len;
		uint8_t     off;
	} cases[] = {
		{ "8", 8u, 0u },     { "64", 64u, 0u },        { "256", 256u, 0u },
		{ "4k", 4096u, 0u }, { "4k_off1", 4096u, 1u },
	};
	static const uint8_t check[] = { '1', '2', '3', '4', '5', '6', '7', '8', '9' };

	/* The standard check value: 0x29B1 for this CRC. */
	impl_ok  = impl_ok && alp_crc16_ccitt_false(check, sizeof(check)) == 0x29B1u &&
	           crc16_agrees(impl, check, sizeof(check));
	crc16_fn = impl;

	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		char         name[40];
		struct stats st;

		cur_src   = src_buf + cases[i].off;
		cur_len   = cases[i].len;
		cur_calls = cases[i].len <= 256u ? SMALL_CALLS : 1u;
		snprintk(name, sizeof(name), "%s_%s", prefix, cases[i].name);

		measure(bench_crc16, cur_calls, &st);

		const bool ok = impl_ok &&
		                st.last == crc16_bitwise(ALP_CRC16_CCITT_FALSE_INIT, cur_src, cur_len) &&
		                crc16_agrees(impl, cur_src, cur_len) && src_intact();

		report(name, (uint32_t)cur_len, "call", cur_calls, &st, st.last, ok);
	}
}

#if defined(CONFIG_CRC_ALIF)
static const struct device *const crc_dev = DEVICE_DT_GET(DT_NODELABEL(crc0));

/* The same CRC on the Alif engine through the Zephyr CRC class API.  The
 * whole begin/update/finish sequence is what a caller would pay, so it is
 * what gets timed; begin takes the driver's semaphore (threads only).  A
 * failed driver call returns 0, which the checks report as ok=0. */
static __noinline uint16_t crc16_hw(uint16_t seed, const uint8_t *buf, size_t len)
{
	struct crc_ctx ctx = {
		.type       = CRC16_CCITT,
		.polynomial = CRC16_CCITT_POLY,
		.seed       = seed,
		.reversed   = 0u,
	};

	if (crc_begin(crc_dev, &ctx) != 0) {
		return 0u;
	}

	const int update = crc_update(crc_dev, &ctx, buf, len);
	const int finish = crc_finish(crc_dev, &ctx);

	return (update == 0 && finish == 0) ? (uint16_t)ctx.result : 0u;
}
#endif

static void run_crc16_suite(void)
{
	run_crc16_cases("crc16_table", crc16_sdk, true);
#if defined(CONFIG_CRC_ALIF)
	/* A device that is not ready makes every crc16_hw_* line ok=0. */
	run_crc16_cases("crc16_hw", crc16_hw, device_is_ready(crc_dev));
#endif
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
	/* BENCH-CFG: how the image was BUILT (compile-time facts only).  dcache=
	 * is the Kconfig request; whether the cache is really on is ccr_dc= in
	 * BENCH-HW, and the two can differ.  alp_sdk=1 marks an image that links
	 * the SDK (the control row for fast_memcpy=1). */
	printk("BENCH-CFG fmt=2 app=aen-core-microbench board=%s zephyr=%s cc=%s cc_ver=%d.%d.%d "
	       "opt=%s lto=%d dcache=%d icache=%d fpu=%d fpu_sharing=%d alp_sdk=%d fast_memcpy=%d "
	       "fast_memset=%d crc_hw=%d buf=%s runs=%d copy_word=%d copy_mve=%d\n",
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
	       IS_ENABLED(CONFIG_ALP_SDK),
	       IS_ENABLED(CONFIG_ALP_SDK_FAST_MEMCPY),
	       IS_ENABLED(CONFIG_ALP_SDK_FAST_MEMSET),
	       IS_ENABLED(CONFIG_CRC_ALIF),
	       BUF_REGION,
	       RUNS,
	       IS_ENABLED(AEN_MICROBENCH_COPY_WORD),
	       RUN_COPY_MVE);

	/*
	 * BENCH-HW: the run-time state.  Most fields are read back from the
	 * core's registers, because Kconfig says what was asked for and the
	 * registers say what happened (a boot stage could have left a cache on
	 * or off):
	 *   SCB->CCR bit 16 (DC) / bit 17 (IC): data / instruction cache enabled.
	 *     A DCACHE=n Zephyr does not turn off a D-cache that is already on,
	 *     so DC can read 1 on such a build.  `tan flash --ram` from
	 *     v0.9.0-rc5 resets the caches before the load, unless J-Link does
	 *     not report the expected data cache size.  The app reports the
	 *     register as it finds it and never changes the D-cache or the
	 *     I-cache (only LOB, below).
	 *   SCB->CCR bit 19 (LOB): the loop and branch info cache of Armv8.1-M,
	 *     which the low-overhead loops (DLS/LE, DLSTP/LETP) use.  This is the
	 *     state the image started in, under which every line outside the copy
	 *     suite runs; the copy suite sets its own (see lob_set()).
	 *   SCB->CPACR (0xE000ED88, the CPACR of the security state this code
	 *     runs in -- not CPACR_NS, not NSACR): CP10 is bits 20-21 and CP11
	 *     bits 22-23, two bits each, 0b00 = no access, 0b01 = privileged
	 *     only, 0b11 = full.  Zephyr grants privileged-only access (field
	 *     0x5) unless CONFIG_USERSPACE=y (field 0xF), so cpacr_cp10_11 is
	 *     the raw 4-bit field and cpacr_fpu=1 means both CP10 and CP11 grant
	 *     some access, i.e. FPU/MVE instructions can execute here.
	 *   DWT->CTRL NOCYCCNT (bit 25): set if this core has no cycle counter
	 *   MPU->CTRL: bit 0 MPU enabled, bit 2 PRIVDEFENA (addresses no region
	 *     covers fall back to the architectural default memory map).
	 *     ccr_dc=1 alone does not say whether buf_addr is cacheable: that is
	 *     decided by the MPU region (and its MAIR attribute) covering it, or
	 *     by the default map when none does.  This app only reads MPU->CTRL;
	 *     it does not walk the regions, which would mean writing MPU->RNR.
	 * Three fields are NOT hardware reads:
	 *   ktimer_hz: sys_clock_hw_cycles_per_sec(), the kernel timer rate from
	 *     Kconfig/devicetree -- the CPU clock only if the timer runs on it.
	 *   kratio: `1` when the kmin cross-check is armed (SysTick on the CPU
	 *     clock, see kratio_known), `unknown` otherwise.
	 *   src_sum: FNV-1a of the freshly filled source buffer; the same in
	 *     every configuration, so a different value means the fill itself
	 *     went wrong before any workload ran.
	 */
	const uintptr_t code   = (uintptr_t)&print_header;
	const uint32_t  cp1011 = (SCB->CPACR >> 20) & 0xFu;
	const bool      fpu_on = (cp1011 & 0x3u) != 0u && (cp1011 & 0xCu) != 0u;

	printk("BENCH-HW ktimer_hz=%u kratio=%s code=%s code_addr=0x%08x buf_addr=0x%08x ccr_dc=%d "
	       "ccr_ic=%d ccr_lob=%d cpacr_cp10_11=0x%x cpacr_fpu=%d dwt_cyccnt=%d mpu_ctrl=0x%08x "
	       "src_sum=0x%08x\n",
	       (unsigned int)sys_clock_hw_cycles_per_sec(),
	       kratio_known ? "1" : "unknown",
	       code_region(code),
	       (unsigned int)code,
	       (unsigned int)(uintptr_t)src_buf,
	       (SCB->CCR & SCB_CCR_DC_Msk) ? 1 : 0,
	       (SCB->CCR & SCB_CCR_IC_Msk) ? 1 : 0,
	       lob_is_on() ? 1 : 0,
	       (unsigned int)cp1011,
	       fpu_on ? 1 : 0,
	       (DWT->CTRL & DWT_CTRL_NOCYCCNT_Msk) ? 0 : 1,
	       (unsigned int)MPU->CTRL,
	       (unsigned int)src_sum);
}

int main(void)
{
	/* Fixed-seed input for the copies and the CRC, and the CRC lookup
	 * table.  Both are set up once, outside every timed region. */
	for (size_t i = 0; i < sizeof(src_buf); i++) {
		src_buf[i] = (uint8_t)rng_next();
	}
	src_sum = fnv1a(src_buf, sizeof(src_buf));
	crc32_table_init();

	/* Arm the kernel-counter cross-check only when the kernel timer is the
	 * SysTick AND the SysTick counts the processor clock (SYST_CSR bit 2,
	 * CLKSOURCE).  Zephyr has started the SysTick before main() runs. */
	kratio_known =
	    IS_ENABLED(CONFIG_CORTEX_M_SYSTICK) && (SysTick->CTRL & SysTick_CTRL_CLKSOURCE_Msk) != 0u;

	print_header();

	/* What a timed call costs with an empty body: subtract it mentally from
	 * the short cases, where it is a visible fraction of the total (the
	 * memcpy_* and copy_* lines have their own baseline, copy_overhead).
	 * The same run fixes the offset between the two counters (k_offset) that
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
	run_crc16_suite();
	run_copy_suite();

	printk("BENCH-DONE results=%u fails=%u timing_warnings=%u dwt_stalls=%u dwt_rearm=%u\n",
	       n_results,
	       n_fails,
	       n_timing_warn,
	       n_dwt_stalls,
	       n_dwt_rearm);

	/* PASS/FAIL is correctness only.  Timing warnings ride on the same line
	 * so a PASS with unusable DWT figures is visible at a glance. */
	if (n_fails == 0u) {
		printk("RESULT PASS: aen-core-microbench %u results timing_warnings=%u\n",
		       n_results,
		       n_timing_warn);
	} else {
		printk("RESULT FAIL: aen-core-microbench %u wrong-answer line(s) timing_warnings=%u\n",
		       n_fails,
		       n_timing_warn);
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
