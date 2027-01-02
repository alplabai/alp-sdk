### Changed — OV5647, IMX296 and IMX335 ISP calibration moves into per-sensor `ISP_SENSOR_*` files (#3149)

**The OV5647, IMX296 and IMX335 ISP calibration now plugs into hal_alif v2.4.0's `ISP_SENSOR_PARAMS` choice instead of being patched into the headers.** Each sensor gets its own `<sensor>_isp_param_conf.c` and `<sensor>_sensor_attributes.c` and a matching `ISP_SENSOR_OV5647` / `ISP_SENSOR_IMX296` / `ISP_SENSOR_IMX335` entry, which the existing `CONFIG_VIDEO_ISP_VSI_CALIB_*` option selects. The compiled tables are byte-identical to the ones before. No camera test was run after the move.

**The hal_alif patch set changes, so a workspace must apply it again.** Patches 0008, 0011 and 0016 are gone (0008 and 0011 are now part of 0006). The gain and exposure conversion in `isp_api_wrapper.c`, before part of 0013, is now patch 0020. `alp_patch_guard.cmake` follows the new set and stops an ISP build for these three sensors in a workspace that still has the old one.

**An ISP build with no `CONFIG_VIDEO_ISP_VSI_CALIB_*` sensor keeps the tables it had.** Patch 0021 adds `ISP_SENSOR_GENERIC` as the last default of the choice, with the same ARX3A0 calibration and OV5647 exposure attributes as before. `aen-isp-regcheck`, which uses the ISP test-pattern generator, is such a build.

**The ISP together with the ARX3A0, OV5675 or MT9M114 driver is no longer refused.** Patch 0016 stopped such a build with an `#error`; it now gets the parameter set that hal_alif ships for that sensor. This is not tested with a camera.
