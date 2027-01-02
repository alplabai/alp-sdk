# CPU benchmarks: compiler, optimisation level and C library

This page publishes the CPU measurements behind three alp-sdk build
decisions: Clang/LLVM as the planned default Cortex-M compiler (#3200), `-O2`
as the default optimisation level for SDK images (#3205), and the measured
approach to hand-optimised kernels (#3227). The tables are for the AEN
Cortex-M55; one section near the end covers the RZ/V2N Cortex-A55 under Linux
(#3205). Every figure was measured
on Alp Lab hardware and copied from the issue or change that recorded it.

**These figures are a dated snapshot, December 2026.** They hold for the
toolchains, Zephyr revision and core named next to each table. A newer
compiler, Zephyr or picolibc can move them. The broader benchmark suite
that will replace this page with per-release tables is #3205.

## Summary

- On the E1M-AEN803 M55-HE, the same C source built with Clang ran up to
  3x faster than the GCC build (a Q15 FIR, where Clang emits Helium and GCC
  14 does not), and never more than 0.1 % slower.
- GCC at `-O3` changed no timing by more than 7 cycles, so the gap comes from
  the compiler back end, not the optimisation level.
- `-O2` instead of `-Os` made `memcpy` and `memset` 5 to 19 times faster,
  mostly because `-O2` links picolibc's speed build. That is why SDK images
  now default to `-O2`.
- With the FPU enabled, picolibc's `memset` switches to an assembly routine
  that is about 40 % slower than its own generic C version on the M55. A
  faster routine, 3.1 times the speed of the current one, is submitted
  upstream (picolibc/picolibc#1521); alp-sdk images do not contain it yet.
  `-O2` M55 images with the FPU on use the SDK's own `memset` instead
  (table 4).
- Link-time optimisation (LTO) brings little on this benchmark: 3 of 54 results
  changed by more than 2 % with GCC and 1 of 54 with Clang (table 5).
- The Alif CRC engine is slower than the C table for CRC-16 at every size
  measured, with GCC and with Clang. Use the C table (table 6).
- On the RZ/V2N Cortex-A55, the CMSIS-DSP Neon paths made a 32x32 `f32` matrix
  product 7.8 times as fast as GCC's own code at `-O3`, and a 64-tap `f32` FIR
  slower (0.86).

## Hardware

| Item | Value |
|---|---|
| SoM | E1M-AEN803 (Alif Ensemble E8) for tables 1 and 2; an Alif Ensemble E8 for table 3 (its SoM SKU is not recorded) |
| Core | Cortex-M55, high-efficiency core (M55-HE) |
| Board target | `alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he` for tables 1 and 2; not recorded for table 3 |
| Core clock | 160 MHz for table 1; not recorded for tables 2 and 3 |
| Code placement | ITCM, RAM-run (table 1; table 2's app links its M55-HE image into ITCM) or TCM (table 3). No XIP from MRAM in any table |

Each table below names its own toolchain, Zephyr revision and method,
because the measurements were taken separately. The hardware for tables 4, 5
and 6 is in their setup paragraphs.

## Table 1: Clang vs GCC on the same C source (#3200)

**Setup.** One Zephyr image links two copies of the same benchmark C file:
one built by the Zephyr SDK's GCC, one built by Clang with its symbols
renamed with a `cl_` prefix. Both copies run against the same kernel, the
same inputs and in the same run, so the comparison is A/B inside one image.

| Item | Value |
|---|---|
| Zephyr | v4.4.1 |
| GCC | Zephyr SDK 1.0.1 `arm-zephyr-eabi` (GCC 14.3.0), `-O2` |
| Clang | Ubuntu clang 21.1.8, `-O2` (not the Zephyr SDK's LLVM; see the caveats) |
| Kconfig | `CONFIG_FPU=y`, `CONFIG_FP_SOFTABI=y` |
| Placement | code in ITCM (RAM-run); data placement and cache state not recorded |
| Timing | CPU cycles from SysTick, cross-checked against the DWT `CYCCNT` (they agreed within 52 cycles) |
| Runs | best (minimum) of 20 |
| Correctness | the results matched between the two builds on every workload |

| Workload | GCC `-O2` (cycles) | Clang `-O2` (cycles) | Clang / GCC |
|---|---|---|---|
| CRC-16/CCITT-FALSE, 4 KiB (the SDK's `alp_crc16_ccitt_false()`, slicing-by-4) | 21586 | 15972 | 0.740 |
| CRC-32 (IEEE), 4 KiB, one table | 28759 | 28770 | 1.000 |
| 128 GD32 bridge replies checked (SOF `0xA5`, status, 64-byte payload, CRC-16) | 51556 | 41526 | 0.805 |
| Q15 FIR, 32 taps x 1024 outputs | 162901 | 54360 | 0.334 |
| 256-byte ring buffer, 200 x 200 push/pop | 524088 | 374139 | 0.714 |

Lower is better; a ratio below 1 means Clang was faster.

- **GCC `-O3` does not close the gap.** Rebuilding the GCC copy with
  `CONFIG_COMPILER_OPT="-O3"` changed no timing by more than 7 cycles.
- **The FIR row is Helium.** Clang emits MVE instructions (`vldrh.u16`,
  `vmlalva.s16` in a low-overhead loop); GCC 14 from the SDK keeps the loop
  scalar.
- **The CRC-16 and bridge rows run on every bridge frame.** Both the GD32
  and the CC3501E bridge protocols check each frame through
  `<alp/protocol/crc16.h>`.
- **Clang code is larger.** Per function, 1.4x to 3.9x the GCC size at
  `-O2` (CRC-16 658 B vs 168 B, ring buffer 362 B vs 118 B).

**The harness is not in the repository.** These figures come from a
one-off measurement image built for #3200. To reproduce the method: build
one Zephyr app for the board target above that links the benchmark C file
twice, once compiled by the Zephyr SDK GCC and once by Clang with
`-fshort-enums` (and `-mfloat-abi=softfp` to match `CONFIG_FP_SOFTABI=y`),
the Clang copy's functions renamed `cl_*`; run each workload once to warm
up and 20 times timed, and keep the minimum. Without `-fshort-enums` the two
objects disagree on enum size; with `-ffreestanding` Clang stops inlining
`memcpy` and CRC-16 became 5x slower. The fixed app for repeatable compiler
comparisons is now [`aen-core-microbench`](../../examples/aen/aen-core-microbench/)
(see "Reproducing" below); it does not contain these five workloads.

## Table 2: `-O2` vs `-Os` (#3205)

Measured with `aen-core-microbench` on an E1M-AEN803 M55-HE, GCC, FPU off,
one build per optimisation level. The change that made `-O2` the default
(#3222) records the gains as ratios; the raw cycle counts were not
published.

| Workload | `-O2` against `-Os` |
|---|---|
| `memcpy` and `memset` | 5 to 19 times faster |
| table CRC-32 | 36 % faster |
| q15 multiply-add | 33 % faster |
| `k_sem` give/take round trip | 16 % faster |
| `.text` of the benchmark image | +3972 B |

Most of the `memcpy`/`memset` gain is the C library, not the app: an `-Os`
image links picolibc's size build, whose copy and fill are byte loops, and
an `-O2` image links its speed build. An image that links the whole SDK
grows by more than 3972 B at `-O2`; two ITCM-linked examples overflowed and
stay at `-Os` (CHANGELOG, #3205).

## Table 3: picolibc `memset`, FPU on vs off (picolibc/picolibc#1520)

**Setup.** A 64 KiB aligned `memset`, timed on the Cortex-M55 high-efficiency
core of an Alif Ensemble E8.

| Item | Value |
|---|---|
| Zephyr | v4.5.0 |
| C library | Zephyr SDK 1.0.1's prebuilt picolibc (`CONFIG_PICOLIBC_USE_TOOLCHAIN=y`) |
| Application | built with `-O2` |
| Placement | code and data in tightly-coupled memory (TCM) |
| Caches | on |
| Timing | DWT cycle counter |
| Runs | minimum of 20 |

| Toolchain | FPU | multilib | `memset` comes from | Cycles | vs GCC, FPU off |
|---|---|---|---|---|---|
| GCC 14.3.0 | off | `thumb/v8-m.main/nofp` | `memset.c` (generic C) | 20549 | 1.000 |
| GCC 14.3.0 | on (`-mfloat-abi=hard -mfpu=fpv5-sp-d16`) | `thumb/v8-m.main+fp/hard` | `memset.S` (`memset-thumb2.S`) | 28733 | 1.398 |
| Clang 19.1.7 | off | `armv8.1m.main_soft_nofp_nomve` | `memset.c` (generic C) | 12356 | 0.601 |
| Clang 19.1.7 | on (`-mfloat-abi=hard`) | `armv8.1m.main_hard_fpdp_nomve` | `memset.S` (`memset-thumb2.S`) | 28737 | 1.398 |

Ratios are computed from the cycle counts; lower is better.

picolibc selects `memset-thumb2.S` whenever `__ARM_FP` is set and the build
is not size-optimised. Its bulk loop stores one word per `str` (about 7
cycles per 16 bytes); the generic C version compiles to `strd` pairs (GCC:
about 5 cycles per 16 bytes; Clang: eight `strd` per 64 bytes, about 12
cycles per 64 bytes). So enabling the FPU makes `memset` slower, while
`memcpy` is unaffected. The Clang FPU-off row is also the fastest `memset`
measured here, 0.601 of GCC's. The issue is reported upstream as
[picolibc/picolibc#1520](https://github.com/picolibc/picolibc/issues/1520).

### The proposed fix (picolibc/picolibc#1521)

We submitted a faster bulk loop: eight `strd` per 64 bytes, the last one
post-indexed. It is open for review upstream and is **not** in the Zephyr SDK's
picolibc.

Until it is, `CONFIG_ALP_SDK_FAST_MEMSET` replaces the routine measured above
with the SDK's own C loop. It is on by default in an `-O2` M55 image with
`CONFIG_ALP_SDK=y` and `CONFIG_FPU=y` (see
[board-config-features.md](../board-config-features.md)). Table 4 has its
timings; it is not one of the versions in the table below.

Measured on an E1M-AEN803 M55-HE (160 MHz configured), Zephyr v4.5.0, GCC
14.3.0, hard-float ABI, code in ITCM, data in DTCM, instruction and data caches
on (read back from the core's `CCR`). One image holds all versions. DWT cycles,
minimum of 20 runs with the call overhead subtracted, identical in three
separate runs and equal to SysTick:

| Destination offset, length | Current assembly | Proposed assembly | Generic C | Generic C built with Helium |
|---|---|---|---|---|
| 0, 65536 | 28705 | 9252 | 12327 | 8230 |
| 1, 65528 | 28726 | 9274 | 12354 | 8260 |
| 0, 256 | 145 | 72 | 87 | 70 |
| 3, 31 | 61 | 61 | 70 | 74 |

Generic C here is picolibc's `memset.c` built with `-O2` for the M55, without
Helium in the first C column. It is not the prebuilt FPU-off library of table 3,
so its cycle count differs from the 20549 there. Only the M55-HE was timed.

## Table 4: the SDK's `memset` (`CONFIG_ALP_SDK_FAST_MEMSET`)

**Setup.** `aen-core-microbench` at commit `24f678c8` on an E1M-AEN803 M55-HE,
Zephyr v4.5.0, `-O2`, `CONFIG_ALP_SDK=y`, `CONFIG_FPU=y`, hard-float ABI, code
in ITCM, data in DTCM, instruction and data caches on (read back from the
core's `CCR`). GCC 14.3.0 and Clang 19.1.7. DWT cycles, minimum of 20 runs,
identical in three separate captures. "picolibc" is the same image with the
option set to `n`. "Misaligned" is 3 bytes past a 32-byte boundary.

| Fill | GCC, picolibc | GCC, SDK | Clang, picolibc | Clang, SDK |
|---|---|---|---|---|
| 64 B aligned | 89 | 65 | 93 | 74 |
| 64 B misaligned | 111 | 83 | 115 | 85 |
| 1 KiB aligned | 509 | 201 | 513 | 212 |
| 1 KiB misaligned | 531 | 233 | 535 | 237 |
| 64 KiB aligned | 28733 | 9273 | 28737 | 9284 |
| 64 KiB misaligned | 28755 | 9305 | 28759 | 9309 |

Short fills are timed as 100 calls in a loop, and their cycles per call
include the loop and call cost. The app measures 12 sizes from 1 to 256 bytes,
each at offsets 0, 1 and 3 from a 32-byte boundary. Up to 48 bytes the SDK's
`memset` is 2 to 33 cycles per call faster with either compiler, and at 64, 128
and 256 bytes 19 to 80 cycles. The one exception is 8 bytes at offset 3, a tie:
55 cycles for both versions with GCC and 54 with Clang.

GCC with the softfp ABI gave the same `memset` numbers as with hard-float.
Clang with softfp was not timed. The option adds 220 B of text to this image
with GCC and 160 B with Clang.

## Table 5: link-time optimisation (#3205)

**Setup.** `aen-core-microbench` at commit `99a06f2f` on an E1M-AEN803 M55-HE,
Zephyr v4.5.0, `-O2`, FPU off, code in ITCM, data in DTCM. GCC 14.3.0 and
Clang 19.1.7. DWT cycles, minimum of 20 runs, identical in five separate
captures; every checksum matched. The LTO rows add `CONFIG_LTO=y` and
`CONFIG_ISR_TABLES_LOCAL_DECLARATION=y`, so they show both options together.

Of 54 results, only these changed by more than 2 %:

| Compiler | Workload | `-O2` | `-O2` + LTO | Change |
|---|---|---|---|---|
| GCC | `k_sem` give/take round trip | 2000 | 1903 | -4.8 % |
| GCC | bitwise CRC-32, 64 KiB | 2818072 | 2752536 | -2.3 % |
| GCC | empty call (`overhead`) | 11 | 12 | +1 cycle |
| Clang | `k_sem` give/take round trip | 2098 | 1906 | -9.2 % |

`memcpy` and `memset` do not gain: they come from the toolchain's prebuilt C
library. The image file shrinks from 29272 to 28136 bytes with GCC and grows
from 41256 to 41668 bytes with Clang; RAM use does not grow. Compare the image
file and not `.text`: with LTO, `size` counts read-only data as `.data`.

## Table 6: CRC-16, the C table against the Alif CRC engine (#3227)

**Result: the Alif CRC engine is slower than the C table at every size
measured, with both compilers. Use the C table, `alp_crc16_ccitt_false()`.**
Nothing in the SDK routes the bridge CRC to the engine:
`<alp/protocol/crc16.h>` stays software.

**Setup.** `aen-core-microbench` with the CRC engine row (`crc-hw.conf`) at
commit `05eaaf5e8` on an E1M-AEN803 M55-HE, 2026-12-29. Zephyr v4.5.0, `-O2`,
FPU off, code in ITCM, data in DTCM, instruction cache on, data cache off
(`ccr_ic=1`, `ccr_dc=0`). GCC 14.3.0 and Clang 19.1.7. The image was a bench
image in RAM, built with the shell, SDK console (`CONFIG_ALP_SDK_CONSOLE=n`),
boot banner and hardware info off. Linux had
booted and was halted. `crc16_table_*` is the SDK's C version of
CRC-16/CCITT-FALSE, the bridge frame CRC. `crc16_hw_*` is the same CRC on the
Alif engine through the Zephyr CRC driver. DWT cycles, minimum per call of 20
runs. Two captures per compiler gave equal minimums. All 4 captures passed with
64 results, 0 fails and 0 timing warnings. Table and engine gave the same
checksum for each size.

| Size in bytes | GCC table | GCC engine | Engine / table | Clang table | Clang engine | Engine / table |
|---|---|---|---|---|---|---|
| 8 | 83 | 366 | 4.41 | 92 | 380 | 4.13 |
| 64 | 447 | 758 | 1.70 | 318 | 660 | 2.08 |
| 256 | 1695 | 2102 | 1.24 | 1110 | 1620 | 1.46 |
| 4096 | 26681 | 29009 | 1.09 | 16985 | 20854 | 1.23 |
| 4096, start offset 1 | 26681 | 29008 | 1.09 | 16985 | 20854 | 1.23 |

From 256 to 4096 bytes each byte costs 6.51 (table) and 7.01 (engine) cycles
with GCC, and 4.13 and 5.01 cycles with Clang. So a larger buffer should not
turn the result around. Why the engine is slower was not measured.

Not measured: `-Os` with the engine, data cache on, the engine without Linux
booted before, and the M55-HP.

## What this means for your build

- **CRC-16.** Use the C table, `alp_crc16_ccitt_false()`. On the M55-HE it was
  faster than the Alif CRC engine at every size measured (table 6).
- **Optimisation level.** SDK images (`CONFIG_ALP_SDK=y`) build at `-O2`
  by default with either compiler (table 2). Opt back to `-Os` with
  `CONFIG_SIZE_OPTIMIZATIONS=y` in the app's `prj.conf` when the image does
  not fit its ITCM or MRAM slot. MCUboot and the other sysbuild images keep
  `-Os`.
- **Compiler.** Pick it once per project in `board.yaml`:

  ```yaml
  build:
    compiler: llvm        # gnu (default) | llvm
  ```

  `llvm` builds every Zephyr core's application image with the Zephyr SDK's
  Clang; MCUboot stays on GCC, and Yocto and bare-metal cores ignore the
  field. Choose `llvm` for DSP-style loops and protocol code (table 1), and
  check the image size against your ITCM or MRAM budget, because Clang's code
  is larger. Clang needs the Zephyr SDK's LLVM toolchain installed; see
  [Building with Clang/LLVM (AEN)](../getting-started.md#building-with-clangllvm-aen)
  and the `build` row of [board-config-schema.md](../board-config-schema.md).
- **The default.** `gnu` is the default today. It changes to `llvm` once
  every example that builds with GCC also builds with Clang in CI and the
  AEN and V2N bench runs pass (#3200); the CHANGELOG entry for that release
  will name `build.compiler: gnu` as the way back.
- **Hand-written kernels.** The order alp-sdk follows is compiler first
  (Clang, `-O2`, then LTO), then hardware blocks and vendor libraries
  (CMSIS-DSP, CMSIS-NN, on-chip accelerators), then ACLE/MVE intrinsics, and
  hand-written assembly only for a measured hot spot. Every such kernel keeps
  a C fallback, is selected per core at build time and lands only with
  bench numbers (#3227). Table 3 shows why: assembly that was the fast path
  on older cores is now slower than compiled C on the M55.

## Reproducing

[`examples/aen/aen-core-microbench`](../../examples/aen/aen-core-microbench/)
is the fixed app for compiler and optimisation comparisons. It times
`memcpy`/`memset` (including the 64 KiB aligned `memset` of table 3), CRC-32,
CRC-16, multiply-add, `k_sem` and `memcpy` copy candidates (the linked `memcpy`, the
SDK's word loop, an `LDM`/`STM` loop and, with the FPU on, a Helium loop; results
with the loop and branch info cache off and on are in its README) with the DWT
cycle counter, minimum and median of 20 runs, and prints build settings
(`BENCH-CFG`) and run-time cache, FPU and placement state (`BENCH-HW`) with every
capture. Its README has the full matrix and the correctness checks; the short
form, from inside the west workspace:

```sh
A=<alp-sdk>/examples/aen/aen-core-microbench
# -O2 row; add -D CONFIG_FPU=y for the FPU-on row
tan build --sdk-root <alp-sdk> --project "$A" \
  --board alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he \
  -D CONFIG_SPEED_OPTIMIZATIONS=y
# RAM-run on the M55-HE and read the RAM console
tan flash --sdk-root <alp-sdk> --project "$A" \
  --ram --core m55_he --confirm --ram-console --wait 5 --format json > he-run.json
```

The console text is the `ramConsole.text` field of the JSON envelope. The
app README covers probe selection and the M55-HP run.

For a Clang row, delete `$A/build/` and run the same build with
`ZEPHYR_TOOLCHAIN_VARIANT=zephyr/llvm` in the environment (the app has no
`board.yaml`, so `build.compiler` does not apply), and pin the same
optimisation level on both compiler rows. Compare rows only when every
`sum=` matches and `ok=1`, `kok=1` hold, and read the actual cache state
from `ccr_dc` in `BENCH-HW`, not from Kconfig.

The app does not reproduce table 1's five workloads (see the note under
table 1), and the run used for table 2 is not published as a capture file.

## Bulk I/O: 4 KiB of UART, SPI and I2C (#3205)

**Setup.** [`aen-io-microbench`](../../examples/aen/aen-io-microbench/) at
commit `e12b869d8` on an E1M-AEN803 M55-HE, 2026-12-29. Zephyr v4.5.0, the
default GCC toolchain, `-O2`, program in RAM (ITCM and DTCM), 160 MHz CPU
cycle rate. The image was a bench image with the boot banner and hardware info
off. Linux had booted and was halted. These are the results of **one run**. The
cache state was not recorded in the run. The app's `prj.conf` sets
`CONFIG_DCACHE=n`, and all its buffers are in DTCM.

| Line, 4096 bytes | Bus speed | Cycles (min / med of 5) | Time (us) | Bytes/s | CPU free (permille) |
|---|---|---|---|---|---|
| `uart_tx_4k` | 115200 baud 8N1 | 56858880 / 56858926 | 355368 | 11526 | 0 |
| `spi_xfer_4k` | 10 MHz (`BAUDR` 20, assumed 200 MHz input clock) | 525646 / 525647 | 3285 | 1246770 | 0 |
| `i2c_read_4k` | 100 kHz requested | 60894610 / 60894612 | 380591 | 10762 | 970 |

Every line had `ok=1 tok=1`, the `cpu_control` line read 999, and the run ended
with `RESULT PASS: aen-io-microbench 3 results`. UART and SPI ran in the
controller's internal loopback with no pad muxed. The I2C line reads the
module's EEPROM, so its checksum differs from module to module and is not given
here.

- **UART.** `alp_uart_write()` leaves no CPU time for other work during the
  transfer. 355368 us is close to the wire time of about 355556 us.
- **SPI.** The polled transfer also leaves no CPU time.
- **I2C.** 970 permille of the CPU stays free during the read.

The SPI input clock is assumed, not measured. The I2C clock was not measured on
a scope. Not measured: M55-HP, Clang, and
UART and SPI transfers on real pins.

## Cortex-A55 under Linux: DSP kernels (#3205)

**Setup.** [`tests/bench/a55`](../../tests/bench/a55/) on an
E1M-V2M103, Linux `6.1.141`, one core at 1700000 kHz (governor `performance`),
Debian GCC 14.2.0, static binaries, CMSIS-DSP commit `45d23287f`, December 2026.
Each figure is the best of three starts of one run of the program set, in ns
per call, with the data warm in the cache.

| Workload, `-O3 -mcpu=cortex-a55` | CMSIS-DSP, no vectors | CMSIS-DSP, compiler | CMSIS-DSP, Neon paths | alp-sdk portable C |
|---|---|---|---|---|
| FFT and magnitudes, 1024 points | 29844 | 24708 | 10126 | 107890 |
| FIR, 64 taps, 1024 samples | 32951 | 32914 | 38477 | 314262 |
| Biquad, 4 sections, 1024 samples | 45208 | 45210 | 46446 | 80352 |
| Complex magnitude, 512 values | 7634 | 2304 | 2182 | not in the API |
| Matrix product 32 x 32, `f32` | 87472 | 87468 | 11227 | not in the API |
| Matrix product 32 x 32, `q7` | 104428 | 68060 | 18148 | not in the API |

- The Neon paths are not faster everywhere: FIR is slower with them than
  without.
- The alp-sdk FIR takes 263358 ns at `-O2 -mcpu=cortex-a55`, less than at
  `-O3`.
- The alp-sdk FIR figures above are of its loop before the change in #3205.  The
  new loop takes 73508 ns at `-O3 -mcpu=cortex-a55` and 76688 ns at `-O2` with the same `-mcpu`
  (64 taps, 1024 samples per call).  Calls of one sample can be slower than before.
- The FFT columns give the same result by different algorithms.

The [README](../../tests/bench/a55/) has every workload, both `-O2`
and `-O3`, and what was and was not examined. A Yocto build uses another
compiler and was not measured. No default changes with these figures.

## Caveats

- **One SoM, one core per table.** Apart from the Cortex-A55 section, all
  figures are from the M55-HE of an Alif Ensemble E8. The M55-HP, the V2N
  Cortex-M33 and the bridge firmware cores are not measured here; #3205 plans
  them.
- **TCM-resident code, not XIP.** Code ran from ITCM. Code executed in place
  from MRAM, the usual layout of a flashed image, is not measured.
- **Table 1 compiled only the benchmark kernels with Clang**, and with
  Ubuntu clang 21.1.8 rather than the Zephyr SDK's Clang 19.1.7; the Zephyr
  kernel, HAL and drivers in that image were built by GCC. A whole image
  built with LLVM was not measured.
- **Table 1 and table 3 used different Zephyr revisions** (v4.4.1 and
  v4.5.0) and different Clang versions; compare rows within a table, not
  across tables.
- **Cache state is only partly recorded.** Table 3 ran with caches on;
  table 1 does not record it. On an AEN RAM-run the D-cache state can be
  inherited from an earlier boot stage (see the `ccr_dc` note in the
  `aen-core-microbench` README). No table here records the loop and branch
  info cache (`CCR.LOB`). An earlier AEN RAM-run capture read `CCR` =
  `0x000b0611`, which has it on (see the app's `prj.conf`). New captures of
  `aen-core-microbench`, loaded with `tan flash --ram` from `v0.9.0-rc5`, have
  it off outside the `_lob` lines; `ccr_lob=` reports what the image found.
- **A dated snapshot.** These numbers will not be updated in place; the
  #3205 suite will publish new tables per release.

## References

- [#3200](https://github.com/alplabai/alp-sdk/issues/3200): build Cortex-M C with LLVM; table 1 and the rollout plan.
- [#3205](https://github.com/alplabai/alp-sdk/issues/3205): the planned benchmark suite and the performance candidates it decides; tables 2 and 5 and the Cortex-A55 section.
- [#3227](https://github.com/alplabai/alp-sdk/issues/3227): per-core hot kernels with C fallbacks; table 6.
- [picolibc/picolibc#1520](https://github.com/picolibc/picolibc/issues/1520): `memset-thumb2.S` is slower than the generic C `memset` on Cortex-M55; table 3.
- [picolibc/picolibc#1521](https://github.com/picolibc/picolibc/pull/1521): the proposed faster loop.
- [`aen-core-microbench` README](../../examples/aen/aen-core-microbench/): the benchmark app, its output format and the configuration matrix.
- [model-perf-capture.md](model-perf-capture.md): the separate recipe for bench-measured model inference points.
