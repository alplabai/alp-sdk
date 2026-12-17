# SPDX-License-Identifier: Apache-2.0
"""
The omitted-`som.hw_rev` warning (#3155 item 2).

When board.yaml names no `som.hw_rev:` and the SoM family has more than one
buildable revision, the loader prints a warning to stderr naming the
revision the build resolved to and the buildable ones.  It is a warning
only: the build proceeds with exactly the output it had before.

Run locally:

    python -m pytest tests/scripts/test_hw_rev_default_warning.py -v
"""

from __future__ import annotations

import shutil
import sys
import textwrap
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "scripts"))

from alp_orchestrate import load_board_yaml  # noqa: E402
from alp_orchestrate import loader as _loader  # noqa: E402
from alp_orchestrate.kconfig import _slice_alp_conf  # noqa: E402


@pytest.fixture(autouse=True)
def _fresh_dedupe(monkeypatch):
    """The warning prints once per process; give each test its own."""
    monkeypatch.setattr(_loader, "_HW_REV_DEFAULT_WARNED", set())


def _board(tmp_path: Path, hw_rev: str | None, name: str = "board.yaml") -> Path:
    rev = f"\n  hw_rev: {hw_rev}" if hw_rev else ""
    path = tmp_path / name
    path.write_text(textwrap.dedent("""\
        som:
          sku: E1M-AEN801{rev}
        preset: e1m-evk
        cores:
          m55_hp:
            app: .
        """).format(rev=rev), encoding="utf-8")
    return path


def test_warns_when_hw_rev_is_omitted_and_several_revisions_build(tmp_path, capsys):
    load_board_yaml(_board(tmp_path, None))
    out, err = capsys.readouterr()
    assert out == ""
    assert err.startswith("alp-sdk: WARNING: ")
    assert "does not set som.hw_rev" in err
    assert "E1M-AEN801's default hardware revision 'r2'" in err
    assert "(r1, r2)" in err
    assert "`hw_rev: r2`" in err


def test_silent_when_hw_rev_is_given(tmp_path, capsys):
    load_board_yaml(_board(tmp_path, "r2"))
    load_board_yaml(_board(tmp_path, "r1", "board-r1.yaml"))
    assert capsys.readouterr() == ("", "")


def test_silent_when_only_one_revision_is_buildable(tmp_path, capsys):
    meta = tmp_path / "metadata"
    shutil.copytree(REPO / "metadata", meta)
    revs = meta / "e1m_modules" / "aen" / "hw-revisions.yaml"
    text = revs.read_text(encoding="utf-8")
    r1_production = ("  r1:\n    min_sdk_version: \"0.3.0\"\n"
                     "    max_sdk_version: ~\n    status: production\n")
    assert r1_production in text
    revs.write_text(text.replace(r1_production, r1_production.replace(
        "status: production", "status: reserved")), encoding="utf-8")

    project = load_board_yaml(_board(tmp_path, None), metadata_root=meta)
    assert project.hw_rev == "r2"
    assert capsys.readouterr() == ("", "")


def test_the_warning_changes_nothing_about_the_build(tmp_path, capsys):
    omitted = load_board_yaml(_board(tmp_path, None))
    explicit = load_board_yaml(_board(tmp_path, "r2", "board-r2.yaml"))
    assert omitted.hw_rev == explicit.hw_rev == "r2"
    assert (_slice_alp_conf(omitted, omitted.cores["m55_hp"])
            == _slice_alp_conf(explicit, explicit.cores["m55_hp"]))
    capsys.readouterr()


def test_the_warning_prints_once_per_process(tmp_path, capsys):
    board = _board(tmp_path, None)
    load_board_yaml(board)
    load_board_yaml(board)
    assert capsys.readouterr().err.count("WARNING") == 1
