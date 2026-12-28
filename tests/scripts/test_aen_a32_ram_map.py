# SPDX-License-Identifier: Apache-2.0
"""Tests for the RAM of the AEN A32 Linux chain (#3275): ram_map.py and the
ALP_A32_LINUX_SRAM switch of scripts/aen_a32/build.sh.

The real `kernel` step needs the vendor kernel and a cross compiler. Here it
runs on a tiny stand-in repository whose device trees are made by this file.
"""
from __future__ import annotations

import os
import re
import shutil
import struct
import subprocess
import sys
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
AEN = REPO / "scripts" / "aen_a32"
LINUX = REPO / "firmware" / "aen-a32-linux" / "linux"

sys.path.insert(0, str(AEN))
import ram_map  # noqa: E402

HYPERRAM = (0xA0000000, 0x4000000)
SRAM = (0x02000000, 0x7DD000)


def _dtb(banks, reserved=(), disabled=()) -> bytes:
    """A device tree with memory banks and reserved areas."""
    strings, tree = b"", b""

    def prop(name: str, value: bytes) -> bytes:
        nonlocal strings
        at = len(strings)
        strings += name.encode() + b"\0"
        return struct.pack(">3I", 3, len(value), at) + value + b"\0" * (-len(value) % 4)

    def node(name: str, body: bytes) -> bytes:
        raw = name.encode() + b"\0"
        return struct.pack(">I", 1) + raw + b"\0" * (-len(raw) % 4) + body + struct.pack(">I", 2)

    def memory(i: int, bank, status: bytes) -> bytes:
        return node(f"memory{i}@{bank[0]:x}", prop("device_type", b"memory\0")
                    + prop("status", status) + prop("reg", struct.pack(">2I", *bank)))

    for i, bank in enumerate(banks):
        tree += memory(i, bank, b"okay\0")
    for i, bank in enumerate(disabled, len(banks)):
        tree += memory(i, bank, b"disabled\0")
    tree += node("reserved-memory", b"".join(
        node(f"buf@{r[0]:x}", prop("reg", struct.pack(">2I", *r))) for r in reserved))
    tree = node("", struct.pack(">I", 4) + tree) + struct.pack(">I", 9)
    head = struct.pack(">10I", 0xD00DFEED, 40 + len(tree) + len(strings), 40, 40 + len(tree),
                       40, 17, 16, 0, len(strings), len(tree))
    return head + tree + strings


def _config(offset: str) -> str:
    return f"CONFIG_XIP_KERNEL=y\nCONFIG_PHYS_OFFSET={offset}\n"


def test_both_layouts_pass():
    ram_map.check(_config("0xa0000000"), _dtb([HYPERRAM]), no_sram0=True)
    ram_map.check(_config("0x2000000"), _dtb([HYPERRAM, SRAM], reserved=[(0x02000000, 0x300000)]))


@pytest.mark.parametrize("config,banks", [
    ("CONFIG_PHYS_OFFSET=0x2000000\n", [HYPERRAM]),
    ("CONFIG_PHYS_OFFSET=0xa0000000\n", [SRAM, HYPERRAM]),
    ("# CONFIG_PHYS_OFFSET is not set\n", [HYPERRAM]),
])
def test_kernel_and_device_tree_must_agree(config, banks):
    with pytest.raises(ram_map.RamError, match="CONFIG_PHYS_OFFSET"):
        ram_map.check(config, _dtb(banks))


@pytest.mark.parametrize("extra", [
    {"reserved": [(0x02000000, 0x300000)]},
    {"reserved": [(0x023FFFFC, 0x1000)]},
    {"disabled": [SRAM]},
])
def test_no_sram0_refuses_every_user_of_sram0(extra):
    dtb = _dtb([HYPERRAM], **extra)
    ram_map.check(_config("0xa0000000"), dtb)
    with pytest.raises(ram_map.RamError, match="SRAM0"):
        ram_map.check(_config("0xa0000000"), dtb, no_sram0=True)


@pytest.mark.parametrize("size", [0x7DE004, 0x800000])
def test_linux_never_gets_the_memory_of_bl32(size):
    with pytest.raises(ram_map.RamError, match="BL32"):
        ram_map.check(_config("0x2000000"), _dtb([(SRAM[0], size), HYPERRAM]))
    with pytest.raises(ram_map.RamError, match="BL32"):
        ram_map.check(_config("0x27fe000"), _dtb([(0x027FE000, 0x1000), HYPERRAM]))


def test_bl32_address_is_the_one_in_pins():
    pins = (LINUX.parent / "pins.env").read_text(encoding="utf-8")
    base = re.search(r"(?m)^TRUSTED_SRAM_BASE=(\w+)", pins)
    assert int(base[1], 0) == ram_map.BL32[0]


def test_sram1_is_not_sram0():
    ram_map.check(_config("0xa0000000"), _dtb([HYPERRAM], reserved=[(0x02400000, 0x1000)]),
                  no_sram0=True)


def test_bad_device_trees_are_refused():
    with pytest.raises(ram_map.RamError, match="no enabled memory"):
        ram_map.check(_config("0xa0000000"), _dtb([], disabled=[HYPERRAM]))
    with pytest.raises(ram_map.RamError, match="not a flattened"):
        ram_map.check(_config("0xa0000000"), b"\0" * 64)


def test_fragment_and_device_tree_patch():
    """The two halves of the change that must never drift apart."""
    cfg = (LINUX / "alp-hyperram-only.cfg").read_text(encoding="utf-8")
    assert re.findall(r"(?m)^CONFIG_.*$", cfg) == [f"CONFIG_PHYS_OFFSET=0x{HYPERRAM[0]:x}"]
    patch, = LINUX.glob("0002-*.patch")
    text = patch.read_text(encoding="utf-8")
    for label in ("mem_stitch", "mem_hyp_stitch", "cpi_buf", "ethosu_reserved", "ethosu_sram"):
        assert f"+/delete-node/ &{label};" in text, label
    # A user that still points at a removed node breaks the device tree build,
    # or its driver.
    for user, props in (("cpi", ["memory-region"]),
                        ("ethosu_npu", ["memory-region", "sram", "dma-ranges"])):
        body = re.search(rf"(?ms)^\+&{user} \{{\n(.*?)^\+\}};", text)
        assert body and re.findall(r"/delete-property/ ([\w-]+);", body[1]) == props, user


# --- build.sh on a stand-in kernel -----------------------------------------

MAKEFILE = """\
D = $(O)/arch/arm/boot
devkit_e8_unicore_defconfig:
\techo CONFIG_PHYS_OFFSET=0x2000000 > $(O)/.config
olddefconfig:
\t:
xipImage:
\tmkdir -p $(D); cp $(O)/.config $(D)/xipImage
dtbs:
\tmkdir -p $(D)/dts/alif/ensemble/devkit; cp *.dtb $(D)/dts/alif/ensemble/devkit
"""
# Called as: merge_config.sh -m -O <dir> .config <fragment>...; the last one wins.
MERGE = """\
#!/bin/sh
shift 3
cat "$@" | awk -F= '/^CONFIG_/ {v[$1] = $0} END {for (k in v) print v[k]}' > new
mv new .config
"""


def _git(cwd: Path, *args: str) -> str:
    return subprocess.run(
        ["git", "-c", "user.name=t", "-c", "user.email=t@example.com",
         "-c", "commit.gpgsign=false", *args],
        cwd=cwd, check=True, capture_output=True, encoding="utf-8").stdout.strip()


@pytest.fixture()
def tree(tmp_path):
    """A checkout with the scripts, and a stand-in kernel with both device trees."""
    sdk, linux = tmp_path / "sdk", tmp_path / "linux"
    fw = sdk / "firmware" / "aen-a32-linux"
    shutil.copytree(AEN, sdk / "scripts" / "aen_a32", ignore=shutil.ignore_patterns("__pycache__"))
    shutil.copy(REPO / "scripts" / "aen_atoc.py", sdk / "scripts")
    (fw / "linux").mkdir(parents=True)
    for cfg in LINUX.glob("*.cfg"):
        shutil.copy(cfg, fw / "linux")

    (linux / "scripts" / "kconfig").mkdir(parents=True)
    merge = linux / "scripts" / "kconfig" / "merge_config.sh"
    merge.write_text(MERGE, encoding="utf-8")
    merge.chmod(0o755)
    (linux / "Makefile").write_text(MAKEFILE, encoding="utf-8")
    (linux / "e1m-aen-evk.dtb").write_bytes(_dtb([SRAM, HYPERRAM]))
    _git(linux, "init", "-q")
    _git(linux, "add", "-A")
    _git(linux, "commit", "-q", "-m", "base")
    base = _git(linux, "rev-parse", "HEAD")
    (linux / "e1m-aen-evk-hyperram.dtb").write_bytes(_dtb([HYPERRAM]))
    _git(linux, "add", "-A")
    _git(linux, "commit", "-q", "-m", "hyperram")
    _git(linux, "format-patch", "-q", "-1", "--binary", "-o", str(fw / "linux"))

    pins = (LINUX.parent / "pins.env").read_text(encoding="utf-8")
    (fw / "pins.env").write_text(re.sub(r"(?m)^LINUX_BASE=.*$", f"LINUX_BASE={base}", pins),
                                 encoding="utf-8")
    return tmp_path


def _build(tree: Path, **env: str) -> subprocess.CompletedProcess:
    full = {k: v for k, v in os.environ.items() if k not in ("ALP_A32_LINUX_SRAM", "WORK_DIR")}
    full.update(ALP_AEN_A32_HW="aen803-r3", LINUX_SRC=str(tree / "linux"),
                OUT_DIR=str(tree / "out"), JOBS="1", **env)
    return subprocess.run(
        ["bash", str(tree / "sdk" / "scripts" / "aen_a32" / "build.sh"), "kernel"],
        env=full, capture_output=True, encoding="utf-8", check=False)


needs_tools = pytest.mark.skipif(
    sys.platform != "linux" or not all(map(shutil.which, ("bash", "git", "make", "awk"))),
    reason="build.sh is a Linux host script; needs bash, git, make and awk")


@needs_tools
@pytest.mark.parametrize("env,offset,dts", [
    ({}, "0xa0000000", "e1m-aen-evk-hyperram"),
    ({"ALP_A32_LINUX_SRAM": "0"}, "0xa0000000", "e1m-aen-evk-hyperram"),
    ({"ALP_A32_LINUX_SRAM": "1"}, "0x2000000", "e1m-aen-evk"),
])
def test_switch_picks_kernel_and_device_tree_together(tree, env, offset, dts):
    r = _build(tree, **env)
    assert r.returncode == 0, r.stderr
    images = tree / "out" / "images"
    kernel = (images / "xipImage.bin").read_text(encoding="utf-8")
    assert f"CONFIG_PHYS_OFFSET={offset}\n" in kernel
    assert (images / "aen-evk-hr-dtb.bin").read_bytes() == (
        tree / "linux" / f"{dts}.dtb").read_bytes()


@needs_tools
def test_build_refuses_a_buffer_in_sram0(tree):
    """build.sh must ask ram_map.py for the SRAM0 check in the new layout only."""
    patch, = (tree / "sdk" / "firmware" / "aen-a32-linux" / "linux").glob("*.patch")
    patch.unlink()
    dtb = _dtb([HYPERRAM], reserved=[(0x02000000, 0x300000)])
    (tree / "linux" / "e1m-aen-evk-hyperram.dtb").write_bytes(dtb)
    _git(tree / "linux", "add", "-A")
    _git(tree / "linux", "commit", "-q", "-m", "camera buffer in SRAM0")
    _git(tree / "linux", "format-patch", "-q", "-2", "--binary", "-o", str(patch.parent))
    r = _build(tree)
    assert r.returncode != 0 and "buf@2000000" in r.stderr and "SRAM0" in r.stderr


@needs_tools
def test_unknown_switch_value_is_refused(tree):
    r = _build(tree, ALP_A32_LINUX_SRAM="yes")
    assert r.returncode != 0 and "ALP_A32_LINUX_SRAM is 'yes'" in r.stderr


@needs_tools
def test_no_image_when_the_two_do_not_agree(tree):
    cfg = tree / "sdk" / "firmware" / "aen-a32-linux" / "linux" / "alp-hyperram-only.cfg"
    cfg.write_text("CONFIG_PHYS_OFFSET=0x90000000\n", encoding="utf-8")
    r = _build(tree)
    assert r.returncode != 0 and "stops without a message" in r.stderr
    assert not (tree / "out" / "images").exists()
