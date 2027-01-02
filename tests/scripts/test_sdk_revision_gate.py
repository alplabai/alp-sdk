# SPDX-License-Identifier: Apache-2.0
"""
`alp_orchestrate.sdk_compat` -- the hw_rev <-> SDK-version gate that
`metadata/sdk_version.yaml` has always documented and nothing implemented
(#1019).

The file claimed `scripts/alp_project.py` "refuses to emit when the
requested hw_rev is outside [min_sdk_version, max_sdk_version]" and that
`scripts/validate_board_yaml.py` runs "the same check, exit code 3 on
mismatch".  A grep for `min_sdk_version` across `scripts/` returned
nothing, so an upgraded SDK emitted normally for a revision it no longer
supported.

These tests pin BOTH halves: the comparison itself (pure, no metadata
tree) and the refusal reaching a caller through the loader.  The
end-to-end cases mutate a COPY of `metadata/` rather than the real tree --
every range shipped today is open-ended on the high side, so nothing in
tree can exercise the upper bound without one.

Run locally:

    python -m pytest tests/scripts/test_sdk_revision_gate.py -v
"""

from __future__ import annotations

import shutil
import sys
from pathlib import Path

import pytest
import yaml

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "scripts"))

from alp_orchestrate import (  # noqa: E402
    SdkRevisionUnsupported,
    load_board_yaml,
)
from alp_orchestrate import sdk_compat as sc  # noqa: E402

# A real example that names a SoM hw_rev, so the family table is consulted.
EXAMPLE = REPO / "examples" / "peripheral-io" / "gpio-button-led" / "board.yaml"


# --------------------------------------------------------------------------
# The comparison itself
# --------------------------------------------------------------------------

@pytest.mark.parametrize("sdk,lo,hi", [
    ("0.13.0", "0.3.0", None),      # every range in tree today
    ("0.13.0", None, None),         # `status: reserved` revs declare neither
    ("0.3.0", "0.3.0", None),       # lower bound is INCLUSIVE
    ("0.5.0", "0.3.0", "0.5.0"),    # upper bound is INCLUSIVE
    ("0.13.0", "v0.3.0", None),     # a `v` prefix parses
])
def test_versions_inside_the_declared_range_are_allowed(sdk, lo, hi):
    assert sc.incompatibility(sdk, lo, hi) is None


def test_below_the_lower_bound_refuses_and_names_both_versions():
    why = sc.incompatibility("0.2.0", "0.3.0", None)
    assert why is not None
    assert "0.3.0" in why and "0.2.0" in why


def test_above_the_upper_bound_refuses_and_names_both_versions():
    why = sc.incompatibility("0.13.0", "0.3.0", "0.5.0")
    assert why is not None
    assert "0.5.0" in why and "0.13.0" in why


def test_the_comparison_is_numeric_not_lexicographic():
    """`0.13.0` must read as ABOVE `0.5.0`, not below it.

    String comparison puts "0.13.0" < "0.5.0" and would have silently
    allowed the exact upgrade this gate exists to catch.
    """
    assert sc.incompatibility("0.13.0", None, "0.5.0") is not None
    assert sc.incompatibility("0.5.0", None, "0.13.0") is None


def test_an_unreadable_sdk_version_stays_quiet():
    """No version is not evidence of a mismatch.

    Mirrors `buildplan._sdk_version`, which returns None when there is no
    adjacent `metadata/` tree (a packaged wheel) rather than failing.
    """
    assert sc.incompatibility(None, "0.3.0", "0.5.0") is None


def test_a_malformed_bound_is_treated_as_absent_not_as_a_refusal():
    """A typo in metadata must not become a refused build.

    Turning malformed metadata into a hard stop would be a worse failure
    than the one this gate prevents; malformed metadata is
    `validate_metadata`'s job.
    """
    assert sc.incompatibility("0.13.0", "garbage", None) is None
    assert sc.incompatibility("0.13.0", None, "not-a-version") is None


def test_an_absent_range_is_unbounded_not_zero():
    """`reserved` revisions r2-r8 declare no range at all.

    Reading an absent bound as a bound would refuse every one of them.
    """
    assert sc.incompatibility("0.13.0", None, None) is None
    assert sc.check("0.13.0",
                    som_revision={},
                    som_label="som",
                    board_revision_entry={},
                    board_label="board") is None


def test_both_sides_are_reported_when_both_refuse():
    why = sc.check(
        "0.13.0",
        som_revision={"max_sdk_version": "0.5.0"},
        som_label="SoM E1M-AEN801 hw_rev r2",
        board_revision_entry={"min_sdk_version": "9.0.0"},
        board_label="board e1m-evk hw_rev r1",
    )
    assert why is not None
    assert "E1M-AEN801" in why and "e1m-evk" in why


# --------------------------------------------------------------------------
# The refusal reaching a caller
# --------------------------------------------------------------------------

def _metadata_copy(tmp_path: Path) -> Path:
    dest = tmp_path / "metadata"
    shutil.copytree(REPO / "metadata", dest)
    return dest


def _cap_family_revision(meta: Path, family: str, rev: str, ceiling: str) -> None:
    path = meta / "e1m_modules" / family / "hw-revisions.yaml"
    doc = yaml.safe_load(path.read_text(encoding="utf-8"))
    doc["hw_revisions"][rev]["max_sdk_version"] = ceiling
    path.write_text(yaml.safe_dump(doc, sort_keys=False), encoding="utf-8")


def test_the_shipped_tree_loads_cleanly():
    """One real example, end to end through the loader.

    `test_every_shipped_revision_range_admits_the_shipped_sdk_version`
    covers the revisions this board does not use.
    """
    project = load_board_yaml(EXAMPLE)
    assert project.sku == "E1M-AEN801"


def _revision_range_problems(meta: Path) -> tuple[int, list[str]]:
    """Compare every SoM family and carrier board `hw_revisions:` range under
    `meta` with `meta`/sdk_version.yaml.

    Returns (number of declared bounds, problems).  Uses the comparison the
    build itself uses, so a pre-release version such as `0.19.0-rc1` counts
    as `0.19.0`.  `incompatibility()` treats an unparseable bound as absent,
    so that case is reported here instead of passing unchecked.
    """
    sdk_version = sc.read_sdk_version(meta)
    if sc.parse_version(sdk_version) is None:
        return 0, [f"sdk_version.yaml: unreadable version {sdk_version!r}"]

    bounds = 0
    problems: list[str] = []
    for path in [*sorted(meta.glob("e1m_modules/*/hw-revisions.yaml")),
                 *sorted(meta.glob("boards/*.yaml"))]:
        doc = yaml.safe_load(path.read_text(encoding="utf-8")) or {}
        for rev, entry in (doc.get("hw_revisions") or {}).items():
            where = f"{path.relative_to(meta).as_posix()} {rev}"
            lo, hi = entry.get("min_sdk_version"), entry.get("max_sdk_version")
            for bound in (lo, hi):
                if bound is None:
                    continue
                bounds += 1
                if sc.parse_version(bound) is None:
                    problems.append(f"{where}: unreadable bound {bound!r}")
            why = sc.incompatibility(sdk_version, lo, hi)
            if why:
                problems.append(f"{where} {why}")
    return bounds, problems


def test_every_shipped_revision_range_admits_the_shipped_sdk_version():
    """#3246: a release must not refuse a hardware revision it ships."""
    bounds, problems = _revision_range_problems(REPO / "metadata")
    assert problems == []
    assert bounds > 0, "no hw_revisions bound found, so nothing was checked"


@pytest.mark.parametrize("sdk,lo,hi,expected", [
    ("0.19.0-rc1", '"0.3.0"', "~", None),
    ("0.19.0-rc1", '"0.19.0"', '"0.19.0"', None),
    ("0.19.0-rc1", '"0.20.0"', "~", "needs SDK >= 0.20.0"),
    ("0.19.0-rc1", "~", '"0.18.0"', "is supported up to SDK 0.18.0"),
    ("0.19.0-rc1", '"0.x"', "~", "unreadable bound '0.x'"),
    ("unknown", '"0.3.0"', "~", "unreadable version 'unknown'"),
])
@pytest.mark.parametrize("rel", ["e1m_modules/fam/hw-revisions.yaml",
                                 "boards/evk.yaml"])
def test_the_revision_range_sweep_reports_a_range_that_excludes_the_sdk(
        tmp_path, rel, sdk, lo, hi, expected):
    (tmp_path / "sdk_version.yaml").write_text(
        f"version: {sdk}\n", encoding="utf-8")
    table = tmp_path / rel
    table.parent.mkdir(parents=True)
    table.write_text(
        "hw_revisions:\n  r1:\n"
        f"    min_sdk_version: {lo}\n    max_sdk_version: {hi}\n",
        encoding="utf-8")

    _, problems = _revision_range_problems(tmp_path)
    if expected is None:
        assert problems == []
    else:
        assert len(problems) == 1, problems
        assert expected in problems[0]


def test_an_out_of_range_som_revision_refuses_through_the_loader(tmp_path):
    meta = _metadata_copy(tmp_path)
    _cap_family_revision(meta, "aen", "r2", "0.5.0")

    with pytest.raises(SdkRevisionUnsupported) as excinfo:
        load_board_yaml(EXAMPLE, metadata_root=meta)

    message = str(excinfo.value)
    assert "0.5.0" in message          # the ceiling that was exceeded
    assert "hw_rev r2" in message      # which revision
    assert "E1M-AEN801" in message     # which SoM


def test_the_refusal_is_an_orchestrator_error_subclass(tmp_path):
    """Existing `except OrchestratorError` handlers must keep catching it."""
    from alp_orchestrate import OrchestratorError

    meta = _metadata_copy(tmp_path)
    _cap_family_revision(meta, "aen", "r2", "0.5.0")

    with pytest.raises(OrchestratorError):
        load_board_yaml(EXAMPLE, metadata_root=meta)
