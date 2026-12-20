#!/usr/bin/env python3
# Copyright 2026 Alp Lab AB
# SPDX-License-Identifier: Apache-2.0
"""
Byte-for-byte `--emit` snapshot regression gate.

The planner of record (`scripts/alp_orchestrate.py`) is being modularized
into a layered package (issue #285).  A refactor must change *shape*, never
*behaviour*: the `--emit` surfaces the IDE/CLI consume (ADR 0014) have to
stay byte-identical.  This gate pins them.

For each (board.yaml, emit-mode) case it runs the emitter and compares the
output, byte-for-byte, to a committed golden under
`tests/fixtures/emit-snapshots/`. Machine-specific absolute paths (the SDK
checkout root and orchestrator Python) are normalised so the goldens are
portable.

This is the explicit behaviour-pin the #285 extractions land against: an
extraction that moves code but keeps `--emit` identical is green here; one
that alters a byte fails immediately.

Usage:

    python3 scripts/check_emit_snapshots.py            # verify against goldens
    python3 scripts/check_emit_snapshots.py --update     # (re)write the goldens
"""
from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
SNAP_DIR = REPO / "tests" / "fixtures" / "emit-snapshots"
sys.path.insert(0, str(REPO / "scripts"))
# The orchestrator is now a package; invoke it as a module.  scripts/ goes on
# PYTHONPATH so the package + its `alp_project` sibling import both resolve
# (replaces the old file-path call to scripts/alp_orchestrate.py).
ORCH = [sys.executable, "-m", "alp_orchestrate"]
PROJ = [sys.executable, str(REPO / "scripts" / "alp_project.py")]

# (snapshot id, tool, board.yaml, emit mode).  Deterministic, write-free
# emits across the three vendor families -- the contract surfaces a refactor
# must preserve.  build-plan carries the SDK-root abs path (normalised below).
#
# Two families of cases:
#   * ORCH (`-m alp_orchestrate`) -- the multicore system-manifest / build-plan
#     surfaces.  build-plan embeds each slice's rendered `alp.conf`, so it also
#     pins `kconfig.py::_slice_alp_conf` byte-for-byte.
#   * PROJ (`alp_project.py`) -- the single-core `--emit` surfaces rendered by
#     `alp_project_emit.py` (dts overlay, native-sim overlay, hw-info header,
#     west libraries, carrier route/netlist) plus `zephyr-conf` (alp.conf for a
#     single core) and `os-topology` (the `loader.py::load_board_yaml`
#     resolution).  These are the seams the #673 alp_project_emit / kconfig /
#     loader splits move; pinning them here is the Phase-0 characterization net
#     those extractions land against.
_PROJ_BOARDS = [
    # (short id, board.yaml).  One AEN E8 SKU, one V2N SKU, one native_sim.
    ("aen", "examples/aen/aen-analog-validate/board.yaml"),
    ("v2n", "examples/v2n/v2n-power-monitor/board.yaml"),
    ("nsim", "examples/peripheral-io/spi-slave/board.yaml"),
]
# Project-wide emit modes valid for every board above (zephyr-targeted).
_PROJ_MODES = [
    "zephyr-conf", "dts-overlay", "native-sim-overlay",
    "hw-info-h", "west-libraries",
]
# Carrier routing / topology emits -- meaningful only for the SoM boards with a
# resolved carrier (the native_sim board has none), so kept off `nsim`.
_PROJ_CARRIER_MODES = ["os-topology", "composed-route-table", "carrier-netlist"]

CASES = [
    ("rpmsg-aen.system-manifest",   ORCH, "examples/multicore/rpmsg-aen/board.yaml",            "system-manifest"),
    ("rpmsg-aen.build-plan",        ORCH, "examples/multicore/rpmsg-aen/board.yaml",            "build-plan"),
    ("rpmsg-v2n.system-manifest",   ORCH, "examples/multicore/rpmsg-v2n/board.yaml",            "system-manifest"),
    ("rpmsg-v2n.build-plan",        ORCH, "examples/multicore/rpmsg-v2n/board.yaml",            "build-plan"),
    ("hetero-offload.system-manifest", ORCH, "examples/multicore/heterogeneous-offload/board.yaml", "system-manifest"),
    ("hetero-offload.build-plan",      ORCH, "examples/multicore/heterogeneous-offload/board.yaml", "build-plan"),
    # `raw_shmem` ipc[] coverage (kconfig.py's `_emit_cross_core_shmem_cache`,
    # #1080 follow-up) -- build-plan embeds each slice's rendered alp.conf, so
    # this is the one fixture that would catch a regression on the
    # CONFIG_DCACHE=n-for-raw_shmem path; every other CASES entry above
    # declares only `rpmsg`/no `ipc:` at all.
    ("mproc-mailbox.system-manifest", ORCH, "examples/multicore/mproc-mailbox/board.yaml", "system-manifest"),
    ("mproc-mailbox.build-plan",      ORCH, "examples/multicore/mproc-mailbox/board.yaml", "build-plan"),
    # The remaining two tests/parity/oracle/*.build-plan.json fixtures
    # (seam-1's frozen 97ad481b oracle) that weren't otherwise covered by a
    # build-plan case above -- added so the seam-1 retune (dropping
    # config-artifact CONTENT from the comparator, #874 follow-up) has a
    # byte-for-byte golden standing in for every oracle board's emitted
    # alp.conf; see tests/parity/README.md.
    ("audio-i2s-tone.build-plan",   ORCH, "examples/audio/i2s-tone/board.yaml",                 "build-plan"),
    ("iot-fleet-ota.build-plan",    ORCH, "examples/connectivity/iot-fleet-ota/board.yaml",      "build-plan"),
    # #1359 coverage hole: none of the CASES above declares a curated
    # library PROJECT-WIDE (`libraries: [<name>]`, no `cores:` key) with an
    # `integration.zephyr.hw_backends` manifest section, which is exactly
    # why the project-wide/core-scoped Kconfig-widening bug shipped
    # invisibly through this gate. `coap-client-get` declares `libraries:
    # [coap]` project-wide and `coap.yaml` carries an `hw_backends` block,
    # so this pins `CONFIG_ALP_COAP_NO_TLS=y`
    # staying in the build-plan's rendered alp.conf for THIS declaration
    # form specifically.
    ("coap-client-get.build-plan",  ORCH, "examples/connectivity/coap-client-get/board.yaml",   "build-plan"),
    # `cameras:` -> -DSHIELD (Zephyr) / cmake-args.txt; pins the resolver
    # output in the plan's command and its rendered cmake-args artefact.
    ("camera-firstlight.build-plan", ORCH, "tests/fixtures/cameras-select/board.yaml",   "build-plan"),
    # `build.compiler: llvm` (#3200): image-scoped ZEPHYR_TOOLCHAIN_VARIANT
    # under sysbuild + toolchain.components + missingToolchainComponent.
    ("compiler-llvm.build-plan",    ORCH, "tests/fixtures/compiler-llvm/board.yaml",     "build-plan"),
    # Project-wide `build.compiler: llvm`: both M55 cores on Clang.
    ("compiler-llvm-dual.build-plan", ORCH, "tests/fixtures/compiler-llvm-dual/board.yaml", "build-plan"),
]
for _bid, _board in _PROJ_BOARDS:
    for _mode in _PROJ_MODES:
        CASES.append((f"proj-{_bid}.{_mode}", PROJ, _board, _mode))
    if _bid != "nsim":
        for _mode in _PROJ_CARRIER_MODES:
            CASES.append((f"proj-{_bid}.{_mode}", PROJ, _board, _mode))

# Keep R2 tested (#3155): one `composed-route-table` golden per AEN SKU with
# `som.hw_rev: r2` pinned in the fixture, so the R2 pad routing cannot change
# by accident when R3 lands (each SKU YAML carries its own `pad_routes:` copy,
# hence one case per SKU, not one per family).  The r1 case is the contrast:
# tests/scripts/test_emit_snapshot_hw_rev.py asserts r1 and r2 differ at
# exactly the pads aen/hw-revisions.yaml overrides, proving the goldens can
# tell revisions apart.  AEN r3 is `status: reserved` and refuses to emit, so
# it has no golden until it becomes buildable.
_HWREV_BOARDS = [
    "aen301-r2", "aen401-r2", "aen501-r2", "aen601-r2", "aen701-r2",
    "aen801-r2", "aen803-r2", "aen801-r1",
]
for _bid in _HWREV_BOARDS:
    CASES.append((
        f"hwrev-{_bid}.composed-route-table", PROJ,
        f"tests/fixtures/emit-snapshots/boards/{_bid}/board.yaml",
        "composed-route-table",
    ))
# Carrier revision (#3163): the 2641-R3 E1M EVK on an r2 SoM.  Pins that the
# board.yaml top-level `hw_rev: r3` reaches the route table, the DTS overlay
# and the alp.conf selector define; tests/scripts/test_emit_snapshot_hw_rev.py
# checks the r3 table differs from boards/aen801-r2's at exactly the macros
# e1m-evk.yaml lists under r3 `route_overrides:` / `route_removals:`.
for _mode in ("composed-route-table", "carrier-netlist", "dts-overlay",
              "zephyr-conf"):
    CASES.append((
        f"hwrev-evk-r3.{_mode}", PROJ,
        "tests/fixtures/emit-snapshots/boards/evk-r3/board.yaml", _mode,
    ))

# --emit scaffold (issue #864): a render_to_envelope(template, sku) render is
# a pure function of --template/--sku, not of a board.yaml -- `board` below
# is unused (alp_project.py dispatches scaffold before --input is ever
# read), kept as a real path only so `_emit`'s fixed `--input <board> --emit
# <mode>` invocation shape needs no special-casing. Pins the minimal
# template's E1M-V2N101 SKU-substitution (som.sku + preset) byte-for-byte.
CASES.append((
    "scaffold.minimal-v2n101", PROJ,
    "examples/peripheral-io/hello-world/board.yaml", "scaffold",
    ("--template", "minimal", "--sku", "E1M-V2N101"),
))
# peripheral's canonical board.yaml carries trailing inline comments on
# BOTH its `sku:` and `preset:` lines describing the AEN801/e1m-evk
# default (Fable review finding) -- this pins that the substitution
# drops the stale comment along with the value, not just the token.
# E1M-V2N101 is back in `peripheral`'s `supported.som_skus` (issue
# #876: `_derive_pin_renames` re-derives the `pins:` block's
# E1M-EVK-only pads to their E1M-X-EVK equivalents via the boards'
# shared `board_alias:` join, so this is a buildable scaffold again,
# not the dead-on-arrival one #864/#877 dropped this case for).
CASES.append((
    "scaffold.peripheral-v2n101", PROJ,
    "examples/peripheral-io/gpio-button-led/board.yaml", "scaffold",
    ("--template", "peripheral", "--sku", "E1M-V2N101"),
))
# sensor/edge-ai both re-derive a single `E1M_I2C0` -> `E1M_X_I2C0`
# pin (issue #876) -- new golden coverage, no prior case existed.
CASES.append((
    "scaffold.sensor-v2n101", PROJ,
    "examples/peripheral-io/i2c-master/board.yaml", "scaffold",
    ("--template", "sensor", "--sku", "E1M-V2N101"),
))
CASES.append((
    "scaffold.edge-ai-v2n101", PROJ,
    "examples/ai/cold-chain-monitor/board.yaml", "scaffold",
    ("--template", "edge-ai", "--sku", "E1M-V2N101"),
))
# multicore-mailbox (issue #1275): the first dual-Zephyr-core template --
# `supported.som_skus` is E1M-AEN801 ONLY (the one SKU with two Zephyr M
# cores), so this is a passthrough render, not a cross-family rename; pins
# the per-core CMakeLists.txt map (`_cmake_core_map`) leaving BOTH the
# root `CMakeLists.txt` (m55_hp, `./src` has no CMakeLists.txt of its own
# so it falls back to the project root) and `peer/CMakeLists.txt`
# (m55_he, self-contained) with their OWN `--core` literal untouched,
# rather than one rename applied blindly to every `*CMakeLists.txt` the
# template owns.
CASES.append((
    "scaffold.multicore-mailbox-aen801", PROJ,
    "examples/multicore/mproc-mailbox/board.yaml", "scaffold",
    ("--template", "multicore-mailbox", "--sku", "E1M-AEN801"),
))


def _normalize_path(text: str, path: str, token: str) -> str:
    """Replace raw, JSON-escaped, and forward-slash forms of one path."""
    for variant in (
        path.replace("\\", "\\\\"),  # JSON-escaped Windows path (do first)
        path,                            # raw path (POSIX / Windows)
        path.replace("\\", "/"),      # forward-slash Windows path
    ):
        text = text.replace(variant, token)
    return text


# A tokenised path's *tail* keeps the host separator: replacing the checkout
# root turns ``C:\...\alp-sdk\firmware\x`` into ``<SDK_ROOT>\\firmware\\x``
# (backslashes doubled by the JSON encoder) while the goldens -- written on
# Linux -- carry ``<SDK_ROOT>/firmware/x``.  Rewrite the separators that follow
# a token so the two hosts agree.  Only a token-led run is touched, so JSON
# escapes elsewhere in the payload are left alone; on POSIX the run contains no
# backslashes and the substitution is a no-op.
_TOKEN_TAIL_RE = re.compile(r"(<SDK_ROOT>|<PYTHON_EXECUTABLE>)((?:\\{1,2}[^\\\"\s,]+)+)")


def _normalize_token_tails(text: str) -> str:
    """Force forward slashes inside paths already reduced to a token."""
    return _TOKEN_TAIL_RE.sub(
        lambda m: m.group(1) + re.sub(r"\\{1,2}", "/", m.group(2)), text)


# `sdkCommit` is the emitting checkout's short git commit (build-plan
# provenance) -- it moves every commit, and a host without git emits `null`
# instead of a hash, so the value can never be byte-stable across the two
# hosts that write vs. check the goldens.  Reduce any value (hash or `null`)
# to a token.  `sdkVersion` is deliberately left real: it comes from
# metadata/sdk_version.yaml and only moves on a release bump, so it stays a
# meaningful, stable part of the golden.
_SDK_COMMIT_RE = re.compile(r'("sdkCommit":\s*)("[0-9a-f]+"|null)')

# A scaffolded README pins its doc links to a GitHub ref chosen by
# `alp_template._docs_ref()`: `v<version>` when metadata/sdk_version.yaml says
# `status: released` AND that tag RESOLVES in the local checkout, else `main`.
# The tag-resolution half makes the emitted bytes depend on the CHECKOUT, not
# the commit: a clone that fetched origin's tags emits `blob/v0.16.0/`, while a
# shallow / `--no-tags` / tarball checkout of the very same commit emits
# `blob/main/` (same for the `tree/` form used for directory links).  That
# is the machine-specific class this module already
# the gate unwinnable: the goldens were written from a tagless checkout, so
# every tagged checkout failed four scaffold snapshots with no code change in
# sight (alp-sdk#1738).  Tokenise it so the goldens pin the LINK SHAPE -- what
# this gate is actually for -- instead of re-drifting at every release tag.
_DOCS_REF_RE = re.compile(
    r"(https://github\.com/alplabai/alp-sdk/(?:blob|tree)/)"
    r"(main|v\d+\.\d+\.\d+(?:-[0-9A-Za-z.]+)?)(/)")


def _normalize_provenance(text: str) -> str:
    """Replace the volatile per-commit ``sdkCommit`` value with a stable token."""
    return _SDK_COMMIT_RE.sub(r'\1"<SDK_COMMIT>"', text)


def _normalize_docs_ref(text: str) -> str:
    """Replace the checkout-dependent scaffold doc-link ref with a token."""
    return _DOCS_REF_RE.sub(r"\1<DOCS_REF>\3", text)


def _normalize_host_paths(text: str, repo: str, python: str) -> str:
    """Replace host-specific SDK and Python paths with stable tokens.

    ``build-plan`` output is JSON, so a Windows checkout root
    (``C:\\Users\\...\\alp-sdk``) appears with its backslashes doubled inside
    JSON strings.  Normalising only the raw ``repo`` string leaves those
    JSON-escaped absolute paths in the emitted snapshot, which breaks the
    byte-for-byte gate on Windows even though the committed goldens use
    ``<SDK_ROOT>``.  Cover the JSON-escaped form and the forward-slash form as
    well as the raw path. The Python executable added to Zephyr commands by
    issue #787 needs the same treatment. On POSIX the variants collapse to
    their raw paths, so the Linux output is unchanged apart from tokenisation.
    The per-commit ``sdkCommit`` provenance value is tokenised too so the
    goldens don't churn on every commit.
    """
    text = _normalize_path(text, repo, "<SDK_ROOT>")
    text = _normalize_path(text, python, "<PYTHON_EXECUTABLE>")
    text = _normalize_provenance(text)
    text = _normalize_docs_ref(text)
    return _normalize_token_tails(text)


def _emit(tool: Path, board: str, mode: str, extra: tuple[str, ...] = ()) -> str:
    """Run the emitter from the repo root; normalise the SDK-root path.

    `extra` appends extra CLI args after `--emit <mode>` -- e.g.
    scaffold's `--template <id> --sku <SKU>` (issue #864).
    """
    env = {**os.environ, "PYTHONIOENCODING": "utf-8"}
    scripts_dir = str(REPO / "scripts")
    env["PYTHONPATH"] = (
        scripts_dir + os.pathsep + env["PYTHONPATH"]
        if env.get("PYTHONPATH") else scripts_dir
    )
    rv = subprocess.run(
        [*tool, "--input", board, "--emit", mode, *extra],
        capture_output=True, text=True, encoding="utf-8", cwd=REPO, check=False, env=env)
    if rv.returncode != 0:
        raise SystemExit(f"check_emit_snapshots: emit failed for {board} "
                         f"--emit {mode} (rc={rv.returncode}):\n{rv.stderr}")
    return _normalize_host_paths(rv.stdout, str(REPO), sys.executable)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--update", action="store_true",
                    help="rewrite the golden snapshots instead of checking")
    args = ap.parse_args()
    SNAP_DIR.mkdir(parents=True, exist_ok=True)

    stale: list[str] = []
    for case in CASES:
        snap_id, tool, board, mode, *rest = case
        extra: tuple[str, ...] = rest[0] if rest else ()
        got = _emit(tool, board, mode, extra)
        golden = SNAP_DIR / f"{snap_id}.snap"
        if args.update:
            golden.write_text(got, encoding="utf-8", newline="")
            print(f"wrote {golden.relative_to(REPO)}")
            continue
        if not golden.is_file():
            stale.append(f"{snap_id}: no golden (run --update)")
            print(f"MISS {snap_id}")
        elif golden.read_text(encoding="utf-8") != got:
            stale.append(f"{snap_id}: emit differs from golden")
            print(f"DIFF {snap_id}")
        else:
            print(f"OK   {snap_id}")

    if args.update:
        print(f"\nupdated {len(CASES)} snapshot(s).")
        return 0
    if stale:
        print(f"\ncheck_emit_snapshots: {len(stale)} snapshot(s) changed -- a "
              f"refactor must keep --emit byte-identical.  If the change is "
              f"intentional, re-run with --update and review the diff.",
              file=sys.stderr)
        for s in stale:
            print(f"  · {s}", file=sys.stderr)
        return 1
    print(f"\ncheck_emit_snapshots: {len(CASES)} --emit surface(s) byte-identical.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
