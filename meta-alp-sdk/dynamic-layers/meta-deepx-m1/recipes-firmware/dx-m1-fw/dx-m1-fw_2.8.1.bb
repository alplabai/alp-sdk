# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Alp Lab AB
#
# DEEPX DX-M1 application firmware for the M.2 (LPDDR5) board type, from
# DEEPX's public dx_fw repository (Apache-2.0), plus a boot-time updater.
#
# E1M-V2M modules have no PMIC on the DX-M1's I2C bus. Firmware 2.7.3 and
# later runs without one, and dx-rt 3.5.1 (pinned in e1m-v2m-deepx.inc)
# refuses firmware older than 2.7.6. Units provisioned before this pin
# carry the Alp-specific 2.4.0 build on the DX-M1's NAND, so the image
# brings the matching firmware with it: dxm1-fw-update.service runs once
# per boot before dxrt.service and, when the DX-M1 reports an older
# version than the image's fw.bin, writes it with `dxrt-cli -u`.
#
# Bump this recipe together with PREFERRED_VERSION_dx-rt /
# PREFERRED_VERSION_dx-driver, never on its own.
SUMMARY = "DEEPX DX-M1 firmware (M.2) and its boot-time updater"
HOMEPAGE = "https://github.com/DEEPX-AI/dx_fw"
LICENSE = "Apache-2.0"
LIC_FILES_CHKSUM = "file://${WORKDIR}/dx-fw-${PV}-LICENSE;md5=86d3f3a95c324c9479bd8986968f4327"

# The dx_fw git history carries every firmware build (~90 MB), so fetch
# the two files at the release tag instead of cloning.
DX_FW_TAG = "v${PV}"
SRC_URI = " \
    https://raw.githubusercontent.com/DEEPX-AI/dx_fw/${DX_FW_TAG}/m1/${PV}/mdot2/fw.bin;downloadfilename=dx-m1-fw-${PV}-mdot2.bin;name=fw \
    https://raw.githubusercontent.com/DEEPX-AI/dx_fw/${DX_FW_TAG}/LICENSE;downloadfilename=dx-fw-${PV}-LICENSE;name=license \
    file://dxm1-fw-update \
    file://dxm1-fw-update.service \
"
SRC_URI[fw.sha256sum] = "dd31bdacb5403c6c91207f06460d57eb5d5dd2665083aef8d6888844b1c60963"
SRC_URI[license.sha256sum] = "c71d239df91726fc519c6eb72d318ec65820627232b2f796219e87dcf35d0ab4"

S = "${WORKDIR}"

inherit allarch systemd

do_configure[noexec] = "1"
do_compile[noexec] = "1"

do_install() {
    install -d ${D}${nonarch_base_libdir}/firmware/deepx/dx-m1/mdot2
    install -m 0644 ${WORKDIR}/dx-m1-fw-${PV}-mdot2.bin \
        ${D}${nonarch_base_libdir}/firmware/deepx/dx-m1/mdot2/fw.bin
    install -d ${D}${libexecdir}/alp
    install -m 0755 ${WORKDIR}/dxm1-fw-update ${D}${libexecdir}/alp/dxm1-fw-update
    install -d ${D}${systemd_system_unitdir}
    install -m 0644 ${WORKDIR}/dxm1-fw-update.service ${D}${systemd_system_unitdir}/
}

SYSTEMD_SERVICE:${PN} = "dxm1-fw-update.service"
SYSTEMD_AUTO_ENABLE:${PN} = "enable"

FILES:${PN} = " \
    ${nonarch_base_libdir}/firmware/deepx \
    ${libexecdir}/alp/dxm1-fw-update \
    ${systemd_system_unitdir}/dxm1-fw-update.service \
"
RDEPENDS:${PN} = "dx-rt-cli"
