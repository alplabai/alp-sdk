# aen-core-microbench — core micro-benchmarks on the AEN803 M55-HE and M55-HP

Times small, well-understood workloads with the Cortex-M55 DWT cycle counter on the
E1M-AEN803 (Alif Ensemble E8) and prints one checksummed line per result. It is the
fixed app that the build-configuration matrix of #3205 (D-cache, `-Os`/`-O2`/LTO,
GCC/Clang, XIP vs ITCM) runs against: the code never changes between runs, only the
build settings do, and every capture records the settings it was built with.
Published results from it and from the #3200 compiler trial are in
[`docs/bench/cpu-benchmarks.md`](../../../docs/bench/cpu-benchmarks.md).

| Core | Board target | Code | Console |
|---|---|---|---|
| M55-HE | `alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he` | HE ITCM (Flow C RAM-run) | RAM console `ram_console_buf`, 24 KiB, read over SWD |
| M55-HP | `alp_e1m_aen803_m55_hp/ae822fa0e5597ls0/rtss_hp` | HP ITCM (SES-booted `M55_HP` ATOC) | UART5 (E1M edge "UART0"), 115200 8N1 |

No `board.yaml`: build each core on its own with `tan build --board <target>`. The per-core files
in `boards/` are applied by Zephyr automatically.

## What it measures

Each workload runs once untimed (warm-up), then 20 times timed. A line reports the
fastest (`min`) and the median (`med`) of the 20, in CPU cycles.

| `name=` | Work per timed call |
|---|---|
| `overhead` | an empty call through the harness: the fixed cost in every other line |
| `copy_overhead` | the call path of the `memcpy_*` and `copy_*` lines with a function that copies nothing: their baseline |
| `memcpy_{64,1k,64k}_{aligned,misaligned}` | `memcpy()` of 64 B / 1 KiB / 64 KiB |
| `memset_{64,1k,64k}_{aligned,misaligned}` | `memset()` of the same sizes |
| `memset_<n>_off{0,1,3}` | 100 `memset()` calls of `<n>` = 1, 4, 7, 8, 15, 16, 31, 32, 48, 64, 128 or 256 bytes, at a 32-byte boundary (`off0`) or 1 or 3 bytes past one (`off1`, `off3`); cycles are **per call** and include the loop around the calls |
| `crc32_table_64k`, `crc32_bitwise_64k` | CRC-32 (IEEE, `0xEDB88320` reflected) over 64 KiB, 256-entry table vs bit-by-bit |
| `crc16_table_{8,64,256,4k}`, `crc16_table_4k_off1` | CRC-16/CCITT-FALSE, the bridge frame CRC: the SDK's `alp_crc16_ccitt_false()` (slicing-by-4) over 8, 64, 256 and 4096 B; `off1` starts 1 byte past a 32-byte boundary |
| `crc16_hw_*` | the same five cases on the Alif CRC engine (`crc0`), one `crc_begin`/`crc_update`/`crc_finish` per CRC. Only in an image built with `crc-hw.conf` (see below) |
| `fmac_f32_1024` | `out[i] = a[i] * b[i] + c[i]`, 1024 `float` elements |
| `mac_q15_1024` | the same loop in q15 fixed point, saturating |
| `ksem_pingpong` | 1000 `k_sem` give/take round trips between two equal-priority threads; cycles are **per round trip** |
| `memcpy_{8,256,4k}_aligned`, `memcpy_{8,64,256,4k}_{off1,srcoff1}` | the linked `memcpy()` at the sizes and alignments of the copy candidates (see below) |
| `copy_word_*`, `copy_ldm_*`, `copy_mve_*` | the copy candidates of #3227, 8 B to 4 KiB (see below) |

"Misaligned" offsets the source by 1 byte and the destination by 3. The two phases
differ, so no copy can move whole words on both sides at once.

The short `memset_<n>_off<k>` lines show the set-up and tail cost of a `memset()`,
which the 1 KiB and 64 KiB lines hide. The loop around the calls costs the same for
every size, so compare these lines with each other and between builds of the same
compiler. Do not compare `memset_64_off0` with `memset_64_aligned`: that one times a
single call through the harness.

`memcpy()` is called through a `volatile` function pointer, so the compiler cannot
expand it inline: the line measures whichever `memcpy` the image links. That is
picolibc's by default, or the SDK's word-copy loop (`src/common/alp_fast_memcpy_core.c`)
when built with `CONFIG_ALP_SDK_FAST_MEMCPY=y` (see the matrix table for the options
it needs). The SDK has no copy function in its public `<alp/*.h>` API; that option
replaces the `memcpy` symbol itself. The `copy_word_*` lines call the same loop by its
internal name, so it can also be compared within one run. It has no effect on
misaligned pairs (its word path needs the same alignment phase on both sides).

picolibc is not compiled with the app: the toolchain ships it prebuilt, in one
multilib per option set. An `-Os` image links the size-optimised picolibc and an
`-O2` image the speed-optimised one, and GCC and Clang link their own builds. So a
memcpy/memset difference between those rows comes from the library build that got
linked, not from how this app was compiled. One exception: with `CONFIG_ALP_SDK=y`,
`CONFIG_FPU=y` and `-O2`, `memset` is the SDK's loop
(`src/zephyr/fast_memset.c`), unless `CONFIG_ALP_SDK_FAST_MEMSET=n`.

Up to 256 B a `crc16_*` timed run makes 100 calls, like the short `memset()` lines, so
those cycles are per call and include the loop around the calls; a 4 KiB run is one
call. Compare `crc16_hw_<size>` with `crc16_table_<size>` of the same capture. A
`crc16_*` line is `ok=1` only when its result equals a bitwise reference and the SDK's C
version, both from the seed `0xFFFF` and from the seed `0x1D0F` with the buffer folded
in two calls, and `"123456789"` gives `0x29B1`.

### The CRC engine row

```sh
tan build --sdk-root <alp-sdk> --project "$A" \
  --board alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he \
  -D CONFIG_SPEED_OPTIMIZATIONS=y \
  -D EXTRA_CONF_FILE=crc-hw.conf -D EXTRA_DTC_OVERLAY_FILE=crc-hw.overlay
```

It adds five `crc16_hw_*` lines (`results=137` with GCC, `crc_hw=1` in `BENCH-CFG`). It is off by
default because the driver is part of the SDK library: the row sets `CONFIG_ALP_SDK=y`,
which changes the image and its defaults, so its other lines are not comparable with a
baseline capture. The engine is in power
domain PD-6 and the driver does not check that it is powered: an access while it is down
is a bus fault (`zephyr/drivers/crc/crc_alif.c`).

**Result on an E1M-AEN803 M55-HE: the engine is slower than the C table at every size
measured, with GCC and with Clang. Use the C table, `alp_crc16_ccitt_false()`.** Why the
engine is slower was not measured. The cycle counts are in
[`docs/bench/cpu-benchmarks.md`](../../../docs/bench/cpu-benchmarks.md).

CRC-32 runs over 64 KiB, not the 512 KiB in #3205: the input must fit in RAM next to the
copy buffers in the HE's 256 KiB DTCM. 512 KiB needs the input as a `const` array in
MRAM, which means an XIP build.

### The copy candidates (#3227)

These lines measure which `memcpy()` is fastest on the Cortex-M55. They change nothing
in the SDK. The figures, with the loop and branch info cache off and on, are under
"Results" below.

| `name=` prefix | Copy | Built at | Present in |
|---|---|---|---|
| `memcpy` | the `memcpy()` the image links. In a GCC `-Os` image without the SDK override that is picolibc's size-optimised build, which copies one byte at a time; a Clang `-Os` image and an `-O2` image of either compiler link one that copies words. With `CONFIG_ALP_SDK_FAST_MEMCPY=y` (`fast_memcpy=1`) it is the SDK's word loop | prebuilt by the toolchain (picolibc) | every image |
| `copy_word` | the SDK's word loop, `alp_fast_memcpy_core()`, called directly. The shipped override, `memcpy()` with `CONFIG_ALP_SDK_FAST_MEMCPY=y` (`src/zephyr/fast_memcpy.c`), is a wrapper around this function, so this line does not include the wrapper's call | always `-Os`, whatever the image level (the SDK ships it only in `-Os` images) | GCC images (the source refuses Clang); `copy_word=1` |
| `copy_ldm` | `src/copy_kernels.c`: 32 bytes per turn with `LDM`/`STM` in inline assembly. With the source off a word boundary, eight unaligned `LDR` and one `STM` | the image's level | every image |
| `copy_mve` | `src/copy_kernels.c`: a tail-predicated Helium loop, 16 byte lanes per turn, ACLE intrinsics. One loop for every alignment | the image's level | `CONFIG_FPU=y` images; `copy_mve=1` |

So compare `copy_ldm` and `copy_mve` with the others only within one capture, and note
`opt=`: they change with it, `copy_word` does not.

Sizes are 8, 64, 256 and 4096 bytes (`8`, `64`, `256`, `4k`). The alignment suffix is:

| Suffix | Source / destination, bytes past a 32-byte boundary |
|---|---|
| `aligned` | 0 / 0 |
| `off1` | 1 / 1 (same phase) |
| `srcoff1` | 1 / 0 (different phase) |

So `copy_ldm_256_srcoff1` is the `LDM` loop copying 256 bytes from an unaligned source.

#### Two passes: the loop and branch info cache off and on

Low-overhead loops (`LE`, `LETP`) use the loop and branch info cache of the M55, enabled
by `SCB->CCR` bit 19 (`LOB`). How an image is started decides how that bit is found.
`tan flash --ram` from `v0.9.0-rc5` (tan-cli#1698) resets the caches before the load,
which writes `CCR = 0x201`, so the bit is off; tan skips the reset when J-Link does not
report the expected data cache size. A program that was started another way can have it
on (see "Which state your program runs in" below). So every line of this section,
`copy_overhead` included, is timed twice:

| Names | `CCR.LOB` |
|---|---|
| as above, such as `copy_ldm_64_aligned` | off |
| the same ending in `_lob`, such as `copy_ldm_64_aligned_lob` | on |

The app sets and clears the bit itself and puts the old value back after the copy lines.
All other lines run in the state the image started in, which `ccr_lob=` in `BENCH-HW`
reports. That includes `memcpy_64_aligned`: it stands for the 64-byte aligned `memcpy`
case of the first pass, which is not timed a second time, so check that `ccr_lob=0`
before using it that way. The second pass has `memcpy_64_aligned_lob`. Lines come one
candidate after the other (first pass, then `_lob`), `copy_mve` last.

Changing the bit takes privileged mode, the write, then `DSB` and `ISB` (Arm, *Cortex-M55
Devices Generic User Guide*, 101273 r1p1, "Enabling the branch cache"). The `ISB` also
empties the cache, as every context synchronization event does (Arm, *Armv8-M
Architecture Reference Manual*, DDI0553 B.z, B3.28 and B3.35). Interrupts stay enabled.
One inside a low-overhead loop does no harm: exception entry and return empty the cache
too, and an `LE` or `LETP` with nothing cached executes and fills it again (B3.28). It
costs that run some cycles, which the minimum discards.

Like the other `memcpy_*` lines, each timed run is one call through the harness.
**Subtract `copy_overhead` (or `copy_overhead_lob`), not `overhead`,** from a
`memcpy_*` or `copy_*` line: it times the same path with a function that copies nothing.
Code placement inside the image is not controlled, so take small differences with care.

Directly before its first line of each pass, each candidate is run, untimed, at every length from 0
to 96 bytes and source and destination offsets 0 to 3; then each timed line is checked.
Both checks compare byte by byte and require the guard bytes in front of and behind the
destination to survive. A failure sets `ok=0` on the line, or on every line of that
candidate, and the first failing case is printed as
`COPY-SELFTEST FAIL <prefix> lob=<0|1> len=<n> src_off=<n> dst_off=<n>`. A line is also
`ok=0` when `CCR.LOB` did not read back as set. `copy_ldm()`'s C parts
also run on the host (`tests/unit/fast_memcpy`); the assembly and Helium do not.

For the Helium lines, add the FPU:

```sh
tan build --sdk-root <alp-sdk> --project "$A" \
  --board alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he -D CONFIG_FPU=y
```

`CONFIG_FPU=y` can change which `memcpy` and `memset` picolibc links.

What the compilers made of the loops, read from the disassembly (Zephyr SDK 1.0.1):
none of `alp_fast_memcpy_core`, `copy_ldm` and `copy_mve` calls `memcpy` or anything
else. GCC writes `copy_mve` as `vctp.8` / `vpst` / `vldrbt.u8` / `vstrbt.8`, in a `le`
loop at `-O2` and in an ordinary branch loop at `-Os`; Clang writes a `dlstp.8` / `letp`
loop at `-Os` and `-O2`, and an ordinary branch loop at `-Oz`. Which candidates hold
low-overhead loops (loops with ordinary branches can depend on `CCR.LOB` too, see
"What the figures show"):

| Build | `memcpy`, `copy_word` | `copy_ldm` | `copy_mve` |
|---|---|---|---|
| GCC `-Os` | none | none | none |
| GCC `-O2` | none | `LE` | `LE` |
| Clang `-Os` and `-O2` | none (no `copy_word` in Clang images) | `LE` | `LETP` |
| Clang `-Oz` (Zephyr's default for Clang) | none (no `copy_word`) | none | none |

The `memcpy` figures are picolibc's. Read it again after a toolchain change. GNU
`objdump` of the linked image prints these Helium encodings as coprocessor
instructions, so use LLVM's:

```sh
llvm-objdump -d --mcpu=cortex-m55 --disassemble-symbols=copy_mve zephyr.elf
```

#### Results

One E1M-AEN803, M55-HE, 2026-12-31: images of commit `67e45c717`, Zephyr 4.5.0, GCC
14.3.0, `CONFIG_FPU=y`, code in ITCM and both buffers in DTCM, I-cache on, D-cache off.
DWT cycles of one call, **minimum** of 20 runs, the same in three RAM runs of each image.
Each cell is **LOB off / LOB on**. The figures include `copy_overhead` (29 cycles at
`-Os`, 30 at `-O2`, the same in both states).

`-Os` image:

| Bytes, alignment | `memcpy` | `copy_word` | `copy_ldm` | `copy_mve` |
|---|---|---|---|---|
| 8, `aligned` | 76 / 65 | 86 / 84 | 85 / 83 | 58 / 58 |
| 8, `off1` | 76 / 65 | 118 / 114 | 119 / 115 | 59 / 59 |
| 8, `srcoff1` | 76 / 65 | 106 / 92 | 84 / 82 | 59 / 59 |
| 64, `aligned` | 356 / 233 | 124 / 119 | 90 / 88 | 100 / 100 |
| 64, `off1` | 356 / 233 | 178 / 167 | 185 / 170 | 110 / 113 |
| 64, `srcoff1` | 356 / 233 | 554 / 428 | 95 / 95 | 104 / 104 |
| 256, `aligned` | 1316 / 809 | 292 / 263 | 162 / 142 | 268 / 268 |
| 256, `off1` | 1316 / 809 | 346 / 311 | 257 / 224 | 308 / 323 |
| 256, `srcoff1` | 1316 / 809 | 2090 / 1580 | 185 / 185 | 284 / 284 |
| 4096, `aligned` | 20516 / 12329 | 3652 / 3143 | 1602 / 1222 | 3628 / 3628 |
| 4096, `off1` | 20516 / 12329 | 3706 / 3191 | 1697 / 1304 | 4268 / 4523 |
| 4096, `srcoff1` | 20516 / 12329 | 32810 / 24620 | 1985 / 1985 | 3884 / 3884 |

`-O2` image (`copy_word` is built `-Os` here too):

| Bytes, alignment | `memcpy` | `copy_word` | `copy_ldm` | `copy_mve` |
|---|---|---|---|---|
| 8, `aligned` | 53 / 53 | 87 / 85 | 74 / 74 | 50 / 50 |
| 8, `off1` | 67 / 67 | 119 / 115 | 101 / 101 | 52 / 52 |
| 8, `srcoff1` | 60 / 60 | 107 / 93 | 76 / 76 | 51 / 51 |
| 64, `aligned` | 79 / 79 | 125 / 120 | 80 / 79 | 86 / 77 |
| 64, `off1` | 109 / 109 | 179 / 168 | 149 / 136 | 97 / 91 |
| 64, `srcoff1` | 86 / 86 | 555 / 429 | 92 / 91 | 90 / 81 |
| 256, `aligned` | 187 / 187 | 293 / 264 | 158 / 139 | 230 / 173 |
| 256, `off1` | 213 / 213 | 347 / 312 | 227 / 198 | 271 / 229 |
| 256, `srcoff1` | 194 / 194 | 2091 / 1581 | 194 / 175 | 246 / 189 |
| 4096, `aligned` | 2347 / 2347 | 3653 / 3144 | 1718 / 1339 | 3110 / 2093 |
| 4096, `off1` | 2373 / 2373 | 3707 / 3192 | 1787 / 1398 | 3751 / 2989 |
| 4096, `srcoff1` | 2354 / 2354 | 32811 / 24621 | 2234 / 1855 | 3366 / 2349 |

#### What the figures show

Which copy is the fastest depends on the size, the alignment, the image level and LOB:

| Image, LOB | Fastest |
|---|---|
| `-Os`, off and on | `copy_mve` at 8 B and at 64 B `off1`; `copy_ldm` in every other row |
| `-O2`, off | `copy_mve` at 8 B and at 64 B `off1`; the linked `memcpy` at 64 B `aligned` and `srcoff1` and at 256 B `off1` and, level with `copy_ldm`, at 256 B `srcoff1`; `copy_ldm` at 256 B `aligned` and at 4096 B |
| `-O2`, on | `copy_mve` at 8 and 64 B; `copy_ldm` at 256 and 4096 B |

Some of these leads are a cycle or two, which code placement alone could turn around.

- **The `-Os` C library `memcpy` is the slow one**, and LOB narrows the gap without
  closing it: with it on, the call takes 14 % fewer cycles at 8 B and 35 to 40 % fewer
  from 64 B (4096 B: 20516 to 12329, against 2347 in the `-O2` image).
- **The `-O2` C library `memcpy` does not change with LOB**, in any row.
- **`copy_ldm` at 4096 B** takes 22 to 24 % fewer cycles with LOB on, `aligned` and
  `off1`, in both images. `srcoff1` gains 17 % at `-O2` and nothing at `-Os`.
- **`copy_mve` gains only in the `-O2` image**, up to 33 % (64 B and more). At `-Os` it
  is unchanged, except that `off1` gets 3 to 6 % slower from 64 B on.
- **`copy_word` gains in both images** (it is the same `-Os` code): 14 % at 4096 B
  `aligned`, 25 % at 4096 B `srcoff1`.

**Why, as far as the disassembly of the two loaded images tells.** At `-O2`, `copy_ldm`
and `copy_mve` are `DLS` / `LE` loops, the case the loop cache is made for, and both
gain. Nothing else holds a low-overhead loop, yet LOB changes some ordinary branch loops
too: the `-Os` `memcpy` is a plain `LDRB` / `STRB` / `BNE` byte loop and gains about
40 %. A possible reason is branch prediction: Arm describes the bit `ACTLR.DISLOBR` as
"Disable branch prediction using low overhead loops" (*Cortex-M55 Devices Generic User
Guide*, 101273 r1p1, "Auxiliary Control Register"). It read 0 (enabled) in these runs;
the start program in this board's MRAM clears it, so another start path may differ. Arm's
guide does not say which branches are predicted, so these stay **open**:
why the ordinary loops of the `-O2` `memcpy`, of `copy_mve` at `-Os` and of `copy_ldm`
at `-Os` with `srcoff1` do not gain, and why `copy_mve` `off1` at `-Os` gets slower.

**Which state your program runs in.** Read `ccr_lob=`, or bit 19 of `SCB->CCR`, on your
own system. LOB is off after reset, and `tan flash --ram` from `v0.9.0-rc5` writes the
reset value `CCR = 0x201`. For a program that boots from MRAM the state was not measured.
The LOB-on figures apply only to a program that has the bit set.

Background: Zephyr's startup for this board does not set or clear `CCR.LOB`, so a Zephyr
program has whatever the boot chain hands over. The start program of the M55-HE on the
board used here has `CCR` = `0x000B0201`, LOB on, but its own startup code sets the bit,
as `SystemInit()` of Alif's HAL does. Zephyr does not call that function. The app's "on"
figures come from the app setting the bit itself.

These figures are one board, GCC only, minimums after a warm-up call. They do not cover the
Clang build, the D-cache, buffers or code outside the TCMs, or a program booted from
MRAM, and they are not a reason yet to change the SDK's `memcpy`.

## Output

```
BENCH-CFG fmt=2 app=aen-core-microbench board=alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he zephyr=<ver> cc=gcc cc_ver=<x.y.z> opt=size lto=0 dcache=0 icache=1 fpu=0 fpu_sharing=0 alp_sdk=0 fast_memcpy=0 fast_memset=0 crc_hw=0 buf=zephyr_sram runs=20 copy_word=1 copy_mve=0
BENCH-HW ktimer_hz=160000000 kratio=1 code=itcm code_addr=0x<hex> buf_addr=0x<hex> ccr_dc=<0|1> ccr_ic=1 ccr_lob=<0|1> cpacr_cp10_11=0x0 cpacr_fpu=0 dwt_cyccnt=1 mpu_ctrl=0x<hex> src_sum=0x<hex>
BENCH name=overhead n=0 unit=call min=<cyc> med=<cyc> kmin=<cyc> sum=0x00000000 ok=1 kok=1
BENCH name=memcpy_1k_aligned n=1024 unit=call min=<cyc> med=<cyc> kmin=<cyc> sum=0x<hex> ok=1 kok=1
...
BENCH name=ksem_pingpong n=1000 unit=roundtrip min=<cyc> med=<cyc> kmin=<cyc> sum=0x00005208 ok=1 kok=1
BENCH-DONE results=132 fails=0 timing_warnings=0 dwt_stalls=0 dwt_rearm=0
RESULT PASS: aen-core-microbench 132 results timing_warnings=0
```

`results` depends on the image:

| Image | GCC | Clang |
|---|---|---|
| baseline | 132 | 108 |
| `CONFIG_FPU=y` | 156 | 132 |

The CRC engine row adds 5 to each.

`fmt=2` is the format above. `fmt=1` (the first silicon capture) had no `kok`, `alp_sdk`,
`cpacr_cp10_11`, `timing_warnings` or `dwt_rearm`, and folded timing problems into `ok`.
Early `fmt=2` captures have no `fast_memset` field (read it as `0`) and no
`memset_<n>_off<k>` lines (`results=18`); captures without `crc_hw` have no `crc16_*`
lines (`results=54` at most) and read it as `0`; captures without `copy_word` and
`copy_mve` have no copy-candidate lines (`results=64` at most), and their `memcpy_*`
lines copied to the start of the destination buffer, not 32 bytes into it (same
alignment). Those captures also have no `copy_overhead` line and no `ccr_lob` field.
Captures without `_lob` lines (`results=112` at most) timed the copy lines in the one
state `ccr_lob=` names. No existing field or line changed meaning in an image started
with `ccr_lob=0`, so the version stays `2`; started with `ccr_lob=1`, the plain
`memcpy_*` and `copy_*` lines of the copy section are now measured with the bit off.

- **`BENCH-CFG`** is what the image was built with (Kconfig and compiler macros):
  compiler and version, optimisation level (`speed` = `-O2`, `size` = `-Os`,
  `size_aggressive` = `-Oz`), LTO, D-cache, I-cache, FPU, FPU sharing, whether the SDK
  is linked (`alp_sdk`), the SDK memcpy and memset overrides, the CRC engine row
  (`crc_hw`), buffer placement, runs.
- **`BENCH-HW`** is the run-time state. Read from the core's registers: where the code
  runs (`itcm` / `mram`) and where the buffers are, the `SCB->CCR` D-cache and I-cache
  enables, the CP10/CP11 field of `SCB->CPACR` (`0xE000ED88`, bits 20-23), whether the
  DWT has a cycle counter, and `MPU->CTRL` (bit 0 MPU on, bit 2 `PRIVDEFENA`). Not
  hardware reads: `ktimer_hz` is `sys_clock_hw_cycles_per_sec()`, the kernel timer rate
  from Kconfig/devicetree, `kratio` says whether the `kmin` cross-check below is
  armed, and `src_sum` is the FNV-1a hash of the freshly filled source buffer (the
  same in every configuration; added within `fmt=2`, so older `fmt=2` captures lack it).
- **`cpacr_fpu=1`** means both CP10 and CP11 grant access, so FPU/MVE instructions run.
  `cpacr_cp10_11` is the raw field: Zephyr grants privileged-only access (`0x5`) unless
  `CONFIG_USERSPACE=y` (`0xF`); `0x0` means no FPU access.
- **`dcache=0` does not mean the D-cache is off.** `dcache=` is the Kconfig request;
  `ccr_dc=` is the register. A `CONFIG_DCACHE=n` Zephyr does not turn a cache off that
  is already on. The first silicon capture of an AEN RAM-run read `ccr_dc=1` on such a
  build: a boot stage or an earlier image had left the cache on. `tan flash --ram`
  from `v0.9.0-rc5` resets the caches before the load, which leaves it off
  (`ccr_dc=0` in the captures of the results above); tan skips the reset
  when J-Link does not report the expected data cache size. The app reports what it
  finds and never changes the D-cache or the I-cache; only the copy lines switch
  `CCR.LOB`, and they put the old value back. So compare D-cache rows by `ccr_dc`,
  and record it for every capture. The matrix section gives the Kconfig option sets
  that produce a known cache-on and caches-off state.
- **`ccr_dc=1` does not prove the buffers are cached.** Whether an SRAM0 access is
  cached depends on the MPU region that covers `buf_addr` and its memory attributes, or
  on the Armv8-M default memory map when no region covers it and `PRIVDEFENA` is set.
  The app prints only `MPU->CTRL`; it does not walk the MPU regions.
- **`BENCH`**: `n` is the work per unit (bytes, elements or round trips), `min`/`med` are
  DWT cycles, `kmin` is the fastest run on the kernel cycle counter (`k_cycle_get_32()`),
  `sum` is a checksum of the result, `ok` is correctness and `kok` is timing (both below).
- **`kok=0`** means the line's DWT `min`/`med` are not usable, though the work itself
  was done right: either the DWT counter stopped for a whole run (`min=0` with a non-zero
  `kmin`, also counted in `dwt_stalls`), or the `kmin` cross-check failed. Each `kok=0`
  line counts once in `timing_warnings`.
- **The `kmin` cross-check** runs only when `kratio=1`: the kernel timer is the SysTick
  and the SysTick counts the processor clock (`SYST_CSR.CLKSOURCE` = 1, read at boot).
  Then one kernel cycle is one CPU cycle, and each line's `kmin` must equal its `min`
  plus the fixed timer-read offset measured on the `overhead` line, within 3 % + 2
  cycles + 64 cycles per sample (divided by the calls or round trips in it, as `min` and
  `kmin` are); outside that the line gets `kok=0`. It catches a DWT counter that stopped or
  ran slow for part of a workload. With `kratio=unknown` the two counters' ratio is not
  known and only the whole-run stall test applies; `kmin` is printed but not compared.
- **`dwt_rearm`** counts samples that were thrown away and run again because the DWT
  counter was found disabled just before or just after the sample. A J-Link session
  that detaches after starting a RAM-run clears `DEMCR.TRCENA`, which stops the
  counter; tan 0.9.0-rc2 reports this as `flash.ram-debugger-detach-clears-trcena`, and
  in the first silicon capture the detach landed inside `memcpy_64k_aligned`
  (`min=0`, `kmin=196736`). `measure()` re-arms the counter and redoes the sample, up to
  8 times per workload, so `dwt_rearm>0` with `timing_warnings=0` is a clean run. The
  redone samples' work is left out of `ksem_pingpong`'s `sum`, so it stays `0x5208`.
- **`sum` must be the same in every configuration.** The inputs come from a fixed seed,
  so a different `sum` means the build changed the answer. The float inputs are exact
  multiples of 1/8, so a fused multiply-add (one rounding) and a separate multiply and
  add (two roundings) give the same bits; a changed `fmac_f32_1024` sum is therefore a
  bug, not FMA contraction.
- **`ok=0`** marks a wrong answer, and only that: a copy whose full content does not
  match its source or that wrote in front of or past it (or whose candidate failed the
  untimed length and offset sweep), a fill with any byte not equal to the
  fill value, a source buffer that changed since it was filled, an output that changed
  while it was being checked (hashed before and after the checks), a CRC-32 kernel that
  fails the `"123456789"` → `0xCBF43926` check or disagrees with the other kernel, a
  CRC-16 result that differs from the bitwise reference (in one call or folded in two) or
  fails `"123456789"` → `0x29B1`, for `crc16_hw_*` also a driver call that failed or a
  device that is not ready, a multiply-add element that differs from the reference, or a
  lost semaphore round trip (`ksem_pingpong`'s `sum` is `0x5208` = 21 × 1000). Timing
  problems never set `ok=0`. Each `ok=0` line counts in `fails`.
- **`dwt_stalls`** counts lines whose DWT minimum is 0 while `kmin` is not: the DWT
  counter stopped (seen on this bench when a J-Link session detached, see
  [`aen-inference-latency`](../aen-inference-latency/)). Those lines' `min`/`med` are
  not usable; `kmin` still is. The DWT is re-armed before every workload and whenever
  a sample finds it disabled (`dwt_rearm`). A counter that stopped for only part of a
  run does not give a zero minimum; the `kmin` cross-check catches that case when
  `kratio=1`.
- **CYCCNT can stop without a debugger.** On Armv8-M the DWT cycle counter does not
  count when Secure non-invasive debug is not allowed (the debug authentication
  signals, `DAUTHCTRL`). A run with no SWD session attached, such as an HP boot read
  only over UART, may therefore report `kok=0` lines; use `kmin` for that run and
  treat the DWT figures as missing.

`RESULT PASS` or `RESULT FAIL` is about correctness only: `PASS` when no line has
`ok=0`. The same line always ends in `timing_warnings=<n>`, so a correct run whose DWT
figures are partly unusable reads `RESULT PASS ... timing_warnings=2`, not a plain PASS.
`main()` then spins in `k_busy_wait()` instead of returning, so the core never idles
and the Secure Enclave keeps the debug port powered for the RAM-console read
([`docs/debugging-aen.md`](../../../docs/debugging-aen.md) section 4).

## Build

From inside the west workspace, with an alp-sdk checkout as `--sdk-root`:

```sh
A=<alp-sdk>/examples/aen/aen-core-microbench
tan build --sdk-root <alp-sdk> --project "$A" \
  --board alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he
tan build --sdk-root <alp-sdk> --project "$A" \
  --board alp_e1m_aen803_m55_hp/ae822fa0e5597ls0/rtss_hp
```

The images land in `$A/build/m55_he-zephyr/` and `$A/build/m55_hp-zephyr/`. Sizes of the
baseline image, without the CRC engine row (ITCM / DTCM, in bytes):

| Build | M55-HE | M55-HP |
|---|---|---|
| GCC `-Os` | 29236 / 189808 | 29484 / 165224 |
| GCC `-O2` | 33132 / 189808 | 33348 / 165224 |
| Clang `-O2` | 47624 / 189816 | 47912 / 165232 |

The HE has 256 KiB of ITCM and 256 KiB of DTCM, the HP DTCM is 1 MiB. Most of the DTCM use
is the two 64 KiB copy buffers and, on the HE, the 24 KiB RAM console.

## Run on the bench

Hold the labgrid reservation for the place first, as for any bench work, and select
the probe for that place (`--probe-usb-path`, under the board-farm J-Link wrapper).

**M55-HE** — a Flow C RAM-run; MRAM is not written:

```sh
JLINK_RUN_PLACE=<place> tan flash --sdk-root <alp-sdk> --project "$A" \
  --ram --core m55_he --confirm --probe-usb-path <bus-port> \
  --ram-console --wait 5 --format json > he-run.json
```

The six runs behind the results above, both passes included, ended within `--wait 5`.
The console text is the `ramConsole.text` field of the JSON envelope. Check that it ends
with a `RESULT PASS` line before using it: a capture cut short has fewer `BENCH` lines,
and then `--wait` needs a larger value.

**M55-HP** — the HP core is held in reset until the Secure Enclave boots an `M55_HP`
ATOC, and `tan flash --ram` is HE-only, so the HP image is written as an HP ATOC with
the same bench helper as [`aen-hp-core-smoke`](../aen-hp-core-smoke/):

```sh
scripts/bench/aen/flash-jlink-hp.sh "$A/build/m55_hp-zephyr/build"
tan monitor --port <port> --baud 115200 --capture --until "RESULT" --log hp-run.txt
```

Start the monitor before the HP core boots (or reset the board with the monitor
running) so the header lines are not missed. An HP ATOC becomes the active boot image;
restore the canonical image afterwards
(`scripts/bench/aen/flash-jlink-mramxip.sh <person_detect-build-dir>`). The HP console
is UART5 because the HP core's RAM console would sit in the HP DTCM, and reading the HP
global window from an HE debug session wedges the HE.

## Running the #3205 configuration matrix

Each matrix row is one build of this unchanged app with one setting changed on the
`tan build` command line, then one run and one saved capture. The baseline is
`prj.conf` as shipped: GCC, `-Os`, no LTO, D-cache not enabled by Zephyr (the actual
state is `ccr_dc`: it depends on what loaded the image), FPU off (the board default),
picolibc `memcpy`, buffers in DTCM, code in ITCM.

| Axis | Add to `tan build` |
|---|---|
| `-O2` | `-D CONFIG_SPEED_OPTIMIZATIONS=y` |
| LTO | `-D CONFIG_LTO=y -D CONFIG_ISR_TABLES_LOCAL_DECLARATION=y` (with `-O2`: all three `-D` options). Zephyr offers LTO only with local interrupt table declarations. Compare the image file and not `.text`: with LTO, `size` counts read-only data as `.data` |
| Clang | run with `ZEPHYR_TOOLCHAIN_VARIANT=zephyr/llvm` in the environment, and delete `$A/build/` first: CMake does not switch compilers in an existing build directory. **Pin the level on both compiler rows**: Zephyr defaults Clang builds to `CONFIG_SIZE_OPTIMIZATIONS_AGGRESSIVE=y` (`-Oz`, `opt=size_aggressive`) but GCC builds to `CONFIG_SIZE_OPTIMIZATIONS=y` (`-Os`, `opt=size`). Build the GCC row and the Clang row both with `-D CONFIG_SIZE_OPTIMIZATIONS=y` (or both with `-D CONFIG_SPEED_OPTIMIZATIONS=y`), and check that `opt=` is the same in both captures |
| caches on | `-D CONFIG_DCACHE=y -D AEN_MICROBENCH_BUF_SRAM0=1`: Zephyr's Alif `soc_reset_hook` enables both caches; expect `ccr_dc=1 ccr_ic=1` |
| caches off | `-D CONFIG_DCACHE=y -D CONFIG_INIT_ARCH_HW_AT_BOOT=y -D AEN_MICROBENCH_BUF_SRAM0=1`: measured on silicon as `ccr_dc=0 ccr_ic=0`. This is the only option set known to turn the D-cache off, and it turns the I-cache off too, so the row is "caches off", not "D-cache off". It works through a Zephyr/Alif boot-order quirk, tracked under #3205 / #2397: the reset path calls the Alif `soc_reset_hook` first, which enables both caches, and then `z_arm_init_arch_hw_at_boot()`, which cleans, invalidates and disables each cache that is configured, and nothing enables them again. Both steps act on the D-cache only when `CONFIG_DCACHE=y`, so `CONFIG_DCACHE=n` with `CONFIG_INIT_ARCH_HW_AT_BOOT=y` leaves the inherited D-cache state alone. The app still never touches the caches; this is a Kconfig option |
| hard float | `-D CONFIG_FPU=y`; check `fpu=1` and `cpacr_fpu=1` (`cpacr_cp10_11=0x5`). Also adds the `copy_mve_*` lines (`copy_mve=1`) |
| SDK memcpy | `-D CONFIG_ALP_SDK=y -D CONFIG_SIZE_OPTIMIZATIONS=y -D CONFIG_ALP_SDK_FAST_MEMCPY=y`. The option sits inside `if ALP_SDK` and also needs an Ensemble SoC, `CONFIG_SIZE_OPTIMIZATIONS=y`, `CONFIG_PICOLIBC_USE_TOOLCHAIN=y` (the default) and GCC, so it cannot be combined with the `-O2` or Clang rows. The size pin is needed because `CONFIG_ALP_SDK=y` switches the default to `-O2` (#3205, `zephyr/Kconfig`). `CONFIG_ALP_SDK=y` also links the SDK itself (the HE image grows from about 25 KB to about 88 KB), so compare this row against a `-D CONFIG_ALP_SDK=y -D CONFIG_SIZE_OPTIMIZATIONS=y` row without the override, not against the plain baseline. Check `alp_sdk=1 fast_memcpy=1` in this row's `BENCH-CFG` and `alp_sdk=1 fast_memcpy=0` in the control row's |
| SDK memset | `-D CONFIG_ALP_SDK=y -D CONFIG_FPU=y`, with GCC or Clang. The override is on by default here because `CONFIG_ALP_SDK=y` also selects `-O2`; it does not exist at `-Os` or with the FPU off. Control row: the same plus `-D CONFIG_ALP_SDK_FAST_MEMSET=n`. Check `opt=speed fpu=1` in both rows' `BENCH-CFG`, and `fast_memset=1` against `fast_memset=0` |
| CRC engine | `-D EXTRA_CONF_FILE=crc-hw.conf -D EXTRA_DTC_OVERLAY_FILE=crc-hw.overlay`. Adds the `crc16_hw_*` lines; see "The CRC engine row" above. Compare them only with the `crc16_table_*` lines of the same capture |
| XIP | not wired yet: needs a Flow D variant that links the code into MRAM slot0, like `aen-inference-latency/flowd/` |

For both cache rows: the DTCM is not behind the D-cache, so the memcpy/memset/CRC
buffers move to SRAM0 (`AEN_MICROBENCH_BUF_SRAM0=1`) in both rows, or the cache cannot
matter. Only those two buffers move; the CRC lookup table and the multiply-add arrays
stay in the DTCM in every setting and are never cached, so the multiply-add lines
cannot show a D-cache effect. Label the rows by `ccr_dc` / `ccr_ic`, never by Kconfig
(`dcache=1` appears in both rows), and check `mpu_ctrl`. A plain baseline capture
(`CONFIG_DCACHE=n`) is neither row: its cache state is what the loader or the boot stage left.

### SRAM0 rows

> **Warning: the SRAM0 rows overwrite memory that other images use.** SRAM0
> (`0x02000000`, 4 MiB) is a global bank, not the HE's own memory. On the reference
> bench the A32 cluster (BL32 + Linux) and the HP image also run from it, and a
> `-D AEN_MICROBENCH_BUF_SRAM0=1` run writes about 128 KiB there (default
> `0x02200000`, which silicon runs showed holds A32 Linux/BL32 data). The
> `E1M-AEN803` metadata has no HE-owned SRAM0 carve-out of that size (its only SRAM0
> row, `sram_ipc` at `0x023E0000`, is 64 KiB of cross-core IPC space), so no default
> address is known to be free. Run the SRAM0 rows only on a bench image where nothing
> else uses SRAM0, or power-cycle the module afterwards before trusting anything else
> that ran on it.

The SRAM0 rows are opt-in: the default build keeps the buffers in the DTCM and touches
no SRAM0. With the knob set, the build prints a CMake warning naming the address.

Other masters also write SRAM0 while this app runs. On the reference bench one writes
`0x0200A070..0x0200A15F` (a live counter, about once a second, plus timestamps) even
with the HE halted, and the page at `0x0237F000` is shared; early SRAM0 builds that put
the buffers at the start of SRAM0 failed at random because of it, not because of the
cache. The build refuses an `AEN_MICROBENCH_SRAM0_OFFSET` that overlaps either range,
which only rules out those two known collisions. Check `buf_addr` in `BENCH-HW`. If
SRAM0 rows fail, look for another writer (read the buffer range over SWD with the core
halted) before blaming the cache. The memcpy/memset/CRC self-checks catch such writes:
they verify the whole written content and the source buffer, and hash the result twice,
so a write between the checks gives `ok=0` instead of `ok=1` next to a wrong `sum`.
`src_sum` in `BENCH-HW` (the hash of the freshly filled source buffer) is the same in
every configuration.

For each row, compare against the baseline:

1. **`sum` per `name`**: every one must match the baseline. A row with a different
   `sum` changed behaviour; do not compare its timings, report it.
2. **`ok=1` everywhere and `RESULT PASS`** (correctness). A row that fails this is a
   bug report, not a measurement.
3. **`kok=1` on every line you compare.** Compare `min`/`med` only on lines with
   `kok=1`; for a `kok=0` line use `kmin` or rerun. `dwt_rearm>0` alone is fine.
4. **`BENCH-CFG` and `BENCH-HW`** show the setting actually took effect (for example
   `opt=speed`, or `ccr_dc=1` for the D-cache row).
5. **`min`** is the number to compare; `med` shows how noisy the run was. Record
   `.text`/`.data`/`.bss` for each build as well (the `Memory region` table that the
   build prints, or `size zephyr.elf`).

Lines are `key=value` with no spaces inside values, so a capture splits with any
whitespace tokeniser. `fmt=` in `BENCH-CFG` versions the format (now `2`); bump it if
a field changes meaning, and do not mix `fmt=1` and `fmt=2` captures in one table.

## Knobs

`-D AEN_MICROBENCH_RUNS=<n>` sets the timed runs per workload (default 20, 2..64).
`-D AEN_MICROBENCH_BUF_SRAM0=1` places the memcpy/memset/CRC buffers in the global
SRAM0 bank instead of the DTCM, at SRAM0 base + `AEN_MICROBENCH_SRAM0_OFFSET`.
This is destructive on a shared bench; read [SRAM0 rows](#sram0-rows) first.
`-D AEN_MICROBENCH_SRAM0_OFFSET=<bytes>` moves them (default `0x00200000`, not known to
be free; the build fails if the two buffers, about 128 KiB together in one struct, would
run past the end of SRAM0 or overlap `0x0200A070..0x0200A15F` or `0x0237F000`). A
generated linker snippet (`build/.../aen_mb_sram0.ld`) places the `.aen_mb_sram0`
section at that address as NOLOAD in the `SRAM0` memory region, so the RAM-run image
does not grow and the DTCM drops to about 42 KB with both GCC and Clang. The build's
`Memory region` table then reports `SRAM0` as used from its start up to the end of the
buffers (2228352 B at the default offset); only the 128 KiB of buffers is written. Every other
setting is a Kconfig option (see the table above).

## Files

| File | Purpose |
|---|---|
| `src/main.c` | harness, memcpy/memset, k_sem ping-pong, header lines, self-checks |
| `src/kernels.c`, `src/kernels.h` | CRC-32, CRC-16 and multiply-add kernels, in their own file so the compiler cannot constant-fold them into `main.c` |
| `src/copy_kernels.c`, `src/copy_kernels.h` | the `copy_ldm` and `copy_mve` candidates, built with the loop-to-`memcpy` rewrite and auto-vectorisation off |
| `prj.conf` | the baseline matrix row, shared by both cores |
| `crc-hw.conf`, `crc-hw.overlay` | the opt-in CRC engine row |
| `boards/*_rtss_he.overlay`, `.conf` | HE: link into ITCM; RAM console |
| `boards/*_rtss_hp.overlay` | HP: link into ITCM for the `M55_HP` ATOC; board-default UART5 console |
| `testcase.yaml` | three build-only twister scenarios: the baseline for both board targets, `fpu` and `crc_hw` for M55-HE |
