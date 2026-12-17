# SPDX-License-Identifier: Apache-2.0
"""Keep R2 tested: the per-revision `composed-route-table` goldens (#3155).

`scripts/check_emit_snapshots.py` pins one `hwrev-<sku>-r2` golden per AEN
SKU, resolved from a fixture board.yaml that names `som.hw_rev: r2`
explicitly.  The gate already fails when any of them drifts; these tests
pin the properties that make those goldens a revision guard rather than
just more snapshots:

* every AEN SKU on disk has an r2 case (a new SKU cannot slip past);
* each fixture pins `hw_rev: r2` itself, so moving the family
  `default_hw_rev` to r3 cannot silently re-point the goldens;
* the r1 and r2 tables differ at exactly the pads
  `metadata/e1m_modules/aen/hw-revisions.yaml` lists under r1
  `pad_route_overrides:` -- the proof that the goldens can tell two
  revisions apart.  When AEN r3 becomes buildable, its golden and an
  r2-vs-r3 test of the same shape belong here.
"""

from __future__ import annotations

import importlib.util
import json
from pathlib import Path

import pytest
import yaml

REPO = Path(__file__).resolve().parents[2]
SCRIPT = REPO / "scripts" / "check_emit_snapshots.py"
SNAP_DIR = REPO / "tests" / "fixtures" / "emit-snapshots"
AEN_REVS = REPO / "metadata" / "e1m_modules" / "aen" / "hw-revisions.yaml"


def _load_gate():
    spec = importlib.util.spec_from_file_location("check_emit_snapshots", SCRIPT)
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def _hwrev_cases() -> dict[str, str]:
    """snap id -> fixture board.yaml path, for every hwrev-* case."""
    return {c[0]: c[2] for c in _load_gate().CASES if c[0].startswith("hwrev-")}


def _golden(bid: str) -> dict:
    path = SNAP_DIR / f"hwrev-{bid}.composed-route-table.snap"
    return json.loads(path.read_text(encoding="utf-8"))


def _routes_by_pad(table: dict) -> dict[str, dict]:
    """Key rows by (e1m, board_macro): one pad can carry several board roles."""
    return {f"{r['e1m']}|{r.get('board_macro')}": r for r in table["routes"]}


def _aen_skus() -> list[str]:
    return sorted(p.stem for p in
                  (REPO / "metadata" / "e1m_modules").glob("E1M-AEN*.yaml"))


@pytest.mark.parametrize("sku", _aen_skus())
def test_every_aen_sku_has_an_r2_routing_golden(sku):
    bid = sku.removeprefix("E1M-").lower() + "-r2"
    assert f"hwrev-{bid}.composed-route-table" in _hwrev_cases(), (
        f"{sku} has no R2 routing golden: add tests/fixtures/emit-snapshots/"
        f"boards/{bid}/board.yaml and `{bid}` to _HWREV_BOARDS in "
        f"scripts/check_emit_snapshots.py, then run it with --update")


@pytest.mark.parametrize("snap_id,board", sorted(_hwrev_cases().items()))
def test_fixture_pins_its_revision_explicitly(snap_id, board):
    """The rev comes from the fixture, never from `default_hw_rev`."""
    rev = snap_id.split(".")[0].rsplit("-", 1)[1]
    doc = yaml.safe_load((REPO / board).read_text(encoding="utf-8"))
    assert doc["som"].get("hw_rev") == rev, (
        f"{board} must name `som.hw_rev: {rev}` itself")
    golden = json.loads((SNAP_DIR / f"{snap_id}.snap").read_text(encoding="utf-8"))
    assert golden["hw_rev"] == rev
    assert golden["som"] == doc["som"]["sku"]


def test_r1_and_r2_differ_at_exactly_the_overridden_pads():
    revs = yaml.safe_load(AEN_REVS.read_text(encoding="utf-8"))["hw_revisions"]
    overrides = {o["e1m"]: o for o in revs["r1"]["pad_route_overrides"]}
    assert overrides, "r1 declares no pad_route_overrides; nothing to contrast"

    r1 = _routes_by_pad(_golden("aen801-r1"))
    r2 = _routes_by_pad(_golden("aen801-r2"))
    assert r1.keys() == r2.keys()

    changed = {key.split("|")[0] for key in r1 if r1[key] != r2[key]}
    assert changed == set(overrides), (
        f"r1/r2 differ at {sorted(changed)}, hw-revisions.yaml overrides "
        f"{sorted(overrides)}")

    for key, row in r1.items():
        ov = overrides.get(row["e1m"])
        if ov is None:
            continue
        assert row["dispatch"] == ov["dispatch"]
        assert row.get("dispatch_pin") == ov.get("dispatch_pin")
        assert (r2[key]["dispatch"], r2[key].get("dispatch_pin")) != (
            ov["dispatch"], ov.get("dispatch_pin"))


def test_r2_routing_is_identical_across_aen_skus():
    """All AEN SKUs share one module PCB (hw-revisions.yaml), so their R2
    route tables must agree row for row; a one-SKU `pad_routes:` edit that
    the per-SKU golden was refreshed to accept still fails here."""
    tables = {sku: _golden(sku.removeprefix("E1M-").lower() + "-r2")["routes"]
              for sku in _aen_skus()}
    reference_sku, reference = next(iter(tables.items()))
    for sku, routes in tables.items():
        assert routes == reference, (
            f"{sku} R2 routing differs from {reference_sku}")
