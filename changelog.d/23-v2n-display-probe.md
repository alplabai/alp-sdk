### Added — `v2n-display-bars`: colour bars on Linux through `<alp/display.h>` (#23)

- **New example `examples/v2n/v2n-display-bars`** with the recipe `alp-display-bars` and the HIL spec `tests/hil/v2m103-x-evk/v2n-display-bars.yaml`. It opens display 0 with `allow_modeset`, reads the size from the display, puts eight vertical colour bars on it and holds them. It takes over the screen, so stop Weston first. No image recipe installs it. The recipe builds from the pinned release commit, so it needs the next release pin.
- A `PASS` means KMS accepted the frame. A person must still check the panel. Both passed on an E1M-V2M103: the frame that KMS scans out is correct at 720x1280, and a second copy of the program gets `ALP_ERR_BUSY`. **Nobody has seen the picture on a panel yet.**
- The display support matrix and the verification status of the Yocto display backend now record the earlier SDK-to-KMS runs on E1M-V2M103. A frame through `<alp/display.h>` seen on a panel is still open.
