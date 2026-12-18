FILESEXTRAPATHS:prepend := "${THISDIR}/linux-renesas:"

# The DRP-AI driver fixes (register-ioctl capability check, s2idle resume) no
# longer live here: since DRP-AI driver V1.50 the driver is the out-of-tree
# kernel-module-drpai, patched by
# dynamic-layers/rz-drpai/recipes-kernel/kernel-module-drpai/.
#
# 0034 (s2idle resume, #3078): drp_resume_noirq() re-initialised a DRP block
# that was never opened, so its CPG was still off and the first register write
# raised an asynchronous SError that panicked the resume.  drivers/drp/ comes
# from meta-rz-codecs or meta-rz-opencva; the patch goes in only with the layer
# that adds its driver.  This bbappend is evaluated BEFORE the vendor layer's
# own linux-renesas bbappends, so a plain SRC_URI:append would resolve ahead of
# the driver patches; the anonymous python runs at parse finalisation, after
# every bbappend, so the patch is appended last.
python () {
    collections = (d.getVar('BBFILE_COLLECTIONS') or '').split()
    if 'meta-rz-codecs' in collections or 'rz-opencva' in collections:
        d.appendVar('SRC_URI', ' file://0034-drp-re-initialise-on-resume-only-when-the-hardware-w.patch')
}
