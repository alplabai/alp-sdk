@page vendors_deepx_dxm1_index DEEPX DX-M1 vendor wrapper

# vendors/deepx-dxm1

Vendor wrapper for the **DEEPX DX-M1** companion AI accelerator that
sits behind PCIe on the **E1M-X V2N-M1** SoM family.

The DX-M1 is a 25-TOPS @ 1.0 GHz DXNN accelerator in an FC-BGA
625-ball package, paired with 2 × LPDDR5X and a SPI NAND boot flash,
all on-module.  The host RZ/V2N's PCIe Root Complex enumerates the
DX-M1 as a single device on `PCIE0`; the Alp SDK's
`<alp/inference.h>` backend talks to it via the DEEPX user-space
runtime on Linux (Yocto first-class target).

## Status

**Backend verified on silicon (#1262, 2026-09-28; re-verified on dx-rt
3.5.1 in #3141, 2026-12-17).** `src/yocto/inference_deepx.cpp` is
implemented against DEEPX's *real* dx_rt API -- `#include
"dxrt/dxrt_cxx_api.h"`, namespace `dxrt` (`dxrt::InferenceEngine`,
`dxrt::Tensor`, `dxrt::InferenceOption`), plus the dx_rt C API for device
telemetry. The current pins are dx-rt 3.5.1, dx-driver 2.7.1 and DX-M1
firmware 2.8.1. On an E1M-V2M103 (first with dx-rt 3.2.0 and FW 2.4.0) a
yolo11n `.dxnn` opens and invokes through `<alp/inference.h>`:
- AUTO selects DEEPX.
- Invokes take about 47 ms.
- `close()` against an in-flight `invoke()` drains cleanly.
- The decoded output matches ONNX Runtime CPU on the same model (box
  correlation 0.9997, class-score correlation 0.9946).

**Runtime path bench-verified separately (2026-09-26, E1M-V2M103).**
The DEEPX kernel driver + userspace runtime this vendor wrapper
targets -- `dx-driver` 1.8.0 + `dx-rt` 3.2.0 from `meta-deepx-m1` --
is confirmed working on real V2N-M1 silicon: the DX-M1 flash-boots
firmware 2.4.0, enumerates as PCIe `1ff4:0000` Gen3 x2, `/dev/dxrt0`
comes up `0660 root:video`, and `dxrt-cli -s` reports rc `0` against
the pinned stack. See [`docs/soms/v2n-m1.md`](../../docs/soms/v2n-m1.md)'s
"DEEPX DX-M1 bring-up" section for the full writeup, including why no
`dxrtd` service unit is enabled at this pin. This is the Yocto
driver/runtime path the SDK backend above runs on.

dx_rt is **proprietary** (DEEPX EULA -- see "Licensing" below), so the
SDK does **not** vendor its headers or libs.  This directory is now a
**doc + detect-and-skip shim only** -- there is no clean-room `dxnn_*`
stub header (the earlier scaffold's `include/dxnn/dxnn.h` declared a
fictional C surface that does not exist in the real SDK and has been
removed).  The backend resolves the real dx_rt headers + `libdxrt`:

- inside a **Yocto cross-build**, from the sysroot (the
  `meta-deepx-m1` `dx-rt` recipe); or
- outside Yocto, or from a Yocto SDK toolchain, from
  `ALP_DEEPX_DXRT_HOME` (`<root>/lib/include` + `<root>/lib`). The
  include dir must be the **installed** dx-rt headers (the `dx-rt-dev`
  package): a dx_rt source clone has no build-generated `dxrt/gen.h`.

All of this is wired directly in `src/yocto/CMakeLists.txt`'s
`ALP_SDK_USE_DEEPX_DXM1` block (default **OFF**).  When ON the backend
links + calls dx_rt for real; when OFF a `.dxnn` is refused with
`ALP_ERR_NOSUPPORT`. There is no fallback to DRP-AI or the CPU.

## Where to get the DEEPX software

DEEPX publishes the M1 software stack on GitHub at
**<https://github.com/DEEPX-AI>**.  Three repos matter for
integrating the DX-M1 into a V2N-M1 Yocto image:

| Repo                                                                                          | Role                                                  |
|-----------------------------------------------------------------------------------------------|-------------------------------------------------------|
| [`dx_rt`](https://github.com/DEEPX-AI/dx_rt)                                                  | Userspace inference runtime (the `dxrt::InferenceEngine` C++ API). |
| [`dx_rt_npu_linux_driver`](https://github.com/DEEPX-AI/dx_rt_npu_linux_driver)                | **PCIe kernel driver** for the host <-> DX-M1 link.   |
| [`meta-deepx-m1`](https://github.com/DEEPX-AI/meta-deepx-m1)                                  | DEEPX M1 Yocto recipes (packages the two above).      |

Two additional repos are useful but not on the runtime path:

- [`dx-compiler`](https://github.com/DEEPX-AI/dx-compiler) -- host-side
  compiler that lowers a `.tflite` / `.onnx` / `.pt` model to the
  DXNN binary the runtime consumes.  Build-time, not runtime.
- [`dx_app`](https://github.com/DEEPX-AI/dx_app) -- reference apps;
  good source-of-truth for actual `dx_rt` API usage examples.

`dx-all-suite` is DEEPX's umbrella meta-repo bundling the above.

### Yocto integration (V2N-M1)

`meta-alp-sdk`'s `conf/layer.conf` `LAYERRECOMMENDS` the Renesas V2N
base BSP plus `meta-deepx-m1` (the real `BBFILE_COLLECTIONS` name of
DEEPX's official layer), and `conf/machine/include/e1m-v2m-deepx.inc`
(`require`d from `e1m-v2m101-a55.conf` / `e1m-v2m102-a55.conf` /
`e1m-v2m103-a55.conf`) appends `dx-driver dx-rt dx-rt-cli` to
`IMAGE_INSTALL` when `ALP_ENABLE_DEEPX_DXM1 = "1"` (the default once
`meta-deepx-m1` is in `bblayers.conf`), so V2N-M1
images ship the DEEPX stack (the tools, `dxrt-cli` included, are in the
`dx-rt-cli` sub-package).  At this pin `meta-deepx-m1` also carries
`dx-stream`, `dx-stream-sample`, `dx-yolo26` and `dx-yolo26-sample`;
`dx-yolo26` fetches a private DEEPX repository, so keep those recipes
out of `IMAGE_INSTALL` and `bitbake world` unless you have that access.  A
`dynamic-layers/meta-deepx-m1/` bbappend also tightens dx-driver's
udev device-node permissions (world-writable by default upstream) --
see `meta-alp-sdk/README.md`.  Verified against commit
`a2864d9f9756d0e9f87ad7d52dc48fcb211dc883` on branch `scarthgap`
(`dx-rt` 3.5.1, `dx-driver` 2.7.1).

Upstream `meta-deepx-m1` (per its README, scarthgap branch) ships
two recipes:

| Recipe       | Provides                                                            |
|--------------|---------------------------------------------------------------------|
| `dx-driver`  | M1 PCIe kernel module (`dx_rt_npu_linux_driver` source).            |
| `dx-rt`      | Userspace DXRT inference runtime (`dx_rt` source).                  |

Both must be installed; userspace has no path to the silicon
without the kernel module.

Adding the layer to a Yocto workspace:

```bash
git clone -b scarthgap https://github.com/DEEPX-AI/meta-deepx-m1.git \
    ../meta-deepx-m1
git -C ../meta-deepx-m1 checkout a2864d9f9756d0e9f87ad7d52dc48fcb211dc883
bitbake-layers add-layer ../meta-deepx-m1
```

The SDK's CMake locates the installed runtime via the standard
sysroot search path; no extra `pkg-config` plumbing is needed
when building inside the Yocto cross-toolchain.

## Licensing

**DEEPX's repos are source-visible on GitHub but NOT openly
licensed.**  `dx_rt/LICENSE` carries the following terms (quoted
verbatim, abridged):

> Copyright (C) 2018- DEEPX Ltd.  All rights reserved.
> This software is the property of DEEPX and is provided
> exclusively to customers who are supplied with DEEPX NPU.
> Unauthorized sharing or usage is strictly prohibited by law.
> The license for this software is allocated to specific users or
> organizations associated with DEEPX [...]

`dx_rt_npu_linux_driver` carries similar terms (the GitHub auto-
detect classifies both as "NOASSERTION").  In practical terms:

- **Anyone with a DEEPX NPU** (including the DX-M1 on E1M-X V2N-M1)
  is authorised to use the runtime + driver against that part.
- **Source visibility is for transparency**, not for permissive
  redistribution.  The alp-sdk repo **does not** include any DEEPX
  source or header content -- not even a clean-room stub.  The backend
  body refers to the dx_rt types/methods by name only and links against
  the real runtime resolved from the Yocto sysroot.

DEEPX may also distribute the runtime via direct customer channels
(developer portal / support email) outside the GitHub mirror; if
your DEEPX agreement makes a different distribution channel
authoritative, follow that one.

### License compatibility

The alp-sdk backend body (`src/yocto/inference_deepx.cpp`) is
**Apache-2.0** (it's our code, referencing only public dx_rt API
names -- not protected by DEEPX's copyright).  The DEEPX runtime is
linked via the sysroot at build time, never bundled.  The
dual-licensing arrangement is safe as long as no DEEPX source is
committed to this repo.

## See also

- [`include/alp/inference.h`](../../include/alp/inference.h)
  -- the unified portable inference surface.
- [`src/yocto/inference_deepx.cpp`](../../src/yocto/inference_deepx.cpp)
  -- the SDK backend that calls into this directory's headers.
- [`docs/recommended-libraries.md`](../../docs/recommended-libraries.md)
  -- the Tier 4 inference-backend evaluation.
