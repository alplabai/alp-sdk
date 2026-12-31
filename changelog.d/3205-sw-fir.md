### Changed — the portable-C FIR moves its history once per block and computes eight outputs side by side (#3205)

`fir_apply()` in `src/backends/dsp/sw_fallback.c`, the path without CMSIS-DSP (Linux
builds use it), moved its whole delay line by one for every sample. It now keeps the
input history in time order, moves it once per block of at most 32 samples, and runs
eight independent sums at a time, each adding its products in the same order as before.
Built without multiply-add contraction (`-std=c17`), the outputs are bit-identical to
the old loop; with contraction they can differ in the last bits where a compiler fuses
the two forms differently. The CMSIS-DSP path, the public API and the handle size do
not change. The code grows by 272 to 332 bytes of `.text` (Cortex-M33 and M55, GCC 14.3,
`-Os` and `-O2`). The new loop has not been timed on a board yet.
