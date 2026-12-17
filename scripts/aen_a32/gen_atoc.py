#!/usr/bin/env python3
# Copyright (c) 2026 Alp Lab AB
# SPDX-License-Identifier: Apache-2.0
"""Write the SETOOLS ATOC config for the AEN A32 Linux chain (#1972).

Entries and addresses are the bench-proven set (E1M-AEN803, 2026-12-15).
BL32 and the kernel are XIP, so the mramAddress values must equal the
TF-A build addresses in firmware/aen-a32-linux/pins.env. The two M55
stubs are Alif's (license-gated, in the SETOOLS tree) and are referenced
by name only.

The hardware gate lives here as well as in build.sh: the chain runs Linux
from the OSPI0 HyperRAM, which needs the corrected clock pair (R17/R18
rework, or R3). Refuses without ``--hw``.
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
import aen_atoc  # noqa: E402

HW_OK = ("aen803-r17r18", "aen803-r3")

# name -> (image, mramAddress, extra); order matters: BOOTLOAD first.
CHAIN = (
    ("BOOTLOAD", "bl32-hr.bin", 0x80002000, {"version": "0.4.4", "flags": ["boot"]}),
    ("A32_DTB", "aen-evk-hr-dtb.bin", 0x80010000, {"version": "1.0.0"}),
    ("A32_APP", "xipImage.bin", 0x80020000, {"version": "1.0.0"}),
    ("A32_ROOT", "aen-rootfs.bin", 0x80380000, {"version": "1.0.0"}),
)
# Slot sizes from the memory map: each image must end before the next.
SLOT_END = {"BOOTLOAD": 0x80010000, "A32_DTB": 0x80020000,
            "A32_APP": 0x80380000, "A32_ROOT": 0x80480000}


def build_config(images: Path) -> dict:
    cfg: dict = {"DEVICE": {"disabled": False, "binary": "app-device-config.json",
                            "version": "0.5.00", "signed": True}}
    for name, binary, addr, extra in CHAIN:
        size = (images / binary).stat().st_size
        if addr + size > SLOT_END[name]:
            raise SystemExit(
                f"aen-a32: {binary} is {size} bytes, overruns its slot "
                f"(0x{addr:08x}..0x{SLOT_END[name]:08x})")
        cfg[name] = {"binary": binary, "mramAddress": f"0x{addr:08x}",
                     "signed": True, "cpu_id": "A32_0", **extra}
    for name, binary, load, cpu in (("HP_APP", "m55_stub_hp.bin", "0x50000000", "M55_HP"),
                                    ("HE_APP", "m55_stub_he.bin", "0x58000000", "M55_HE")):
        cfg[name] = {"disabled": False, "binary": binary, "version": "1.0.0",
                     "signed": True, "loadAddress": load, "cpu_id": cpu,
                     "flags": ["load", "boot"]}
    aen_atoc.validate_atoc_entries(cfg)
    return cfg


def main(argv: "list[str] | None" = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--hw", help="board this chain is for: " + " | ".join(HW_OK))
    ap.add_argument("--images", required=True, type=Path)
    ap.add_argument("--out", required=True, type=Path)
    a = ap.parse_args(argv)
    if a.hw not in HW_OK:
        print("aen-a32: refusing: --hw must be one of " + ", ".join(HW_OK) +
              " (E1M-AEN803 with the R17/R18 OSPI0 clock-pair rework, or R3). "
              "See docs/aen-a32-linux.md.", file=sys.stderr)
        return 2
    cfg = build_config(a.images)
    a.out.write_text(json.dumps(cfg, indent=4) + "\n", encoding="utf-8")
    print(f"aen-a32: wrote {a.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
