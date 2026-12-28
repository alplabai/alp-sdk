# SPDX-License-Identifier: Apache-2.0
"""Per-product core ownership: assignable defaults, board.yaml override,
rejection of bad cores / instances, fixed rows untouched, manifest key."""
import json
import shutil
import sys
from pathlib import Path

import pytest
import yaml

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "scripts"))

from alp_orchestrate import emit_system_manifest, load_board_yaml  # noqa: E402
from alp_orchestrate.models import OrchestratorError  # noqa: E402
from alp_orchestrate.ownership import (load_ownership_doc, ownership_doc_rel, pad_pfc,  # noqa: E402
                                       resolve_ownership, validate_assignable,
                                       validate_m33_irqsel)

DOC = load_ownership_doc(REPO / "metadata", "v2n")
SRC = REPO / "examples" / "multicore" / "rpmsg-v2n"


def _project(tmp_path, ownership=None):
    dst = tmp_path / "p"
    shutil.copytree(SRC, dst)
    b = dst / "board.yaml"
    if ownership is not None:
        b.write_text(b.read_text(encoding="utf-8") + "\n" + yaml.safe_dump({"ownership": ownership}),
                     encoding="utf-8")
    return b


def test_defaults_are_a55_for_every_assignable_instance():
    got = resolve_ownership(DOC)
    assert set(got) == {"e1m_uart0", "e1m_uart1", "e1m_spi0", "e1m_spi1", "e1m_spi2", "e1m_i3c0",
                       "e1m_i2c2", "e1m_can0", "e1m_can1"}
    assert set(got.values()) == {"a55"}


def test_restating_the_default_is_accepted_and_fixed_rows_unaffected():
    before = list(DOC["core_ownership"])
    got = resolve_ownership(DOC, {"e1m_spi0": "a55"})
    assert got["e1m_spi0"] == "a55" and got["e1m_uart0"] == "a55"
    assert DOC["core_ownership"] == before
    # the default is never frozen as a fixed row
    fixed = {r["pad"] for r in DOC["core_ownership"]}
    assert not fixed & {"P34", "P35", "P50", "P51", "P52", "P53", "P84", "P85", "P86", "P87",
                        "P90", "P91", "P92", "P93", "P94"}


def _doc(**entry):
    e = {"default": "a55", "candidates": ["a55", "m33"], "rows": []}
    e.update(entry)
    return {"assignable": {"e1m_x": e}}


def test_override_needs_an_m33_candidate_and_block_so_both_trees_can_follow():
    with pytest.raises(OrchestratorError, match="e1m_x: 'm33' differs from the SoM default 'a55'.*no `m33:`"):
        resolve_ownership(_doc(), {"e1m_x": "m33"})
    assert resolve_ownership(_doc(), {"e1m_x": "a55"}) == {"e1m_x": "a55"}
    blk = {"m33": {"dt_label": "sci0", "alias": "alp-uart9"}}
    assert resolve_ownership(_doc(**blk), {"e1m_x": "m33"}) == {"e1m_x": "m33"}


def test_handing_a_node_to_linux_needs_linux_enable():
    blk = {"default": "m33", "m33": {"dt_label": "sci0", "alias": "alp-uart9"}}
    with pytest.raises(OrchestratorError, match="not bench-evidenced"):
        resolve_ownership(_doc(**blk), {"e1m_x": "a55"})
    assert resolve_ownership(_doc(linux_enable=True, **blk), {"e1m_x": "a55"}) == {"e1m_x": "a55"}


def test_hw_blocked_instance_rejects_an_override_with_the_reason():
    doc = _doc(hw_blocked={"reason": "P90-P92 not 3.3 V tolerant"})
    with pytest.raises(OrchestratorError, match="e1m_x is hardware-blocked on every core: P90-P92"):
        resolve_ownership(doc, {"e1m_x": "m33"})
    assert DOC["assignable"]["e1m_spi0"]["candidates"] == ["a55"]


def test_override_to_a_core_the_project_does_not_declare_is_rejected():
    with pytest.raises(OrchestratorError, match="e1m_x is assigned to 'a55'.*does not declare"):
        resolve_ownership(_doc(), {"e1m_x": "a55"}, declared_core_types={"cortex-m33"})


@pytest.mark.parametrize("inst", ["e1m_can0", "e1m_uart0", "e1m_uart1", "e1m_spi0"])
def test_invalid_core_rejected_naming_instance_and_allowed(inst):
    with pytest.raises(OrchestratorError, match=rf"{inst}.*'m33'.*\['a55'\]"):
        resolve_ownership(DOC, {inst: "m33"})


def test_unknown_instance_rejected():
    with pytest.raises(OrchestratorError, match="unknown instance 'e1m_i2c0'"):
        resolve_ownership(DOC, {"e1m_i2c0": "a55"})


def test_fixed_pad_instance_cannot_be_overridden():
    with pytest.raises(OrchestratorError, match="unknown instance"):
        resolve_ownership(DOC, {"GD32_SPI.MOSI": "a55"})


def test_loader_and_manifest_roundtrip(tmp_path):
    out = yaml.safe_load(emit_system_manifest(load_board_yaml(_project(tmp_path))))
    assert out["ownership"]["e1m_spi0"] == "a55"
    out = yaml.safe_load(emit_system_manifest(
        load_board_yaml(_project(tmp_path / "o", {"e1m_spi0": "a55"}))))
    assert out["ownership"]["e1m_spi0"] == "a55"


def test_loader_rejects_bad_override(tmp_path):
    with pytest.raises(OrchestratorError, match="e1m_can0 cannot be owned by 'm33'"):
        load_board_yaml(_project(tmp_path, {"e1m_can0": "m33"}))


def test_loader_rejects_override_to_m33_on_a_default_a55_instance(tmp_path):
    with pytest.raises(OrchestratorError, match="e1m_spi0 cannot be owned by 'm33'"):
        load_board_yaml(_project(tmp_path, {"e1m_spi0": "m33"}))


def test_non_v2n_sku_has_no_ownership_key():
    out = yaml.safe_load(emit_system_manifest(
        load_board_yaml(REPO / "examples/multicore/rpmsg-aen/board.yaml")))
    assert "ownership" not in out


def test_validate_assignable_catches_bad_metadata():
    bad = {"core_ownership": [{"peripheral": "X", "pad": "P1"}],
           "assignable": {"i": {"default": "m33", "candidates": ["a55", "zz"],
                                "rows": [{"peripheral": "X", "pad": "P1"}]}}}
    msgs = "\n".join(validate_assignable(bad, set(), {"cortex-a55"}))
    assert "default 'm33' not in candidates" in msgs
    assert "'zz' is not a core" in msgs
    assert "matches no owner=renesas row" in msgs
    assert "also a FIXED" in msgs


def test_validate_assignable_checks_cs_gpio_pads():
    row = lambda pad: [{"peripheral": f"S_{pad}", "pad": pad}]
    def ent(pad, cs):
        return {"default": "a55", "candidates": ["a55"], "rows": row(pad), "linux_cs_gpios": cs}
    pm = {("S_P1", "P1"), ("S_P2", "P2")}
    doc = {"core_ownership": [{"peripheral": "F", "pad": "P9"}],
           "assignable": {"a": ent("P1", ["P9", "P2"]), "b": ent("P2", ["P2"])}}
    msgs = "\n".join(validate_assignable(doc, pm, {"cortex-a55"}))
    assert "linux_cs_gpios pad P9 is also a FIXED" in msgs
    assert "pad P2 already used by a" in msgs or "row pad P2 already used by a" in msgs
    assert "linux_cs_gpios" not in "\n".join(validate_assignable(
        {"assignable": {"a": ent("P1", ["P3"])}}, pm, {"cortex-a55"}))


# --- m33_irqsel: CM33 interrupt slots reserved for CAN-FD (#1146) ---

SOC = json.loads((REPO / "metadata/socs/renesas/rzv2n/n44.json").read_text(encoding="utf-8"))


def _irqsel(*events, instances=("e1m_can0",)):
    return {"assignable": {"e1m_can0": {}},
            "m33_irqsel": [{"instances": list(instances), "evidence": "t",
                            "events": [{"name": n, "event": e, "irq": i} for n, e, i in events]}]}


def test_canfd_slots_are_reserved_and_valid():
    assert validate_m33_irqsel(DOC, SOC) == []
    got = {ev["event"]: (ev["irq"], tuple(entry["instances"]))
           for entry in DOC["m33_irqsel"] for ev in entry["events"]}
    ch2, ch3, both = ("e1m_can1",), ("e1m_can0",), ("e1m_can0", "e1m_can1")
    assert got == {356: (454, ch2), 357: (455, ch3), 362: (456, ch2), 363: (457, ch3),
                   366: (458, both), 367: (459, both), 370: (460, ch2), 371: (461, ch3)}


@pytest.mark.parametrize("events, message", [
    ([("a", 356, 352)], "irq 352 is outside the CM33 SELECT slots 353..479"),
    ([("a", 356, 480)], "irq 480 is outside the CM33 SELECT slots 353..479"),
    ([("a", 356, 454), ("b", 357, 454)], "m33_irqsel.b: irq 454 is already reserved for a"),
    ([("a", 356, 454), ("b", 356, 455)], "m33_irqsel.b: event 356 is already routed as a"),
    ([("a", 356, 406)], "irq 406 is already used by gpt0"),
    ([("a", 356, 453)], "irq 453 is already used by"),
    ([("a", 356, 403)], "irq 403 is already used by adc0"),
    ([("a", 356, 384)], "irq 384 is already used by tint31"),  # the GD32 ATTN route
])
def test_bad_irqsel_reservation_is_rejected(events, message):
    msgs = validate_m33_irqsel(_irqsel(*events), SOC)
    assert len(msgs) == 1 and message in msgs[0]


def test_irqsel_for_an_unknown_instance_is_rejected():
    msgs = validate_m33_irqsel(_irqsel(("a", 356, 454), instances=("e1m_can9",)), SOC)
    assert msgs == ["m33_irqsel: 'e1m_can9' is not an assignable instance"]


# --- Zephyr emit: assignable nodes disabled on the board, enabled per project ---

def _meta_with_m33_uart0(tmp_path):
    """A metadata tree whose e1m_uart0 DEFAULTS to the M33 (the real one is
    a55-only until the P51 pull-up is bench-proven).  Its PFC functions come
    from the real SoC linux_dt.UART0.pinmux."""
    root = tmp_path / "metadata"
    shutil.copytree(REPO / "metadata", root)
    f = root / "e1m_modules" / "v2n" / "core-ownership.yaml"
    doc = yaml.safe_load(f.read_text(encoding="utf-8"))
    e = doc["assignable"]["e1m_uart0"]
    e["candidates"] = ["a55", "m33"]
    e["default"] = "m33"
    e["m33"] = {"dt_label": "sci0", "alias": "alp-uart9", "kconfig": ["CONFIG_SERIAL=y"],
                "pinctrl": {"group_label": "sci0_asg_pins", "node": "sci0_asg",
                            "child_node": "sci0-asg-pinmux"}}
    f.write_text(yaml.safe_dump(doc), encoding="utf-8")
    return root


def test_board_tree_declares_assignable_node_disabled_with_metadata_pinctrl(tmp_path):
    from gen_zephyr_board import emit_zephyr_board
    root = _meta_with_m33_uart0(tmp_path)
    files = emit_zephyr_board("E1M-V2N101", "m33_sm", root)
    pin = next(v for k, v in files.items() if k.endswith("-pinctrl.dtsi"))
    dts = next(v for k, v in files.items() if k.endswith(".dts"))
    assert "sci0_asg_pins: sci0_asg {" in pin
    assert "RZV_PINMUX(PORT_05, 0, 1)" in pin and "RZV_PINMUX(PORT_05, 1, 1)" in pin
    assert "&sci0 {\n\tpinctrl-0 = <&sci0_asg_pins>;\n\tpinctrl-names = \"default\";\n\tstatus = \"disabled\";" in dts


def test_board_tree_unchanged_without_m33_blocks(tmp_path):
    from gen_zephyr_board import emit_zephyr_board
    files = emit_zephyr_board("E1M-V2N101", "m33_sm", REPO / "metadata")
    assert "sci0_asg" not in "".join(files.values())


def test_project_overlay_and_conf_enable_only_the_owner(tmp_path):
    root = _meta_with_m33_uart0(tmp_path)
    proj = load_board_yaml(_project(tmp_path), metadata_root=root)
    from alp_orchestrate import _slice_alp_conf
    from alp_orchestrate.ownership import project_m33_overlay
    dts, kc = project_m33_overlay(proj, "m33_sm")
    dts = " ".join(dts)
    assert "&sci0 {" in dts and "alp-uart9 = &sci0;" in dts and kc == ["CONFIG_SERIAL=y"]
    assert "Assignable peripherals owned by this core" in _slice_alp_conf(proj, proj.cores["m33_sm"])
    assert project_m33_overlay(proj, "a55_cluster") == ([], [])
    # real metadata (everything a55): nothing emitted
    plain = load_board_yaml(_project(tmp_path / "d"))
    assert project_m33_overlay(plain, "m33_sm") == ([], [])


def test_m33_assignment_without_devicetree_block_is_a_clear_error():
    from alp_orchestrate.ownership import m33_overlay
    doc = {"assignable": {"e1m_x": {"default": "a55", "candidates": ["a55", "m33"]}}}
    with pytest.raises(OrchestratorError, match="e1m_x.*no `m33:` devicetree block"):
        m33_overlay(doc, {"e1m_x": "m33"})


def test_pad_pfc_rejects_letter_ports():
    with pytest.raises(OrchestratorError, match="letter ports are not mapped"):
        pad_pfc("PA7", 1)


def test_validate_assignable_soc_instance_and_m33_pfc():
    pairs = {("X", "P50")}
    doc = {"assignable": {"i": {"soc_instance": "UART0", "default": "a55", "candidates": ["a55"],
           "rows": [{"peripheral": "X", "pad": "P50"}]}}}
    ok = {"UART0": {"label": "sci0", "pinmux": {"X": 1}}}
    assert validate_assignable(doc, pairs, {"cortex-a55"}, ok) == []
    assert "not a key of the SoC linux_dt" in "\n".join(
        validate_assignable(doc, pairs, {"cortex-a55"}, {}))
    doc["assignable"]["i"]["m33"] = {}
    assert "no function for ['X']" in "\n".join(
        validate_assignable(doc, pairs, {"cortex-a55"}, {"UART0": {"label": "sci0"}}))
    assert pad_pfc("P50", 1) == ("PORT_05", 0, 1) and pad_pfc("P96", 2) == ("PORT_09", 6, 2)


def test_hw_blocked_instance_cannot_be_enabled_on_m33(tmp_path):
    from alp_orchestrate.ownership import m33_overlay
    doc = {"assignable": {"e1m_spi0": {"hw_blocked": {"reason": "P90-P92 not 3.3 V tolerant"},
                                       "m33": {"dt_label": "rspi0", "alias": "alp-spi2"}}}}
    with pytest.raises(OrchestratorError, match="hardware-blocked.*3.3 V"):
        m33_overlay(doc, {"e1m_spi0": "m33"})


def test_override_flips_cm33_overlay_linux_fragment_and_pad_claims_consistently(tmp_path):
    """One board.yaml override drives the CM33 node, the Linux node status and
    the CM33 clock hold; the default project changes none of them."""
    from alp_orchestrate.linux_ownership import emit_linux_ownership_dts
    from alp_orchestrate.ownership import project_m33_overlay
    root = _meta_with_m33_uart0(tmp_path)
    f = root / "e1m_modules" / "v2n" / "core-ownership.yaml"
    doc = yaml.safe_load(f.read_text(encoding="utf-8"))
    doc["assignable"]["e1m_uart0"]["default"] = "a55"
    f.write_text(yaml.safe_dump(doc), encoding="utf-8")

    plain = load_board_yaml(_project(tmp_path / "d"), metadata_root=root)
    own = load_board_yaml(_project(tmp_path / "o", {"e1m_uart0": "m33"}), metadata_root=root)
    assert own.ownership["e1m_uart0"] == "m33" and plain.ownership["e1m_uart0"] == "a55"

    sci0 = [r for r in doc["assignable"]["e1m_uart0"]["rows"]]
    assert sci0
    # CM33 side
    assert project_m33_overlay(plain, "m33_sm") == ([], [])
    assert "&sci0 {" in " ".join(project_m33_overlay(own, "m33_sm")[0])
    # Linux side: same decision, plus the clock hold
    lin_own, lin_plain = emit_linux_ownership_dts(own), emit_linux_ownership_dts(plain)
    assert '&sci0 {\n\tstatus = "disabled";' in lin_own
    assert '&sci0 {\n\tstatus = "disabled";' not in lin_plain
    clk = own.soc_spec["linux_dt"]["UART0"]["cpg_clocks"]
    assert all(f'"{c}"' in lin_own for c in clk)
    assert not any(f'"{c}"' in lin_plain for c in clk)


def test_default_project_fragment_equals_the_committed_som_default_fragment():
    from alp_orchestrate.linux_ownership import emit_linux_ownership_dts
    proj = load_board_yaml(SRC / "board.yaml")
    committed = (REPO / "meta-alp-sdk/recipes-kernel/linux/linux-renesas/e1m-v2n-ownership.dtsi")
    assert emit_linux_ownership_dts(proj) == committed.read_text(encoding="utf-8")


def test_non_assignable_som_emits_a_stub():
    from alp_orchestrate.linux_ownership import emit_linux_ownership_dts
    out = emit_linux_ownership_dts(load_board_yaml(REPO / "examples/multicore/rpmsg-aen/board.yaml"))
    assert out.startswith("/* No assignable")


def test_ownership_doc_is_read_from_the_given_metadata_root(tmp_path):
    """A metadata root not named `metadata` (a project-local override tree)
    resolves under the root itself, not under root.parent/'metadata'."""
    root = tmp_path / "meta-override"
    dst = root / "e1m_modules" / "v2n"
    dst.mkdir(parents=True)
    shutil.copy(REPO / "metadata/e1m_modules/v2n/core-ownership.yaml", dst)
    assert load_ownership_doc(root, "v2n") == DOC
    assert ownership_doc_rel(root, "v2n") == "metadata/e1m_modules/v2n/core-ownership.yaml"
