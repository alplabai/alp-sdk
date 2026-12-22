#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Every `CONFIG_ALP_SDK_*` option named in the C sources has a Kconfig definition.

The sources give most options a fallback (`#ifndef CONFIG_X` / `#define
CONFIG_X 2`), so code that uses an option nobody defined still builds. The
option then cannot be set: Kconfig stops the build of a `prj.conf` that names
it. Issues #3255 and #3266 found sixteen of them, most of them pool sizes that
comments and public headers told the user to raise.

The check reads every `.c`, `.cpp` and `.h` file under src/, include/ and
chips/, comments included, because a comment that names a missing option
misleads the reader too. The definition must be a `config` or `menuconfig`
line in a Kconfig file under zephyr/. A name that ends in `_` (such as
`CONFIG_ALP_SDK_CC3501E_*` in a comment) is a prefix and is skipped.

It cannot see a name that a macro puts together, or an option whose
`depends on` is false where the code uses it.

Run locally:

    python3 scripts/check_kconfig_symbols_defined.py
"""
from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

_SOURCE_DIRS = ("src", "include", "chips")
_SOURCE_SUFFIXES = {".c", ".cpp", ".h"}
_USE_RE = re.compile(r"\bCONFIG_(ALP_SDK_\w*[A-Za-z0-9])\b")
_DEFINITION_RE = re.compile(r"^\s*(?:menu)?config\s+(ALP_SDK_\w+)", re.MULTILINE)


def _defined_symbols(root: Path) -> set[str]:
    return {
        name
        for path in (root / "zephyr").rglob("*")
        if path.is_file()
        and (path.name.startswith("Kconfig") or path.suffix == ".kconfig")
        for name in _DEFINITION_RE.findall(path.read_text(encoding="utf-8"))
    }


def find_problems(root: Path) -> list[str]:
    """One message per undefined option, at the first place that names it."""
    defined = _defined_symbols(root)
    first_use: dict[str, str] = {}
    for directory in _SOURCE_DIRS:
        for path in sorted((root / directory).rglob("*")):
            if path.suffix not in _SOURCE_SUFFIXES or not path.is_file():
                continue
            rel = path.relative_to(root).as_posix()
            lines = path.read_text(encoding="utf-8").splitlines()
            for lineno, line in enumerate(lines, 1):
                for name in _USE_RE.findall(line):
                    if name not in defined:
                        first_use.setdefault(name, f"{rel}:{lineno}")
    return [
        f"{where}: CONFIG_{name} has no `config {name}` in any Kconfig file under "
        f"zephyr/, so nobody can set it -- define it in zephyr/kconfigs/, or use a "
        f"plain constant if it must not change"
        for name, where in sorted(first_use.items())
    ]


def main() -> int:
    parser = argparse.ArgumentParser(description="Check CONFIG_ALP_SDK_* definitions.")
    parser.add_argument("--root", type=Path, default=ROOT)
    problems = find_problems(parser.parse_args().root)
    if problems:
        for problem in problems:
            print(f"kconfig-symbols-defined: {problem}", file=sys.stderr)
        return 1
    print("OK: every CONFIG_ALP_SDK_* named in src/, include/ and chips/ is defined.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
