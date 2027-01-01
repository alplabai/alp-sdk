### Added — a Linux build of the SDK can use CMSIS-DSP, as an opt-in (#3205)

Plain CMake with `ALP_OS=yocto`: `-DALP_SDK_BUILD_SHARED=ON -DALP_HAS_CMSIS_DSP=ON
-DALP_CMSIS_DSP_DIR=<CMSIS-DSP source tree>` builds the library unchanged into
`libalp_sdk.so`, which does not export its symbols. Off by default. On 64-bit Arm the
FFT and the magnitudes use Neon (`ALP_CMSIS_DSP_NEON`); the FIR and the biquad are
built without it, and `alp_dsp_stats_f32()` keeps the SDK's single pass, because each
was slower on a Cortex-A55 the other way. `<alp/dsp.h>` on a Neon build of CMSIS-DSP
now compiles. Cortex-M builds are unchanged.

Licences: CMSIS-DSP is Apache-2.0; a Neon build also contains Ne10 (BSD-3-Clause) and
parts of Arm's Compute Library (MIT). The licence texts of the given tree are
installed under `share/licenses/alp-sdk/`.

`ALP_HAS_CMSIS_DSP=ON` with `ALP_OS=yocto` now fails the configure without
`ALP_SDK_BUILD_SHARED=ON` (a static archive could clash with an application's own
CMSIS-DSP) or without `ALP_CMSIS_DSP_DIR`; before, it only defined the macro.
