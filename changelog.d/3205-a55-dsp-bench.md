### Added — Cortex-A55 Linux benchmark for CMSIS-DSP (with and without vectors) and the SDK's portable C (#3205)

`tests/bench/a55/` cross-builds static aarch64 programs that time CMSIS-DSP without
vectors, as GCC vectorises it and with its Neon paths, and the SDK's portable DSP, PID,
AHRS and CRC code at `-O2`, `-O3` and `-mcpu=cortex-a55`, checking every result against
a host reference. Measured once on an E1M-V2M103 (tables in the README and
`docs/bench/cpu-benchmarks.md`): the Neon paths help `f32` and `q7` matrix products most,
and the FIR is slower with them; the SDK's own FIR is slower at `-O3` than at `-O2` with
`-mcpu=cortex-a55`. No default changes.
