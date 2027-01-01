### Added — a Linux build of the SDK can use CMSIS-DSP, as an opt-in (#3205)

Plain CMake with `ALP_OS=yocto`: `-DALP_HAS_CMSIS_DSP=ON
-DALP_CMSIS_DSP_DIR=<CMSIS-DSP source tree>` builds the library unchanged and links it
into `libalp_sdk`. Yocto: `PACKAGECONFIG` `cmsis-dsp` (not yet covered by a BitBake
run). Both are off by default. On 64-bit Arm the FFT and the magnitudes use Neon
(`ALP_CMSIS_DSP_NEON`); the FIR and the biquad are built without it, and
`alp_dsp_stats_f32()` keeps the SDK's single pass, because each was slower on a
Cortex-A55 the other way. `<alp/dsp.h>` on a Neon build of CMSIS-DSP now compiles.
Cortex-M builds are unchanged.

`ALP_HAS_CMSIS_DSP=ON` with `ALP_OS=yocto` now fails the configure when
`ALP_CMSIS_DSP_DIR` is not set; before, it only defined the macro.
