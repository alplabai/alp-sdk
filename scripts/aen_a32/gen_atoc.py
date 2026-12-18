#!/usr/bin/env python3
# Copyright (c) 2026 Alp Lab AB
# SPDX-License-Identifier: Apache-2.0
"""Write the SETOOLS ATOC config for the AEN A32 Linux chain (#1972).

Entries and addresses are the bench-proven set (E1M-AEN803, 2026-12-15).
BL32 and the kernel are XIP, so the mramAddress values must equal the
TF-A build addresses in firmware/aen-a32-linux/pins.env. The two M55
stubs are Alif's (license-gated, in the SETOOLS tree) and are referenced
by name only.

Addresses and slot ends come from firmware/aen-a32-linux/pins.env, the same
file build.sh uses, so the two cannot drift.

The hardware gate lives here as well as in build.sh: the chain runs Linux
from the OSPI0 HyperRAM, which needs the OSPI0 HyperRAM clock-pair
correction (a reworked R2 module; R3 is expected to work but is not built or
verified). Refuses without ``--hw``.
"""
from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
import aen_atoc  # noqa: E402

HW_OK = ("aen803-r2-ckfix", "aen803-r3")
HW_HELP = ("aen803-r2-ckfix = E1M-AEN803 2626-R2 with the OSPI0 HyperRAM "
           "clock-pair correction (bench-proven); aen803-r3 = R3 PCB "
           "(expected to work, NOT built or verified yet)")
PINS = Path(__file__).resolve().parents[2] / "firmware" / "aen-a32-linux" / "pins.env"


def load_pins(path: Path = PINS) -> "dict[str, int | str]":
    """Parse pins.env (KEY=VALUE, '#' comments); numbers become ints."""
    out: "dict[str, int | str]" = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        key, _, val = line.partition("=")
        out[key] = int(val, 0) if re.fullmatch(r"0[xX][0-9a-fA-F]+|[0-9]+", val) else val
    return out


def chain(pins: "dict[str, int | str]"):
    """(name, image, mramAddress, slot_end, extra); order: BOOTLOAD first."""
    dtb, app, root = pins["MRAM_DTB"], pins["MRAM_XIPIMAGE"], pins["MRAM_ROOTFS"]
    return (
        ("BOOTLOAD", "bl32-hr.bin", pins["MRAM_BL32"], dtb,
         {"version": "0.4.4", "flags": ["boot"]}),
        ("A32_DTB", "aen-evk-hr-dtb.bin", dtb, app, {"version": "1.0.0"}),
        ("A32_APP", "xipImage.bin", app, root, {"version": "1.0.0"}),
        ("A32_ROOT", "aen-rootfs.bin", root, root + pins["ROOTFS_SIZE"],
         {"version": "1.0.0"}),
    )


def build_config(images: Path, pins: "dict[str, int | str] | None" = None) -> dict:
    cfg: dict = {"DEVICE": {"disabled": False, "binary": "app-device-config.json",
                            "version": "0.5.00", "signed": True}}
    for name, binary, addr, end, extra in chain(pins or load_pins()):
        size = (images / binary).stat().st_size
        if addr + size > end:
            raise SystemExit(
                f"aen-a32: {binary} is {size} bytes, overruns its slot "
                f"(0x{addr:08x}..0x{end:08x})")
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
    ap.add_argument("--hw", help="board this chain is for: " + HW_HELP)
    ap.add_argument("--images", required=True, type=Path)
    ap.add_argument("--out", required=True, type=Path)
    a = ap.parse_args(argv)
    if a.hw not in HW_OK:
        print("aen-a32: refusing: --hw must be one of " + ", ".join(HW_OK) +
              " (E1M-AEN803 with the OSPI0 HyperRAM clock-pair correction; R3 unverified). "
              "See docs/aen-a32-linux.md.", file=sys.stderr)
        return 2
    cfg = build_config(a.images)
    a.out.write_text(json.dumps(cfg, indent=4) + "\n", encoding="utf-8", newline="")
    print(f"aen-a32: wrote {a.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
