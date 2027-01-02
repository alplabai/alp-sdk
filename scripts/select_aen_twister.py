#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Pick the pr-twister-aen.yml matrix legs a pull request needs (#2541).

The job builds every scenario under examples/ that names one of the real
boards in LEGS (#3256).  Per leg group, a changed path decides:

  * neutral          changelog.d/, docs/, any *.md, tests/scripts/ -- builds
                     nothing, so it never pulls a group in;
  * group-exclusive  zephyr/boards/alp/<board>/ -- only the group with that
                     board builds it;
  * anything else    shared input (examples, drivers, west.yml, the workflow
                     itself, ...) -- every group runs.

A group runs iff some changed path is neither neutral nor exclusive to another
group.  Anything uncertain (no base, failed git call) runs every group; the
workflow always runs full on push, schedule and dispatch.

When every non-neutral changed path sits inside an example (the nearest
directory holding a testcase.yaml lies under ROOT), the PR is narrowed:
twister builds just those example directories, per group in min(shards,
configurations) shuffled shards, where configurations counts the narrowed
testcase.yaml `platform_allow` entries for that group; a group with none gets
no leg (#2885).  Anything else -- shared code, a file outside every example, a
directory name outside SAFE_DIR, more than NARROW_MAX examples, a test with no
platform_allow (twister would build it for every -p platform), or no PyYAML --
runs the full split.

Prints the matrix as a JSON list for `strategy.matrix.include`: one entry per
group x twister `--subset i/shards` shard, each carrying the
`--testsuite-root` arguments it builds.  An empty list means "run nothing".
"""

from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
from pathlib import Path
from typing import NamedTuple

REPO = Path(__file__).resolve().parents[1]


class Leg(NamedTuple):
    label: str
    shards: int  # twister --subset shards of a full run
    platforms: tuple[str, ...]


# The real boards CI builds examples for.  This is the only list:
# check_example_board_coverage.py reads it, and test_select_aen_twister pins
# pr-twister-llvm.yml's -p flags to it.
#
# Shards: about 25 build-only configurations each.  A cold-ccache run (a PR
# touching a shared backend rebuilds everything) was measured at 26-55 of 62
# configurations in the 34 min step cap with two shards (#2848), and at 23 of
# 31 with four (one build alone took 13 min).  The workflow also passes
# --shuffle-tests with a fixed seed so heavy builds do not cluster in one
# shard (#2885).
LEGS = {
    "aen801": Leg("AEN801 (M55-HE + M55-HP)", 8, (
        "alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he",
        "alp_e1m_aen801_m55_hp/ae822fa0e5597ls0/rtss_hp",
    )),
    "aen803": Leg("AEN803 (M55-HE + M55-HP)", 7, (
        "alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he",
        "alp_e1m_aen803_m55_hp/ae822fa0e5597ls0/rtss_hp",
    )),
    "aen401-v2n": Leg("AEN401 (M55-HP) + V2N101 / V2M101 (CM33)", 2, (
        "alp_e1m_aen401_m55_hp/ae402fa0e5597le0/rtss_hp",
        "alp_e1m_v2n101_m33_sm/r9a09g056n48gbg/cm33",
        "alp_e1m_v2m101_m33_sm/r9a09g056n48gbg/cm33",
    )),
}
PLATFORMS = tuple(p for leg in LEGS.values() for p in leg.platforms)
NEUTRAL_PREFIXES = ("changelog.d/", "docs/", "tests/scripts/")

# The whole tree, not a list of examples: a list had to be extended by hand,
# and examples with a board scenario were left out of it four times (#2173,
# #2265, #2521, #2885).
ROOT = "examples"

# What a full run builds: every example, plus board-only programs outside
# examples/ (#3273).  A change to one of the latter runs the full split.
FULL_ROOTS = (ROOT, "tests/zephyr/aen_se_soc_reset", "tests/zephyr/wdt_aen_expiry",
              "tests/zephyr/aen_fix_probes", "tests/zephyr/aen_hwinfo_secure_storage",
              "tests/zephyr/aen_persistent_psa_keys",
              "tests/zephyr/aen_i2c_spi_safety",
              "tests/zephyr/aen_uart_write_timeout", "tests/zephyr/aen_adc_limit")

# A PR touching more examples than this runs the full split instead.
NARROW_MAX = 10

# matrix.roots is pasted unquoted into the workflow's `run:` block, so a
# narrowed root must be a plain path: no spaces or glob characters.  Anything
# else falls back to the full (fixed) root.
SAFE_DIR = re.compile(r"[A-Za-z0-9._/-]+")


def _exclusive_to(path: str) -> str | None:
    for name, leg in LEGS.items():
        for platform in leg.platforms:
            board = platform.split("/")[0].removeprefix("alp_")
            if path.startswith(f"zephyr/boards/alp/{board}/"):
                return name
    return None


def _neutral(path: str) -> bool:
    return path.endswith(".md") or path.startswith(NEUTRAL_PREFIXES)


def _example_dir(path: str, repo: Path) -> str | None:
    """The nearest directory above `path` holding a testcase.yaml, or None
    when no directory on the way up has one (a shared file: full run)."""
    parts = path.split("/")
    for end in range(len(parts) - 1, 1, -1):
        d = "/".join(parts[:end])
        if (repo / d / "testcase.yaml").is_file():
            return d
    return None


def narrowed_roots(paths: list[str], repo: Path) -> list[str] | None:
    """The example directories to build when the change is examples-only,
    else None (full run).  Empty list: nothing here to build."""
    dirs: set[str] = set()
    for p in paths:
        if _neutral(p):
            continue
        d = _example_dir(p, repo) if p.startswith(f"{ROOT}/") else None
        if d is None or not SAFE_DIR.fullmatch(d):
            return None
        dirs.add(d)
    if len(dirs) > NARROW_MAX:
        return None
    return sorted(dirs)


def root_args(roots) -> str:
    return " ".join(f"--testsuite-root alp-sdk/{r}" for r in roots)


def _names(value) -> list[str]:
    if not value:
        return []
    return value.split() if isinstance(value, str) else [str(v) for v in value]


def scenario_platforms(data: dict) -> dict[str, list[str]]:
    """The platform_allow list twister uses for each scenario of a parsed
    testcase.yaml.  twister concatenates common: and the test's own list
    (config_parser.get_scenario), it does not pick one."""
    common = _names((data.get("common") or {}).get("platform_allow"))
    return {
        name: common + _names((test or {}).get("platform_allow"))
        for name, test in (data.get("tests") or {}).items()
    }


def config_counts(roots: list[str], repo: Path) -> dict[str, int] | None:
    """Configurations per leg group twister selects under `roots` (it walks
    each root recursively, so nested testcase.yaml files count): one per test
    x matching `platform_allow` entry.  None when that cannot be told -- no
    PyYAML, an unreadable file, or a test without platform_allow, which
    twister builds for every -p platform."""
    try:
        import yaml
    except ImportError:
        print("select_aen_twister: no PyYAML, examples-only narrowing off",
              file=sys.stderr)
        return None
    counts = dict.fromkeys(LEGS, 0)
    for r in roots:
        for tc in sorted((repo / r).rglob("testcase.yaml")):
            try:
                data = yaml.safe_load(tc.read_text(encoding="utf-8")) or {}
            except (OSError, yaml.YAMLError):
                return None
            for names in scenario_platforms(data).values():
                if not names:
                    return None
                for group, leg in LEGS.items():
                    counts[group] += sum(1 for n in names if n in leg.platforms)
    return counts


def affected_skus(paths: list[str]) -> list[str]:
    if not paths:
        return list(LEGS)
    out = []
    for group in LEGS:
        for p in paths:
            if _neutral(p):
                continue
            if _exclusive_to(p) not in (None, group):
                continue
            out.append(group)
            break
    return out


def matrix(skus: list[str], roots: list[str] | None = None,
           counts: dict[str, int] | None = None) -> list[dict]:
    """One leg per group x shard.  None builds FULL_ROOTS in each group's
    full shard count.  `roots` + `counts` narrow to those example directories,
    a group in min(shards, counts[group]) shards (none when 0): never a shard
    with nothing to build, and a many-configuration example keeps its split."""
    if roots and counts is None:
        raise ValueError("narrowed roots need their configuration counts")
    args = root_args(roots or FULL_ROOTS)
    legs = []
    for sku in skus:
        leg = LEGS[sku]
        subsets = min(leg.shards, counts[sku]) if roots and counts is not None else leg.shards
        flags = " ".join(f"-p {p}" for p in leg.platforms)
        for subset in range(1, subsets + 1):
            legs.append(
                {
                    "sku": sku,
                    "subset": subset,
                    "subsets": subsets,
                    "label": leg.label,
                    "platform_flags": flags,
                    "roots": args,
                }
            )
    return legs


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--base", help="base revision; omit for the full matrix")
    ap.add_argument("--head", default="HEAD")
    ap.add_argument("--github-output", action="store_true",
                    help="append matrix=<json> to $GITHUB_OUTPUT")
    args = ap.parse_args(argv)

    paths: list[str] = []
    if args.base:
        try:
            diff = subprocess.run(
                ["git", "diff", "--name-only", "--no-renames", args.base, args.head],
                check=True, capture_output=True, text=True, encoding="utf-8",
            ).stdout
            paths = [p for p in diff.splitlines() if p]
        except (OSError, subprocess.CalledProcessError):
            paths = []  # fail safe: full matrix
    roots = narrowed_roots(paths, REPO) if paths else None
    if roots == []:
        legs = []
    else:
        counts = config_counts(roots, REPO) if roots else None
        if counts is None:
            legs = matrix(affected_skus(paths))
        else:
            legs = matrix(affected_skus(paths), roots, counts)
    text = json.dumps(legs, separators=(",", ":"))
    print(f"select_aen_twister: {len(legs)} leg(s)", file=sys.stderr)
    if args.github_output:
        with open(os.environ["GITHUB_OUTPUT"], "a", encoding="utf-8") as fh:
            fh.write(f"matrix={text}\n")
    else:
        print(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
