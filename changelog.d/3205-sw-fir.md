### Changed — the portable-C FIR moves its history once per block and computes eight outputs side by side (#3205)

`fir_apply()` in `src/backends/dsp/sw_fallback.c`, the path without CMSIS-DSP (Linux
builds use it), moved its whole delay line by one for every sample. It now keeps the
input history in time order, moves it once per block of at most 32 samples, and runs
eight independent sums at a time, each adding its products in the same order as before.
Built without multiply-add contraction (Zephyr's `-std=c17`), the outputs are
bit-identical to the old loop. In builds where the compiler may fuse multiply and add
(not Zephyr's `-std=c17`), the last bits can depend on how a stream is cut into calls.
One-sample calls with few taps cost slightly more than before (at most about 100
instructions per call; break-even about 8 taps at `-O2` and just under 32 at `-Os`,
counted instructions on a Cortex-M33 in an emulator). The CMSIS-DSP path, the public
API and the handle size do not change. The code grows by 272 to 332 bytes of `.text`
(Cortex-M33 and M55, GCC 14.3, `-Os` and `-O2`). `tests/bench/a55` gains FIR rows for
calls of 1, 4, 8 and 16 samples at 8 and 64 taps. The new loop has not been timed on a
board yet.
