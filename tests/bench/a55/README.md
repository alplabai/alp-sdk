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

It prints the two tables below.  It fails on a missing, renamed or incomplete
capture, on an `ok=0` or `RESULT FAIL` line, and when the captures do not all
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

Two things to know before turning Neon on for the SDK itself:

- `src/backends/dsp/sw_fallback.c` does not compile with `ARM_MATH_NEON`: the
  Neon `arm_rfft_fast_f32()` takes an extra temporary buffer.
- Plain CMake's `ALP_HAS_CMSIS_DSP` only defines the macro.  It neither builds
  nor links CMSIS-DSP.

## Crypto against nocrypto tune

The N44 modules (E1M-V2N101..103, E1M-V2M101..103) build with
`-mcpu=cortex-a55`, the N48 modules with
`-mcpu=cortex-a55+crypto`.  `build.sh` compiles with both and compares the
assembly (`crypto-compare.txt`).  With Debian's GCC 14.2.0 it is identical for
every SDK source of this benchmark at `-O2` and `-O3`, and for the CMSIS-DSP
sources at `-O3`, without and with `ARM_MATH_NEON`.  There is nothing to time: for this code the
tune changes only the package architecture.

## Results

**Not measured yet.**  Times from an emulator are not results.

Table 1: CMSIS-DSP, ns per run, data warm in the cache.

| workload | no vectors `-O2` | compiler `-O2` | Neon paths `-O2` | no vectors `-O3` a55 | compiler `-O3` a55 | Neon paths `-O3` a55 |
|---|---|---|---|---|---|---|
| all | not measured yet | not measured yet | not measured yet | not measured yet | not measured yet | not measured yet |

Table 2: SDK portable C, ns per run, data warm in the cache.

| workload | `-O2` | `-O2` a55 | `-O3` | `-O3` a55 | `-O3` a55, no vectors |
|---|---|---|---|---|---|
| all | not measured yet | not measured yet | not measured yet | not measured yet | not measured yet |

`-O2 -mcpu=cortex-a55` is the closest of these to a Yocto build of the SDK,
whose compiler is not Debian's.
