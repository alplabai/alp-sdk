# SPDX-License-Identifier: Apache-2.0
#
# Shared DEEPX DX-M1 block for the V2M (DEEPX-populated) MACHINEs --
# e1m-v2m101..103-a55.conf all `require` this include instead of repeating
# the block three times; the 104..106 N48 twins inherit it via their twin conf.
#
# The DEEPX runtime is consumed from DEEPX's own OFFICIAL, publicly
# published Yocto layer -- `meta-deepx-m1`
# (github.com/DEEPX-AI/meta-deepx-m1, branch scarthgap, verified commit
# a2864d9f9756d0e9f87ad7d52dc48fcb211dc883) -- added by the BUILDER to
# bblayers.conf (see meta-alp-sdk/README.md).  This layer no longer
# carries an in-tree `dx-rt` placeholder recipe: DEEPX now publishes
# `dx_rt` + `dx_rt_npu_linux_driver` + `meta-deepx-m1` themselves, so
# there is nothing left for meta-alp-sdk to stub or SKIP_RECIPE.

# ON BY DEFAULT whenever meta-deepx-m1 is in bblayers.conf (#482).  The
# DX-M1 is DEEPX's own chip on every V2M SoM, and DEEPX publishes
# dx_rt / dx_rt_npu_linux_driver / meta-deepx-m1 openly on GitHub for
# the users of that chip -- their terms cover "customers who are
# supplied with DEEPX NPU", which every V2M customer is (see
# docs/vendor-partnerships.md's DEEPX section).  Nothing for this layer
# to gate: a V2M image that carries DEEPX's layer ships the runtime.
# A build WITHOUT the layer still builds (minus the DX-M1 inference
# path) instead of failing on "Nothing PROVIDES dx-rt".  Force it off
# with ALP_ENABLE_DEEPX_DXM1 = "0" in local.conf; setting "1" without
# the layer is a loud bb.fatal in alp-sdk_git.bb.
ALP_ENABLE_DEEPX_DXM1 ?= "${@'1' if 'meta-deepx-m1' in (d.getVar('BBFILE_COLLECTIONS') or '').split() else '0'}"

# `dx-driver` builds the DX-M1 PCIe kernel module(s) (`dx_dma.ko` +
# `dxrt_driver.ko`).  KERNEL_MODULE_AUTOLOAD below is defensive, not
# strictly required: `dx_dma` carries a PCI MODULE_DEVICE_TABLE, so udev
# already autoloads it via the standard modalias path, and dx-driver's
# own `dx_dma.conf` modprobe.d snippet declares
# `softdep dx_dma pre: dxrt_driver`, which pulls `dxrt_driver` in ahead
# of it -- but an explicit KERNEL_MODULE_AUTOLOAD is the documented,
# layer-owned way to guarantee both load at boot regardless of udev/
# initramfs timing on a given image.  `dx-rt` is the userspace DXRT
# runtime library; at meta-deepx-m1@a2864d9f its recipe splits the tools
# into a `dx-rt-cli` sub-package (`FILES:${PN}-cli` = dxrt-cli, dxrtd,
# parse_model, run_model, dxtop, dxbenchmark), so it must be installed
# explicitly. dx-rt_3.5.1 also builds with -DUSE_ORT=ON and
# DEPENDS += "libonnxruntime", so the opt-in pulls ONNX Runtime in too.
IMAGE_INSTALL:append = "${@' dx-driver dx-rt dx-rt-cli dx-m1-fw' if d.getVar('ALP_ENABLE_DEEPX_DXM1') == '1' else ''}"
KERNEL_MODULE_AUTOLOAD:append = "${@' dx_dma dxrt_driver' if d.getVar('ALP_ENABLE_DEEPX_DXM1') == '1' else ''}"
# dx-rt 3.5.1 installs its dxrt.service (dxrtd, service mode) only when
# DXRT_USE_SYSTEMD = "1"; upstream enables that for smarc-rzg3e alone. The
# recipe reads it in an `inherit ${@...}` line, so it must be set here, in
# the machine config, not in a bbappend (see dx-rt_%.bbappend, #2398).
DXRT_USE_SYSTEMD:pn-dx-rt = "1"
# DXRT_USE_SYSTEMD changes what dx-rt installs, so this machine's dx-rt is
# not the same package as another cortexa55 machine's: keep it out of the
# shared tune-arch feed.
PACKAGE_ARCH:pn-dx-rt = "${MACHINE_ARCH}"

# SECURITY: upstream dx-driver ships /etc/udev/rules.d/99-dx-dma.rules
# with `KERNEL=="dxrt*", MODE="0666"` (world-writable device node).
# meta-alp-sdk/dynamic-layers/meta-deepx-m1/recipes-runtime/dx-driver/
# dx-driver_%.bbappend rewrites that to `MODE="0660", GROUP="video"`
# (parsed only when meta-deepx-m1 is in bblayers.conf, via
# BBFILES_DYNAMIC in conf/layer.conf) -- see that bbappend for the
# rationale and the loud-fail-on-drift guard.

# Pinned together, not independently: dx-driver, dx-rt and the DX-M1
# firmware move in lockstep. Per DEEPX's DX-RT release notes:
#   FW 2.4.0        <-> DX-RT 3.1/3.2 + driver 1.8.0
#   FW 2.7.6 or later <-> DX-RT 3.5.x + driver 2.7.x   (this pin)
# DX-RT 3.5.1 refuses a driver older than 2.7.0 or firmware older than
# 2.7.6. These SKUs run stock DEEPX firmware 2.8.1 (dx_fw m1/2.8.1/mdot2):
# since firmware 2.7.3 the M1 no longer needs a PMIC on its I2C, which
# these modules do not have, so the Alp-specific no-PMIC 2.4.0 build is no
# longer required. With a third-party PMIC the firmware keeps the NPU core
# at the fixed voltage the board sets (0.75 V from the DA9292).
# Bump PREFERRED_VERSION here ONLY together with a firmware bump --
# never independently, or dxrt-cli -s will report a runtime/firmware
# mismatch on-target.
PREFERRED_VERSION_dx-driver = "2.7.1"
PREFERRED_VERSION_dx-rt = "3.5.1"
