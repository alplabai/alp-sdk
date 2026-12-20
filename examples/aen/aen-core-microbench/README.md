# aen-core-microbench — core micro-benchmarks on the AEN803 M55-HE and M55-HP

Times small, well-understood workloads with the Cortex-M55 DWT cycle counter on the
E1M-AEN803 (Alif Ensemble E8) and prints one checksummed line per result. It is the
fixed app that the build-configuration matrix of #3205 (D-cache, `-Os`/`-O2`/LTO,
GCC/Clang, XIP vs ITCM) runs against: the code never changes between runs, only the
build settings do, and every capture records the settings it was built with.

| Core | Board target | Code | Console |
|---|---|---|---|
| M55-HE | `alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he` | HE ITCM (Flow C RAM-run) | RAM console `ram_console_buf`, 8 KiB, read over SWD |
| M55-HP | `alp_e1m_aen803_m55_hp/ae822fa0e5597ls0/rtss_hp` | HP ITCM (SES-booted `M55_HP` ATOC) | UART5 (E1M edge "UART0"), 115200 8N1 |

No `board.yaml`: build each core on its own with `tan build --board`. The per-core files
in `boards/` are applied by Zephyr automatically.

## What it measures

Each workload runs once untimed (warm-up), then 20 times timed. A line reports the
fastest (`min`) and the median (`med`) of the 20, in CPU cycles.

| `name=` | Work per timed call |
|---|---|
| `overhead` | an empty call through the harness: the fixed cost in every other line |
| `memcpy_{64,1k,64k}_{aligned,misaligned}` | `memcpy()` of 64 B / 1 KiB / 64 KiB |
| `memset_{64,1k,64k}_{aligned,misaligned}` | `memset()` of the same sizes |
| `crc32_table_64k`, `crc32_bitwise_64k` | CRC-32 (IEEE, `0xEDB88320` reflected) over 64 KiB, 256-entry table vs bit-by-bit |
| `fmac_f32_1024` | `out[i] = a[i] * b[i] + c[i]`, 1024 `float` elements |
| `mac_q15_1024` | the same loop in q15 fixed point, saturating |
| `ksem_pingpong` | 1000 `k_sem` give/take round trips between two equal-priority threads; cycles are **per round trip** |

"Misaligned" offsets the source by 1 byte and the destination by 3. The two phases
differ, so no copy can move whole words on both sides at once.

`memcpy()` is called through a `volatile` function pointer, so the compiler cannot
expand it inline: the line measures whichever `memcpy` the image links. That is
picolibc's by default, or the SDK's word-copy loop (`src/common/alp_fast_memcpy_core.c`)
when built with `CONFIG_ALP_SDK_FAST_MEMCPY=y` (see the matrix table for the options
it needs). The SDK has no separately callable copy function in its public `<alp/*.h>`
API; that option replaces the `memcpy` symbol itself, so the two are compared as two
builds, not two lines of one run. The SDK loop has no effect on misaligned pairs (its
word path needs the same alignment phase on both sides).

picolibc is not compiled with the app: the toolchain ships it prebuilt, in one
multilib per option set. An `-Os` image links the size-optimised picolibc and an
`-O2` image the speed-optimised one, and GCC and Clang link their own builds. So a
memcpy/memset difference between those rows comes from the library build that got
linked, not from how this app was compiled.

CRC-32 runs over 64 KiB, not the 512 KiB in #3205: the input must fit in RAM next to the
copy buffers in the HE's 256 KiB DTCM. 512 KiB needs the input as a `const` array in
MRAM, which means an XIP build.

## Output

```
BENCH-CFG fmt=1 app=aen-core-microbench board=alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he zephyr=<ver> cc=gcc cc_ver=<x.y.z> opt=size lto=0 dcache=0 icache=1 fpu=0 fpu_sharing=0 fast_memcpy=0 buf=zephyr_sram runs=20
BENCH-HW ktimer_hz=160000000 kratio=1 code=itcm code_addr=0x<hex> buf_addr=0x<hex> ccr_dc=0 ccr_ic=1 cpacr_fpu=0 dwt_cyccnt=1 mpu_ctrl=0x<hex>
BENCH name=overhead n=0 unit=call min=<cyc> med=<cyc> kmin=<cyc> sum=0x00000000 ok=1
BENCH name=memcpy_1k_aligned n=1024 unit=call min=<cyc> med=<cyc> kmin=<cyc> sum=0x<hex> ok=1
...
BENCH name=ksem_pingpong n=1000 unit=roundtrip min=<cyc> med=<cyc> kmin=<cyc> sum=0x00005208 ok=1
BENCH-DONE results=18 fails=0 dwt_stalls=0 kdisagree=0
RESULT PASS: aen-core-microbench 18 results
```

- **`BENCH-CFG`** is what the image was built with (Kconfig and compiler macros):
  compiler and version, optimisation level (`speed` = `-O2`, `size` = `-Os`), LTO,
  D-cache, I-cache, FPU, FPU sharing, the SDK memcpy override, buffer placement, runs.
- **`BENCH-HW`** is the run-time state. Read from the core's registers: where the code
  runs (`itcm` / `mram`) and where the buffers are, the `SCB->CCR` D-cache and I-cache
  enables, FPU access in `SCB->CPACR`, whether the DWT has a cycle counter, and
  `MPU->CTRL` (bit 0 MPU on, bit 2 `PRIVDEFENA`). Not hardware reads: `ktimer_hz` is
  `sys_clock_hw_cycles_per_sec()`, the kernel timer rate from Kconfig/devicetree, and
  `kratio` says whether the `kmin` cross-check below is armed.
- **`ccr_dc=1` does not prove the buffers are cached.** Whether an SRAM0 access is
  cached depends on the MPU region that covers `buf_addr` and its memory attributes, or
  on the Armv8-M default memory map when no region covers it and `PRIVDEFENA` is set.
  The app prints only `MPU->CTRL`; it does not walk the MPU regions.
- **`BENCH`**: `n` is the work per unit (bytes, elements or round trips), `min`/`med` are
  DWT cycles, `kmin` is the fastest run on the kernel cycle counter (`k_cycle_get_32()`),
  `sum` is a checksum of the result, and `ok` is the in-run self-check plus the `kmin`
  cross-check.
- **The `kmin` cross-check** runs only when `kratio=1`: the kernel timer is the SysTick
  and the SysTick counts the processor clock (`SYST_CSR.CLKSOURCE` = 1, read at boot).
  Then one kernel cycle is one CPU cycle, and each line's `kmin` must equal its `min`
  plus the fixed timer-read offset measured on the `overhead` line, within 3 % + 64
  cycles. A line outside that gets `ok=0` and counts in `kdisagree`. It catches a DWT
  counter that stopped or ran slow for part of a workload. With `kratio=unknown` the two
  counters' ratio is not known and the check is skipped; `kmin` is printed but not
  compared.
- **`sum` must be the same in every configuration.** The inputs come from a fixed seed,
  so a different `sum` means the build changed the answer. The float inputs are exact
  multiples of 1/8, so a fused multiply-add (one rounding) and a separate multiply and
  add (two roundings) give the same bits; a changed `fmac_f32_1024` sum is therefore a
  bug, not FMA contraction.
- **`ok=0`** marks a failed self-check: a copy that does not match its source or wrote
  past its end, a CRC kernel that fails the `"123456789"` → `0xCBF43926` check or
  disagrees with the other kernel, a multiply-add element that differs from the
  reference, or a lost semaphore round trip (`ksem_pingpong` expects `0x5208` =
  21 × 1000).
- **`dwt_stalls`** counts lines whose DWT minimum is 0 while `kmin` is not: the DWT
  counter stopped (seen on this bench when a J-Link session detached, see
  [`aen-inference-latency`](../aen-inference-latency/)). Those lines' `min`/`med` are
  not usable; `kmin` still is. The DWT is re-armed before every workload. A counter
  that stopped for only part of a run does not give a zero minimum; the `kmin`
  cross-check catches that case when `kratio=1`.
- **CYCCNT can stop without a debugger.** On Armv8-M the DWT cycle counter does not
  count when Secure non-invasive debug is not allowed (the debug authentication
  signals, `DAUTHCTRL`). A run with no SWD session attached, such as an HP boot read
  only over UART, may therefore report stalls or `kdisagree` lines; use `kmin` for
  that run and treat the DWT figures as missing.

The run ends with `RESULT PASS` only when there are no failed lines (self-check or
`kmin` cross-check) and no DWT stalls. `main()` then spins in `k_busy_wait()` instead
of returning, so the core never idles and the Secure Enclave keeps the debug port powered for the RAM-console read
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

The images land in `$A/build/m55_he-zephyr/` and `$A/build/m55_hp-zephyr/`. With the
baseline settings (Zephyr SDK 1.0.1 GCC 14.3.0, `-Os`) the HE image uses 24576 B of
the 256 KiB ITCM and 173408 B of the 256 KiB DTCM, mostly the two 64 KiB copy buffers
and the 8 KiB RAM console. The HP image uses 24824 B of its ITCM and 165208 B of its
1 MiB DTCM.

## Run on the bench

Hold the labgrid reservation for the place first, as for any bench work, and select
the probe for that place (`--probe-usb-path`, under the board-farm J-Link wrapper).

**M55-HE** — a Flow C RAM-run; MRAM is not written:

```sh
JLINK_RUN_PLACE=<place> tan flash --sdk-root <alp-sdk> --project "$A" \
  --ram --core m55_he --confirm --probe-usb-path <bus-port> \
  --ram-console --wait 5 --format json > he-run.json
```

The whole run should take well under a second at 160 MHz; `--wait 5` leaves margin.
The console text is the `ramConsole.text` field of the JSON envelope. Check that it ends with a
`RESULT PASS` line before using it: a capture cut short has fewer `BENCH` lines.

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
`prj.conf` as shipped: GCC, `-Os`, no LTO, D-cache off, FPU off (the board default),
picolibc `memcpy`, buffers in DTCM, code in ITCM.

| Axis | Add to `tan build` |
|---|---|
| `-O2` | `-D CONFIG_SPEED_OPTIMIZATIONS=y` |
| LTO | `-D CONFIG_LTO=y` (with `-O2`: both `-D` options) |
| Clang | run with `ZEPHYR_TOOLCHAIN_VARIANT=zephyr/llvm` in the environment, and delete `$A/build/` first: CMake does not switch compilers in an existing build directory |
| D-cache | `-D CONFIG_DCACHE=y -D AEN_MICROBENCH_BUF_SRAM0=1` — the DTCM is not behind the D-cache, so the memcpy/memset/CRC buffers must move to SRAM0 for the cache to matter; run the cache-off row with `AEN_MICROBENCH_BUF_SRAM0=1` too. Only those two buffers move: the CRC lookup table and the multiply-add arrays stay in the DTCM in every setting and are never cached, so the multiply-add lines cannot show a D-cache effect. Check `ccr_dc` and `mpu_ctrl` (see "Output") |
| hard float | `-D CONFIG_FPU=y` |
| SDK memcpy | `-D CONFIG_ALP_SDK=y -D CONFIG_ALP_SDK_FAST_MEMCPY=y`. The option sits inside `if ALP_SDK` and also needs an Ensemble SoC, `CONFIG_SIZE_OPTIMIZATIONS=y` (the baseline `-Os`), `CONFIG_PICOLIBC_USE_TOOLCHAIN=y` (the default) and GCC, so it cannot be combined with the `-O2` or Clang rows. `CONFIG_ALP_SDK=y` also links the SDK itself (the HE image grows from 24576 B to 88140 B), so compare this row against a `-D CONFIG_ALP_SDK=y` row without the override, not against the plain baseline. Check `fast_memcpy=1` in `BENCH-CFG` |
| XIP | not wired yet: needs a Flow D variant that links the code into MRAM slot0, like `aen-inference-latency/flowd/` |

For each row, compare against the baseline:

1. **`sum` per `name`**: every one must match the baseline. A row with a different
   `sum` changed behaviour; do not compare its timings, report it.
2. **`ok=1` everywhere and `RESULT PASS`.**
3. **`BENCH-CFG` and `BENCH-HW`** show the setting actually took effect (for example
   `opt=speed`, or `ccr_dc=1` for the D-cache row).
4. **`min`** is the number to compare; `med` shows how noisy the run was. Record
   `.text`/`.data`/`.bss` for each build as well (the `Memory region` table that the
   build prints, or `size zephyr.elf`).

Lines are `key=value` with no spaces inside values, so a capture splits with any
whitespace tokeniser. `fmt=1` in `BENCH-CFG` versions the format; change it if a
field changes meaning.

## Knobs

`-D AEN_MICROBENCH_RUNS=<n>` sets the timed runs per workload (default 20, 2..64).
`-D AEN_MICROBENCH_BUF_SRAM0=1` places the memcpy/memset/CRC buffers in the global
SRAM0 bank (`0x02000000`) instead of the DTCM. Every other setting is a Kconfig option
(see the table above).

## Files

| File | Purpose |
|---|---|
| `src/main.c` | harness, memcpy/memset, k_sem ping-pong, header lines, self-checks |
| `src/kernels.c`, `src/kernels.h` | CRC-32 and multiply-add kernels, in their own file so the compiler cannot constant-fold them into `main.c` |
| `prj.conf` | the baseline matrix row, shared by both cores |
| `boards/*_rtss_he.overlay`, `.conf` | HE: link into ITCM; RAM console |
| `boards/*_rtss_hp.overlay` | HP: link into ITCM for the `M55_HP` ATOC; board-default UART5 console |
| `testcase.yaml` | build-only twister scenario for both board targets |
