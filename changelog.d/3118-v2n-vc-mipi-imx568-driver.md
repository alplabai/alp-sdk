### Added — V2N/V2M: opt-in Linux support for the Vision Components IMX568 camera modules, BENCH-UNVERIFIED (#3118)

**`ALP_CAMERA_CAM0 = "vc_mipi_imx568"` (mono) or `"vc_mipi_imx568c"` (colour) now builds a CAM0 devicetree and the `vc_mipi` kernel driver for these modules.** No module was available, so this has only been compiled: it has never found a camera or captured a frame.

- **Other builds do not change.** Kernel patch `0038-media-i2c-add-vision-components-mipi-csi-2-camera-module-driver.patch` and `camera-vc_mipi.cfg` are added only when one of the two modules is selected.
- **The driver is the Vision Components GPL-2.0 driver** (NXP version, adapted to Linux 6.1), with a `V4L2_CID_PIXEL_RATE` control that the RZ/V2N CSI-2 receiver needs. Errors in the vendor code are fixed: a failed I2C read no longer counts as data, values from the module and from user space are checked, and the search for a missing module ends after about 2 seconds. The header of the patch lists them.
- **Limits:** 2 lanes only on the X-EVK CAM0 connector, and a mono module cannot stream 12-bit. Linux cannot switch the module off or reset it with a pin. See "Vision Components IMX568" in `docs/v2n-camera-csi.md`.
