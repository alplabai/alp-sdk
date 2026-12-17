# SPDX-License-Identifier: Apache-2.0
"""Tests for scripts/aen_a32/gen_atoc.py (#1972): hardware gate + slot guard."""
from __future__ import annotations

import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
SCRIPT = REPO / "scripts" / "aen_a32" / "gen_atoc.py"
BUILD = REPO / "scripts" / "aen_a32" / "build.sh"
PINS = REPO / "firmware" / "aen-a32-linux" / "pins.env"
IMAGES = ("bl32-hr.bin", "aen-evk-hr-dtb.bin", "xipImage.bin", "aen-rootfs.bin")


def _run(tmp_path: Path, *extra: str) -> subprocess.CompletedProcess:
    return subprocess.run(
        [sys.executable, str(SCRIPT), "--images", str(tmp_path),
         "--out", str(tmp_path / "o.json"), *extra],
        capture_output=True, encoding="utf-8", check=False)


@pytest.fixture()
def images(tmp_path):
    for n in IMAGES:
        (tmp_path / n).write_bytes(b"\0" * 1024)
    return tmp_path


def test_refuses_without_hw(images):
    r = _run(images)
    assert r.returncode == 2 and "clock-pair" in r.stderr
    assert not (images / "o.json").exists()


def test_refuses_unknown_hw(images):
    assert _run(images, "--hw", "aen801").returncode == 2


@pytest.mark.parametrize("hw", ["aen803-r2-ckfix", "aen803-r3"])
def test_proven_map(images, hw):
    assert _run(images, "--hw", hw).returncode == 0
    cfg = json.loads((images / "o.json").read_text(encoding="utf-8"))
    assert cfg["BOOTLOAD"]["flags"] == ["boot"]
    # pins.env is the single source of the map; the JSON must carry it.
    pins = _pins()
    for name, key in (("BOOTLOAD", "MRAM_BL32"), ("A32_DTB", "MRAM_DTB"),
                      ("A32_APP", "MRAM_XIPIMAGE"), ("A32_ROOT", "MRAM_ROOTFS")):
        assert int(cfg[name]["mramAddress"], 0) == pins[key], name


def _pins() -> dict:
    out = {}
    for line in PINS.read_text(encoding="utf-8").splitlines():
        if line and not line.startswith("#") and "=" in line:
            k, _, v = line.partition("=")
            out[k] = int(v, 0) if re.fullmatch(r"0[xX][0-9a-fA-F]+|[0-9]+", v) else v
    return out


def test_pins_match_proven_map():
    """The proven 2026-12-15 MRAM map; a deliberate map change edits both."""
    p = _pins()
    assert (p["MRAM_BL32"], p["MRAM_DTB"], p["MRAM_XIPIMAGE"], p["MRAM_ROOTFS"]) == (
        0x80002000, 0x80010000, 0x80020000, 0x80380000)


def test_build_sh_uses_pins_not_literals():
    text = BUILD.read_text(encoding="utf-8")
    for key in ("MRAM_BL32", "MRAM_DTB", "MRAM_XIPIMAGE", "MRAM_ROOTFS"):
        assert key in text, key
    assert "0x80002000" not in text and "0x80380000" not in text


# build.sh is a Linux host script; on Windows "bash" may resolve to the
# WSL launcher, which does not see this checkout's paths.
@pytest.mark.skipif(shutil.which("bash") is None or sys.platform == "win32",
                    reason="needs a POSIX bash")
def test_build_sh_refuses_without_hw_gate():
    env = {k: v for k, v in os.environ.items() if k != "ALP_AEN_A32_HW"}
    r = subprocess.run(["bash", str(BUILD), "atoc"], capture_output=True,
                       encoding="utf-8", env=env, check=False)
    assert r.returncode != 0 and "ALP_AEN_A32_HW" in r.stderr


def test_oversized_kernel_rejected(images):
    (images / "xipImage.bin").write_bytes(b"\0" * 0x360001)
    r = _run(images, "--hw", "aen803-r3")
    assert r.returncode != 0 and "overruns" in r.stderr
