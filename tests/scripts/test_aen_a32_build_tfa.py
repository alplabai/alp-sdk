# SPDX-License-Identifier: Apache-2.0
"""Tests for the `tfa` step of scripts/aen_a32/build.sh (#3289).

The real step needs the vendor TF-A tree, a cross compiler and the internal
patch. Here it runs on a tiny stand-in repository: the patches add one line
each to a log, and the Makefile writes a "BL32" of the size that a test asks for.
"""
from __future__ import annotations

import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
BUILD = REPO / "scripts" / "aen_a32" / "build.sh"
FW = REPO / "firmware" / "aen-a32-linux"
SLOT = 0xE000  # 0x80002000 (BL32) to 0x80010000 (device tree)

MAKEFILE = """\
bl32:
\tmkdir -p build/devkit_e7/debug
\thead -c $(FAKE_SIZE) /dev/zero > build/devkit_e7/debug/bl32.bin
\techo $(ALIF_PSCI_SYSTEM_RESET) > reset-switch
"""

needs_tools = pytest.mark.skipif(
    sys.platform != "linux" or not all(map(shutil.which, ("bash", "git", "make"))),
    reason="build.sh is a Linux host script; needs bash, git and make")


def _git(cwd: Path, *args: str) -> str:
    return subprocess.run(
        ["git", "-c", "user.name=t", "-c", "user.email=t@example.com",
         "-c", "commit.gpgsign=false", *args],
        cwd=cwd, check=True, capture_output=True, encoding="utf-8").stdout.strip()


@pytest.fixture()
def tree(tmp_path):
    """A checkout with build.sh, a stand-in TF-A and one patch per directory."""
    sdk, tfa = tmp_path / "sdk", tmp_path / "tfa"
    public = sdk / "firmware" / "aen-a32-linux" / "tfa"
    internal = (tmp_path / "internal" / "vendors" / "alif-ensemble" / "e1m-aen-a32"
                / "patches" / "tfa")
    for d in (public, internal, tfa, sdk / "scripts" / "aen_a32"):
        d.mkdir(parents=True)
    shutil.copy(BUILD, sdk / "scripts" / "aen_a32")

    _git(tfa, "init", "-q")
    (tfa / "Makefile").write_text(MAKEFILE, encoding="utf-8")
    _git(tfa, "add", "-A")
    _git(tfa, "commit", "-q", "-m", "base")
    base = _git(tfa, "rev-parse", "HEAD")
    for name, where in (("public", public), ("internal", internal)):
        (tfa / name).write_text(name, encoding="utf-8")
        _git(tfa, "add", "-A")
        _git(tfa, "commit", "-q", "-m", name)
        _git(tfa, "format-patch", "-q", "-1", "-o", str(where))
        _git(tfa, "reset", "-q", "--hard", base)

    pins = (FW / "pins.env").read_text(encoding="utf-8")
    pins = re.sub(r"(?m)^TFA_BASE=.*$", f"TFA_BASE={base}", pins)
    (public.parent / "pins.env").write_text(pins, encoding="utf-8")
    return tmp_path


def _build(tree: Path, size: int = 1024, **env: str) -> subprocess.CompletedProcess:
    full = {k: v for k, v in os.environ.items() if k != "ALP_A32_REBOOT"}
    full.update(ALP_AEN_A32_HW="aen803-r3", ALP_SDK_INTERNAL=str(tree / "internal"),
                TFA_SRC=str(tree / "tfa"), OUT_DIR=str(tree / "out"), JOBS="1",
                FAKE_SIZE=str(size), **env)
    full.pop("WORK_DIR", None)
    return subprocess.run(
        ["bash", str(tree / "sdk" / "scripts" / "aen_a32" / "build.sh"), "tfa"],
        env=full, capture_output=True, encoding="utf-8", check=False)


@needs_tools
def test_public_patches_are_applied_before_the_internal_ones(tree):
    r = _build(tree)
    assert r.returncode == 0, r.stderr
    log = _git(tree / "out" / "src" / "tfa", "log", "--reverse", "--format=%s")
    assert log.split() == ["base", "public", "internal"]


@needs_tools
def test_bl32_must_fit_below_the_device_tree(tree):
    assert _build(tree, SLOT).returncode == 0
    image = tree / "out" / "images" / "bl32-hr.bin"
    assert image.stat().st_size == SLOT
    image.unlink()

    r = _build(tree, SLOT + 1)
    assert r.returncode != 0 and "over the 57344-byte slot" in r.stderr
    assert not image.exists()


@needs_tools
@pytest.mark.parametrize("env,want", [({}, "1"), ({"ALP_A32_REBOOT": "1"}, "1"),
                                      ({"ALP_A32_REBOOT": "0"}, "0")])
def test_restart_switch_reaches_tfa(tree, env, want):
    assert _build(tree, **env).returncode == 0
    got = (tree / "out" / "src" / "tfa" / "reset-switch").read_text(encoding="utf-8")
    assert got.strip() == want


@needs_tools
def test_unknown_restart_switch_is_refused(tree):
    r = _build(tree, ALP_A32_REBOOT="no")
    assert r.returncode != 0 and "ALP_A32_REBOOT" in r.stderr


def test_restart_patch_only_changes_the_bsd_platform_files():
    """Other files of the vendor tree have a licence that does not let us
    publish changes to them."""
    patches = sorted((FW / "tfa").glob("*.patch"))
    assert patches
    text = "".join(p.read_text(encoding="utf-8") for p in patches)
    board = "plat/alif/board/devkit_e7/"
    assert set(re.findall(r"^diff --git a/(\S+) b/\S+$", text, re.MULTILINE)) == {
        board + "common/devkit_e7_pm.c",
        board + "common/include/platform_def.h",
        board + "platform.mk",
    }
