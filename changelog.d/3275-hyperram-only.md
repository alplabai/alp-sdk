### Changed — the A32 Linux of the E1M-AEN803 leaves the on-chip SRAM to the M55 cores (#3275)

**Linux now uses only the 64 MiB HyperRAM.** Before, it also used `0x02000000` to `0x027dcfff` as RAM, so an M55 program with buffers in SRAM0 overwrote the running kernel.

- **Not run on a board yet.** The kernel started in an emulator with memory at the same addresses. Speed and stability on the module are not known.
- **Linux has about 8 MiB more memory,** because 16 MiB + 384 KiB of the HyperRAM are no longer set aside for the NPU, which is disabled in this Linux. The camera buffer in SRAM0 is gone too.
- **While Linux runs, M55 programs must not enter STOP or STANDBY,** hold the power domains of the module or use OSPI0. All of this can stop the HyperRAM and with it Linux. `aen-power-domains`, `aen-power-stop` and `aen-ospi-regcheck` now say so.
- **To keep the old layout,** build the kernel with `ALP_A32_LINUX_SRAM=1`.
- The build now stops when the kernel and the device tree do not agree about the RAM.

**A module that already runs this Linux needs a new kernel, a new device tree and a new boot package,** which replaces the whole old one. Do not use the new device tree with an old kernel. See `docs/aen-a32-linux.md`.
