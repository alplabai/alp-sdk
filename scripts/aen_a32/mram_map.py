#!/usr/bin/env python3
# Copyright (c) 2026 Alp Lab AB
# SPDX-License-Identifier: Apache-2.0
"""MRAM map of the AEN A32 Linux chain: the flash window and its limits (#3275).

Linux maps one MRAM window as a flash device and reads the root file system
from it. The window is exactly the root file system slot, so it is derived
from MRAM_ROOTFS and ROOTFS_SIZE in firmware/aen-a32-linux/pins.env and is
never written down a second time.

The kernel can write through that mapping even though the flash device
refuses writes, so the window must not reach the boot package. The Secure
Enclave's package ends at the top of MRAM and its start moves with its size;
the limit here is the start of the band that is reserved for it
(aen_atoc.py). ``aen_atoc.py --package-map`` refuses a package that starts
below that band, so the two checks together keep them apart.

  mram_map.py fragment --out FILE   write the kernel options for the window
  mram_map.py check --config FILE   check a finished kernel .config
"""
from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
import aen_atoc  # noqa: E402

PINS = Path(__file__).resolve().parents[2] / "firmware" / "aen-a32-linux" / "pins.env"

_A32_BASE, _A32_SIZE = aen_atoc.SLOT0_WINDOWS["A32_0"]
# First address that is reserved for the boot package.
BOOT_PACKAGE_FLOOR = _A32_BASE + _A32_SIZE

# These probes send flash commands, which are plain writes, to the window.
# Without them physmap uses map_rom, which refuses every write with -EROFS.
WRITING_PROBES = ("CONFIG_MTD_CFI", "CONFIG_MTD_JEDECPROBE", "CONFIG_MTD_QINFO_PROBE")


class MapError(ValueError):
    """The MRAM map or the kernel configuration breaks a limit."""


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


def check_map(pins: "dict[str, int | str]") -> None:
    """Check the root file system slot, which is also the flash window."""
    start, size = pins["MRAM_ROOTFS"], pins["ROOTFS_SIZE"]
    # physmap-core.c rounds the flash size down to a power of two
    # ("info->win_order = fls64(resource_size(res)) - 1"), so any other size
    # would hide the end of the root file system from Linux.
    if size < 4096 or size & (size - 1):
        raise MapError(
            f"ROOTFS_SIZE is {size} bytes, but the kernel only maps a power of two "
            "of at least 4096 bytes. Set it to a power of two in pins.env.")
    if start + size > BOOT_PACKAGE_FLOOR:
        raise MapError(
            f"the root file system window 0x{start:08x}..0x{start + size:08x} reaches "
            f"the boot package area at 0x{BOOT_PACKAGE_FLOOR:08x}. Lower MRAM_ROOTFS "
            "or ROOTFS_SIZE in pins.env.")


def kernel_fragment(pins: "dict[str, int | str]") -> str:
    check_map(pins)
    return (f"CONFIG_MTD_PHYSMAP_START=0x{pins['MRAM_ROOTFS']:x}\n"
            f"CONFIG_MTD_PHYSMAP_LEN=0x{pins['ROOTFS_SIZE']:x}\n")


def check_config(text: str, pins: "dict[str, int | str]") -> None:
    """Check that a finished kernel .config maps the slot, and only as ROM."""
    check_map(pins)
    cfg = dict(re.findall(r"^(CONFIG_\w+)=(.*)$", text, re.MULTILINE))
    for key, want in (("CONFIG_MTD_PHYSMAP_START", pins["MRAM_ROOTFS"]),
                      ("CONFIG_MTD_PHYSMAP_LEN", pins["ROOTFS_SIZE"])):
        got = cfg.get(key)
        if got is None or int(got, 0) != want:
            raise MapError(
                f"{key} is {got or 'not set'} in the kernel configuration, but pins.env "
                f"needs 0x{want:x}. Remove the other setting and build again.")
    if cfg.get("CONFIG_MTD_ROM") != "y":
        raise MapError("CONFIG_MTD_ROM is not built in, so Linux cannot open the root "
                       "file system read-only. Set CONFIG_MTD_ROM=y.")
    for key in WRITING_PROBES:
        if key in cfg:
            raise MapError(f"{key} is enabled, and its probe writes flash commands to "
                           "MRAM. Turn it off.")


def main(argv: "list[str] | None" = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("fragment").add_argument("--out", required=True, type=Path)
    sub.add_parser("check").add_argument("--config", required=True, type=Path)
    a = ap.parse_args(argv)
    try:
        if a.cmd == "fragment":
            a.out.write_text(kernel_fragment(load_pins()), encoding="utf-8", newline="")
        else:
            check_config(a.config.read_text(encoding="utf-8"), load_pins())
    except MapError as exc:
        print(f"aen-a32: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
