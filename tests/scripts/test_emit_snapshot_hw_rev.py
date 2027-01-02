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
import os
import sys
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


@pytest.mark.parametrize("snap_id,board", sorted(
    (k, v) for k, v in _hwrev_cases().items() if k.startswith("hwrev-aen")))
def test_fixture_pins_its_revision_explicitly(snap_id, board):
    """The SoM rev comes from the fixture, never from `default_hw_rev`."""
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


# ---------------------------------------------------------------------
# Carrier revision (#3163): board.yaml top-level `hw_rev:` on e1m-evk
# ---------------------------------------------------------------------

EVK_PRESET = REPO / "metadata" / "boards" / "e1m-evk.yaml"
EVK_R3_BOARD = SNAP_DIR / "boards" / "evk-r3" / "board.yaml"
EVK_R2_BOARD = SNAP_DIR / "boards" / "aen801-r2" / "board.yaml"


def _evk_r3_changes() -> tuple[dict[str, str], set[str]]:
    """({macro: e1m} from r3 `route_overrides:`, r3 `route_removals:`)."""
    rev = yaml.safe_load(EVK_PRESET.read_text(encoding="utf-8"))["hw_revisions"]["r3"]
    overrides = {e["macro"]: e["e1m"]
                 for entries in (rev.get("route_overrides") or {}).values()
                 for e in entries}
    return overrides, set(rev.get("route_removals") or [])


def _board_rows(table: dict) -> dict[str, dict]:
    return {r["board_macro"]: r for r in table["routes"] if r.get("board_macro")}


def test_evk_r3_routes_differ_from_r2_at_exactly_the_r3_macros():
    overrides, removals = _evk_r3_changes()
    assert overrides or removals, "e1m-evk r3 declares no route changes"

    r2 = _board_rows(_golden("aen801-r2"))
    r3 = _board_rows(json.loads(
        (SNAP_DIR / "hwrev-evk-r3.composed-route-table.snap").read_text(encoding="utf-8")))

    assert set(r2) - set(r3) == removals
    assert set(r3) - set(r2) == set()
    changed = {m for m in r3 if r3[m] != r2[m]}
    assert changed == set(overrides), (
        f"r2/r3 differ at {sorted(changed)}, e1m-evk.yaml r3 overrides "
        f"{sorted(overrides)}")
    for macro, e1m in overrides.items():
        assert r3[macro]["e1m"] == e1m


def _load(path: Path):
    sys.path.insert(0, str(REPO / "scripts"))
    from alp_orchestrate import load_board_yaml
    return load_board_yaml(path)


def test_carrier_r3_build_defines_the_revision_selector(tmp_path):
    """Declaring `hw_rev: r3` is enough: the Zephyr alp.conf, the plain-CMake
    args and the Yocto local.conf all carry ALP_E1M_EVK_HW_REV_R3, the macro
    include/alp/boards/alp_e1m_evk_routes.h keys its r3 block on."""
    sys.path.insert(0, str(REPO / "scripts"))
    from alp_orchestrate.kconfig import (_slice_alp_conf, _slice_cmake_args,
                                         _slice_local_conf)
    define = "ALP_E1M_EVK_HW_REV_R3"
    header = (REPO / "include" / "alp" / "boards" / "alp_e1m_evk_routes.h")
    assert f"#ifdef {define}" in header.read_text(encoding="utf-8")

    r3 = _load(EVK_R3_BOARD)
    assert r3.board_hw_rev == "r3"
    slice_ = r3.cores["m55_hp"]
    assert f"-D{define}" in _slice_alp_conf(r3, slice_)
    assert f"-D{define}" in _slice_cmake_args(r3, slice_).splitlines()

    r2 = _load(EVK_R2_BOARD)
    assert "HW_REV_" not in _slice_cmake_args(r2, r2.cores["m55_hp"])
    assert "_HW_REV_R" not in _slice_alp_conf(r2, r2.cores["m55_hp"])

    yocto = tmp_path / "board.yaml"
    yocto.write_text(
        "som:\n  sku: E1M-AEN801\n  hw_rev: r2\npreset: e1m-evk\nhw_rev: r3\n"
        "cores:\n  a32_cluster:\n    os: yocto\n    image: alp-image-edge\n",
        encoding="utf-8")
    project = _load(yocto)
    out = _slice_local_conf(project, project.cores["a32_cluster"])
    assert f'ALP_SDK_BOARD_HW_REV_DEFINE ?= "{define}"' in out


def _evk_base_pad(macro: str) -> str:
    routes = yaml.safe_load(EVK_PRESET.read_text(encoding="utf-8"))["e1m_routes"]
    return next(e["e1m"] for entries in routes.values() for e in entries
                if e["macro"] == macro)


def _pins_board(tmp_path: Path, pin: dict) -> Path:
    board = tmp_path / "board.yaml"
    board.write_text(
        "som:\n  sku: E1M-AEN801\n  hw_rev: r2\npreset: e1m-evk\nhw_rev: r3\n"
        "cores:\n  m55_hp:\n    app: ./src\n    peripherals: []\n"
        f"pins:\n  - {{ e1m: {pin['e1m']}, macro: {pin['macro']} }}\n",
        encoding="utf-8")
    return board


def _r3_moved_pins() -> list[tuple[str, str, str]]:
    """(macro, r2 pad, r3 pad) for every r3 override that moves a pad."""
    overrides, _ = _evk_r3_changes()
    moved = [(m, _evk_base_pad(m), e1m) for m, e1m in overrides.items()
             if _evk_base_pad(m) != e1m]
    assert moved, "e1m-evk r3 moves no macro to another pad"
    return moved


@pytest.mark.parametrize("macro,r2_pad,r3_pad", _r3_moved_pins())
def test_carrier_r3_pins_follow_the_r3_routes(tmp_path, macro, r2_pad, r3_pad):
    """`pins:` is checked against the carrier revision's routes: on r3 the
    r3 pad passes and the stale r2 pad is refused."""
    sys.path.insert(0, str(REPO / "scripts"))
    from alp_orchestrate.models import OrchestratorError
    assert _load(_pins_board(tmp_path, {"e1m": r3_pad, "macro": macro})).board_hw_rev == "r3"
    with pytest.raises(OrchestratorError, match=macro):
        _load(_pins_board(tmp_path, {"e1m": r2_pad, "macro": macro}))


@pytest.mark.parametrize("macro", sorted(_evk_r3_changes()[1]))
def test_carrier_r3_pins_refuse_a_removed_macro(tmp_path, macro):
    sys.path.insert(0, str(REPO / "scripts"))
    from alp_orchestrate.models import OrchestratorError
    pad = _evk_base_pad(macro)
    # r3 drops the route, so the pad itself is no longer in the board.
    with pytest.raises(OrchestratorError,
                       match=rf"pins\[0\]\.e1m: {pad}` is not in the resolved board"):
        _load(_pins_board(tmp_path, {"e1m": pad, "macro": macro}))


# ---------------------------------------------------------------------
# Carrier revision: populated parts (#3155)
# ---------------------------------------------------------------------

EVK_R3_ABSENT = {"bmi323", "icm42670", "bmp581", "tcal9538"}


def _chip_lines(project) -> dict[str, str]:
    from alp_orchestrate.kconfig import _slice_alp_conf
    conf = _slice_alp_conf(project, project.cores["m55_hp"])
    return dict(line.split("=", 1) for line in conf.splitlines()
                if line.startswith(("CONFIG_ALP_SDK_CHIP_", "CONFIG_ALP_SDK_BLOCK_")))


def test_evk_r3_disables_exactly_the_absent_parts():
    r2, r3 = _load(EVK_R2_BOARD), _load(EVK_R3_BOARD)
    before, after = _chip_lines(r2), _chip_lines(r3)
    assert before.keys() == after.keys()
    changed = {k for k in before if before[k] != after[k]}
    assert changed == {f"CONFIG_ALP_SDK_CHIP_{c.upper()}" for c in EVK_R3_ABSENT}
    assert all((before[k], after[k]) == ("y", "n") for k in changed)


def test_evk_r3_bom_drops_exactly_the_absent_parts():
    """The carrier-netlist path resolves the board through the other loader."""
    sys.path.insert(0, str(REPO / "scripts"))
    from alp_project_emit.bom_netlist import _carrier_bom_rows
    from alp_project_loader import _resolve_inline_or_preset_board

    def parts(hw_rev):
        board = _resolve_inline_or_preset_board(
            {"preset": "e1m-evk", "hw_rev": hw_rev}, REPO / "metadata")
        return {r["item_id"] for r in _carrier_bom_rows(board, REPO / "metadata")}

    assert parts("r2") - parts("r3") == EVK_R3_ABSENT
    assert parts("r3") < parts("r2")
    assert parts(None) == parts("r2")


def test_project_chips_turns_an_absent_r3_part_back_on(tmp_path):
    board = tmp_path / "board.yaml"
    board.write_text(EVK_R3_BOARD.read_text(encoding="utf-8")
                     + "\nchips: [bmi323]\n", encoding="utf-8")
    lines = _chip_lines(_load(board))
    assert lines["CONFIG_ALP_SDK_CHIP_BMI323"] == "y"
    assert lines["CONFIG_ALP_SDK_CHIP_BMP581"] == "n"


def test_board_at_revision_leaves_the_preset_unchanged():
    sys.path.insert(0, str(REPO / "scripts"))
    from alp_orchestrate.sdk_compat import board_at_revision
    preset = yaml.safe_load(EVK_PRESET.read_text(encoding="utf-8"))
    r3 = board_at_revision(preset, "r3")
    assert r3["populated"]["bmi323"] is False
    assert preset == yaml.safe_load(EVK_PRESET.read_text(encoding="utf-8"))
    # No override, no revision and an unknown one (refused elsewhere): as is.
    for rev in ("r2", None, "r9"):
        assert board_at_revision(preset, rev) is preset


def _metadata_with_r3_override(tmp_path: Path, override: str) -> Path:
    import shutil
    root = tmp_path / "metadata"
    shutil.copytree(REPO / "metadata", root)
    preset = root / "boards" / "e1m-evk.yaml"
    text = preset.read_text(encoding="utf-8")
    assert text.count("    populated_overrides:\n") == 1
    preset.write_text(text.replace("    populated_overrides:\n",
                                   f"    populated_overrides:\n      {override}\n"),
                      encoding="utf-8")
    return root


@pytest.mark.parametrize("override,message", [
    ("bmi232: false", "bmi232: not in the board's `populated:` block"),
    ("bme280: 1", "bme280: must be true or false"),
])
def test_bad_populated_override_is_refused(tmp_path, override, message):
    """Both board loaders and validate_metadata.py refuse it; r2 still loads."""
    sys.path.insert(0, str(REPO / "scripts"))
    import validate_metadata
    from alp_orchestrate import load_board_yaml
    from alp_orchestrate.models import OrchestratorError
    from alp_project_loader import _resolve_inline_or_preset_board

    root = _metadata_with_r3_override(tmp_path, override)
    with pytest.raises(OrchestratorError) as orch:
        load_board_yaml(EVK_R3_BOARD, metadata_root=root)
    assert message in str(orch.value)
    with pytest.raises(SystemExit) as legacy:
        _resolve_inline_or_preset_board({"preset": "e1m-evk", "hw_rev": "r3"}, root)
    assert message in str(legacy.value)
    assert load_board_yaml(EVK_R2_BOARD, metadata_root=root).board_hw_rev == "r2"

    [(_, msgs)] = validate_metadata._check_board_populated_overrides(
        [root / "boards" / "e1m-evk.yaml"])
    assert any(message in m for m in msgs)
    assert not validate_metadata._check_board_populated_overrides(
        sorted((REPO / "metadata" / "boards").glob("*.yaml")))


def test_schema_types_populated_overrides():
    import jsonschema
    schema = json.loads((REPO / "metadata" / "schemas" / "board-preset.schema.json")
                        .read_text(encoding="utf-8"))
    validator = jsonschema.Draft202012Validator(schema)
    doc = yaml.safe_load(EVK_PRESET.read_text(encoding="utf-8"))
    assert not list(validator.iter_errors(doc))
    for bad in ({"bmi323": "no"}, ["bmi323"]):
        doc["hw_revisions"]["r3"]["populated_overrides"] = bad
        assert list(validator.iter_errors(doc))


def test_rev_selector_define_maps_a_dashed_rev_key():
    """A schema-legal rev key with `-` still yields a C identifier, and the
    generated header keys its block on the same spelling."""
    sys.path.insert(0, str(REPO / "scripts"))
    import gen_board_header as gbh
    assert gbh.rev_selector_define("E1M-EVK", "r3-a") == "ALP_E1M_EVK_HW_REV_R3_A"
    routes = {"gpio": [{"e1m": "E1M_GPIO_IO4", "macro": "EVK_PIN_X"}]}
    block = gbh._emit_rev_overrides(
        "e1m_evk", routes, {"r3-a": {"route_removals": ["EVK_PIN_X"]}})
    assert "#ifdef ALP_E1M_EVK_HW_REV_R3_A" in block


def test_composed_route_table_refuses_an_unknown_carrier_revision(tmp_path):
    """The route-table emit resolves the board on its own, so it must refuse
    an undeclared carrier hw_rev rather than emit the base routes."""
    import subprocess
    board = tmp_path / "board.yaml"
    board.write_text(
        "som:\n  sku: E1M-AEN801\n  hw_rev: r2\npreset: e1m-evk\nhw_rev: r9\n"
        "cores:\n  m55_hp:\n    app: ./src\n    peripherals: []\n",
        encoding="utf-8")
    rv = subprocess.run(
        [sys.executable, str(REPO / "scripts" / "alp_project.py"),
         "--input", str(board), "--emit", "composed-route-table"],
        capture_output=True, text=True, encoding="utf-8", cwd=REPO, check=False,
        env={**os.environ, "PYTHONPATH": str(REPO / "scripts")})
    assert rv.returncode != 0
    assert "'r9'" in rv.stderr


# ---------------------------------------------------------------------
# Carrier revision: I2C devices and defaults (#3155)
# ---------------------------------------------------------------------


def test_evk_r3_marks_exactly_the_absent_devices_unfitted():
    sys.path.insert(0, str(REPO / "scripts"))
    from alp_orchestrate.sdk_compat import board_at_revision
    preset = yaml.safe_load(EVK_PRESET.read_text(encoding="utf-8"))
    r3 = board_at_revision(preset, "r3")
    changed = {new["macro"] for old, new in zip(preset["i2c_devices"], r3["i2c_devices"])
               if old != new}
    assert changed == {
        "EVK_I2C_ADDR_ICM42670", "EVK_I2C_ADDR_BMI323",
        "EVK_I2C_ADDR_BMP581", "EVK_I2C_ADDR_TCAL9538_MAIN",
    }
    assert r3["defaults"]["primary_imu"] is None
    assert r3["defaults"]["display"] == preset["defaults"]["display"]
    assert board_at_revision(preset, "r2")["defaults"]["primary_imu"] == "bmi323"


@pytest.mark.parametrize("entry,message", [
    ({"populated_overrides": {"bmi323": False}},
     "primary_imu `bmi323` is not fitted"),
    ({"default_overrides": {"primary_imuu": None}},
     "default_overrides/primary_imuu: not in the board's `defaults:` block"),
])
def test_bad_default_override_is_refused(entry, message):
    sys.path.insert(0, str(REPO / "scripts"))
    from alp_orchestrate.sdk_compat import board_at_revision
    preset = yaml.safe_load(EVK_PRESET.read_text(encoding="utf-8"))
    preset["hw_revisions"]["r3"] = {"status": "preview", **entry}
    with pytest.raises(ValueError, match=message):
        board_at_revision(preset, "r3")


def test_a_device_only_revision_still_gets_its_selector():
    """Without route changes the header block still needs the define."""
    sys.path.insert(0, str(REPO / "scripts"))
    import gen_board_header as gbh
    board = {"name": "E1M-EVK", "i2c_devices": [{"part": "bmi323"}],
             "hw_revisions": {"r4": {"populated_overrides": {"bmi323": False}},
                              "r5": {"populated_overrides": {"bme280": False}}}}
    assert gbh.board_rev_selector(board, "r4") == "ALP_E1M_EVK_HW_REV_R4"
    assert gbh.board_rev_selector(board, "r5") is None
