# SPDX-License-Identifier: Apache-2.0
"""The on-module xSPI NOR of the V2N family is multi-source (#3238): U-Boot must know the
JEDEC ids of every vendor, and must keep the bank register it needs above 16 MiB."""
import re
from pathlib import Path

UBOOT = Path(__file__).resolve().parents[2] / "meta-alp-sdk" / "recipes-bsp" / "u-boot"
FRAGMENT = UBOOT / "u-boot" / "xspi-multisource.cfg"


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
