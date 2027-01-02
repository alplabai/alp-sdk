# SPDX-License-Identifier: Apache-2.0
"""scripts/gen_linux_ownership_dt.py: the Linux ownership fragment follows the
metadata (resolved ownership, linux_enable, hw_blocked, SoC linux_dt PFC codes,
CM33-owned clocks)."""
import copy
import re
import shutil
import subprocess
import sys
from pathlib import Path

import pytest
import yaml

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "scripts"))

import gen_linux_ownership_dt as g  # noqa: E402
from alp_orchestrate import linux_ownership as lo  # noqa: E402
from alp_orchestrate.ownership import resolve_ownership  # noqa: E402

DOC, SOC, LINKS = g._load(REPO)
GEN = str(REPO / "scripts" / "gen_linux_ownership_dt.py")


def _enabled(doc, *insts):
    doc = copy.deepcopy(doc)
    for i in insts:
        doc["assignable"][i]["linux_enable"] = True
        doc["assignable"][i]["linux_evidence"] = "test"
    return doc


def test_committed_fragment_is_in_sync():
    r = subprocess.run([sys.executable, GEN, "--check"], capture_output=True, text=True, encoding="utf-8")
    assert r.returncode == 0, r.stderr


# #3096: carrier parts are 1.8 V I/O.
RELEASED = {"rspi0", "i3c", "rsci_spi2", "rsci_spi3"}


def test_default_fragment_enables_only_the_released_buses():
    """The shipped default turns on exactly the buses released by #3096 (SPI0,
    I3C, SCI-B SPI1/SPI2) and nothing else -- plus the CM33 clock hold."""
    text, labels = lo.render(DOC, SOC, LINKS)
    assert "GENERATED (scripts/gen_linux_ownership_dt.py" in text and "DO NOT EDIT" in text
    assert text.count('status = "okay"') == len(RELEASED)
    assert {l for l in labels if "/" not in l} == {"cpg"} | RELEASED
    assert {i for i, e in DOC["assignable"].items() if e.get("linux_enable")} == {
        "e1m_spi0", "e1m_i3c0", "e1m_spi1", "e1m_spi2"}
    assert 'pinctrl-names = "master"' in text and "num-cs = <2>;" in text
    assert "RZV2N_GPIO(5, 7)" in text  # SPI1 CS0 = P57 as a GPIO
    assert "left at the vendor status" in text


def test_enabled_uart0_gets_pinctrl_from_the_soc_metadata():
    soc = copy.deepcopy(SOC)
    soc["linux_dt"]["UART0"]["pinmux"] = {"UART0_TXD0": 7, "UART0_RXD0": 7}
    soc["linux_dt"]["UART0"]["label"] = "sciX"
    text, labels = lo.render(_enabled(DOC, "e1m_uart0"), soc, LINKS)
    assert "RZV2N_PORT_PINMUX(5, 0, 7)" in text and "&sciX {" in text and 'status = "okay"' in text
    assert {l for l in labels if "/" not in l} == {"sciX", "cpg"} | RELEASED


def test_linux_enable_needs_evidence_and_a_pfc_code_is_never_guessed():
    doc = _enabled(DOC, "e1m_uart1")
    text, _ = lo.render(doc, SOC, LINKS)
    assert "GAP -- no PFC function code" in text and "&sci1 {" not in text
    del doc["assignable"]["e1m_uart1"]["linux_evidence"]
    with pytest.raises(lo.GenError, match="needs linux_evidence"):
        lo.render(doc, SOC, LINKS)


def test_can_channel_and_m33_owner():
    soc = copy.deepcopy(SOC)
    soc["linux_dt"]["CANFD3"]["pinmux"] = {"CANFD3_CRX3": 9, "CANFD3_CTX3": 9}
    text, labels = lo.render(_enabled(DOC, "e1m_can0"), soc, LINKS)
    assert "&canfd {" in text and "channel3 {" in text and "canfd/channel3" in labels
    text, _ = lo.render(_enabled(DOC, "e1m_uart0"), SOC, LINKS, {**resolve_ownership(DOC), "e1m_uart0": "m33"})
    assert "owned by m33; Linux must not claim it" in text
    assert '&sci0 {\n\tstatus = "disabled";' in text


def test_hw_blocked_wins_over_linux_enable():
    doc = _enabled(DOC, "e1m_spi0")
    doc["assignable"]["e1m_spi0"]["hw_blocked"] = {"reason": "P90-P92 not 3.3 V tolerant"}
    soc = copy.deepcopy(SOC)
    soc["linux_dt"]["RSPI0"]["pinmux"] = {r["peripheral"]: 1 for r in doc["assignable"]["e1m_spi0"]["rows"]}
    text, _ = lo.render(doc, soc, LINKS)
    assert "&rspi0 {" not in text and "hardware-blocked" in text
    del doc["assignable"]["e1m_spi0"]["hw_blocked"]
    assert "&rspi0 {" in lo.render(doc, soc, LINKS)[0]


def test_unknown_soc_instance_is_an_error():
    doc = copy.deepcopy(DOC)
    doc["assignable"]["e1m_uart0"]["soc_instance"] = "NOPE"
    with pytest.raises(lo.GenError, match="NOPE"):
        lo.render(doc, SOC, LINKS)


def test_vendor_dtsi_check_rejects_a_missing_label(tmp_path):
    v = tmp_path / "r9a09g056.dtsi"
    v.write_text("\t\tsci1: serial@12801000 {\n\t\t};\n", encoding="utf-8")
    assert g.check_vendor({"sci0"}, v) == ["label &sci0 is not defined in r9a09g056.dtsi"]
    v.write_text("\t\tsci0: serial@12800c00 {\n\t\t};\n", encoding="utf-8")
    assert g.check_vendor({"sci0"}, v) == []


def _tree(tmp_path, mutate):
    """A throw-away --root with the generator's inputs, `mutate(doc)` applied
    to core-ownership.yaml."""
    for rel in (lo.SRC, g.LINKS, g.SOC.as_posix()):
        (tmp_path / rel).parent.mkdir(parents=True, exist_ok=True)
        shutil.copy(REPO / rel, tmp_path / rel)
    f = tmp_path / lo.SRC
    doc = yaml.safe_load(f.read_text(encoding="utf-8"))
    mutate(doc)
    f.write_text(yaml.safe_dump(doc), encoding="utf-8")
    return tmp_path


def test_main_emits_the_cm33_clock_hold_for_an_m33_default(tmp_path):
    """What main() writes, not what render() returns: a SoM that defaults
    UART0 to the M33 holds its clocks next to RSCI7 and does not enable it."""
    def mutate(doc):
        e = doc["assignable"]["e1m_uart0"]
        e["candidates"], e["default"] = ["a55", "m33"], "m33"
    root = _tree(tmp_path, mutate)
    (root / g.OUT).parent.mkdir(parents=True, exist_ok=True)
    assert subprocess.run([sys.executable, GEN, "--root", str(root)]).returncode == 0
    text = (root / g.OUT).read_text(encoding="utf-8")
    sci7 = ", ".join(f'"{c}"' for c in SOC["linux_dt"]["SCI7"]["cpg_clocks"])
    uart0 = ", ".join(f'"{c}"' for c in SOC["linux_dt"]["UART0"]["cpg_clocks"])
    assert f"renesas,cm33-owned-clocks = {sci7}, {uart0};" in text
    assert '&sci0 {\n\tstatus = "disabled";' in text and "e1m_uart0_pins" not in text
    # the real default holds the GD32 link only
    real = (REPO / g.OUT).read_text(encoding="utf-8")
    assert f"renesas,cm33-owned-clocks = {sci7};" in real


def test_m33_owned_instance_without_cpg_clocks_is_an_error():
    soc = copy.deepcopy(SOC)
    del soc["linux_dt"]["UART0"]["cpg_clocks"]
    with pytest.raises(lo.GenError, match="no cpg_clocks"):
        lo.cm33_clocks(DOC, soc, LINKS, {**resolve_ownership(DOC), "e1m_uart0": "m33"})


def test_project_emit_cli_and_fragment_verification(tmp_path):
    """alp_project.py --emit linux-ownership-dts writes a fragment that
    --fragment verifies against the vendor dtsi (the bbappend's check)."""
    out = tmp_path / "linux-ownership.dtsi"
    r = subprocess.run([sys.executable, str(REPO / "scripts" / "alp_project.py"),
                        "--input", str(REPO / "examples/multicore/rpmsg-v2n/board.yaml"),
                        "--emit", "linux-ownership-dts", "--output", str(out)],
                       capture_output=True, text=True, encoding="utf-8")
    assert r.returncode == 0, r.stderr
    assert out.read_text(encoding="utf-8") == (REPO / g.OUT).read_text(encoding="utf-8")
    v = tmp_path / "r9a09g056.dtsi"
    v.write_text("\t\tcpg: clock-controller@10420000 {\n\t\t};\n\t\tcanfd: can@12440000 {\n"
                 + "".join(f"\t\t\tchannel{c} {{\n\t\t\t}};\n" for c in range(6)) + "\t\t};\n"
                 + "".join(f"\t\t{l}: node@0 {{\n\t\t}};\n" for l in sorted(RELEASED | {"pinctrl"})),
                 encoding="utf-8")
    cmd = [sys.executable, GEN, "--fragment", str(out), "--vendor-dtsi", str(v)]
    assert subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8").returncode == 0
    out.write_text(out.read_text(encoding="utf-8") + '&nope {\n\tstatus = "disabled";\n};\n', encoding="utf-8")
    assert subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8").returncode == 1


def _project_manifest(tmp_path, override=None):
    board = REPO / "examples/multicore/rpmsg-v2n/board.yaml"
    b = tmp_path / "board.yaml"
    b.write_text(board.read_text(encoding="utf-8") + (override or ""), encoding="utf-8")
    m = tmp_path / "system-manifest.yaml"
    r = subprocess.run([sys.executable, str(REPO / "scripts" / "alp_project.py"), "--input", str(b),
                        "--emit", "system-manifest", "--output", str(m)], capture_output=True, text=True, encoding="utf-8")
    assert r.returncode == 0, r.stderr
    return m


def test_manifest_render_equals_project_emit_for_an_override_project(tmp_path):
    """The bbappend path (--manifest) and the CLI path (--emit
    linux-ownership-dts) render the same bytes for the same board.yaml."""
    m = _project_manifest(tmp_path, "\nownership:\n  e1m_uart0: a55\n")
    out = tmp_path / "o.dtsi"
    assert subprocess.run([sys.executable, GEN, "--manifest", str(m), "--output", str(out)]).returncode == 0
    emit = tmp_path / "e.dtsi"
    r = subprocess.run([sys.executable, str(REPO / "scripts" / "alp_project.py"),
                        "--input", str(tmp_path / "board.yaml"), "--emit", "linux-ownership-dts",
                        "--output", str(emit)], capture_output=True, text=True, encoding="utf-8")
    assert r.returncode == 0, r.stderr
    assert out.read_bytes() == emit.read_bytes()
    assert out.read_text(encoding="utf-8") == (REPO / g.OUT).read_text(encoding="utf-8")


def test_manifest_with_a_stale_ownership_set_fails(tmp_path):
    m = _project_manifest(tmp_path)
    doc = yaml.safe_load(m.read_text(encoding="utf-8"))
    doc["ownership"].pop("e1m_can1")
    m.write_text(yaml.safe_dump(doc), encoding="utf-8")
    r = subprocess.run([sys.executable, GEN, "--manifest", str(m), "--output", str(tmp_path / "o")],
                       capture_output=True, text=True, encoding="utf-8")
    assert r.returncode == 1 and "stale manifest" in r.stderr


def test_fragment_labels_include_channel_children():
    text = '&canfd {\n\tstatus = "okay";\n\n\tchannel3 {\n\t\tstatus = "okay";\n\t};\n};\n&cpg {\n};\n'
    assert g.fragment_labels(text) == {"canfd", "canfd/channel3", "cpg"}


KERNEL = REPO / "meta-alp-sdk" / "recipes-kernel" / "linux"


def test_default_kernel_build_includes_the_ownership_fragment():
    """A build with no system-manifest must still compile the SoM-default
    ownership dtsi: it carries the cm33-owned-clocks hold that keeps the CM33's
    RSCI7 clocks on through clk_disable_unused, so it can never be skipped or
    turned into a hard failure."""
    bb = (KERNEL / "linux-renesas_%.bbappend").read_text(encoding="utf-8")
    assert "e1m-v2n-ownership.dtsi" in bb.split("do_configure:prepend", 1)[1].split("install", 1)[1].split("/\"", 1)[0]
    # no manifest -> warn and keep the committed fragment, never bbfatal
    no_manifest = bb.split("if [ -f \"${ALP_OWN_M}\" ]", 1)[1].split("    fi", 1)[0].split("    else", 1)[1]
    assert "bbwarn" in no_manifest
    # ...but a stale committed fragment is still fatal on that path
    assert "--check" in no_manifest and "--vendor-dtsi" in no_manifest and "bbfatal" in no_manifest
    assert "ALP_OWNERSHIP_SOM_DEFAULT" not in bb
    # every V2N/V2M board dts includes the fragment exactly once (last), the
    # SoM dtsi not at all, and the fragment holds RSCI7
    som = (KERNEL / "linux-renesas" / "e1m-v2n-som.dtsi").read_text(encoding="utf-8")
    assert "e1m-v2n-ownership.dtsi" not in som
    for dts in ("e1m-v2n101-x-evk.dts", "e1m-v2m101-x-evk.dts"):
        assert (KERNEL / "linux-renesas" / dts).read_text(encoding="utf-8").count('#include "e1m-v2n-ownership.dtsi"') == 1
    frag = (REPO / g.OUT).read_text(encoding="utf-8")
    assert all(f'"{c}"' in frag for c in SOC["linux_dt"]["SCI7"]["cpg_clocks"])


def _can_only(*insts):
    """DOC with linux_enable on exactly these CAN instances."""
    doc = copy.deepcopy(DOC)
    for i in ("e1m_can0", "e1m_can1"):
        doc["assignable"][i].pop("linux_enable", None)
    return _enabled(doc, *insts)


def test_can_is_off_by_default():
    """#2332: the transceiver location is not confirmed, and with the channels
    enabled the four pads belong to the CAN controller from boot, before any
    user starts CAN.  So the shipped default
    claims no CAN pad, disables every channel, maps no netdev (alp_can_open
    fails) and does not drive the standby line."""
    text = (REPO / g.OUT).read_text(encoding="utf-8")
    assert "e1m_can0_pins" not in text and "e1m_can1_pins" not in text
    for port_pin in ("8, 4", "8, 5", "8, 6", "8, 7"):
        assert f"RZV2N_PORT_PINMUX({port_pin}, " not in text
    canfd = text.split("&canfd {", 1)[1].split("\n};", 1)[0]
    assert "&canfd {" not in text.split("&canfd {", 1)[1] and "okay" not in canfd
    assert [f'channel{c} {{\n\t\tstatus = "disabled";' in canfd for c in range(6)] == [True] * 6
    assert 'alp,e1m-can-netdev = "", "";' in text
    som = (KERNEL / "linux-renesas" / "e1m-v2n-som.dtsi").read_text(encoding="utf-8")
    node = som.split("reg_can_stby: regulator-can-stby {", 1)[1].split("};", 1)[0]
    assert 'status = "disabled";' in node


def test_documented_can_snippet_matches_the_generator():
    """#2332: the snippet a carrier copies from the docs sets the same pins,
    channels and netdev map as the generator with both channels enabled."""
    doc = (REPO / "docs" / "build-yocto-v2n.md").read_text(encoding="utf-8")
    snippet = doc.split("<!-- can-fd-enable:", 1)[1].split("```dts\n", 1)[1].split("```", 1)[0]
    text, _ = lo.render(_can_only("e1m_can0", "e1m_can1"), SOC, LINKS)
    pins = text.split("&pinctrl {\n", 1)[1].split("\n\te1m_i3c0_pins", 1)[0].rstrip()
    assert pins.count("RZV2N_PORT_PINMUX") == 4 and f"&pinctrl {{\n{pins}\n}};" in snippet
    node = "&canfd {\n\tpinctrl-0" + text.split("&canfd {\n\tpinctrl-0", 1)[1].split("\n};", 1)[0] + "\n};"
    assert node in snippet
    assert re.search(r"alp,e1m-can-netdev = .*;", text).group(0) in snippet
    assert '&reg_can_stby {\n\tstatus = "okay";\n};' in snippet


def test_both_can_channels_share_one_node_with_both_pin_groups():
    """#2332: the channels are children of one &canfd node.  Two `&canfd`
    overrides would leave only the last pinctrl-0, i.e. one bus without pads."""
    text, _ = lo.render(_can_only("e1m_can0", "e1m_can1"), SOC, LINKS)
    assert text.count("pinctrl-0 = <&e1m_can") == 1
    assert "pinctrl-0 = <&e1m_can0_pins>, <&e1m_can1_pins>;" in text
    for port, pin in ((8, 4), (8, 5), (8, 6), (8, 7)):
        assert f"RZV2N_PORT_PINMUX({port}, {pin}, 5)" in text
    for c in (2, 3):
        assert f'channel{c} {{\n\t\tstatus = "okay";' in text
        assert f'channel{c} {{\n\t\tstatus = "disabled";' not in text
    # E1M CAN0 = CANFD3 = can1 (#2352).
    assert 'alp,e1m-can-netdev = "can1", "can0";' in text


@pytest.mark.parametrize("m33_bus", ["e1m_can0", "e1m_can1"])
def test_can_controller_split_between_cores_is_an_error(m33_bus):
    """#2332: both buses are channels of one &canfd node, so disabling it for the
    M33's bus would also disable Linux's bus."""
    both = _can_only("e1m_can0", "e1m_can1")
    own = {**resolve_ownership(both), m33_bus: "m33"}
    with pytest.raises(lo.GenError, match=rf"{m33_bus}: owned by m33.*&canfd.*one core must own"):
        lo.render(both, SOC, LINKS, own)
    # Both on the M33: no conflict, Linux leaves the controller alone.
    text, _ = lo.render(both, SOC, LINKS, {**own, "e1m_can0": "m33", "e1m_can1": "m33"})
    assert '&canfd {\n\tstatus = "disabled";' in text and "e1m_can0_pins" not in text


def test_can_standby_is_not_a_hog_on_the_bridge_gpiochip():
    """#2332: the bridge driver refuses line 20 below protocol 0.13 and defers it
    while the bridge is silent.  A hog that cannot be requested fails the whole
    gpiochip (Wi-Fi/BT enable, panel reset), so a separate node holds the line."""
    som = (KERNEL / "linux-renesas" / "e1m-v2n-som.dtsi").read_text(encoding="utf-8")
    node = som.split("reg_can_stby: regulator-can-stby {", 1)[1].split("};", 1)[0]
    assert 'compatible = "regulator-fixed";' in node
    assert "gpio = <&gd32_gpio 20 GPIO_ACTIVE_LOW>;" in node
    assert "regulator-always-on;" in node and "enable-active-high" not in node
    bridge = som.split("gd32_gpio: gpio@70 {", 1)[1].split("rv3028: rtc@52", 1)[0]
    assert "gpio-hog" not in bridge
    # line 20 of gpio-line-names is can-stby
    names = re.findall(r'"([^"]*)"', re.sub(
        r"/\*.*?\*/", "", bridge.split("gpio-line-names =", 1)[1], flags=re.S).split(";", 1)[0])
    assert names[20] == "can-stby"


def test_can_netdev_map_is_rank_among_enabled_channels():
    """#2352: rank over the `linux_enable` channels only (the only ones set okay)."""
    both = _can_only("e1m_can0", "e1m_can1")
    soc = SOC
    own = resolve_ownership(both)
    # Both enabled: E1M CAN0 = CANFD3 -> can1, E1M CAN1 = CANFD2 -> can0.
    assert lo.can_netdev_map(both, soc, own) == ["can1", "can0"]
    assert 'alp,e1m-can-netdev = "can1", "can0";' in lo.render(both, soc, LINKS)[0]
    # Only CANFD3 enabled: it is the first (only) enabled channel -> can0; CAN1 has none.
    one = _can_only("e1m_can0")
    assert lo.can_netdev_map(one, soc, resolve_ownership(one)) == ["can0", ""]
    # Only CANFD2 enabled: CAN0 has none.
    two = _can_only("e1m_can1")
    assert lo.can_netdev_map(two, soc, resolve_ownership(two)) == ["", "can0"]
    # linux_enable on a channel whose PFC codes are missing (GAP) leaves it disabled: not ranked.
    gap = copy.deepcopy(SOC)
    del gap["linux_dt"]["CANFD3"]["pinmux"]
    assert lo.can_netdev_map(one, gap, resolve_ownership(one)) == ["", ""]
    # Nothing enabled: map present, every entry empty (fail closed).
    none = _can_only()
    assert lo.can_netdev_map(none, soc, resolve_ownership(none)) == ["", ""]
    # An M33-owned CAN0 is never a Linux netdev.
    assert lo.can_netdev_map(both, soc, {**own, "e1m_can0": "m33"}) == ["", "can0"]
    # No CAN instances -> no property.
    doc = copy.deepcopy(DOC)
    for k in ("e1m_can0", "e1m_can1"):
        del doc["assignable"][k]
    assert lo.can_netdev_map(doc, soc, resolve_ownership(doc)) == []
    assert "alp,e1m-can-netdev" not in lo.render(doc, SOC, LINKS)[0]


def test_can_unused_channels_are_forced_disabled_so_rank_is_enabled_order():
    """#2352: every channel Linux does not enable is disabled explicitly, so the
    kernel's probe order equals the rank the map was computed from."""
    text, labels = lo.render(_can_only(), SOC, LINKS)  # no CAN bus enabled
    for c in range(6):
        assert f'channel{c} {{\n\t\tstatus = "disabled";' in text and f"canfd/channel{c}" in labels
    text, labels = lo.render(_can_only("e1m_can0"), SOC, LINKS)
    for c in (0, 1, 2, 4, 5):
        assert f'channel{c} {{\n\t\tstatus = "disabled";' in text
    assert 'channel3 {\n\t\tstatus = "okay";' in text and 'channel3 {\n\t\tstatus = "disabled"' not in text


def test_cs_gpio_pad_must_be_a_digit_port_pad():
    doc = copy.deepcopy(DOC)
    doc["assignable"]["e1m_spi1"]["linux_cs_gpios"] = ["PA7"]
    with pytest.raises(lo.GenError, match="not P<digit port><pin>"):
        lo.render(doc, SOC, LINKS)
