### Added — nightly Clang build of the example scenarios for the Cortex-M targets (#3200)

**`.github/workflows/pr-twister-llvm.yml` builds every example twister scenario that targets one of seven Cortex-M targets, with the Zephyr SDK's LLVM toolchain.** The targets are the M55-HE and M55-HP of the E1M-AEN801 and E1M-AEN803, the M55-HP of the E1M-AEN401, and the CM33 of the E1M-V2N101 and E1M-V2M101. 69 of the 180 example apps have no such scenario and are not built; `docs/ci/README.md` lists the AEN and V2N ones, which need a scenario before Clang becomes the default. The job is split into 16 shards. It runs every night, on manual dispatch and on pull requests that change the Clang build files, the Zephyr patches, the Clang-specific example files or `metadata/toolchains.json`. It is advisory: a failure does not block a merge. It downloads the Zephyr SDK and its arm-zephyr-eabi and LLVM toolchains from `metadata/toolchains.json` and checks each against its sha256. MCUboot images are still built with GCC. Twister runs with `--overflow-as-errors`, so a GNU ld or imgtool size overflow fails the shard instead of being skipped, and a shard that built nothing fails.

**Examples that Clang refused to compile now build.** Under Clang, warnings are errors. The first sweep failed 154 of 282 example builds. Most of those failures came from code shared by many examples:

- `gpio_pad_alif.c`: the port index cast to `uint8_t`, and a build-time check that each GPIO instance is an LPGPIO or `gpio0`-`gpio14`.
- `alp_console_companion.c`: a variable that is unused when the CC3501E event IRQ is off now sits inside that `#if`.
- `dac_alif.c`: `dac_clear_config()`, `dac_hp_mode_enable()` and `dac_lp_mode_enable()` have no caller in any configuration and are marked `__maybe_unused`.
- `aen-trace-runner`, `aen-rpc-pingpong` and `aen-alp-rpc` no longer define variables or functions that a configuration does not use.
- The Renesas FSP `r_sci_b_spi.c`, `r_dmac_b.c`, `r_mhu_b_ns.c` and `r_wdt.c` files build with `-Wno-compound-token-split-by-macro` under Clang, because the HAL's `R_BSP_MODULE_START`/`STOP` macros wrap a `{}` block in parentheses.

**hal_alif patch `0019-isp-check-pixel-format-before-narrowing.patch` fixes an error check that never ran.** `isp_vsi_update_cfg()` stored the pixel-format lookup in a `PIXEL_FORMAT_E` field before comparing it with `-1`. With `-fshort-enums` that field is unsigned, so an unsupported format was never rejected, with GCC as well as Clang. The result is now checked as an `int` and `-ENOTSUP` returned before the narrowing. The patch guard checks it on `CONFIG_VIDEO_ISP_VSI` builds.

**`-fshort-enums` is now passed as two single-language options.** The combined `$<COMPILE_LANGUAGE:C,CXX>` generator expression reached the micro-ROS external build as raw text and broke its CMake configure.

**Zephyr patch `0008-llvm-bintools-s19-without-srec-len.patch` lets Clang produce the S19 image.** The RZ/V2N SoC turns on `CONFIG_BUILD_OUTPUT_S19`, so every V2N and V2M CM33 image built with Clang failed after the link with `llvm-objcopy: error: unknown argument '--srec-len=1'`. With the patch, the S19 conversion passes a record length only when the toolchain's objcopy has an option for it. GCC builds are unchanged.

**micro-ROS on the V2N CM33 gets further with Clang.** Two patches fix the colcon build of the micro-ROS libraries and change nothing with GCC:

- `examples/multicore/microros-ros2-v2n/m33_sm/patches/0003-microros-clang-target.patch` passes `--target`. Without it the build rejected `-mcpu=cortex-m33` and `-mtp=soft`.
- `0004-microros-clang-sysroot.patch` compiles against Clang's own sysroot. Without it `string.h` was not found.

**`aen-evk-demo`, `aen-trace-runner` and `aen-trace-runner/hp_vision` build at `-Oz` under Clang, so their ITCM images fit.** At their GCC levels (`-Os`, `-O2` and `-Os`), the Clang images overflowed the 256 KB ITCM by 10216 to 30900 bytes. Each example's `Kconfig` now defaults to `CONFIG_SIZE_OPTIMIZATIONS_AGGRESSIVE` when the toolchain is LLVM, except in a `CONFIG_DEBUG` or `CONFIG_COVERAGE` build, and to the GCC level its `prj.conf` set before otherwise. `build.optimization` in `board.yaml` still overrides it. Frame timing of `aen-trace-runner` built with Clang has not been measured on hardware yet. It must be measured before Clang becomes the default compiler. `ai-object-detection-realtime` does the same on the RZ/V2N CM33 only: its Clang image at `-O2` was 37509 bytes too large for the CM33's RAM, and it uses 963524 B (93 %) at `-Oz`.

**The Clang CI job has four known failures, in `scripts/ci/twister-llvm-quarantine.yaml` and `docs/ci/README.md`.** Twister skips them with the open issue as the reason, so any other failure turns a shard red. All four also fail with GCC. `audio-wake-word`, `acoustic-anomaly-wind-turbine` and `acoustic-safety-events` overflow `RAM` on the E1M-AEN801 M55-HE (#3229). The micro-ROS V2N CM33 build stops in micro-ROS's `rcutils`, because the application's warnings-as-errors reach it: on `-Werror=unused-parameter` with GCC and on `-Wstrict-prototypes` with Clang (#3230).
