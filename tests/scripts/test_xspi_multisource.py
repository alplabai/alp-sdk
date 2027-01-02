# SPDX-License-Identifier: Apache-2.0
"""The on-module xSPI NOR of the V2N family is multi-source (#3238): U-Boot must know the
JEDEC ids of every vendor, and must keep the bank register it needs above 16 MiB. The
presets' nor_flash_class and the SoC's cm33_boot must agree with the Linux device tree."""
import json
import re
from pathlib import Path

import pytest
import yaml

REPO = Path(__file__).resolve().parents[2]
UBOOT = REPO / "meta-alp-sdk" / "recipes-bsp" / "u-boot"
FRAGMENT = UBOOT / "u-boot" / "xspi-multisource.cfg"
SOM_DTSI = REPO / "meta-alp-sdk/recipes-kernel/linux/linux-renesas/e1m-v2n-som.dtsi"
PRESETS = sorted((REPO / "metadata/e1m_modules").glob("E1M-V2[NM]10[1-6].yaml"))


def _flash_node() -> str:
    """The `&xspi { ... };` block of the SoM device tree, without comments."""
    text = re.sub(r"/\*.*?\*/", "", SOM_DTSI.read_text(encoding="utf-8"), flags=re.S)
    return re.search(r"^&xspi \{\n(.*?)^\};", text, re.M | re.S)[1]


def test_all_twelve_presets_are_checked():
    assert len(PRESETS) == 12


@pytest.mark.parametrize("preset", PRESETS, ids=lambda p: p.stem)
def test_nor_flash_class_matches_the_device_tree(preset):
    flash, node = yaml.safe_load(preset.read_text(encoding="utf-8"))["on_module"]["nor_flash_class"], _flash_node()
    assert flash == {"data_width": 4, "voltage_v": 1.8, "jedec_detect_required": True,
                     "min_size_bytes": 32 << 20}
    sizes = [(int(start, 16), int(size, 16)) for start, size in
             re.findall(r'label = "\w+";\s*reg = <(0x[0-9a-f]+) (0x[0-9a-f]+)>', node)]
    # the smallest allowed part must hold every partition of the Linux device tree
    assert sizes and sum(size for _, size in sizes) <= flash["min_size_bytes"]
    assert max(start + size for start, size in sizes) <= flash["min_size_bytes"]
    assert set(re.findall(r"spi-[rt]x-bus-width = <(\d+)>", node)) == {str(flash["data_width"])}
    assert re.findall(r'compatible = "([^"]+)"', node)[0] == "jedec,spi-nor"    # no part name
    assert "vcc-supply = <&reg_1p8v>" in node


def test_cm33_image_is_inside_its_partition_and_below_16_mib():
    boot = json.loads((REPO / "metadata/socs/renesas/rzv2n/n44.json").read_text(encoding="utf-8"))["cm33_boot"]
    parts = {label: (int(start, 16), int(size, 16)) for label, start, size in
             re.findall(r'label = "(\w+)";\s*reg = <(0x[0-9a-f]+) (0x[0-9a-f]+)>', _flash_node())}
    start, size = parts[boot["mtd_name"]]
    assert start + boot["xspi_offset"] == 0x200000          # where BL2 reads it (RZV2N_M33_FW_OFFSET)
    assert boot["xspi_offset"] + boot["image_max"] <= size
    assert 0x200000 + boot["image_max"] <= 16 << 20         # BL2 and U-Boot use 3 address bytes


def test_fragment_enables_exactly_the_five_vendors():
    symbols = dict(re.findall(r"^(CONFIG_\w+)=(\S+)$", FRAGMENT.read_text(encoding="utf-8"), re.M))
    assert symbols == {f"CONFIG_SPI_FLASH_{v}": "y"
                       for v in ("GIGADEVICE", "MACRONIX", "WINBOND", "ISSI", "STMICRO")}


def test_bbappend_lists_the_fragment():
    text = (UBOOT / "u-boot_%.bbappend").read_text(encoding="utf-8")
    src_uri = re.search(r'^SRC_URI:append:rzv2n-family = "(.*?)"', text, re.M | re.S)[1]
    assert f"file://{FRAGMENT.name}" in src_uri.split()


def test_no_fragment_turns_the_bank_register_off_or_sfdp_on():
    for cfg in (UBOOT / "u-boot").glob("*.cfg"):
        text = cfg.read_text(encoding="utf-8")
        assert not re.search(r"^# CONFIG_SPI_FLASH_BAR is not set|^CONFIG_SPI_FLASH_BAR=n", text, re.M), cfg.name
        assert not re.search(r"^CONFIG_SPI_FLASH_SFDP_SUPPORT=y", text, re.M), cfg.name
