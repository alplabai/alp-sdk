# tests/bench/a55/ -- Cortex-A55 under Linux (RZ/V2N)

A userspace benchmark for the Cortex-A55 of the RZ/V2N modules, for two rows
of [#3205](https://github.com/alplabai/alp-sdk/issues/3205):

- **row 12:** CMSIS-DSP on one core: no vectors, what GCC vectorises by
  itself, and the hand-written Neon paths;
- **row 11:** the SDK's portable C at `-O2`, `-O3`, with `-mcpu=cortex-a55`
  and with GCC's vectorisers off.

It measures only.  It changes no default, no public header and no Yocto
recipe, and it is not part of the `alp_bench` program one directory up: it
needs a cross compiler and a CMSIS-DSP checkout, and it builds with its own
script.

## Build

`build.sh` needs `aarch64-linux-gnu-gcc` with its `objdump`, a native `gcc`,
`cmake`, and a CMSIS-DSP checkout (read only).  On a host without the cross compiler, use a
Debian container:

```bash
printf 'FROM docker.io/library/debian:13-slim\nRUN apt-get update && apt-get install -y --no-install-recommends gcc gcc-aarch64-linux-gnu libc6-dev libc6-dev-arm64-cross cmake make qemu-user\n' |
    podman build -t a55-cross -
podman run --rm -v "$SDK":/sdk:ro -v "$CMSIS_DSP":/cmsis-dsp:ro -v "$OUT":/out \
    -e CMSIS_DSP=/cmsis-dsp a55-cross /sdk/tests/bench/a55/build.sh /out
```

`SDK` is this repository, `CMSIS_DSP` the CMSIS-DSP checkout and `OUT` an
empty directory.  The binaries land in `$OUT/bin` with their `SHA256SUMS`,
linked static, so a target needs no extra files.  With `qemu-aarch64`
installed the script also runs each one once: that checks the results, never
the speed.

## Run

On the module, as any user:

```bash
./a55-dsp-neon-O2 1     # the argument is the core to pin to (default 1)
```

Run every binary three times, keep each output as `<binary>.<run>.txt` in one
directory, and give that directory to the judge on the host:

```bash
python3 tests/bench/a55/judge.py captures/
```

It prints the two tables below, a third one for the FIR in short calls and a
fourth for the SDK built with CMSIS-DSP.  It
fails on a missing, renamed or incomplete capture, on an `ok=0` or `RESULT FAIL` line, and when the captures do not all
share one compiler, kernel, core, cpufreq governor and core frequency.  Nothing else on the module should be using the CPU: stop
demos and inference services first, and start them again afterwards.

## What is measured

**The times are for data already warm in the cache:** every workload works on a
few KiB that stay in the caches from one run to the next, after a warm-up.  A
first pass over data still in DRAM costs more, and none of these lines shows it.

Each output line is `BENCH name=... iters=... min_ns=... med_ns=... err=... ok=...`:
the best and the median of 31 samples of `iters` runs each, after one warm-up
sample, on `CLOCK_MONOTONIC_RAW`, pinned to one core.  `BENCH-CFG` names the
compiler and the build, `BENCH-HW` the kernel and, at start and end, the
core's cpufreq governor and `cur_freq`.

`ok=1` means the output of the first run matches a reference made on the build
host, and `err=` is the largest difference found.  For the DSP workloads the
reference is the textbook definition in double precision (`a55_ref.c`: a DFT,
the convolution sum, plain matrix loops).  The decimator, PID, AHRS and CRC
lines are checked against the same SDK sources built at `-O0` on the host,
which catches a miscompiled build but not a wrong algorithm.

| Tolerance | Workloads |
|---|---|
| 1e-4 of the largest reference value | every `f32` workload, `pid_1000steps`, `ahrs_1000steps` |
| exact | `dot_q15`, `scale_q15`, `decim3_q15`, `crc16_4k` |
| 1 LSB | `mat32_q15`, `mat32_q7` |
| 32 LSB | `mat32_q31` |

The Neon `arm_mat_mult_q31` does not give the plain C kernel's bits: it differs
from the exact result by up to 20 LSB on this data (plain C: 0).

| Workload | Size |
|---|---|
| `fft1024_mag_f32` | real FFT, 1024 points, 513 magnitudes |
| `fir64_f32` | FIR, 64 taps, 1024 samples |
| `biquad4_f32` | 4 biquad sections (DF1), 1024 samples |
| `stats_f32` | mean, RMS, min, max, absolute max of 1024 values |
| `dot_f32`, `dot_q15` | dot product, 1024 elements |
| `scale_q15` | Q8.8 gain, 1024 samples |
| `cmplx_mag_f32` | 512 complex magnitudes |
| `mat32_*` | 32 x 32 matrix product (`f32`, `q31`, `q15`, `q7`) |
| `decim3_q15` | `alp_dsp_decimator`, ratio 3, 960 samples |
| `pid_1000steps`, `ahrs_1000steps` | 1000 calls of `alp_pid_step()` / `alp_ahrs_update_imu()` |
| `crc16_4k` | `alp_crc16_ccitt_false()` over 4 KiB |
| `fir64_call1`, `_call4`, `_call8`, `_call16` | FIR, 64 taps, 1024 samples in calls of 1, 4, 8 or 16 (SDK only) |
| `fir8_call1`, `_call4`, `_call8`, `_call16` | the same with 8 taps (SDK only) |

The `a55-sdkdsp-*` programs are the SDK built with CMSIS-DSP, as
`ALP_HAS_CMSIS_DSP=ON` builds it: `plain` with the library without Neon, `neon`
with its Neon paths except the FIR and the biquad, both at `-O2` and `-O3 -mcpu=cortex-a55`.  Their lines
have the names of the `a55-sdk-*` lines; `judge.py` prints them as a fourth
table.  Their results are at the end of this page.

The `a55-sdk-*` programs do not link CMSIS-DSP, so their `fft1024_mag_f32`,
`fir64_f32`, `biquad4_f32`, `stats_f32` and `scale_q15` lines are the SDK's
portable fallback of the same function, on the same data.  The SDK API has no
dot product or matrix multiply.

## Three forms of the CMSIS-DSP program

"Built without `ARM_MATH_NEON`" is not the same as scalar: GCC vectorises some
of the plain C by itself.  So there are three forms:

| Form | `ARM_MATH_NEON` | GCC's vectorisers |
|---|---|---|
| `novec` ("no vectors") | no | off (`-fno-tree-vectorize -fno-tree-slp-vectorize`) |
| `compiler` | no | as the `-O` level sets them |
| `neon` ("Neon paths") | yes | as the `-O` level sets them |

`build.sh` reads every binary with `objdump` and counts, per timed function, the
instructions that compute on a vector arrangement (`vector-report.txt`).  It
fails if a "no vectors" build has one.

Kernels that GCC 14.2.0 vectorises by itself (`compiler` form):

| Kernel | `-O2` | `-O3` a55 |
|---|---|---|
| `arm_dot_prod_f32`, `arm_dot_prod_q15`, `arm_rms_f32` | yes | yes |
| `arm_cfft_f32` (inside `arm_rfft_fast_f32`), `arm_cmplx_mag_f32`, `arm_scale_q15` | no | yes |
| `arm_mat_mult_q31`, `_q15`, `_q7` | no | yes |
| `arm_fir_f32` (a single instruction: in effect scalar) | no | yes |
| `arm_biquad_cascade_df1_f32`, `arm_mat_mult_f32`, `arm_mean_f32`, `arm_min_f32`, `arm_max_f32`, `arm_absmax_f32` | no | no |

Kernels with a hand-written Neon path, read in the CMSIS-DSP source at commit
`45d23287f` (`ARM_MATH_NEON` blocks):

| Measured | Neon path |
|---|---|
| `arm_rfft_fast_f32` (through the bundled Ne10 FFT) | yes |
| `arm_cmplx_mag_f32`, `arm_fir_f32`, `arm_biquad_cascade_df1_f32`, `arm_dot_prod_f32` | yes |
| `arm_rms_f32`, `arm_min_f32`, `arm_max_f32` | yes |
| `arm_mat_mult_f32`, `_q31`, `_q15`, `_q7` | yes |
| `arm_mean_f32` | no (only under `ARM_MATH_NEON_EXPERIMENTAL`) |
| `arm_absmax_f32`, `arm_dot_prod_q15`, `arm_scale_q15`, `arm_fir_decimate_q15` | no |
| `arm_biquad_cascade_df2T_f32` (not measured) | no: its Neon block is disabled with `#if 0` |

A kernel without a Neon path still differs between `novec` and `compiler` when
GCC vectorises it.

## The SDK's portable C

The `a55-sdk-*` forms are `-O2`, `-O2 -mcpu=cortex-a55`, `-O3`,
`-O3 -mcpu=cortex-a55` and the last one with the vectorisers off.  Functions in
which GCC computes on vectors by itself:

| Function (workload) | from |
|---|---|
| `alp_audio_scale_s16()` (`scale_q15`) | `-O2` |
| `alp_dsp_decimator_process()` (`decim3_q15`) | `-O3` |
| the software DSP backend's apply functions and FFT core (`fir64_f32`, `biquad4_f32`, `fft1024_mag_f32`; this can be only their copy and magnitude loops) | `-O3` |

The `stats_f32`, `pid_1000steps`, `ahrs_1000steps` and `crc16_4k` code stays
scalar in every form.

The SDK can be built against CMSIS-DSP on Linux: `-DALP_SDK_BUILD_SHARED=ON
-DALP_HAS_CMSIS_DSP=ON -DALP_CMSIS_DSP_DIR=<CMSIS-DSP source tree>`, off by
default.  On 64-bit Arm it
uses the Neon paths for the transform and the magnitudes, not for the FIR and
the biquad (`ALP_CMSIS_DSP_NEON`), and keeps the SDK's own statistics pass.

## Crypto against nocrypto tune

The N44 modules (E1M-V2N101..103, E1M-V2M101..103) build with
`-mcpu=cortex-a55`, the N48 modules with
`-mcpu=cortex-a55+crypto`.  `build.sh` compiles with both and compares the
assembly (`crypto-compare.txt`).  With Debian's GCC 14.2.0 it is identical for
every SDK source of this benchmark at `-O2` and `-O3`, and for the CMSIS-DSP
sources at `-O3`, without and with `ARM_MATH_NEON`.  There is nothing to time: for this code the
tune changes only the package architecture.

## Results

| Item | Value |
|---|---|
| Module | E1M-V2M103 (RZ/V2N N44 and DEEPX DX-M1) |
| Kernel | `6.1.141-cip43-yocto-standard`, aarch64 |
| Core and clock | core 1, 1700000 kHz at start and end of every run, governor `performance` |
| Compiler | `aarch64-linux-gnu-gcc` (Debian 14.2.0-19) 14.2.0, static binaries |
| CMSIS-DSP | commit `45d23287f` |
| Runs | one run of the program set, three starts of each program (33 starts, all `RESULT PASS`) |
| Other load | the module's demo stopped, other system services left running |

Each cell is the best sample of the three starts, in ns per run, with the data
warm in the cache.  The largest spread between the three starts of one program
was 3.3 %.  "a55" means `-mcpu=cortex-a55`.

Table 1: CMSIS-DSP (a ratio above 1: the second build is faster).

| workload (ns per run) | no vectors -O2 | compiler -O2 | Neon paths -O2 | no vectors -O3 a55 | compiler -O3 a55 | Neon paths -O3 a55 | compiler -O2 / Neon paths -O2 | compiler -O3 a55 / Neon paths -O3 a55 | no vectors -O3 a55 / Neon paths -O3 a55 |
|---|---|---|---|---|---|---|---|---|---|
| `fft1024_mag_f32` | 30073 | 30130 | 10032 | 29844 | 24708 | 10126 | 3.00 | 2.44 | 2.95 |
| `fir64_f32` | 33255 | 33255 | 39799 | 32951 | 32914 | 38477 | 0.84 | 0.86 | 0.86 |
| `biquad4_f32` | 45824 | 45822 | 46443 | 45208 | 45210 | 46446 | 0.99 | 0.97 | 0.97 |
| `stats_f32` | 18228 | 18837 | 14124 | 17917 | 18526 | 13515 | 1.33 | 1.37 | 1.33 |
| `dot_f32` | 2759 | 3215 | 1087 | 2606 | 3215 | 1088 | 2.96 | 2.95 | 2.39 |
| `dot_q15` | 1845 | 1694 | 1694 | 1996 | 1010 | 1010 | 1.00 | 1.00 | 1.98 |
| `scale_q15` | 5658 | 5655 | 5655 | 5657 | 1320 | 1317 | 1.00 | 1.00 | 4.29 |
| `cmplx_mag_f32` | 7712 | 7712 | 2182 | 7634 | 2304 | 2182 | 3.54 | 1.06 | 3.50 |
| `mat32_f32` | 92412 | 92395 | 11488 | 87472 | 87468 | 11227 | 8.04 | 7.79 | 7.79 |
| `mat32_q31` | 68063 | 68062 | 20608 | 63035 | 63058 | 20351 | 3.30 | 3.10 | 3.10 |
| `mat32_q15` | 103943 | 103944 | 59728 | 103302 | 78338 | 59340 | 1.74 | 1.32 | 1.74 |
| `mat32_q7` | 105795 | 105793 | 18081 | 104428 | 68060 | 18148 | 5.85 | 3.75 | 5.75 |

Table 2: the SDK's portable C (a ratio above 1: the second build is faster).

| workload (ns per run) | -O2 | -O2 a55 | -O3 | -O3 a55 | -O3 a55, no vectors | -O2 a55 / -O3 a55 | -O2 / -O2 a55 | -O3 a55, no vectors / -O3 a55 |
|---|---|---|---|---|---|---|---|---|
| `fft1024_mag_f32` | 115029 | 114010 | 108565 | 107890 | 114781 | 1.06 | 1.01 | 1.06 |
| `fir64_f32` | 301762 | 263358 | 325392 | 314262 | 263967 | 0.84 | 1.15 | 0.84 |
| `biquad4_f32` | 83085 | 83066 | 80518 | 80352 | 82833 | 1.03 | 1.00 | 1.03 |
| `stats_f32` | 6749 | 6751 | 6749 | 6751 | 6750 | 1.00 | 1.00 | 1.00 |
| `scale_q15` | 1539 | 1536 | 1539 | 1536 | 8594 | 1.00 | 1.00 | 5.60 |
| `decim3_q15` | 119934 | 106373 | 42902 | 43473 | 102372 | 2.45 | 1.13 | 2.35 |
| `pid_1000steps` | 53579 | 53578 | 53579 | 53578 | 53580 | 1.00 | 1.00 | 1.00 |
| `ahrs_1000steps` | 132386 | 132385 | 132385 | 132388 | 132385 | 1.00 | 1.00 | 1.00 |
| `crc16_4k` | 9152 | 9150 | 9151 | 9150 | 9150 | 1.00 | 1.00 | 1.00 |

### What the data show

- **Neon paths, against what GCC does by itself:** the largest gains are
  `mat32_f32` (8.04 at `-O2`, 7.79 at `-O3` a55) and `mat32_q7` (5.85 and
  3.75).  `cmplx_mag_f32` gains 3.54 at `-O2` but only 1.06 at `-O3` a55,
  where GCC vectorises it too.  `mat32_q31`, `fft1024_mag_f32` and `dot_f32`
  gain 2.4 to 3.3, `mat32_q15` and `stats_f32` 1.3 to 1.7.
- **The Neon path loses** on `fir64_f32` (0.84 at `-O2`, 0.86 at `-O3` a55)
  and slightly on `biquad4_f32` (0.99 and 0.97).
- **GCC's own vectorisation is not always a gain:** `dot_f32` is slower with it
  than without (3215 against 2759 ns at `-O2`, 2606 at `-O3` a55).
- **The SDK's FIR is slower at `-O3` a55 than at `-O2` a55** (314262 against
  263358 ns, 0.84).  With the vectorisers off, `-O3` a55 takes 263967 ns.
- **The SDK's decimator and gain step gain from vectorisation:** at `-O3` a55,
  `decim3_q15` is 2.35 times and `scale_q15` 5.60 times as fast as with the
  vectorisers off.  The decimator needs `-O3` for it (106373 ns at `-O2` a55,
  43473 at `-O3` a55).  GCC vectorises the gain step already at `-O2`.
- `stats_f32`, `pid_1000steps`, `ahrs_1000steps` and `crc16_4k` differ by less
  than 1 % between `-O2` a55 and `-O3` a55.

### The SDK's portable C beside CMSIS-DSP

Only five workloads exist on both sides.  Each pair takes the same input and
passes the same result check; the SDK column also pays for the public API call
and, for the filters and the FFT, its copies.  `scale_q15` is the exception: it is
the inline gain step of the audio backend, with no API call.  Both at `-O3` a55, ns per run:

| Workload | SDK | CMSIS-DSP, compiler | CMSIS-DSP, Neon paths | Same work? |
|---|---|---|---|---|
| `fft1024_mag_f32` | 107890 | 24708 | 10126 | same result, another algorithm: the SDK runs a radix-2 complex FFT, CMSIS-DSP a real FFT |
| `fir64_f32` | 314262 | 32914 | 38477 | yes; the SDK loop measured here also shifted its delay line for every sample |
| `biquad4_f32` | 80352 | 45210 | 46446 | yes: four direct form 1 sections |
| `stats_f32` | 6751 | 18526 | 13515 | same five values; the SDK reads the data once (and derives the variance), the CMSIS-DSP side calls five kernels |
| `scale_q15` | 1536 | 1320 | 1317 | yes |

At `-O2` a55 the SDK's `fir64_f32` takes 263358 ns, still about 8 times the
CMSIS-DSP time.  `decim3_q15`,
`pid_1000steps`, `ahrs_1000steps` and `crc16_4k` have no line in the CMSIS-DSP program, and
the dot and matrix workloads have no SDK line.

The `fir64_f32` numbers, vector forms and disassembly notes of the SDK on this
page are of the loop before its change in #3205, which now moves its history
once per block and computes eight outputs side by side.  In the new loop GCC
14.2.0 computes on vectors already at `-O2`.

Old and new loop were then measured in one run: the same module, kernel, core,
clock and compiler as above, both with the same benchmark source, old and new in
turn, three starts of each program (24 starts, all `RESULT PASS`, largest spread
1.1 %).  64 taps, 1024 samples per call:

| workload (ns per run) | -O2 old | -O2 new | old / new | -O2 a55 old | -O2 a55 new | old / new | -O3 old | -O3 new | old / new | -O3 a55 old | -O3 a55 new | old / new |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| `fir64_f32` | 301754 | 76625 | 3.94 | 263358 | 76688 | 3.43 | 325392 | 73442 | 4.43 | 314262 | 73508 | 4.28 |

At `-O3` a55 that is still 2.2 times the CMSIS-DSP time without Neon paths (32914 ns).
The eight other SDK workloads of Table 2 moved by less than 1 %.

### Why the two FIR results

Read from the disassembly of the measured binaries.  It was not confirmed with
performance counters.

- **CMSIS-DSP, Neon against plain C:** the plain C build keeps eight
  independent sums, one per output, each advanced by a fused `fmadd`.  The Neon
  path keeps two vector sums, and each step is a separate `fmul` and `fadd`,
  with `ext` instructions to shift the input window.  Its additions therefore
  wait on each other more.
- **SDK, `-O3` against `-O2`:** at `-O2` the tap loop is a chain of `fmadd`.
  At `-O3` GCC forms four products at once with a vector `fmul`, but the sum
  must keep its order, so it extracts them and adds them one at a time with
  `fadd`: the fused operation is lost and lane moves are added.

The cause of the slightly slower Neon biquad was not examined.

### What this would support

The numbers would support trying the CMSIS-DSP Neon paths kernel by kernel
rather than for the whole library, and looking at the SDK's FIR loop before any
change of its optimisation level.  They change no default: a Yocto build of the
SDK uses another compiler, and it was not measured.

## The SDK's FIR in short calls

A stream is often filtered a few samples at a time, where the cost of one call
matters more than the tap loop.  The `fir64_call*` and `fir8_call*` lines filter
the same 1024 samples per run in calls of 1, 4, 8 or 16.  They were added after
the run above, so the tables above do not have them.

Measured in the same run as the old and new loop above:

| workload (ns per run) | -O2 old | -O2 new | old / new | -O2 a55 old | -O2 a55 new | old / new | -O3 old | -O3 new | old / new | -O3 a55 old | -O3 a55 new | old / new |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| `fir64_call1` | 410521 | 393054 | 1.04 | 360762 | 380896 | 0.95 | 444662 | 400204 | 1.11 | 423950 | 388550 | 1.09 |
| `fir64_call4` | 330288 | 249242 | 1.33 | 288392 | 246354 | 1.17 | 358625 | 250917 | 1.43 | 347217 | 248021 | 1.40 |
| `fir64_call8` | 316579 | 95608 | 3.31 | 275867 | 94158 | 2.93 | 341825 | 94046 | 3.63 | 329338 | 92908 | 3.54 |
| `fir64_call16` | 310558 | 85233 | 3.64 | 270496 | 84708 | 3.19 | 333208 | 82888 | 4.02 | 321362 | 82317 | 3.90 |
| `fir8_call1` | 159054 | 172467 | 0.92 | 143823 | 160275 | 0.90 | 177340 | 179250 | 0.99 | 165158 | 167594 | 0.99 |
| `fir8_call4` | 78927 | 69940 | 1.13 | 71923 | 66894 | 1.08 | 91725 | 71617 | 1.28 | 88831 | 68265 | 1.30 |
| `fir8_call8` | 64988 | 31473 | 2.06 | 59354 | 30104 | 1.97 | 74852 | 29992 | 2.50 | 70892 | 28850 | 2.46 |
| `fir8_call16` | 58040 | 23127 | 2.51 | 53090 | 22483 | 2.36 | 66315 | 20819 | 3.19 | 63002 | 20238 | 3.11 |

- **Calls of 8 samples and more** gain most: 2.0 to 4.0 times as fast.
- **Calls of 4 samples** never reach the loop with eight outputs and gain 1.08 to
  1.43.
- **Calls of one sample** can be slower: at `-O2` a55 by 16 ns per call with 8 taps
  and by 20 ns with 64 taps, at `-O2` by 13 ns with 8 taps.  Filter in blocks where
  the application allows it.

## The SDK built with CMSIS-DSP

Measured in a later run of its own: the same module, kernel, core, clock,
compiler and CMSIS-DSP commit as above, three starts of each program (18 starts,
all `RESULT PASS`, largest spread 2.4 %), the module's demo stopped.  "off" is
the SDK's portable C, "plain" the SDK with CMSIS-DSP built without Neon, "Neon"
with CMSIS-DSP's Neon paths except the FIR and the biquad.  A ratio above 1: the
build with CMSIS-DSP is faster.

| workload (ns per run) | -O2 off | -O2 plain | -O2 Neon | off / Neon | -O3 a55 off | -O3 a55 plain | -O3 a55 Neon | off / Neon |
|---|---|---|---|---|---|---|---|---|
| `fft1024_mag_f32` | 115156 | 33990 | 14927 | 7.71 | 107142 | 26925 | 13604 | 7.88 |
| `fir64_f32` | 76625 | 42479 | 42479 | 1.80 | 73508 | 38754 | 38754 | 1.90 |
| `biquad4_f32` | 83087 | 50768 | 50768 | 1.64 | 79884 | 47265 | 47267 | 1.69 |
| `stats_f32` | 6748 | 6751 | 6751 | 1.00 | 6748 | 6748 | 6749 | 1.00 |
| `scale_q15` | 1540 | 5655 | 5657 | 0.27 | 1538 | 1319 | 1319 | 1.17 |
| `decim3_q15` | 119940 | 58093 | 58107 | 2.06 | 43482 | 44936 | 44985 | 0.97 |
| `pid_1000steps` | 53577 | 53579 | 53578 | 1.00 | 53578 | 53578 | 53579 | 1.00 |
| `ahrs_1000steps` | 132388 | 132386 | 132385 | 1.00 | 132385 | 132385 | 132385 | 1.00 |
| `crc16_4k` | 9154 | 9152 | 9152 | 1.00 | 9151 | 9152 | 9152 | 1.00 |

- **With Neon**, at `-O2` and `-O3` a55: the 1024-point FFT magnitudes are 7.7 to
  7.9 times as fast, the 64-tap FIR 1.8 to 1.9 times, the four biquad sections 1.6
  to 1.7 times.  Without Neon the FFT still gains 3.4 to 4.0 times; the FIR and
  the biquad are the same code in both.
- **Statistics** take the same time in all three, as designed: on 64-bit Arm Linux
  the SDK keeps its own pass.
- **The decimator** is 2.06 times as fast at `-O2`, the SDK's default, and 3.5 %
  slower at `-O3 -mcpu=cortex-a55`.  It uses the library in both.
- **The gain step** (`scale_q15`) is 3.7 times as slow at `-O2` (5657 against 1540
  ns), where GCC vectorises the SDK's own loop and not `arm_scale_q15`.  Only the
  Zephyr audio backend uses it, so a Linux user sees no effect.

The FIR in short calls, ns per 1024 samples:

| workload (ns per run) | -O2 off | -O2 plain | -O2 Neon | off / Neon | -O3 a55 off | -O3 a55 plain | -O3 a55 Neon | off / Neon |
|---|---|---|---|---|---|---|---|---|
| `fir64_call1` | 393571 | 405738 | 406254 | 0.97 | 388725 | 481829 | 481892 | 0.81 |
| `fir64_call4` | 249262 | 256554 | 256704 | 0.97 | 248050 | 309725 | 309721 | 0.80 |
| `fir64_call8` | 95612 | 64533 | 64608 | 1.48 | 92925 | 59467 | 59467 | 1.56 |
| `fir64_call16` | 85258 | 51725 | 51796 | 1.65 | 82308 | 47467 | 47462 | 1.73 |
| `fir8_call1` | 173085 | 156619 | 158450 | 1.09 | 167594 | 165762 | 165765 | 1.01 |
| `fir8_call4` | 69940 | 66742 | 66894 | 1.05 | 68352 | 71462 | 71600 | 0.95 |
| `fir8_call8` | 31473 | 28275 | 28350 | 1.11 | 28850 | 25421 | 25421 | 1.14 |
| `fir8_call16` | 23127 | 20233 | 20308 | 1.14 | 20238 | 17033 | 17035 | 1.19 |

**Short calls of a long FIR are slower with CMSIS-DSP.**  With 64 taps at
`-O3` a55, 1 sample per call takes 24 % longer (91 ns per call) and 4 samples per
call 25 % longer (241 ns per call); at `-O2` both take about 3 % longer.  With 8
taps and 4 samples per call at `-O3` a55 it is 4.8 % longer.  From 8 samples per
call on, every FIR case is faster.  Use calls of 8 samples or more.
