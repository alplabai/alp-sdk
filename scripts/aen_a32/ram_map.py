#!/usr/bin/env python3
# Copyright (c) 2026 Alp Lab AB
# SPDX-License-Identifier: Apache-2.0
"""RAM map of the AEN A32 Linux chain: does the kernel fit the device tree? (#3275)

An XIP kernel puts its page tables and data at CONFIG_PHYS_OFFSET before it
reads the device tree. If the two do not agree, it stops before it can print
anything, so the build checks them.

  ram_map.py check --config FILE --dtb FILE [--no-sram0]

Linux must never get the memory of BL32 and its message page as RAM.

``--no-sram0`` also refuses a device tree in which a memory bank or a
reserved area lies in SRAM0, which then belongs to the Cortex-M55 cores.
"""
from __future__ import annotations

import argparse
import re
import struct
import sys
from pathlib import Path

SRAM0 = (0x02000000, 0x02400000)
# BL32 (TRUSTED_SRAM_BASE in pins.env) and the page for the Secure Enclave.
BL32 = (0x027DE000, 0x027FF000)

_FDT_MAGIC = 0xD00DFEED
_BEGIN_NODE, _END_NODE, _PROP, _NOP, _END = 1, 2, 3, 4, 9


class RamError(ValueError):
    """The kernel configuration and the device tree do not fit together."""


def parse_dtb(blob: bytes) -> "dict[str, dict[str, bytes]]":
    """Flattened device tree -> {node path: {property: raw value}}."""
    if len(blob) < 40 or struct.unpack_from(">I", blob)[0] != _FDT_MAGIC:
        raise RamError("the device tree file is not a flattened device tree")
    pos, strings = struct.unpack_from(">2I", blob, 8)

    def text(at: int) -> str:
        return blob[at:blob.index(b"\0", at)].decode("ascii")

    nodes: "dict[str, dict[str, bytes]]" = {}
    path: "list[str]" = []
    while True:
        token = struct.unpack_from(">I", blob, pos)[0]
        pos += 4
        if token == _BEGIN_NODE:
            name = text(pos)
            pos += (len(name) + 4) & ~3
            path.append(name)
            nodes["/".join(path) or "/"] = {}
        elif token == _END_NODE:
            path.pop()
        elif token == _PROP:
            size, name_at = struct.unpack_from(">2I", blob, pos)
            pos += 8
            nodes["/".join(path) or "/"][text(strings + name_at)] = blob[pos:pos + size]
            pos += (size + 3) & ~3
        elif token == _END:
            return nodes
        elif token != _NOP:
            raise RamError(f"the device tree file is damaged at offset {pos - 4}")


def _ranges(props: "dict[str, bytes]") -> "list[tuple[int, int]]":
    """`reg` as (start, end). The root and /reserved-memory use one cell each."""
    reg = props.get("reg", b"")
    cells = struct.unpack(f">{len(reg) // 4}I", reg)
    return [(a, a + n) for a, n in zip(cells[::2], cells[1::2])]


def banks(nodes: "dict[str, dict[str, bytes]]") -> "list[tuple[int, int]]":
    """The memory banks that Linux uses, lowest first."""
    return sorted(
        r for props in nodes.values()
        if props.get("device_type") == b"memory\0"
        and props.get("status", b"okay\0") in (b"okay\0", b"ok\0")
        for r in _ranges(props))


def check(config: str, dtb: bytes, no_sram0: bool = False) -> None:
    nodes = parse_dtb(dtb)
    ram = banks(nodes)
    if not ram:
        raise RamError("the device tree has no enabled memory bank")
    for start, end in ram:
        if start < BL32[1] and end > BL32[0]:
            raise RamError(
                f"the memory bank 0x{start:08x}..0x{end:08x} in the device tree covers BL32 at "
                f"0x{BL32[0]:08x}..0x{BL32[1]:08x}. Linux would overwrite BL32. End the bank below it.")
    m = re.search(r"^CONFIG_PHYS_OFFSET=(\w+)$", config, re.MULTILINE)
    if m is None or int(m[1], 0) != ram[0][0]:
        raise RamError(
            f"CONFIG_PHYS_OFFSET is {m[1] if m else 'not set'} in the kernel configuration, "
            f"but the first memory bank in the device tree starts at 0x{ram[0][0]:08x}. "
            "Such a kernel stops without a message. Make the two equal.")
    if not no_sram0:
        return
    for path, props in nodes.items():
        if props.get("device_type") != b"memory\0" and not path.startswith("/reserved-memory/"):
            continue
        for start, end in _ranges(props):
            if start < SRAM0[1] and end > SRAM0[0]:
                raise RamError(
                    f"{path} in the device tree uses 0x{start:08x}..0x{end:08x}, which is in "
                    "SRAM0. SRAM0 belongs to the M55 cores in this build. Remove the node.")


def main(argv: "list[str] | None" = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    c = sub.add_parser("check")
    c.add_argument("--config", required=True, type=Path)
    c.add_argument("--dtb", required=True, type=Path)
    c.add_argument("--no-sram0", action="store_true")
    a = ap.parse_args(argv)
    try:
        check(a.config.read_text(encoding="utf-8"), a.dtb.read_bytes(), a.no_sram0)
    except RamError as exc:
        print(f"aen-a32: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
