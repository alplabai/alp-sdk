# SPDX-License-Identifier: Apache-2.0
"""
Unit tests for scripts/alp_orchestrate/ -- `--emit build-plan` (the
Wave C consumer contract: the `alp` CLI consumes this JSON instead of
re-implementing the planner), plus its app-path-anchoring (#596) and
Yocto app-only-target (#597) regression guards.

Split out of the orchestrator test suite as part of issue #460 / #673
Phase 3 (module-size reduction).

Run locally:

    python -m pytest tests/scripts/test_orchestrate_buildplan.py -v
"""

from __future__ import annotations

import shutil
import sys
from pathlib import Path

import pytest
import yaml

sys.path.insert(0, str(Path(__file__).resolve().parent))

from _orchestrate_support import REPO, V2N_HAPPY, _write_board  # noqa: E402

from alp_orchestrate import load_board_yaml  # noqa: E402


# ---------------------------------------------------------------------
# --emit build-plan (the Wave C consumer contract: the `alp` CLI
# consumes this JSON instead of re-implementing the planner).
# Settled 2026-06-04 with the alp-sdk-vscode team:
#   * camelCase keys, schemaVersion'd independently of board.yaml;
#   * GeneratedFile entries MUST carry `contents` (CLI materialise
#     stays pure IO);
#   * no `inputHash` (the CLI recomputes its cache key) and no
#     `sequential` (parallelism policy belongs to the CLI scheduler);
#   * one slice per non-`off` core; command-less slices carry
#     `command: null` + a warning instead of being dropped.
# ---------------------------------------------------------------------


# Top-level `emit_build_plan` envelope keys whose value is read from ambient
# process/repository state AT CALL TIME rather than derived from the
# `project` / `board_yaml` / `build_root` inputs a comparison test varies.
# Verified by tracing `emit_build_plan`'s full call graph (buildplan.py plus
# every helper it reaches in headers.py / kconfig.py / secure.py /
# orchestrator.py) for subprocess/time/env/hostname reads -- the only such
# call site in the whole reachable set is `buildplan._sdk_commit`.
#
#   * `sdkCommit` -- `_sdk_commit()` shells out to a live `git -C <repo>
#     rev-parse --short HEAD` on every single call.  Any concurrent commit,
#     rebase, or branch switch in the same worktree between two calls moves
#     it, with nothing to do with either call's inputs -- this is the exact
#     2026-09-06 failure (issue #2014):
#     `{'sdkCommit': '3dadd4584'} != {'sdkCommit': 'a284f7647'}`, every other
#     key byte-identical.  Whole-envelope equality across two calls
#     therefore asserts a property ("nothing else touched the checkout
#     meanwhile") this test was never meant to guard.
#
# `sdkVersion` (`_sdk_commit`'s neighbour, `_sdk_version()`) is deliberately
# NOT in this set even though it is also a call-time repository read: it
# comes from `metadata/sdk_version.yaml` and only moves on a deliberate
# release-version bump (`scripts/bump_version.py`), never as a side effect
# of ordinary concurrent commit/rebase/branch-switch activity -- the same
# asymmetry `scripts/check_emit_snapshots.py::_normalize_provenance` already
# encodes for the golden-snapshot gate (it tokenises `sdkCommit` but
# "deliberately left [sdkVersion] real"). Adding it here too would be an
# over-broad exclusion, not a verified one: it would mask a real regression
# where `sdkVersion` genuinely goes wrong.
#
# `tests/parity/seam1_field_diff.py:350-355` drops `sdkVersion` too, which
# looks like a contradiction of the paragraph above until the comparison it
# is doing is named: that harness diffs a FROZEN cross-release oracle
# (`tests/parity/oracle/*.json`, pinned to whatever SDK version was checked
# out when the oracle was captured, e.g. 0.11.1) against a fresh emit from
# THIS checkout's version (e.g. 0.16.0) -- `sdkVersion` is GUARANTEED to
# differ there, by construction, on every version-bump PR since the oracle
# was last regenerated, with zero shape change. Dropping it is correct for
# that comparison for exactly the opposite reason `sdkVersion` stays in
# THIS file's comparisons: here both calls run back-to-back against the
# SAME checkout, so `sdkVersion` differing would be a real signal, not
# guaranteed noise.
_ENV_DERIVED_ENVELOPE_FIELDS = frozenset({"sdkCommit"})


def _without_env_derived_fields(plan: dict) -> dict:
    """A copy of a parsed build-plan envelope minus
    `_ENV_DERIVED_ENVELOPE_FIELDS` -- the single helper every
    whole-envelope comparison test in this file must route through, so the
    exclusion can never silently drift out of lockstep between call
    sites."""
    return {k: v for k, v in plan.items() if k not in _ENV_DERIVED_ENVELOPE_FIELDS}


V2N_BOOT_MCUBOOT = """
som:
  sku: E1M-V2N101

cores:
  m33_sm:
    os: zephyr
    app: ./m33

boot:
  method: mcuboot
  signing:
    algorithm: rsa2048
    key_file: keys/dev_rsa.pem
"""


def _write_boot_board(tmp_path: Path, name: str = "board.yaml") -> Path:
    """Write V2N_BOOT_MCUBOOT plus the key its `key_file:` names, since the
    planner refuses a signing key that is not a file."""
    (tmp_path / "keys").mkdir(exist_ok=True)
    (tmp_path / "keys" / "dev_rsa.pem").write_text("pem", encoding="utf-8")
    return _write_board(tmp_path, V2N_BOOT_MCUBOOT, name=name)


V2N_OFF_AND_COMMANDLESS = """
som:
  sku: E1M-V2N101

cores:
  a55_cluster:
    os: 'off'
  m33_sm:
    os: zephyr
"""


def test_emit_build_plan_happy(tmp_path: Path) -> None:
    """The plan carries the settled top-level shape, one slice per
    non-off core (sorted), the exact tool command per slice, and
    contents-bearing artefacts."""
    import json as _json
    from alp_orchestrate import emit_build_plan

    path = _write_board(tmp_path, V2N_HAPPY)
    project = load_board_yaml(path)
    out = emit_build_plan(project, board_yaml=path,
                          build_root=Path("build"))
    plan = _json.loads(out)

    assert plan["schemaVersion"] == 1
    assert plan["sku"] == "E1M-V2N101"
    assert plan["boardYaml"] == path.as_posix()
    assert plan["buildRoot"] == "build"
    assert isinstance(plan["warnings"], list)

    # Settled schema decisions: the CLI owns cache keys + parallelism.
    assert "sequential" not in plan
    for s in plan["slices"]:
        assert "inputHash" not in s

    # Slices sorted by coreId, one per non-off core.
    assert [s["coreId"] for s in plan["slices"]] == \
        ["a55_cluster", "m33_sm"]

    m33 = next(s for s in plan["slices"] if s["coreId"] == "m33_sm")
    assert m33["backend"] == "zephyr"
    assert m33["buildDir"] == "build/m33_sm-zephyr"
    assert m33["command"]["tool"] == "west"
    assert m33["command"]["args"][:2] == ["build", "-b"]
    # #3217: every Zephyr slice passes the board.yaml PSA key-slot count
    # (empty when unset) for the configure guard; checked, then dropped.
    assert m33["command"]["args"][-1] == "-DALP_PSA_KEY_SLOTS="
    m33_args = m33["command"]["args"][:-1]
    assert m33_args[-4] == "--"
    # Issue #865: a literal ${PYTHON} token, not a baked-in sys.executable --
    # tan-cli substitutes its own interpreter at materialise time.
    assert m33_args[-3] == "-DPython3_EXECUTABLE=${PYTHON}"
    # Option A (#871): non-sysbuild Zephyr slices wire the per-core
    # alp.conf via -DEXTRA_CONF_FILE (${PROJECT_ROOT}-tokened, #865).
    assert m33_args[-2].startswith("-DEXTRA_CONF_FILE=")
    assert m33_args[-2].endswith(f"/{m33['buildDir']}/alp.conf")
    # #3200: every Zephyr slice names its compiler for the configure guard.
    assert m33_args[-1] == "-DALP_REQUESTED_COMPILER=gnu"
    assert m33["command"]["cwd"] == m33["buildDir"]
    assert m33["env"]["ALP_SDK_ROOT"]
    confs = {a["path"]: a["contents"] for a in m33["configArtefacts"]}
    assert "build/m33_sm-zephyr/alp.conf" in confs
    assert "CONFIG_ALP_SDK=y" in confs["build/m33_sm-zephyr/alp.conf"]

    a55 = next(s for s in plan["slices"] if s["coreId"] == "a55_cluster")
    assert a55["backend"] == "yocto"
    assert a55["command"]["tool"] == "bitbake"
    assert a55["command"]["args"] == ["alp-image-edge"]
    confs = {a["path"]: a["contents"] for a in a55["configArtefacts"]}
    assert "build/a55_cluster-yocto/local.conf" in confs
    assert confs["build/a55_cluster-yocto/local.conf"].strip()

    # Shared artefacts carry contents (the CLI byte-writes them).
    shared = {a["path"]: a["contents"] for a in plan["sharedArtefacts"]}
    assert "build/generated/alp/system_ipc.h" in shared
    assert "build/generated/dts-reservations.dtsi" in shared
    assert "build/generated/dts-partitions.dtsi" in shared
    for contents in shared.values():
        assert contents.strip()


def test_emit_build_plan_python_executable_uses_forward_slashes(
    tmp_path: Path, monkeypatch,
) -> None:
    """Issue #865: the Zephyr slice bakes a literal `${PYTHON}` token, never
    `sys.executable` -- the historical Windows backslash / CMake
    `Invalid character escape '\\U'` bug (found via the tan<->alp-sdk e2e
    build) is now tan-cli's problem to forward-slash when it substitutes
    its own resolved interpreter, not the SDK's. Monkeypatching
    `sys.executable` here must have NO effect on the emitted arg -- proof
    the SDK never reads it for this field any more."""
    import sys as _sys
    import json as _json
    from alp_orchestrate import emit_build_plan

    monkeypatch.setattr(_sys, "executable",
                        r"C:\Users\x\.venv\Scripts\python.exe")
    path = _write_board(tmp_path, V2N_HAPPY)
    project = load_board_yaml(path)
    plan = _json.loads(emit_build_plan(
        project, board_yaml=path, build_root=Path("build")))

    m33 = next(s for s in plan["slices"] if s["backend"] == "zephyr")
    pyexe = next(a for a in m33["command"]["args"]
                 if a.startswith("-DPython3_EXECUTABLE="))
    assert "\\" not in pyexe
    assert pyexe == "-DPython3_EXECUTABLE=${PYTHON}"


def test_emit_build_plan_carries_sdk_provenance(tmp_path: Path) -> None:
    """The envelope's `sdkVersion`/`sdkCommit` (additive, ADR 0014 -- no
    schemaVersion bump) trace a plan back to the planner that produced it:
    `sdkVersion` matches metadata/sdk_version.yaml's `version:` verbatim,
    and `sdkCommit` is either a lowercase-hex git commit or null.

    This is the ONE place in the file that checks `sdkCommit`'s shape --
    `test_emit_build_plan_app_paths_independent_of_cwd` (#2014) excludes
    the field from its whole-envelope comparison rather than re-asserting
    its shape here a second time.

    `None` IS a legitimate value, not a swallowed failure: `_sdk_commit()`
    (`buildplan.py:337-354`) returns it only when the `git` subprocess call
    itself raises (`CalledProcessError`/`OSError` -- no `git` binary, no
    `.git` dir, e.g. a wheel-installed CLI with no checkout), never as a
    silent fallback from a call that actually ran. That degrade path has
    its own dedicated, isolated test --
    `test_sdk_commit_degrades_to_none_when_git_unavailable` monkeypatches
    `subprocess.run` to raise and asserts `_sdk_commit() is None` directly
    -- so tolerating `None` here does not hide a regression in that path;
    it just means this end-to-end test doesn't re-assert which of the two
    documented outcomes a real git checkout happens to produce."""
    import json as _json
    import re
    from alp_orchestrate import emit_build_plan

    path = _write_board(tmp_path, V2N_HAPPY)
    project = load_board_yaml(path)
    plan = _json.loads(emit_build_plan(
        project, board_yaml=path, build_root=Path("build")))

    sdk_version_yaml = (REPO / "metadata" / "sdk_version.yaml").read_text(
        encoding="utf-8")
    want_version = re.search(
        r"^version:\s*(\S+)", sdk_version_yaml, re.MULTILINE).group(1)
    assert plan["sdkVersion"] == want_version
    assert plan["sdkCommit"] is None or re.fullmatch(
        r"[0-9a-f]+", plan["sdkCommit"])


def test_sdk_commit_degrades_to_none_when_git_unavailable(monkeypatch) -> None:
    """`_sdk_commit` never raises -- a missing `git` binary (or any
    subprocess failure) degrades to `None`, matching `build_receipt.
    _git_rev`'s robustness."""
    import subprocess
    from alp_orchestrate.buildplan import _sdk_commit

    def _raise(*a, **kw):
        raise FileNotFoundError("git")

    monkeypatch.setattr(subprocess, "run", _raise)
    assert _sdk_commit() is None


def test_sdk_version_degrades_to_none_when_metadata_missing(monkeypatch) -> None:
    """`_sdk_version` never raises -- an unreadable/absent
    `metadata/sdk_version.yaml` (e.g. packaged as a wheel with no adjacent
    metadata tree) degrades to `None`, matching `alp_cli._version`'s OSError
    guard, so provenance is best-effort and the emit never fails on it."""
    from pathlib import Path as _Path
    from alp_orchestrate.buildplan import _sdk_version

    def _raise(self, *a, **kw):
        raise FileNotFoundError("metadata/sdk_version.yaml")

    monkeypatch.setattr(_Path, "read_text", _raise)
    assert _sdk_version() is None


def test_emit_build_plan_stock_shim_resolves_to_sdk_app(tmp_path: Path) -> None:
    """A core left on the stock M-core shim (app: alp-stock-shim) gets a
    normal west command pointed at the SDK-owned shim app."""
    import json as _json
    from alp_orchestrate import emit_build_plan

    board = """
name: stock-shim-board
som:
  sku: E1M-V2N101
  hw_rev: r1

cores:
  m33_sm:
    os: zephyr
    app: alp-stock-shim
"""
    path = _write_board(tmp_path, board)
    project = load_board_yaml(path)
    out = emit_build_plan(project, board_yaml=path, build_root=Path("build"))
    plan = _json.loads(out)

    m33 = next(s for s in plan["slices"] if s["coreId"] == "m33_sm")
    assert m33["command"]["tool"] == "west"
    assert m33["command"]["args"][:3] == [
        "build",
        "-b",
        "alp_e1m_v2n101_m33_sm/r9a09g056n48gbg/cm33",
    ]
    # No explicit `-d`: west's default output (<cwd>/build) is reconciled by
    # the consumer, so the app dir follows the board directly (finding M14).
    # ${SDK_ROOT}-tokened (#865): the stock shim lives in the SDK checkout,
    # not the project.
    assert m33["command"]["args"][3] == "${SDK_ROOT}/firmware/alp-stock-shim"
    assert m33["command"]["cwd"] == "build/m33_sm-zephyr"

    stock_warns = [w for w in plan["warnings"]
                   if w["code"] == "stock-shim-unimplemented"]
    assert stock_warns == []

    # Carried, not dropped: the slice still ships its alp.conf artefact.
    assert any(a["path"].endswith("alp.conf")
               for a in m33["configArtefacts"])


def test_emit_build_plan_deterministic(tmp_path: Path, monkeypatch) -> None:
    """Spec parity with the other emits: byte-identical re-runs -- the
    actual serialized bytes (key order, `indent=2`, the trailing newline
    `emit_build_plan` appends), not just the parsed fields. `_sdk_commit`
    is pinned to a constant (issue #2014) rather than excluded from the
    comparison: a concurrent commit landing in the same worktree between
    the two calls below would otherwise move `sdkCommit` for a reason that
    has nothing to do with THIS emitter's own determinism for a fixed set
    of inputs, the property under test -- but pinning beats excluding here,
    for free: unlike the CWD-independence test below, this test owns both
    calls back-to-back with no real work in between, so one monkeypatched
    return value covers both and the byte-identity claim stays intact for
    every field, `sdkCommit` included."""
    import json as _json
    from alp_orchestrate import buildplan, emit_build_plan

    monkeypatch.setattr(buildplan, "_sdk_commit", lambda: "0000000")
    path = _write_board(tmp_path, V2N_HAPPY)
    out_a = emit_build_plan(load_board_yaml(path), board_yaml=path,
                            build_root=Path("build"))
    out_b = emit_build_plan(load_board_yaml(path), board_yaml=path,
                            build_root=Path("build"))
    assert out_a == out_b
    assert _json.loads(out_a)["sdkCommit"] == "0000000"


def test_emit_build_plan_writes_nothing(
    tmp_path: Path, monkeypatch
) -> None:
    """The emit is pure -- no build dirs, no config files, nothing."""
    from alp_orchestrate import emit_build_plan

    monkeypatch.chdir(tmp_path)
    path = _write_board(tmp_path, V2N_HAPPY)
    project = load_board_yaml(path)
    emit_build_plan(project, board_yaml=path, build_root=Path("build"))
    assert [p.name for p in tmp_path.iterdir()] == ["board.yaml"]


# test_emit_build_plan_matches_materialiser hangs indefinitely on
# Windows-native py>=3.14 ONLY (#840) -- not reproducible on Windows
# py3.11 or any CI runner (a py3.14-specific interpreter regression, not
# a product bug: the compared path is pure Python, no subprocess). The
# byte-parity contract it asserts still runs on every other runner
# (Linux + Windows py<3.14 python-smoke), so coverage is unchanged.
@pytest.mark.skipif(
    sys.platform == "win32" and sys.version_info[:2] >= (3, 14),
    reason="hangs on Windows-native py>=3.14 only; see #840",
)
def test_emit_build_plan_matches_materialiser(tmp_path: Path) -> None:
    """By-construction parity: every artefact the plan carries is
    byte-identical to `_shared_artefacts`/`_slice_config_artefact` --
    the same pure helpers an external materialiser reads from (the
    contract promised to the CLI side; ADR-0020 Phase 4 retired the
    SDK-side materialiser itself, so this checks the shared source
    functions directly instead of a real on-disk write)."""
    import json as _json
    from alp_orchestrate import (DtsOverlayUnavailable, HwInfoUnavailable,
                                 emit_build_plan)
    from alp_orchestrate.buildplan import (_shared_artefacts,
                                           _slice_cmake_args_artefact,
                                           _slice_config_artefact,
                                           _slice_dts_overlay_artefact,
                                           _slice_hw_info_artefact,
                                           _slice_west_libs_artefact)

    path = _write_board(tmp_path, V2N_HAPPY)
    build_root = tmp_path / "build"
    project = load_board_yaml(path)

    plan = _json.loads(emit_build_plan(
        project, board_yaml=path, build_root=build_root))

    want_shared = {p.as_posix(): c
                   for p, c in _shared_artefacts(project, build_root)}
    got_shared = {a["path"]: a["contents"] for a in plan["sharedArtefacts"]}
    assert got_shared == want_shared

    for s in plan["slices"]:
        slice_ = project.cores[s["coreId"]]
        artefact = _slice_config_artefact(project, slice_)
        want_confs = {}
        if artefact is not None:
            name, contents = artefact
            want_confs[f"{s['buildDir']}/{name}"] = contents
        try:
            extra = _slice_dts_overlay_artefact(project, slice_)
        except DtsOverlayUnavailable:
            extra = None  # the plan carries a `dts-overlay-unavailable` warning
        blocked_baremetal = (s["command"] is None
                             and slice_.os == "baremetal")
        if extra is not None and not blocked_baremetal:
            want_confs[f"{s['buildDir']}/{extra[0]}"] = extra[1]
        extra = _slice_cmake_args_artefact(project, slice_)
        if extra is not None and not blocked_baremetal:
            want_confs[f"{s['buildDir']}/{extra[0]}"] = extra[1]
        try:
            extra = _slice_hw_info_artefact(project, slice_)
        except HwInfoUnavailable:
            extra = None  # the plan carries a `hw-info-unavailable` warning
        if extra is not None and not blocked_baremetal:
            want_confs[f"{s['buildDir']}/{extra[0]}"] = extra[1]
        extra = _slice_west_libs_artefact(project, slice_)
        if extra is not None and not blocked_baremetal:
            want_confs[f"{s['buildDir']}/{extra[0]}"] = extra[1]
        got_confs = {a["path"]: a["contents"] for a in s["configArtefacts"]}
        assert got_confs == want_confs


def test_emit_build_plan_off_core_excluded_commandless_warns(
    tmp_path: Path,
) -> None:
    """`off` cores never enter the plan; a slice the script cannot
    yet build is carried with `command: null` plus a machine-readable
    warning, so the CLI can still report the core."""
    import json as _json
    from alp_orchestrate import emit_build_plan

    path = _write_board(tmp_path, V2N_OFF_AND_COMMANDLESS)
    project = load_board_yaml(path)
    # Simulate a SoM whose topology hasn't pinned this core's Zephyr
    # board target yet (the pending-HW-config TBD case): the loader
    # permits `board: None` for zephyr -- only `app:` is enforced --
    # and _slice_command then has nothing to hand `west build -b`.
    project.cores["m33_sm"].board = None
    # Use a real app so this isolates the board-missing -> no-command path;
    # the SoM preset would otherwise default this M-core to the stock shim,
    # which has its own warning code (see test_emit_build_plan_stock_shim_skipped).
    project.cores["m33_sm"].app = "./m33"
    plan = _json.loads(emit_build_plan(
        project, board_yaml=path, build_root=Path("build")))

    assert [s["coreId"] for s in plan["slices"]] == ["m33_sm"]
    m33 = plan["slices"][0]
    assert m33["command"] is None
    codes = [(w["code"], w.get("coreId")) for w in plan["warnings"]]
    assert ("no-command", "m33_sm") in codes


AEN701_NO_BOARD_TREE = """
som:
  sku: E1M-AEN701

cores:
  m55_hp:
    app: ./src
"""


def test_emit_build_plan_missing_board_tree_blocks_command_not_dropped(
    tmp_path: Path,
) -> None:
    """`E1M-AEN701`'s `topology.m55_hp.board:` names
    `alp_e1m_aen701_m55_hp`, which has no tree under `zephyr/boards/alp/`
    (issue #999's own finding, one layer down at emit time): the plan
    must never carry a `west build -b alp_e1m_aen701_m55_hp` command --
    Zephyr's own board lookup is guaranteed to reject it with "No board
    named ... Invalid BOARD". The slice is still carried (never dropped)
    with `command: null` plus a `board-tree-missing` warning naming the
    SKU, core, and the board it wanted -- the customer's own terms, not
    just an internal code. The message deliberately does NOT enumerate
    the boards that DO exist (issue #999 review finding): that would
    make one SKU's plan text depend on every other SKU's board tree, so
    an unrelated bring-up landing a new tree would redden this SKU's
    frozen fixtures."""
    import json as _json
    from alp_orchestrate import emit_build_plan

    path = _write_board(tmp_path, AEN701_NO_BOARD_TREE)
    plan = _json.loads(emit_build_plan(
        load_board_yaml(path), board_yaml=path, build_root=Path("build")))

    m55_hp = next(s for s in plan["slices"] if s["coreId"] == "m55_hp")
    assert m55_hp["command"] is None

    warning = next(w for w in plan["warnings"] if w["coreId"] == "m55_hp")
    assert warning["code"] == "board-tree-missing"
    assert "E1M-AEN701" in warning["message"]
    assert "m55_hp" in warning["message"]
    assert "alp_e1m_aen701_m55_hp" in warning["message"]
    # Not enumerated in the message text (still available on the raised
    # exception's `.real_boards` attribute for a caller that wants it).
    assert "alp_e1m_aen801_m55_hp" not in warning["message"]


AEN_A32_STOCK_DEFAULT = """
som:
  sku: {sku}

cores:
  m55_hp:
    os: "off"
  m55_he:
    os: "off"
"""


@pytest.mark.parametrize(
    ("sku", "machine", "expect_in_message", "expect_not_in_message"),
    [
        # e1m-aen501/601/803-a32 ship NO meta-alp-sdk/conf/machine/*.conf
        # at all -- the "strictly more unbuildable" class; only #1971
        # applies (there is no broken/commented-out `require` to blame,
        # so no #1968). AEN803 is the bench module #1982 itself names.
        ("E1M-AEN501", "e1m-aen501-a32", ("#1971",), ("#1968",)),
        ("E1M-AEN601", "e1m-aen601-a32", ("#1971",), ("#1968",)),
        ("E1M-AEN803", "e1m-aen803-a32", ("#1971",), ("#1968",)),
        # e1m-aen701-a32 ships a conf but its `require` is commented out
        # pending meta-alif-ensemble being vendored -- also #1971 only.
        ("E1M-AEN701", "e1m-aen701-a32", ("#1971",), ("#1968",)),
        # e1m-aen801-a32 ships a conf with an ACTIVE `require` naming a
        # file absent upstream -- the one class that also cites #1968.
        ("E1M-AEN801", "e1m-aen801-a32", ("#1968", "#1971"), ()),
    ],
)
def test_emit_build_plan_aen_a32_machine_unbuildable_blocks_command(
    tmp_path: Path,
    sku: str,
    machine: str,
    expect_in_message: tuple[str, ...],
    expect_not_in_message: tuple[str, ...],
) -> None:
    """Every AEN A32 cluster's default topology (`app: alp-image-edge`,
    `machine: <sku>-a32`) is the `STOCK_IMAGE_APP` token, exempt from
    the `recipe:` requirement -- but all five AEN SoMs that declare a
    `topology.a32_cluster.machine:` (`E1M-AEN{501,601,701,801,803}`)
    are known-non-buildable MACHINEs (issue #1982), split into two
    failure classes covered here so neither regresses silently: AEN701
    and AEN801 ship a conf with a broken or commented-out `require`;
    AEN501/601/803 (the bench module) ship no conf at all. The plan
    must never carry `bitbake alp-image-edge` for any of them -- the
    slice is still carried (never dropped) with `command: null` plus a
    `yocto-machine-unbuildable` warning naming the blocking issues.
    Regression: before this was parametrized, only AEN801 (the lead
    part, not the bench module) had end-to-end coverage."""
    import json as _json
    from alp_orchestrate import emit_build_plan

    path = _write_board(tmp_path, AEN_A32_STOCK_DEFAULT.format(sku=sku))
    plan = _json.loads(emit_build_plan(
        load_board_yaml(path), board_yaml=path, build_root=Path("build")))

    a32 = next(s for s in plan["slices"] if s["coreId"] == "a32_cluster")
    assert a32["command"] is None

    warning = next(w for w in plan["warnings"] if w["coreId"] == "a32_cluster")
    assert warning["code"] == "yocto-machine-unbuildable"
    assert machine in warning["message"]
    for needle in expect_in_message:
        assert needle in warning["message"]
    for needle in expect_not_in_message:
        assert needle not in warning["message"]


def test_real_zephyr_board_names_lists_every_shipped_tree() -> None:
    """No test named the actual members of `_real_zephyr_board_names`,
    only that ONE of them showed up in a warning message -- a regression
    that dropped every board but one would still pass that check. Pin
    the full set."""
    from alp_orchestrate.orchestrator import REPO, _real_zephyr_board_names

    assert _real_zephyr_board_names(REPO) == {
        "alp_e1m_aen401_m55_hp", "alp_e1m_aen601_m55_hp",
        "alp_e1m_aen801_m55_he", "alp_e1m_aen801_m55_hp",
        "alp_e1m_aen803_m55_he", "alp_e1m_aen803_m55_hp",
        "alp_e1m_v2m101_m33_sm", "alp_e1m_v2n101_m33_sm",
        "alp_e1m_v2m104_m33_sm", "alp_e1m_v2n104_m33_sm",
    }


def test_real_zephyr_board_names_raises_on_corrupt_board_yml(
    tmp_path: Path,
) -> None:
    """A broken `board.yml` must crash loudly (matching
    `check_board_target_tree_parity.py`'s `_load_real_board_names`,
    which has no such guard), never silently drop that board from the
    real set -- a swallowed `yaml.YAMLError` here would misreport a
    board whose tree DOES exist (e.g. the lead part AEN801) as missing,
    with the wrong root cause: 'bring-up hasn't happened yet' instead of
    'this board.yml is broken'."""
    from alp_orchestrate.orchestrator import _real_zephyr_board_names

    board_dir = tmp_path / "zephyr" / "boards" / "alp" / "e1m_aen801_m55_hp"
    board_dir.mkdir(parents=True)
    (board_dir / "board.yml").write_text(
        "board: [unclosed", encoding="utf-8")

    with pytest.raises(yaml.YAMLError):
        _real_zephyr_board_names(tmp_path)


def test_emit_build_plan_carries_boot_sysbuild_conf(
    tmp_path: Path,
) -> None:
    """A `boot:` block surfaces as the build/alp_sysbuild.conf shared
    artefact (this also pins the fix for emit_sysbuild_conf never being
    wired into the shared-artefacts list)."""
    import json as _json
    from alp_orchestrate import emit_build_plan

    path = _write_boot_board(tmp_path)
    build_root = tmp_path / "build"
    plan = _json.loads(emit_build_plan(
        load_board_yaml(path), board_yaml=path, build_root=build_root))

    shared = {a["path"]: a["contents"] for a in plan["sharedArtefacts"]}
    sysbuild_path = (build_root / "alp_sysbuild.conf").as_posix()
    assert sysbuild_path in shared
    assert "SB_CONFIG_BOOTLOADER_MCUBOOT=y" in shared[sysbuild_path]


def test_zephyr_slice_command_wires_sysbuild_overlay(tmp_path: Path) -> None:
    """ADR 0014 Phase-3: a `boot:` block (-> build/alp_sysbuild.conf) makes
    the Zephyr slice command pass `--sysbuild` plus a `-DSB_CONF_FILE=`
    define naming that overlay; a project without one adds no sysbuild flag.

    SB_CONF_FILE must be ABSOLUTE and must sit after west's `--` separator:
    sysbuild resolves a relative SB_CONF_FILE against APP_DIR rather than the
    slice's cwd (issue #805).  Both shapes also pin CMake to the
    orchestrator's Python so a stale cache cannot select a west-less
    interpreter."""
    import json as _json
    from alp_orchestrate import emit_build_plan

    # With boot: -> sysbuild overlay emitted -> command carries the flags.
    path = _write_boot_board(tmp_path)
    plan = _json.loads(emit_build_plan(
        load_board_yaml(path), board_yaml=path, build_root=Path("build")))
    z = next(s for s in plan["slices"]
             if s["backend"] == "zephyr" and s["command"])
    args = z["command"]["args"]
    assert args[:2] == ["build", "-b"]
    assert "--sysbuild" in args
    # The relative board.yaml `key_file` is passed as an anchored -D (#2950),
    # not left bare-relative in the overlay; drop it to check the tail.
    key_args = [a for a in args
                if a.startswith("-DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE=")]
    assert len(key_args) == 1
    assert "${PROJECT_ROOT}/keys/dev_rsa.pem" in key_args[0]
    # #3217 / #3200: the PSA key-slot count and the compiler request trail
    # the command; checked, then dropped.
    assert args[-1] == "-DALP_PSA_KEY_SLOTS="
    assert args[-2] == "-DALP_REQUESTED_COMPILER=gnu"
    args = [a for a in args[:-2] if a not in key_args]

    # Anchored on the board.yaml's own directory (`base_dir`, #596), never
    # the test-runner's CWD -- `_write_board` drops board.yaml straight
    # into `tmp_path`, so that IS base_dir here. ${PROJECT_ROOT}-tokened
    # (#865), not an absolute path.
    assert args[-4:-1] == [
        "--",
        "-DPython3_EXECUTABLE=${PYTHON}",
        "-DSB_CONF_FILE=${PROJECT_ROOT}/build/alp_sysbuild.conf",
    ]
    # The overlay define is a CMake define, never a west flag: it has to
    # land AFTER `--`, and (#849-class bug) forward-slashed even on
    # Windows, since CMake's cmake_path() (which sysbuild_kconfig.cmake
    # uses to split the `;`-joined list) only recognises `/`.
    assert args.index("--sysbuild") < args.index("--")
    assert "\\" not in args[-2]
    # #866: a --sysbuild slice never carries a bare -DEXTRA_CONF_FILE (it
    # would land on the sysbuild image); it carries the image-scoped
    # -D<image>_EXTRA_CONF_FILE, <image> = the app dir's basename.
    assert not any(a.startswith("-DEXTRA_CONF_FILE=") for a in args)
    # `app: ./m33` -> sysbuild's app image is named `m33`.
    assert args[-1] == (
        f"-Dm33_EXTRA_CONF_FILE=${{PROJECT_ROOT}}/{z['buildDir']}/alp.conf")

    # Without boot: -> no sysbuild overlay -> no flag, bare command.
    path2 = _write_board(tmp_path, V2N_HAPPY, name="board-noboot.yaml")
    plan2 = _json.loads(emit_build_plan(
        load_board_yaml(path2), board_yaml=path2, build_root=Path("build")))
    z2 = next(s for s in plan2["slices"]
              if s["backend"] == "zephyr" and s["command"])
    assert "--sysbuild" not in z2["command"]["args"]
    assert not any(a.startswith("-DSB_CONF_FILE=")
                   for a in z2["command"]["args"])
    assert z2["command"]["args"][-1] == "-DALP_PSA_KEY_SLOTS="
    z2_args = z2["command"]["args"][:-1]
    assert z2_args[-4] == "--"
    assert z2_args[-3] == "-DPython3_EXECUTABLE=${PYTHON}"
    assert z2_args[-2].startswith("-DEXTRA_CONF_FILE=")
    assert z2_args[-2].endswith(f"/{z2['buildDir']}/alp.conf")
    assert z2_args[-1] == "-DALP_REQUESTED_COMPILER=gnu"


# Every option the emitter is allowed to hand to `west build`: the exact set
# Zephyr 4.4's scripts/west_commands/build.py defines, plus the `--no-sysbuild`
# that argparse.BooleanOptionalAction derives from `--sysbuild`.
#
# `west build` is a ZEPHYR EXTENSION command -- the west package ships no
# build command at all -- so this set tracks the Zephyr revision in west.yml,
# NOT the west version (issue #805).
WEST_BUILD_FLAGS = {
    "-b", "--board", "-d", "--build-dir", "-t", "--target",
    "-p", "--pristine", "-c", "--cmake", "--cmake-only", "--cmake-opt",
    "-n", "--just-print", "--dry-run", "--recon",
    "-o", "--build-opt", "-S", "--snippet", "-s", "--source-dir",
    "-T", "--test-item", "--sysbuild", "--no-sysbuild", "--domain",
    "--shield", "--extra-conf", "--extra-dtc-overlay",
}


def test_zephyr_slice_command_invents_no_west_flags(tmp_path: Path) -> None:
    """Every `--flag` the plan emits before west's `--` separator must be one
    Zephyr's `west build` actually defines.

    The suite only ever inspects the emitted plan STRING -- nothing here runs
    `west build` -- so an invented flag used to sail through the gate and fail
    only on a real configure, which is exactly how `--sysbuild-config` shipped
    (issue #805): west forwarded the unknown argument to CMake, which died
    with `Unknown argument --sysbuild-config`.  Anything past `--` is a CMake
    define and is deliberately not checked here."""
    import json as _json
    from alp_orchestrate import emit_build_plan

    for src, name in ((V2N_BOOT_MCUBOOT, "board-boot.yaml"),
                      (V2N_HAPPY, "board-noboot.yaml")):
        if src is V2N_BOOT_MCUBOOT:
            path = _write_boot_board(tmp_path, name=name)
        else:
            path = _write_board(tmp_path, src, name=name)
        plan = _json.loads(emit_build_plan(
            load_board_yaml(path), board_yaml=path,
            build_root=Path("build")))
        for slice_ in plan["slices"]:
            if slice_["backend"] != "zephyr" or not slice_["command"]:
                continue
            args = slice_["command"]["args"]
            west_args = args[:args.index("--")] if "--" in args else args
            bogus = [a for a in west_args
                     if a.startswith("-") and a not in WEST_BUILD_FLAGS]
            assert not bogus, (
                f"{name}: emitted west build option(s) Zephyr does not "
                f"define: {bogus}")


def test_cli_emit_build_plan(tmp_path: Path, capsys, monkeypatch) -> None:
    """`--emit build-plan` prints the JSON to stdout, rc 0, writes
    nothing to disk."""
    import json as _json
    from alp_orchestrate import main as orchestrate_main

    monkeypatch.chdir(tmp_path)
    path = _write_board(tmp_path, V2N_HAPPY)
    rc = orchestrate_main(["--input", str(path), "--emit", "build-plan"])
    out = capsys.readouterr().out
    assert rc == 0
    plan = _json.loads(out)
    assert plan["schemaVersion"] == 1
    assert [p.name for p in tmp_path.iterdir()] == ["board.yaml"]


# ---------------------------------------------------------------------
# Issue #596 -- app paths anchor on board.yaml, never the process CWD
# ---------------------------------------------------------------------


def test_emit_build_plan_app_paths_independent_of_cwd(
    tmp_path: Path, monkeypatch
) -> None:
    """The plan's slice `command` + `appDir` resolve relative to
    board.yaml's own directory, byte-identical no matter which
    directory the emitting process happens to be running from --
    the #596 repro (`west build`'s target used to fall back to the
    repo root because the CWD-anchored resolve missed the app dir and
    the parent CMakeLists.txt fallback silently matched the root).

    Compared minus `_ENV_DERIVED_ENVELOPE_FIELDS` (issue #2014): those keys
    read live process/repository state (see that constant's comment) that a
    concurrent commit/rebase/branch-switch in the same worktree can change
    between the two `emit_build_plan()` calls below, for reasons that have
    nothing to do with CWD -- the property this test exists to pin. Every
    path, token, and slice this test actually cares about is still compared
    byte-for-byte via plain dict equality."""
    import json as _json
    from alp_orchestrate import emit_build_plan

    project_dir = tmp_path / "project"
    project_dir.mkdir()
    (project_dir / "m33").mkdir()
    (project_dir / "m33" / "CMakeLists.txt").write_text("", encoding="utf-8")
    path = _write_board(project_dir, V2N_HAPPY)

    elsewhere = tmp_path / "somewhere-else-entirely"
    elsewhere.mkdir()

    # Same board.yaml, same build_root; only the CWD differs.
    monkeypatch.chdir(project_dir)
    plan_same_dir = _json.loads(emit_build_plan(
        load_board_yaml(path), board_yaml=path, build_root=Path("build")))

    monkeypatch.chdir(elsewhere)
    plan_other_dir = _json.loads(emit_build_plan(
        load_board_yaml(path), board_yaml=path, build_root=Path("build")))

    assert (_without_env_derived_fields(plan_same_dir)
            == _without_env_derived_fields(plan_other_dir))
    # The excluded field's own shape (lowercase-hex-or-None, never a crash)
    # is not re-asserted here -- that would be a verbatim duplicate of
    # `test_emit_build_plan_carries_sdk_provenance`, which already owns it
    # and adds no coverage repeated a second time in a test whose subject
    # is CWD-independence, not `sdkCommit`'s shape.

    m33 = next(s for s in plan_other_dir["slices"] if s["coreId"] == "m33_sm")
    # Correctly anchored on the project dir -- NOT the unrelated CWD, and
    # NOT the repo root (the historical parent-CMakeLists.txt fallback
    # trap). ${PROJECT_ROOT}-tokened (#865), not an absolute path.
    args = m33["command"]["args"]
    assert args[args.index("--") - 1] == "${PROJECT_ROOT}/m33"
    assert m33["appDir"] == "${PROJECT_ROOT}/m33"


def test_slice_command_helpers_take_explicit_base_dir(tmp_path: Path) -> None:
    """`_resolve_app_path` / `_zephyr_app_dir` / `_slice_command` require
    an explicit `base_dir` and never fall back to `Path.cwd()` -- the
    exact seam issue #596 flagged (`orchestrator.py` used to call
    `Path.cwd()` directly)."""
    from alp_orchestrate.orchestrator import _resolve_app_path

    project_dir = tmp_path / "myproj"
    (project_dir / "src").mkdir(parents=True)

    resolved = _resolve_app_path("./src", project_dir)
    assert resolved == (project_dir / "src").resolve()

    # Absolute paths pass through untouched regardless of base_dir.
    abs_dir = tmp_path / "abs-app"
    abs_dir.mkdir()
    assert _resolve_app_path(str(abs_dir), project_dir) == abs_dir


# ---------------------------------------------------------------------
# Issue #865 -- tokened paths; a path outside both roots blocks + warns
# ---------------------------------------------------------------------


def test_emit_build_plan_declares_planpathmode_tokened(tmp_path: Path) -> None:
    """Every emit carries `planPathMode: "tokened"` (issue #865, additive
    to schemaVersion 1) -- a refactor that silently drops the key or the
    token substitution must fail this test, not just the schema/seam-1
    gates."""
    import json as _json
    from alp_orchestrate import emit_build_plan

    path = _write_board(tmp_path, V2N_HAPPY)
    plan = _json.loads(emit_build_plan(
        load_board_yaml(path), board_yaml=path, build_root=Path("build")))
    assert plan["planPathMode"] == "tokened"


def test_emit_build_plan_app_outside_both_roots_blocks_command(
    tmp_path: Path,
) -> None:
    """The split-brain safety net: an `app:` resolving outside BOTH
    `${PROJECT_ROOT}` (board.yaml's own directory) and `${SDK_ROOT}`
    (this checkout) must never leak a bare absolute path into
    `command.args` on a plan tagged `planPathMode: tokened`.
    `_slice_command`'s `_tokenize` call raises `UnrootedPathError`; the
    emit catches it, blocks that slice's command (`command: null`), and
    records a `command-unrooted` warning instead of silently emitting a
    non-hermetic command. A refactor that drops the guard would instead
    emit a real (non-null) command carrying the raw absolute `outside`
    path -- this test fails on that regression."""
    import json as _json
    from alp_orchestrate import emit_build_plan

    project_dir = tmp_path / "project"
    project_dir.mkdir()
    outside = tmp_path / "outside"
    outside.mkdir()

    board = f"""
name: split-brain-board
som:
  sku: E1M-V2N101
  hw_rev: r1

cores:
  m33_sm:
    os: zephyr
    app: {outside.as_posix()}
"""
    path = _write_board(project_dir, board)
    plan = _json.loads(emit_build_plan(
        load_board_yaml(path), board_yaml=path, build_root=Path("build")))

    m33 = next(s for s in plan["slices"] if s["coreId"] == "m33_sm")
    assert m33["command"] is None
    codes = [(w["code"], w["coreId"]) for w in plan["warnings"]]
    assert ("command-unrooted", "m33_sm") in codes


# ---------------------------------------------------------------------
# Issue #597 -- Yocto app-only slices need a valid bitbake target
# ---------------------------------------------------------------------


YOCTO_APP_ONLY_NO_RECIPE = """
som:
  sku: E1M-V2N101
  hw_rev: r1

cores:
  a55_cluster:
    app: ./src
  m33_sm:
    os: "off"
"""


YOCTO_APP_ONLY_WITH_RECIPE = """
som:
  sku: E1M-V2N101
  hw_rev: r1

cores:
  a55_cluster:
    app: ./src
    recipe: alp-my-app
  m33_sm:
    os: "off"
"""


def test_yocto_app_only_without_recipe_blocks_not_bitbake_path(
    tmp_path: Path,
) -> None:
    """An app-only Yocto slice (`app:` set, no `image:`, no `recipe:`)
    must never emit `bitbake <path>` -- `app:` is a source directory, not
    a recipe name.  The plan blocks it explicitly instead (#597)."""
    import json as _json
    from alp_orchestrate import emit_build_plan

    path = _write_board(tmp_path, YOCTO_APP_ONLY_NO_RECIPE)
    plan = _json.loads(emit_build_plan(
        load_board_yaml(path), board_yaml=path, build_root=Path("build")))

    a55 = next(s for s in plan["slices"] if s["coreId"] == "a55_cluster")
    assert a55["command"] is None
    # ${PROJECT_ROOT}-tokened (#865), not an absolute path.
    assert a55["appDir"] == "${PROJECT_ROOT}/src"
    codes = [(w["code"], w.get("coreId")) for w in plan["warnings"]]
    assert ("yocto-recipe-missing", "a55_cluster") in codes
    # Never the historical bug shape.
    for s in plan["slices"]:
        if s["command"]:
            assert s["command"]["args"] != ["./src"]


def test_yocto_app_only_with_recipe_emits_valid_bitbake_target(
    tmp_path: Path,
) -> None:
    """An app-only Yocto slice that names its `recipe:` gets a real
    bitbake target; the app source dir is retained separately as
    `appDir` for tooling that wants it (#597)."""
    import json as _json
    from alp_orchestrate import emit_build_plan

    path = _write_board(tmp_path, YOCTO_APP_ONLY_WITH_RECIPE)
    plan = _json.loads(emit_build_plan(
        load_board_yaml(path), board_yaml=path, build_root=Path("build")))

    a55 = next(s for s in plan["slices"] if s["coreId"] == "a55_cluster")
    assert a55["command"] == {
        "tool": "bitbake",
        "args": ["alp-my-app"],
        "cwd":  "build/a55_cluster-yocto",
    }
    # ${PROJECT_ROOT}-tokened (#865), not an absolute path.
    assert a55["appDir"] == "${PROJECT_ROOT}/src"
    assert not [w for w in plan["warnings"]
                if w["coreId"] == "a55_cluster"]


def test_yocto_image_and_app_both_set_image_wins_app_dir_retained(
    tmp_path: Path,
) -> None:
    """When both `image:` and `app:` are set, the recipe-valued `image:`
    is the actual bitbake target (never the app path); the app source
    dir is still carried as `appDir` for tooling, matching the
    acceptance criterion that image+app slices stay covered (#597)."""
    import json as _json
    from alp_orchestrate import emit_build_plan

    path = _write_board(tmp_path, V2N_HAPPY)
    plan = _json.loads(emit_build_plan(
        load_board_yaml(path), board_yaml=path, build_root=Path("build")))

    a55 = next(s for s in plan["slices"] if s["coreId"] == "a55_cluster")
    assert a55["command"]["args"] == ["alp-image-edge"]
    # ${PROJECT_ROOT}-tokened (#865), not an absolute path.
    assert a55["appDir"] == "${PROJECT_ROOT}/linux"


def test_yocto_stock_image_app_token_still_resolves_without_recipe(
    tmp_path: Path,
) -> None:
    """The SoM preset's stock A-core default (`app: alp-image-edge`,
    no `image:`) is already a real bitbake recipe name, not a project
    source path -- it must keep building without requiring a `recipe:`
    override (regression guard: the #597 fix must not block the
    default/uncustomised topology every V2N/AEN A-core inherits)."""
    import json as _json
    from alp_orchestrate import emit_build_plan

    board = """
    som:
      sku: E1M-V2N101
      hw_rev: r1

    cores:
      m33_sm:
        os: "off"
    """
    path = _write_board(tmp_path, board)
    plan = _json.loads(emit_build_plan(
        load_board_yaml(path), board_yaml=path, build_root=Path("build")))

    a55 = next(s for s in plan["slices"] if s["coreId"] == "a55_cluster")
    assert a55["command"] == {
        "tool": "bitbake",
        "args": ["alp-image-edge"],
        "cwd":  "build/a55_cluster-yocto",
    }
    # Stock image token isn't a source path -- nothing to report.
    assert a55["appDir"] is None


# ---------------------------------------------------------------------
# ADR-0020 Phase 1 -- emit_build_plan() must enumerate slices via the
# single `iter_buildable_slices()` source, sorted by core_id, never a
# dict/insertion order that could silently diverge from it (as this
# fixture's SoC spec deliberately is not already sorted).
# ---------------------------------------------------------------------

# `project.cores` dict order tracks `soc_spec["cores"]` list order (see
# `loader._validate_topology_cores`), NOT board.yaml's own `cores:`
# mapping order -- so the divergence is manufactured here at the SoC-spec
# level: `zulu_yocto` sorts last but is declared first, `delta_off` (an
# `os: off` core) sits between the two zephyr cores, and the two zephyr
# cores (`alpha_zephyr`, `bravo_zephyr`) are declared in an order that
# happens to already match sorted order by themselves -- only the full
# 3-core buildable set's dict order (`zulu_yocto, alpha_zephyr,
# bravo_zephyr`) diverges from its sorted order (`alpha_zephyr,
# bravo_zephyr, zulu_yocto`).
_MULTICORE_SOC_SPEC = {
    "cores": [
        {"id": "zulu_yocto", "type": "cortex-a55", "count": 1},
        {"id": "delta_off", "type": "cortex-m33", "count": 1},
        {"id": "alpha_zephyr", "type": "cortex-m33", "count": 1},
        {"id": "bravo_zephyr", "type": "cortex-m33", "count": 1},
    ],
    "npus": [],
    "peripherals": {},
}

_MULTICORE_SOM_PRESET = """\
schema_version: 1
sku: E1M-TST002
family: test-multicore
silicon: test:multicore:x1
topology:
  zulu_yocto:
    app: ./linux
    image: alp-image-edge
    machine: e1m-tst002-yocto
    toolchain: poky-glibc
  delta_off:
    os: 'off'
  alpha_zephyr:
    app: ./m33a
    board: alp_e1m_aen401_m55_hp
    toolchain: arm-zephyr-eabi
  bravo_zephyr:
    app: ./m33b
    board: alp_e1m_aen601_m55_hp
    toolchain: arm-zephyr-eabi
default_hw_rev: r1
default_board: E1M-EVK
"""

_MULTICORE_BOARD = """\
som:
  sku: E1M-TST002
  hw_rev: r1
cores:
  delta_off:
    os: 'off'
"""


def _write_multicore_fixture(
    tmp_path: Path, board_body: str = _MULTICORE_BOARD,
) -> tuple[Path, Path]:
    """Synthetic 4-core SoM/SoC project: 3 buildable cores (mixed
    zephyr + yocto backends) whose dict-insertion order is NOT sorted
    by core_id, plus one `os: off` core.  Returns `(board_yaml,
    metadata_root)`.

    `board_body` defaults to `_MULTICORE_BOARD`; pass a different
    board.yaml body to exercise a `cores.<id>.toolchain` override
    (issue #964) against the same synthetic SoM/SoC without duplicating
    the scratch-metadata-root setup below.

    The SoM preset / SoC spec are never schema-validated by
    `load_board_yaml` (only board.yaml is) -- see `loader._resolve_board`
    -- so both are hand-authored minimal dicts carrying only the fields
    the loader/emitters actually read, same pattern as
    `test_orchestrate_slices._make_som_only_project`.
    """
    import json as _json
    meta = tmp_path / "metadata"
    e1m = meta / "e1m_modules"
    schemas = meta / "schemas"
    socs = meta / "socs" / "test" / "multicore"
    registries = meta / "registries"
    for d in (e1m, schemas, socs, registries):
        d.mkdir(parents=True)

    bc_schema = _json.loads((REPO / "metadata" / "schemas"
                            / "board.schema.json").read_text(encoding="utf-8"))
    sku_prop = bc_schema["properties"]["som"]["properties"]["sku"]
    # Splice a TST[0-9]{3} branch into the *real* pattern (rather than
    # hard-coding a copy) so this fixture can never drift back to a
    # pre-#1089 literal when the schema's own pattern changes.
    assert sku_prop["pattern"].endswith(")$")
    sku_prop["pattern"] = sku_prop["pattern"][:-2] + "|TST[0-9]{3})$"
    (schemas / "board.schema.json").write_text(
        _json.dumps(bc_schema), encoding="utf-8")
    # `_slice_alp_conf` resolves the SoM-silicon Kconfig symbol against
    # `project.effective_metadata_root()` (#1485) -- copy the real registry
    # so this scratch root resolves for real instead of erroring on a
    # missing file.
    shutil.copy(REPO / "metadata" / "registries" / "silicon-kconfig.json",
                registries / "silicon-kconfig.json")
    shutil.copy(REPO / "metadata" / "registries" / "peripheral-kconfig.json",
                registries / "peripheral-kconfig.json")

    (socs / "x1.json").write_text(
        _json.dumps(_MULTICORE_SOC_SPEC), encoding="utf-8")
    (e1m / "E1M-TST002.yaml").write_text(
        _MULTICORE_SOM_PRESET, encoding="utf-8")

    board_path = tmp_path / "board.yaml"
    board_path.write_text(board_body, encoding="utf-8")
    return board_path, meta


def test_emit_build_plan_slice_order_matches_iter_buildable_slices(
    tmp_path: Path,
) -> None:
    """The ordered `coreId` list `emit_build_plan` produces must equal
    `iter_buildable_slices(project)`'s order exactly, and both must
    exclude the `os: off` core.  Pre-`iter_buildable_slices` this failed
    on a project whose cores aren't already declared in sorted order:
    `emit_build_plan` sorted; `fan_out` (and, transitively, anything
    that trusted dict order) did not."""
    import json as _json
    from alp_orchestrate import emit_build_plan, iter_buildable_slices

    path, meta = _write_multicore_fixture(tmp_path)
    project = load_board_yaml(path, metadata_root=meta)

    plan = _json.loads(emit_build_plan(
        project, board_yaml=path, build_root=Path("build")))
    plan_core_ids = [s["coreId"] for s in plan["slices"]]

    iter_core_ids = [s.core_id for s in iter_buildable_slices(project)]

    # `plan_core_ids == iter_core_ids` only proves emit routes through the
    # shared helper; the hard-coded list below is the independent ground
    # truth that actually falsifies a sort regression against the
    # deliberately-unsorted fixture insertion order.
    assert plan_core_ids == iter_core_ids
    assert plan_core_ids == ["alpha_zephyr", "bravo_zephyr", "zulu_yocto"]
    assert "delta_off" not in plan_core_ids
    assert "delta_off" not in iter_core_ids


def test_emit_build_plan_command_and_build_dir_match_slice_command(
    tmp_path: Path,
) -> None:
    """Per matching core, the plan's `command` (tool + args) and
    `buildDir` must equal what `_slice_command`/`_slice_build_dir`
    themselves resolve for that slice -- locks command/buildDir parity
    against future divergence between the two enumeration sites."""
    import json as _json
    from dataclasses import replace
    from alp_orchestrate import emit_build_plan
    from alp_orchestrate.buildplan import _slice_build_dir
    from alp_orchestrate.orchestrator import _slice_command

    path, meta = _write_multicore_fixture(tmp_path)
    build_root = Path("build")
    project = load_board_yaml(path, metadata_root=meta)
    base_dir = Path(path).resolve().parent

    plan = _json.loads(emit_build_plan(
        project, board_yaml=path, build_root=build_root))

    for entry in plan["slices"]:
        slice_ = project.cores[entry["coreId"]]
        want_build_dir = _slice_build_dir(build_root, slice_)
        want_cmd = _slice_command(
            project, replace(slice_, build_dir=want_build_dir),
            base_dir=base_dir)

        assert entry["buildDir"] == want_build_dir.as_posix()
        if want_cmd is None:
            assert entry["command"] is None
        else:
            assert entry["command"] == {
                "tool": want_cmd[0],
                "args": want_cmd[1:],
                "cwd":  want_build_dir.as_posix(),
            }


def test_emit_build_plan_env_append_carries_extra_zephyr_modules(
        tmp_path: Path) -> None:
    """ADR-0020 item 3: a zephyr slice's new `envAppendPath` key carries
    the SDK-module path a real `west build` appends to
    `EXTRA_ZEPHYR_MODULES` (`_alp_common.env_with_sdk` /
    `_workspace.subprocess_env`) -- so a plan consumer stops hand-porting
    that append. `env` itself stays exactly `{"ALP_SDK_ROOT": ...}`
    (set-verbatim, unchanged) -- the append keys live only in the new
    additive `envAppendPath` map, never in `env`."""
    import json as _json
    from alp_orchestrate import emit_build_plan

    path, meta = _write_multicore_fixture(tmp_path)
    project = load_board_yaml(path, metadata_root=meta)
    plan = _json.loads(emit_build_plan(
        project, board_yaml=path, build_root=Path("build")))

    zephyr_slice = next(s for s in plan["slices"] if s["backend"] == "zephyr")
    # ${SDK_ROOT}-tokened (#865), not an absolute path.
    assert zephyr_slice["env"] == {"ALP_SDK_ROOT": "${SDK_ROOT}"}
    assert "${SDK_ROOT}" in zephyr_slice["envAppendPath"]["EXTRA_ZEPHYR_MODULES"]


def test_emit_build_plan_env_append_carries_pythonpath(
        tmp_path: Path) -> None:
    """ADR-0020 item 3: a zephyr slice's `envAppendPath["PYTHONPATH"]`
    carries `<sdk>/scripts`, the append a real `west build` needs to
    resolve `python -m alp_orchestrate` (mirrors
    `_alp_common.env_with_sdk` / `_workspace.subprocess_env`). `env`
    stays exactly `{"ALP_SDK_ROOT": ...}` -- unchanged by this key."""
    import json as _json
    from alp_orchestrate import emit_build_plan

    path, meta = _write_multicore_fixture(tmp_path)
    project = load_board_yaml(path, metadata_root=meta)
    plan = _json.loads(emit_build_plan(
        project, board_yaml=path, build_root=Path("build")))

    zephyr_slice = next(s for s in plan["slices"] if s["backend"] == "zephyr")
    # ${SDK_ROOT}-tokened (#865), not an absolute path.
    assert zephyr_slice["env"] == {"ALP_SDK_ROOT": "${SDK_ROOT}"}
    assert "${SDK_ROOT}/scripts" in \
        zephyr_slice["envAppendPath"]["PYTHONPATH"]


def test_emit_build_plan_publishes_execution_policy(tmp_path: Path) -> None:
    """The envelope's `executionPolicy` publishes the skip-vs-fail rules
    the executor applies (unknown backend -> fail, tool missing from PATH
    -> skip, command: null -> skip), so a plan consumer stops hand-porting
    that policy. Additive, schemaVersion 1."""
    import json as _json
    from alp_orchestrate import emit_build_plan

    path = _write_board(tmp_path, V2N_HAPPY)
    project = load_board_yaml(path)
    plan = _json.loads(emit_build_plan(
        project, board_yaml=path, build_root=Path("build")))

    assert plan["executionPolicy"] == {
        "unknownBackend": "fail",
        "missingTool":    "skip",
        "nullCommand":    "skip",
    }


# ---------------------------------------------------------------------
# Issue #964 -- board.yaml `cores.<core>.toolchain` override.
# ---------------------------------------------------------------------

_MULTICORE_BOARD_TOOLCHAIN_OVERRIDE = """\
som:
  sku: E1M-TST002
  hw_rev: r1
cores:
  delta_off:
    os: 'off'
  alpha_zephyr:
    toolchain: arm-none-eabi
"""


def test_emit_build_plan_toolchain_override_flows_to_slice(
    tmp_path: Path,
) -> None:
    """A `cores.<core>.toolchain` override (issue #964) replaces the SoM
    preset's `topology.<core>.toolchain` default in the emitted
    build-plan's `slices[].toolchain` -- `id`/`targetTriple`/`compiler`
    all derive from the override, exactly as they already derive from
    the SoM-preset default (`_slice_toolchain`, unchanged by this
    feature). The sibling `bravo_zephyr` core, which does NOT override
    `toolchain:`, still resolves the SoM preset's `arm-zephyr-eabi`
    default -- proving the override is per-core, not global."""
    import json as _json
    from alp_orchestrate import emit_build_plan

    path, meta = _write_multicore_fixture(
        tmp_path, board_body=_MULTICORE_BOARD_TOOLCHAIN_OVERRIDE)
    project = load_board_yaml(path, metadata_root=meta)
    plan = _json.loads(emit_build_plan(
        project, board_yaml=path, build_root=Path("build")))

    alpha = next(s for s in plan["slices"] if s["coreId"] == "alpha_zephyr")
    assert alpha["toolchain"] == {
        "targetTriple": "arm-none-eabi",
        "compiler":     "arm-none-eabi-gcc",
        "sysroot":      None,
        "id":           "arm-none-eabi",
    }

    bravo = next(s for s in plan["slices"] if s["coreId"] == "bravo_zephyr")
    assert bravo["toolchain"] == {
        "targetTriple": "arm-zephyr-eabi",
        "compiler":     "arm-zephyr-eabi-gcc",
        "sysroot":      None,
        "id":           "arm-zephyr-eabi",
    }


def test_emit_build_plan_no_toolchain_override_keeps_todays_default(
    tmp_path: Path,
) -> None:
    """A board.yaml that never sets `cores.<core>.toolchain` (today's
    common case -- the `_MULTICORE_BOARD` fixture every other test in
    this module drives) resolves EVERY slice's toolchain purely from the
    SoM preset's `topology.<core>.toolchain` default, byte-identical to
    the pre-#964 behaviour. Absent means unchanged -- the additive-field
    contract this feature is built to."""
    import json as _json
    from alp_orchestrate import emit_build_plan

    path, meta = _write_multicore_fixture(tmp_path)
    project = load_board_yaml(path, metadata_root=meta)
    plan = _json.loads(emit_build_plan(
        project, board_yaml=path, build_root=Path("build")))

    alpha = next(s for s in plan["slices"] if s["coreId"] == "alpha_zephyr")
    bravo = next(s for s in plan["slices"] if s["coreId"] == "bravo_zephyr")
    zulu = next(s for s in plan["slices"] if s["coreId"] == "zulu_yocto")
    assert alpha["toolchain"]["id"] == "arm-zephyr-eabi"
    assert bravo["toolchain"]["id"] == "arm-zephyr-eabi"
    assert zulu["toolchain"]["id"] == "poky-glibc"


# ---------------------------------------------------------------------
# Issue #1987 -- `cores.<id>.app:` is the THIRD raw path that reached
# `.resolve()` / `.is_file()` unguarded, after #1961 closed the same
# antipattern in `validate.py`'s `extra_libraries.<name>.profile:` and
# in `loader.py`'s `--input`.  A guard added without a test is a guard
# nothing keeps: these two tests fail if either `except` clause in
# `_resolve_app_path()` / `_zephyr_app_dir()` is removed or narrowed
# back to a POSIX-only exception tuple.
# ---------------------------------------------------------------------


def test_resolve_app_path_posix_symlink_loop_clean_error(monkeypatch) -> None:
    """POSIX shape: a symlink loop makes `Path.resolve()` raise
    `RuntimeError` (ELOOP).  `_resolve_app_path()` must turn that into a
    clean `OrchestratorError` naming the offending `app:` value, not let
    it escape as an unhandled crash."""
    from alp_orchestrate.orchestrator import (
        OrchestratorError,
        _resolve_app_path,
    )

    def _raise_eloop(self, *args, **kwargs):
        raise RuntimeError("Symlink loop from '/tmp/loop-app'")

    monkeypatch.setattr(Path, "resolve", _raise_eloop)

    with pytest.raises(OrchestratorError) as excinfo:
        _resolve_app_path("./loop-app", Path("/nonexistent-base"))
    msg = str(excinfo.value)
    assert "loop-app" in msg
    assert "could not be resolved" in msg


def test_zephyr_app_dir_windows_symlink_loop_clean_error(
    tmp_path: Path, monkeypatch
) -> None:
    """Windows shape, and the reason the POSIX test above is not enough.

    Driving a real WSL-created symlink loop on an NTFS drive with
    Windows CPython shows `.resolve()` returning *without* raising, and
    `.is_file()` raising a plain `OSError` (`WinError 1920`, "The file
    cannot be accessed by the system") -- neither a `RuntimeError` nor a
    `PermissionError`.  `_zephyr_app_dir()` calls `.is_file()` twice (the
    app dir's own `CMakeLists.txt`, then its parent's), so both call
    sites need the guard; this test covers the first.  Reverting either
    `except (OSError, RuntimeError)` to a POSIX-only tuple turns this
    red while the test above stays green -- exactly how the original
    #1961 blocker shipped unseen."""
    from alp_orchestrate.orchestrator import (
        OrchestratorError,
        _zephyr_app_dir,
    )

    app_dir = tmp_path / "winloop-app"
    app_dir.mkdir()
    real_is_file = Path.is_file

    def _raise_windows_shape(self):
        if self.name == "CMakeLists.txt":
            # `OSError(22, msg)` alone leaves `.winerror` None, so set it
            # explicitly -- this must reproduce the real shape
            # (errno=22, winerror=1920), not merely an errno match.
            err = OSError(22, "The file cannot be accessed by the system")
            err.winerror = 1920
            raise err
        return real_is_file(self)

    monkeypatch.setattr(Path, "is_file", _raise_windows_shape)

    with pytest.raises(OrchestratorError) as excinfo:
        _zephyr_app_dir("./winloop-app", tmp_path)
    msg = str(excinfo.value)
    assert "winloop-app" in msg
    assert "could not be resolved" in msg


def test_emit_build_plan_rejects_unrooted_absolute_build_root(tmp_path: Path) -> None:
    """#2953: an absolute build root outside project and SDK used to null
    every slice command and still exit 0; it must now be an error."""
    from alp_orchestrate import OrchestratorError
    from alp_orchestrate.buildplan import emit_build_plan

    path = _write_board(tmp_path, V2N_HAPPY)
    project = load_board_yaml(path)
    with pytest.raises(OrchestratorError, match="outside both"):
        emit_build_plan(project, board_yaml=path,
                        build_root=Path("/nonexistent-root/build"))


def test_tokenize_prefers_the_more_specific_root_when_sdk_nested_in_project(
    tmp_path: Path,
) -> None:
    """An SDK checkout nested under the project dir: a path under the SDK is
    under BOTH roots and must tokenize against the deeper `${SDK_ROOT}`."""
    from alp_orchestrate.orchestrator import _tokenize

    project_dir = tmp_path / "project"
    sdk = project_dir / "vendor" / "alp-sdk"
    assert _tokenize(sdk / "samples" / "x", project_dir, sdk) == "${SDK_ROOT}/samples/x"
    assert _tokenize(sdk, project_dir, sdk) == "${SDK_ROOT}"
    assert _tokenize(project_dir / "app", project_dir, sdk) == "${PROJECT_ROOT}/app"
