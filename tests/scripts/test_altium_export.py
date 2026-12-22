# SPDX-License-Identifier: Apache-2.0
"""Run tools/altium/export_e1m_pinmap.pas on made-up projects (alp-sdk#3239).

The script needs Altium Designer, so it is compiled here with Free Pascal
against the stand-in API in tests/fixtures/altium/harness.pas. That covers the
script's own logic; it does not prove the real DM_* names or unique-id format.
"""

from __future__ import annotations

import csv
import shutil
import subprocess
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]

pytestmark = pytest.mark.skipif(shutil.which("fpc") is None, reason="Free Pascal (fpc) not installed")

# Two instances of one sheet share the part id PARTREPT; R1 was replaced, so
# variant "Release" still holds the Not Fitted entry of the old part.
PROJECT = [
    ("PART", "R1", "10k", r"\PARTNEW1", "1,10", '0.413" Dia'),
    ("PART", "R2", "10k", r"\PARTNFIT", "1", "x"),
    ("PART", "C1_A", "1u", r"\SHEET00A\PARTREPT", "1", "x"),
    ("PART", "C1_B", "1u", r"\SHEET00B\PARTREPT", "1", "x"),
    ("PART", "TP1", "tp", "", "1", "x"),
    ("VARIANT", "First"),
    ("VARIANT", "Release"),
    ("VAR", "R1", "1", r"\PARTOLD1"),
    ("VAR", "R?", "1", r"\PARTNFIT"),
    ("VAR", "C1_B", "1", r"\SHEET00B\PARTREPT"),
    ("VAR", "R1", "2", r"\PARTNEW1"),
    ("CURRENT", "Release"),
]


@pytest.fixture(scope="module")
def harness(tmp_path_factory: pytest.TempPathFactory) -> Path:
    out = tmp_path_factory.mktemp("altium")
    exe = out / "harness"
    build = subprocess.run(
        ["fpc", f"-Fi{REPO / 'tools/altium'}", f"-FU{out}", f"-o{exe}",
         str(REPO / "tests/fixtures/altium/harness.pas")],
        capture_output=True, text=True, encoding="utf-8", timeout=120,
    )
    assert build.returncode == 0, build.stdout + build.stderr
    return exe


def _export(harness: Path, tmp_path: Path, rows: list[tuple[str, ...]], variant: str) -> str:
    scenario = tmp_path / "project.txt"
    scenario.write_text("".join("\t".join(r) + "\n" for r in rows), encoding="utf-8")
    run = subprocess.run([str(harness), str(scenario), str(tmp_path / "board"), variant],
                         capture_output=True, text=True, encoding="utf-8", timeout=30)
    assert run.returncode == 0, run.stdout + run.stderr
    return run.stdout


def _rows(tmp_path: Path, name: str) -> list[dict[str, str]]:
    with (tmp_path / f"board_{name}.csv").open(newline="", encoding="utf-8") as f:
        return list(csv.DictReader(f, strict=True))


def _dnp(tmp_path: Path) -> set[str]:
    return {r["Designator"] for r in _rows(tmp_path, "components") if r["DNP"] == "1"}


def test_dnp_follows_the_unique_id(harness: Path, tmp_path: Path) -> None:
    """Replaced R1 is fitted, re-annotated R2 is DNP, and only sheet B's C1 is."""
    message = _export(harness, tmp_path, PROJECT, "Release")
    assert _dnp(tmp_path) == {"R2", "C1_B"}
    assert "1 Not Fitted entries match no part" in message
    assert "WARNING" not in message
    stale = {"Variant": "Release", "Designator": "R1", "Kind": "1", "UniqueId": r"\PARTOLD1"}
    assert stale in _rows(tmp_path, "variants")
    assert len(_rows(tmp_path, "variants")) == 4


def test_current_variant_is_the_default(harness: Path, tmp_path: Path) -> None:
    assert "(variant: Release)" in _export(harness, tmp_path, PROJECT, "@default")


def test_first_variant_is_the_default_without_a_current_one(harness: Path, tmp_path: Path) -> None:
    assert "(variant: First)" in _export(harness, tmp_path, PROJECT[:-1], "@default")


def test_unknown_variant_writes_nothing(harness: Path, tmp_path: Path) -> None:
    assert "nothing exported" in _export(harness, tmp_path, PROJECT, "Relaese")
    assert not list(tmp_path.glob("*.csv"))


def test_base_design_is_all_fitted(harness: Path, tmp_path: Path) -> None:
    _export(harness, tmp_path, PROJECT, "")
    assert _dnp(tmp_path) == set()


def test_ids_without_a_sheet_path_warn(harness: Path, tmp_path: Path) -> None:
    """With no path the two C1 instances cannot be told apart, so say so."""
    rows = [(*r[:3], "PARTREPT", *r[4:]) if r[1].startswith("C1_") and r[0] == "PART" else r
            for r in PROJECT]
    message = _export(harness, tmp_path, rows, "Release")
    assert _dnp(tmp_path) == {"R2", "C1_A", "C1_B"}
    assert "WARNING: 1 Not Fitted entries match several parts" in message


def test_blank_id_matches_nothing(harness: Path, tmp_path: Path) -> None:
    rows = [*PROJECT[:-1], ("VAR", "X1", "1", ""), PROJECT[-1]]
    _export(harness, tmp_path, rows, "Release")
    assert "TP1" not in _dnp(tmp_path)


def test_quotes_and_commas_survive_csv(harness: Path, tmp_path: Path) -> None:
    _export(harness, tmp_path, PROJECT, "Release")
    r1 = _rows(tmp_path, "components")[0]
    assert r1["Parameters"] == 'Value=0.413" Dia | '
    assert r1["UniqueId"] == r"\PARTNEW1"
    assert _rows(tmp_path, "pinmap")[0]["PinNumber"] == "1,10"


def test_pinmap_quotes_designator_and_pin_only_when_needed(harness: Path, tmp_path: Path) -> None:
    """The pin map is searched with `grep ',U46,'`, so plain values stay bare."""
    _export(harness, tmp_path, PROJECT, "Release")
    lines = (tmp_path / "board_pinmap.csv").read_text(encoding="utf-8").splitlines()
    assert lines[1:3] == ['"NET",R1,"1,10","PIN"', '"NET",R2,1,"PIN"']
