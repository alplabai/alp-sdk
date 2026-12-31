### Added — Cortex-A55 Linux benchmark for CMSIS-DSP (with and without vectors) and the SDK's portable C (#3205)

`tests/bench/a55/` cross-builds static aarch64 programs that time CMSIS-DSP with and
without `ARM_MATH_NEON` (and with the compiler's vectorisers off), and the SDK's portable DSP, PID, AHRS and CRC code at `-O2`,
`-O3` and `-mcpu=cortex-a55`, checking every result against a host reference. No
default changes, and no times are measured on a board yet.
