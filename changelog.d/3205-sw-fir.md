### Changed — the portable-C FIR moves its history once per block and computes eight outputs side by side (#3205)

`fir_apply()` in `src/backends/dsp/sw_fallback.c`, the path without CMSIS-DSP (Linux
builds use it), moved its whole delay line by one for every sample. It now keeps the
input history in time order, moves it once per block of at most 32 samples, and runs
eight independent sums at a time, each adding its products in the same order as before.
Built without multiply-add contraction (Zephyr's `-std=c17`), the outputs are
bit-identical to the old loop. In builds where the compiler may fuse multiply and add
(not Zephyr's `-std=c17`), the last bits can depend on how a stream is cut into calls.
On a Cortex-A55 at 1.7 GHz (E1M-V2M103, GCC 14.2.0) the new loop is 3.4 to 4.4 times as
fast with 64 taps and 1024 samples per call, and 2.0 to 4.0 times with calls of 8 and 16
samples. Calls of one sample can be slower: by up to 20 ns per call at
`-O2 -mcpu=cortex-a55`. On a Cortex-M33 in an emulator, one-sample calls break even at
about 8 taps at `-O2` and just under 32 at `-Os` (counted instructions, at most about 100
more per call); no Cortex-M board was timed.
The CMSIS-DSP path, the public
API and the handle size do not change. The code grows by 272 to 332 bytes of `.text`
(Cortex-M33 and M55, GCC 14.3, `-Os` and `-O2`). `tests/bench/a55` gains FIR rows for
calls of 1, 4, 8 and 16 samples at 8 and 64 taps.
