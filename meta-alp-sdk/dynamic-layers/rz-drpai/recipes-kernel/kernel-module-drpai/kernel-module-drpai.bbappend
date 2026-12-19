FILESEXTRAPATHS:prepend := "${THISDIR}/files:"

# DRP-AI driver V1.50 is an out-of-tree module (kernel-module-drpai, meta-rz-drpai),
# not a kernel patch as it was through AI SDK v6.30, so the two Alp fixes for
# drivers/drpai/drpai-if.c are applied to the module sources instead of
# linux-renesas.  The module recipe unpacks them under ${S}/v2h (DRPAI_DRV_DIR for
# RZ/V2N); patchdir points the patches there.  Loaded via BBFILES_DYNAMIC
# (conf/layer.conf) so a build without meta-rz-drpai does not see a dangling append.
#
# 0018 (register ioctls): the vendor driver lets any opener of /dev/drpai0
# read/write the DRP, DRP-AI and CPG register blocks (ioctls 64-69;
# WRITE_CPG_REG can gate CM33-owned clocks).  The runtime never calls them, so
# the patch demands CAP_SYS_RAWIO.  Residual risk (docs/bring-up-drpai-v2n.md):
# DMA descriptors from DRPAI_ASSIGN / DRPAI_START still reach any physical
# address.
#
# 0035 (s2idle resume, #3078): drpai_resume_noirq() re-initialised a DRP-AI block
# that was never opened, so its CPG was still off and the first register write
# raised an asynchronous SError that panicked the resume.
SRC_URI:append = " \
    file://0018-drpai-require-CAP_SYS_RAWIO-for-the-register-ioctls.patch;patchdir=v2h \
    file://0035-drpai-re-initialise-on-resume-only-when-the-hardware.patch;patchdir=v2h \
"
