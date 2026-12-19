"""Text-level pins for the DRP-AI access-control / DRP1 Yocto wiring."""

from pathlib import Path

L = Path(__file__).resolve().parents[2] / "meta-alp-sdk"


def _t(rel: str) -> str:
    return (L / rel).read_text(encoding="utf-8")


def test_drpai_driver_patches_ride_the_module_bbappend_in_a_dynamic_layer():
    # DRP-AI driver V1.50 is the out-of-tree kernel-module-drpai, so the Alp fixes
    # patch the module sources (patchdir=v2h), not linux-renesas.  The bbappend is
    # loaded through BBFILES_DYNAMIC so a build without meta-rz-drpai has no
    # dangling append.
    d = "dynamic-layers/rz-drpai/recipes-kernel/kernel-module-drpai/"
    s = _t(d + "kernel-module-drpai.bbappend")
    assert "file://0018-" in s and "file://0035-" in s and "patchdir=v2h" in s
    assert (L / d / "files").is_dir()
    assert "rz-drpai:${LAYERDIR}/dynamic-layers/rz-drpai/" in _t("conf/layer.conf")
    for rel in ("recipes-kernel/linux/linux-renesas_6.1.bbappend", "recipes-kernel/linux/linux-renesas_%.bbappend"):
        assert "file://0018-" not in _t(rel) and "file://0035-" not in _t(rel)


def test_drp1_stub_or_real_switch():
    s = _t("recipes-kernel/linux/linux-renesas_%.bbappend")
    assert 'if [ "${ALP_DRP1_DT_ENABLE}" = "1" ]' in s
    assert "rz-opencva" in s and "meta-rz-codecs" in s


def test_udev_package_rides_packageconfig_drpai():
    s = _t("recipes-core/alp-sdk/alp-sdk_git.bb")
    line = next(x for x in s.splitlines() if x.startswith("PACKAGECONFIG[drpai]"))
    assert "alp-drpai-udev" in line
    assert "root drpai" in _t("recipes-bsp/alp-drpai-udev/files/alp-drpai-tmpfiles.conf")
    assert "f /run/alp/drpai.lock 0660 root drpai" in _t(
        "recipes-bsp/alp-drpai-udev/files/alp-drpai-tmpfiles.conf"
    )
    assert 'KERNEL=="rgnmm|rgnmmbuf", MODE="0660", GROUP="drpai"' in _t(
        "recipes-bsp/alp-drpai-udev/files/99-alp-drpai.rules"
    )


def test_recipe_inherits_pkgconfig():
    # gles PACKAGECONFIG detects egl/glesv2 via pkg_check_modules.
    s = _t("recipes-core/alp-sdk/alp-sdk_git.bb")
    line = next(x for x in s.splitlines() if x.startswith("inherit "))
    assert "pkgconfig" in line.split()
