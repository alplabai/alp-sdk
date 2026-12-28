### Changed — the A32 Linux of the E1M-AEN803 leaves the on-chip SRAM to the M55 cores (#3275)

**Linux now uses only the 64 MiB HyperRAM.** Before, it also used `0x02000000` to `0x027dcfff` as RAM, so an M55 program with buffers in SRAM0 overwrote the running kernel.

- **Tested on one E1M-AEN803 on its EVK.** 35 of 35 starts were good, 10 of them after a cold power cycle. In 60 minutes of load there was no wrong hash and no kernel error, while a program on the M55-HE used all 4 MiB of SRAM0 for 30 minutes without a wrong word. Other E1M-AEN modules were not measured.
- **The speed is almost the same.** The slowest test, 200 process starts, takes 0.43 s instead of 0.41 s. User programs probably ran from the HyperRAM before too, so this mainly shows the cost of moving the kernel.
- **`MemTotal` is 64528 kB instead of 55784 kB,** because 16 MiB + 384 KiB of the HyperRAM are no longer set aside for the NPU, which is disabled in this Linux. The camera buffer in SRAM0 is gone too.
- **While Linux runs, M55 programs must not enter STOP or STANDBY,** hold the power domains of the module or use OSPI0. All of this can stop the HyperRAM and with it Linux. `aen-power-domains`, `aen-power-stop` and `aen-ospi-regcheck` now say so.
- **`tan flash --ram` still refuses a program with code or data in SRAM0** when the module starts Linux from its boot list. tan cannot tell the new layout from the old one.
- **To keep the old layout,** build the kernel with `ALP_A32_LINUX_SRAM=1`.
- The build now stops when the kernel and the device tree do not agree about the RAM.

**On a module that already runs this Linux, build TF-A, the kernel and the device tree again, together,** and write them with a new boot package, which replaces the whole old one. Mixing old and new images is not supported. See `docs/aen-a32-linux.md`.
