#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""
CI gate: every example is built for a real board in CI.

Invariant
---------
Every directory under `examples/` whose CMakeLists.txt calls
`find_package(Zephyr ...)` is an application, and needs a `testcase.yaml`
next to it with at least one scenario whose `platform_allow` names a target
CI builds.  Those targets are `LEGS` in `scripts/select_aen_twister.py`,
which `pr-twister-aen.yml` (GCC) and `pr-twister-llvm.yml` (Clang) both use.
A scenario marked `skip: true` does not count: twister never builds it.

Why this exists (issue #3256): 69 of the 180 example applications had no such
scenario.  Eleven had no `testcase.yaml` at all; the rest named only
`native_sim`, or a board no CI job selects.  Both jobs were green, and a build
break in a customer build of those examples would have shown up on the bench.

Exemptions
----------
`EXEMPT` maps an example directory to the reason it cannot be built for any
CI target.  An entry that is no longer needed -- the directory is gone, or it
has a scenario now -- is an error, so the list only shrinks.

Usage:
    python3 scripts/check_example_board_coverage.py [--root ROOT]
"""
from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

import yaml

sys.path.insert(0, str(Path(__file__).resolve().parent))
from select_aen_twister import PLATFORMS, ROOT as EXAMPLES, scenario_platforms  # noqa: E402

REPO = Path(__file__).resolve().parents[1]

EXEMPT = {
    "examples/power-timing/power-managed-sensor":
        "board.yaml names E1M-AEN301, which has no board under zephyr/boards/alp/",
}

# At the start of a line, so a comment that mentions the call does not count
# (the Linux halves of the multicore examples have one).
_ZEPHYR_APP = re.compile(r"^\s*find_package\s*\(\s*Zephyr\b", re.MULTILINE | re.IGNORECASE)


def example_apps(root: Path) -> list[str]:
    """Every Zephyr application directory under examples/, as posix paths."""
    return sorted(
        cml.parent.relative_to(root).as_posix()
        for cml in (root / EXAMPLES).rglob("CMakeLists.txt")
        if _ZEPHYR_APP.search(cml.read_text(encoding="utf-8"))
    )


def _coverage_problem(testcase: Path) -> str | None:
    """Why this testcase.yaml gives no real-board build, or None when it does."""
    if not testcase.is_file():
        return "has no testcase.yaml"
    data = yaml.safe_load(testcase.read_text(encoding="utf-8")) or {}
    skip_all = bool((data.get("common") or {}).get("skip"))
    for name, platforms in scenario_platforms(data).items():
        test = (data.get("tests") or {}).get(name) or {}
        if test.get("skip", skip_all):
            continue
        if any(p in PLATFORMS for p in platforms):
            return None
    return "has no testcase.yaml scenario for a real board CI builds"


def find_problems(root: Path, exempt: dict[str, str] | None = None) -> list[str]:
    exempt = EXEMPT if exempt is None else exempt
    problems = []
    apps = example_apps(root)
    for app in apps:
        why = _coverage_problem(root / app / "testcase.yaml")
        if why and app not in exempt:
            problems.append(
                f"{app}: {why}. Add a `build_only: true` scenario whose platform_allow "
                "names the board its board.yaml describes (the targets are LEGS in "
                "scripts/select_aen_twister.py).")
        elif not why and app in exempt:
            problems.append(f"{app}: has a real-board scenario now; remove it from EXEMPT.")
    for gone in sorted(set(exempt) - set(apps)):
        problems.append(f"{gone}: in EXEMPT but not a Zephyr example; remove the entry.")
    return problems


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Every example is built for a real board in CI.")
    ap.add_argument("--root", type=Path, default=REPO)
    args = ap.parse_args(argv)
    problems = find_problems(args.root)
    if problems:
        print(f"check_example_board_coverage: {len(problems)} problem(s):", file=sys.stderr)
        for p in problems:
            print(f"  {p}", file=sys.stderr)
        return 1
    print(f"check_example_board_coverage: OK ({len(example_apps(args.root))} example "
          f"apps, {len(EXEMPT)} exempt)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
