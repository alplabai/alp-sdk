# SPDX-License-Identifier: Apache-2.0
"""Tests for scripts/aen_a32/gen_atoc.py (#1972): hardware gate + slot guard."""
from __future__ import annotations

import json
import subprocess
import sys
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
SCRIPT = REPO / "scripts" / "aen_a32" / "gen_atoc.py"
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
    assert r.returncode == 2 and "R17/R18" in r.stderr
    assert not (images / "o.json").exists()


def test_refuses_unknown_hw(images):
    assert _run(images, "--hw", "aen801").returncode == 2


@pytest.mark.parametrize("hw", ["aen803-r17r18", "aen803-r3"])
def test_proven_map(images, hw):
    assert _run(images, "--hw", hw).returncode == 0
    cfg = json.loads((images / "o.json").read_text(encoding="utf-8"))
    assert cfg["BOOTLOAD"]["mramAddress"] == "0x80002000"
    assert cfg["BOOTLOAD"]["flags"] == ["boot"]
    assert cfg["A32_APP"]["mramAddress"] == "0x80020000"
    assert cfg["A32_ROOT"]["mramAddress"] == "0x80380000"


def test_oversized_kernel_rejected(images):
    (images / "xipImage.bin").write_bytes(b"\0" * 0x360001)
    r = _run(images, "--hw", "aen803-r3")
    assert r.returncode != 0 and "overruns" in r.stderr
