"""provision.ledger_out: unit.yaml merge (manual keys never overwritten, inline
'#' kept), md/log writing, ship check, manifest promotion, xlsx regen call."""

from __future__ import annotations

import sys
from datetime import datetime, timezone

import pytest
import yaml
from provision import ledger_out as lo

CAT = {
    "eeprom_unique_id": {"group": "identity", "source": "x", "mode": "auto", "ship_required": True},
    "uboot_version": {"group": "firmware", "source": "x", "mode": "auto", "ship_required": True},
    "dram_part": {"group": "memory", "source": "op", "mode": "manual", "ship_required": False},
    "disposition": {"group": "disposition", "source": "op", "mode": "manual", "ship_required": True},
    "test_*": {"group": "campaign", "source": "hil", "mode": "auto", "ship_required": False},
}
UNIT = """# header comment
dram_part: vendor part (see repo#1234)
uboot_version: old
  # indented comment
notes: keep # this
"""


def test_merge_keeps_manual_and_order(tmp_path):
    p = tmp_path / "u.unit.yaml"
    p.write_text(UNIT, encoding="utf-8")
    changed = lo.merge_unit_yaml(p, {"uboot_version": "U-Boot 2024.07", "dram_part": "EVIL",
                                     "eeprom_unique_id": "06 03", "test_i2c": "pass"}, CAT)
    assert changed == ["uboot_version", "eeprom_unique_id", "test_i2c"]
    text = p.read_text(encoding="utf-8")
    assert text.splitlines()[:5] == ["# header comment", "dram_part: vendor part (see repo#1234)",
                                     "uboot_version: U-Boot 2024.07", "  # indented comment",
                                     "notes: keep # this"]
    assert text.endswith("eeprom_unique_id: 06 03\ntest_i2c: pass\n") and "\r" not in text
    assert lo.read_unit_yaml(p)["notes"] == "keep # this"
    assert lo.merge_unit_yaml(p, {"uboot_version": "U-Boot 2024.07"}, CAT) == []


def test_merge_defaults_only_fill_absent_keys(tmp_path):
    p = tmp_path / "u.unit.yaml"
    assert lo.merge_unit_yaml(p, {}, CAT, {"disposition": "bench-only"}) == ["disposition"]
    p.write_text("disposition: ship\n", encoding="utf-8")
    assert lo.merge_unit_yaml(p, {"disposition": "scrap"}, CAT, {"disposition": "bench-only"}) == []
    assert lo.read_unit_yaml(p)["disposition"] == "ship"


def test_merge_refuses_newline(tmp_path):
    with pytest.raises(ValueError):
        lo.merge_unit_yaml(tmp_path / "u.yaml", {"uboot_version": "a\nb"}, CAT)


def test_ship_check():
    ok = {"eeprom_unique_id": "06", "uboot_version": "U", "disposition": "ship", "test_functional": "pass", "known_defects": "none"}
    assert lo.ship_check(ok, CAT) == []
    r = lo.ship_check({**ok, "act88760_gpio4_defect": "yes", "disposition": "bench-only",
                       "uboot_version": ""}, CAT)
    assert "missing uboot_version" in r
    assert any("bench-only" in x for x in r)
    assert not any("gpio4_defect" in x for x in r)          # legacy key: informational, never a blocker
    assert lo.ship_check({**ok, "known_defects": "cracked"}, CAT) == ["known_defects: cracked"]
    assert lo.ship_check({**ok, "provision_overrides": "tier_triangle: rework"}, CAT) ==         ["provision_overrides: tier_triangle: rework"]
    assert lo.ship_check({**ok, "rootfs_bundle_version": "build-dir:deploy"}, CAT)
    # a bundle.json with no signature is as unsigned as a --build-dir
    r = lo.ship_check({**ok, "rootfs_bundle_version": "unsigned:som-1.2.3"}, CAT)
    assert len(r) == 1 and "unsigned" in r[0]
    assert lo.ship_check({**ok, "rootfs_bundle_version": "som-1.2.3"}, CAT) == []


DXM1 = ("dxm1_fw_uart_boot_md5", "dxm1_fw_md5", "dxm1_fw_version")
CAT_DXM1 = {**CAT, **{k: {"group": "dxm1", "source": "x", "mode": "auto", "ship_required": False,
                          "ship_required_for": ["v2n-m1"]} for k in DXM1}}


def test_ship_check_requires_catalogue_listed_keys_for_their_family_only():
    ok = {"eeprom_unique_id": "06", "uboot_version": "U", "disposition": "ship", "test_functional": "pass", "known_defects": "none"}
    assert lo.ship_check(ok, CAT_DXM1, "v2n-m1") == [f"missing {k}" for k in DXM1]
    assert lo.ship_check({**ok, **{k: "x" for k in DXM1}}, CAT_DXM1, "v2n-m1") == []
    assert lo.ship_check(ok, CAT_DXM1, "v2n") == [] and lo.ship_check(ok, CAT_DXM1) == []


def test_ship_check_blocks_only_when_the_image_did_not_release_the_gd32():
    ok = {"eeprom_unique_id": "06", "uboot_version": "U", "disposition": "ship", "test_functional": "pass", "known_defects": "none"}
    assert lo.ship_check({**ok, "act88760_gpio4_after_boot": "0x08"}, CAT) == []
    r = lo.ship_check({**ok, "act88760_gpio4_after_boot": "0x88"}, CAT)
    assert any("act88760_gpio4_after_boot" in x and "0x88" in x for x in r)


def test_catalogue_loader(tmp_path):
    p = tmp_path / "v2n.keys.yaml"
    p.write_text(yaml.safe_dump({"schema": 1, "family": "v2n", "keys": CAT}), encoding="utf-8")
    assert lo.load_catalogue(p)["dram_part"]["mode"] == "manual"
    p.write_text(yaml.safe_dump({"schema": 1, "keys": {"k": {"mode": "auto"}}}), encoding="utf-8")
    with pytest.raises(ValueError):
        lo.load_catalogue(p)


def test_md_log_promote(tmp_path):
    md = tmp_path / "E1M-X" / "2026W38-0001.md"
    lo.append_md_section(md, "run", "- a\n", datetime(2026, 9, 24, 12, tzinfo=timezone.utc))
    assert "## run (2026-09-24 12:00:00Z)" in md.read_text(encoding="utf-8")
    log = lo.write_log(tmp_path, "E1M-X", "2026W38-0001", "census", "hello")
    assert log.parent == tmp_path / "E1M-X" / "logs" / "2026W38-0001" and log.name.startswith("census-")
    d = tmp_path / "E1M-X"
    (d / "2026W38-0001.manifest.staged.bin").write_bytes(b"m")
    assert lo.promote_manifest(d, "2026W38-0001").read_bytes() == b"m"
    (d / "2026W38-0001.manifest.staged.bin").write_bytes(b"n")
    with pytest.raises(ValueError, match="already exists"):
        lo.promote_manifest(d, "2026W38-0001")


def test_regen_xlsx_invokes_tool(tmp_path):
    tool = tmp_path / "ledger_xlsx.py"
    tool.write_text("import sys; print(' '.join(sys.argv[1:]))\n", encoding="utf-8")
    p = lo.regen_xlsx(tmp_path / "ledger", tool, tmp_path / "out.xlsx")
    assert p.returncode == 0 and "--ledger-root" in p.stdout and "out.xlsx" in p.stdout
    assert sys.executable


def test_ship_check_treats_an_unread_census_value_as_missing():
    """census records a failed read as `unread (<error>)`; that must not satisfy ship_required."""
    ok = {"eeprom_unique_id": "01 02", "uboot_version": "2024.07", "disposition": "ship", "test_functional": "pass"}
    assert lo.ship_check(ok, CAT) == []
    bad = {**ok, "eeprom_unique_id": "unread (rc=2: i2cget: Error: Read failed)"}
    assert lo.ship_check(bad, CAT) == ["missing eeprom_unique_id"]


def test_ship_check_treats_a_bare_unread_as_missing_too():
    """eth_phy_id_mismatch is written as a bare `unread` when a PHY ID could not be read."""
    ok = {"eeprom_unique_id": "01 02", "uboot_version": "2024.07", "disposition": "ship", "test_functional": "pass"}
    for bad in ("unread", " unread ", "unread (x)"):
        assert lo.ship_check({**ok, "eeprom_unique_id": bad}, CAT) == ["missing eeprom_unique_id"]
    assert lo.ship_check({**ok, "uboot_version": "unreadable-but-a-value"}, CAT) == []


SHIP_OK = {"eeprom_unique_id": "06", "uboot_version": "U", "disposition": "ship", "test_functional": "pass"}


@pytest.mark.parametrize("size", [32 << 20, 128 << 20])
def test_ship_check_accepts_the_smallest_xspi_nor_and_larger_ones(size):
    assert lo.ship_check({**SHIP_OK, "xspi_size_bytes": str(size)}, CAT, min_xspi_bytes=32 << 20) == []


def test_ship_check_refuses_a_too_small_xspi_nor():
    assert lo.ship_check({**SHIP_OK, "xspi_size_bytes": str(16 << 20)}, CAT, min_xspi_bytes=32 << 20) == [
        "xspi_size_bytes: found 16777216 bytes, too small; the smallest allowed xSPI NOR is 33554432 bytes"]


@pytest.mark.parametrize("unit", [{}, {"xspi_size_bytes": "unread (no valid SFDP table in sysfs)"}],
                         ids=["no-value", "unread"])
def test_ship_check_never_passes_an_unread_xspi_size(unit):
    r = lo.ship_check({**SHIP_OK, **unit}, CAT, min_xspi_bytes=32 << 20)
    assert len(r) == 1 and "size not read" in r[0] and "33554432 bytes" in r[0], r
