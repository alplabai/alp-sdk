# SPDX-License-Identifier: Apache-2.0
"""
Per-revision `board_datecode` (#3155 item 4).

E1M-AEN R3 is a different PCB (board 2641-R3) from R2 (2626-R2), so one
family-wide datecode cannot name both.  A `hw_revisions.<rN>` entry may now
carry its own `board_datecode:`, which wins over the family value for that
revision only.  `scripts/board_designator.py` is the one resolver: the
EEPROM programmers and the build-side emitters
(`CONFIG_ALP_SDK_SOM_HW_REV`, `ALP_HW_BUILD_SOM_HW_REV`) all go through it.

Run locally:

    python -m pytest tests/scripts/test_hw_rev_datecode.py -v
"""

from __future__ import annotations

import json
import os
import re
import shutil
import subprocess
import sys
import textwrap
from pathlib import Path

import jsonschema
import pytest

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "scripts"))

import board_designator as bd  # noqa: E402
from alp_orchestrate import load_board_yaml, sdk_compat  # noqa: E402
from alp_orchestrate.buildplan import _slice_hw_info_h  # noqa: E402
from alp_orchestrate.kconfig import _slice_alp_conf  # noqa: E402

SCHEMA = json.loads(
    (REPO / "metadata" / "schemas" / "hw-revisions-v1.schema.json")
    .read_text(encoding="utf-8"))

# A family table where r3 is a different PCB: its own datecode overrides the
# family one.  r10 exists only to push the composed string past 7 chars.
TABLE = {
    "family": "aen",
    "display_name": "E1M-AEN (Alif Ensemble)",
    "board_datecode": "2626",
    "hw_revisions": {
        "r2": {"status": "production"},
        "r3": {"status": "preview", "board_datecode": "2641"},
        "r10": {"status": "preview", "board_datecode": "2641"},
    },
}


# --------------------------------------------------------------------------
# The resolver
# --------------------------------------------------------------------------

def test_per_revision_datecode_wins_over_the_family_value():
    assert bd.board_datecode(TABLE, "r3") == "2641"
    assert bd.board_designator(TABLE, "r3") == "2641-r3"


def test_a_revision_without_its_own_datecode_falls_back_to_the_family():
    assert bd.board_datecode(TABLE, "r2") == "2626"
    assert bd.board_designator(TABLE, "r2") == "2626-r2"


def test_no_datecode_anywhere_leaves_the_bare_key():
    table = {"hw_revisions": {"r1": {"status": "production"}}}
    assert bd.board_datecode(table, "r1") is None
    assert bd.board_designator(table, "r1") == "r1"
    assert bd.board_designator(None, "r1") == "r1"
    assert bd.board_designator(TABLE, None) is None


def test_sdk_compat_reexports_the_same_resolver():
    """One helper, not copies: the build side and the EEPROM side must not
    be able to drift."""
    assert sdk_compat.board_datecode is bd.board_datecode
    assert sdk_compat.board_designator is bd.board_designator


# --------------------------------------------------------------------------
# The schema
# --------------------------------------------------------------------------

def test_schema_accepts_a_per_revision_datecode():
    jsonschema.validate(TABLE, SCHEMA)


@pytest.mark.parametrize("bad", ["26411", "264", "26a1", 2641, ""])
def test_schema_rejects_a_malformed_per_revision_datecode(bad):
    table = json.loads(json.dumps(TABLE))
    table["hw_revisions"]["r3"]["board_datecode"] = bad
    with pytest.raises(jsonschema.ValidationError):
        jsonschema.validate(table, SCHEMA)


# --------------------------------------------------------------------------
# The EEPROM programmers and the build side agree on an override
# --------------------------------------------------------------------------

def _metadata_with_r3_override(tmp_path: Path) -> Path:
    """A copy of the real metadata tree with aen r3 made buildable and
    given its own datecode (no in-tree revision carries one yet)."""
    root = tmp_path / "metadata"
    shutil.copytree(REPO / "metadata", root)
    revs = root / "e1m_modules" / "aen" / "hw-revisions.yaml"
    text = revs.read_text(encoding="utf-8")
    reserved_r3 = ("  r3:\n    min_sdk_version: ~\n    max_sdk_version: ~\n"
                   "    status: reserved\n")
    assert reserved_r3 in text
    text = text.replace(
        reserved_r3,
        "  r3:\n    min_sdk_version: ~\n    max_sdk_version: ~\n"
        "    status: preview\n    board_datecode: \"2641\"\n"
        "  r10:\n    status: preview\n    board_datecode: \"2641\"\n")
    revs.write_text(text, encoding="utf-8")
    return root


def _program(tool: str, board: Path, out: Path, meta: Path):
    return subprocess.run(
        [sys.executable, str(REPO / "scripts" / tool),
         "--board-yaml", str(board), "--serial", "2026W36-0001",
         "--mfg-date", "2026-09-04", "--output", str(out),
         "--metadata-root", str(meta)],
        capture_output=True, text=True, encoding="utf-8",
        env={**os.environ, "PYTHONIOENCODING": "utf-8"}, check=False)


def _board(tmp_path: Path, hw_rev: str) -> Path:
    path = tmp_path / f"board-{hw_rev}.yaml"
    path.write_text(textwrap.dedent(f"""\
        som:
          sku: E1M-AEN801
          hw_rev: {hw_rev}
        preset: e1m-evk
        cores:
          m55_hp:
            app: .
        """), encoding="utf-8")
    return path


def test_override_reaches_eeprom_and_build_side_identically(tmp_path):
    meta = _metadata_with_r3_override(tmp_path)
    board = _board(tmp_path, "r3")

    rv = _program("program_eeprom.py", board, tmp_path / "m.bin", meta)
    assert rv.returncode == 0, rv.stderr
    # hw_rev sits at offset 48, width 8.
    manifest = (tmp_path / "m.bin").read_bytes()[48:56].split(b"\0", 1)[0]
    assert manifest == b"2641-r3"

    rv = _program("program_eeprom_secure_page.py", board, tmp_path / "s.bin", meta)
    assert rv.returncode == 0, rv.stderr
    mirror = (tmp_path / "s.bin").read_bytes()[0x15:0x15 + 12].split(b"\0", 1)[0]
    assert mirror == b"2641-r3"

    project = load_board_yaml(board, metadata_root=meta)
    slice_ = project.cores["m55_hp"]
    assert 'CONFIG_ALP_SDK_SOM_HW_REV="2641-r3"' in _slice_alp_conf(project, slice_)
    assert re.search(r'ALP_HW_BUILD_SOM_HW_REV\s+"2641-r3"',
                     _slice_hw_info_h(project, slice_))


def test_a_revision_without_an_override_still_composes_the_family_datecode(tmp_path):
    meta = _metadata_with_r3_override(tmp_path)
    rv = _program("program_eeprom.py", _board(tmp_path, "r2"),
                  tmp_path / "m.bin", meta)
    assert rv.returncode == 0, rv.stderr
    assert (tmp_path / "m.bin").read_bytes()[48:56].split(b"\0", 1)[0] == b"2626-r2"


def test_an_override_that_overflows_the_7_char_field_is_refused(tmp_path):
    """`2641-r10` is 8 characters; the manifest's hw_rev field holds 7 plus
    its NUL.  An override must not slip past the budget."""
    meta = _metadata_with_r3_override(tmp_path)
    out = tmp_path / "m.bin"
    rv = _program("program_eeprom.py", _board(tmp_path, "r10"), out, meta)
    assert rv.returncode != 0
    assert "2641-r10" in rv.stderr
    assert "7-byte budget" in rv.stderr
    assert not out.exists()


def _in_tree_buildable_revisions():
    import yaml
    for revs in sorted((REPO / "metadata" / "e1m_modules").glob("*/hw-revisions.yaml")):
        table = yaml.safe_load(revs.read_text(encoding="utf-8"))
        for key in table["hw_revisions"]:
            if sdk_compat.revision_buildable(table, key) is True:
                yield pytest.param(table, key, id=f"{table['family']}-{key}")


@pytest.mark.parametrize("table,key", list(_in_tree_buildable_revisions()))
def test_every_in_tree_buildable_revision_without_override_uses_the_family_datecode(table, key):
    entry = table["hw_revisions"][key]
    if "board_datecode" in entry:
        pytest.skip(f"{key} declares its own board_datecode")
    assert bd.board_designator(table, key) == f"{table['board_datecode']}-{key}"


# The composed strings already provisioned into shipped modules' EEPROMs.
# Pinned as literals: a change here re-identifies every unit in the field.
_SHIPPED_DESIGNATORS = {
    ("aen", "r1"): "2626-r1",
    ("aen", "r2"): "2626-r2",
    ("v2n", "r1"): "2625-r1",
    ("v2n", "r2"): "2625-r2",
    ("v2n-m1", "r1"): "2625-r1",
    ("v2n-m1", "r2"): "2625-r2",
}


@pytest.mark.parametrize("family,key", sorted(_SHIPPED_DESIGNATORS))
def test_shipped_revisions_compose_their_provisioned_designator(family, key):
    import yaml
    revs = REPO / "metadata" / "e1m_modules" / family / "hw-revisions.yaml"
    table = yaml.safe_load(revs.read_text(encoding="utf-8"))
    assert bd.board_designator(table, key) == _SHIPPED_DESIGNATORS[(family, key)]


def test_every_in_tree_family_table_still_validates():
    import yaml
    tables = sorted((REPO / "metadata" / "e1m_modules").glob("*/hw-revisions.yaml"))
    assert tables
    for revs in tables:
        jsonschema.validate(yaml.safe_load(revs.read_text(encoding="utf-8")), SCHEMA)
