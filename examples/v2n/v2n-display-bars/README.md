# v2n-display-bars

Put a known frame on the screen through the portable `<alp/display.h>` surface:
eight vertical bars, left to right **white, yellow, cyan, green, magenta, red,
blue, black**. The program reads the size from the display, so it follows the
connected output (for example 720x1280 or 1280x800).

> **Run on an E1M-V2M103 (2026-12-29), not yet seen on a panel.** KMS scanned out
> the correct frame at 720x1280, but nobody has checked the glass. The
> [`<alp/display.h>` Linux backend](../../../src/backends/display/yocto_drv.c)
> it uses is described in rows 7 and 8 of
> the [display support matrix](../../../docs/display-support-matrix.md).

## It takes over the screen

`alp_display_open()` on Linux becomes the DRM master and sets the video mode, so
the SDK refuses it unless the caller sets `allow_modeset = true`. This program
sets it. Before you run it, stop Weston (`systemctl stop weston`) or whatever
else holds `/dev/dri/card0`. While another process is the DRM master, the open
fails with `ALP_ERR_BUSY`. When the program closes the display, the bars go away.

Do not set `allow_modeset` in an application that should not replace what is on
the screen.

## What PASS means

`PASS` means KMS accepted the mode and the frame. It does **not** prove that the
panel shows it: a MIPI-DSI connector can report `connected` with no panel fitted.
Look at the panel (or a camera picture of it) during the hold and check the bar
order.

## Build and run

From this directory, or from your own copy of it:

```bash
tan build
```

`board.yaml` names the `alp-display-bars` recipe for the A55, so read the note
on the recipe's pin below first. This build path has not been tried.

### Yocto and standalone builds

No image recipe installs this program. Add the `alp-display-bars` recipe to your
image (`IMAGE_INSTALL:append = " alp-display-bars"`), or cross-compile it: see
the comment in [`CMakeLists.txt`](CMakeLists.txt).

The recipe fetches the pinned release commit of this repository. That pin is
older than this example until the next release, so until then cross-compile the
example and `libalp_sdk` from the same checkout instead.

On the target:

```bash
v2n-display-bars          # hold the frame for 20 s
v2n-display-bars -t 60    # hold it for 60 s
```

## Expected output

```
[display] <width>x<height> format=<n>
[display] holding the frame for 20 s: white, yellow, cyan, green, magenta, red, blue, black from left to right
[display] PASS frame accepted by KMS, check the panel by eye
```

A failure prints one `[display] FAIL ...` line and exits non-zero.

HIL: [`tests/hil/v2m103-x-evk/v2n-display-bars.yaml`](../../../tests/hil/v2m103-x-evk/v2n-display-bars.yaml)
(passed on an E1M-V2M103; the panel is not part of the spec). Panel wiring and its known limits:
[`docs/boards/e1m-x-evk.md`](../../../docs/boards/e1m-x-evk.md).
