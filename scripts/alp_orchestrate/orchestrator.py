#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Slice-command resolution -- the planner-side helpers `buildplan.py`'s
`emit_build_plan` reads to describe (never run) each slice's build command.

ADR-0020 Phase 4 (preview) retired the SDK-side executor -- the
`Orchestrator` class that fanned build sub-processes out and materialised
artefacts to disk.  What remains here is pure, side-effect-free: resolving
what a slice's build command WOULD be, so `emit_build_plan` can describe the
SDK reference plan to parity tooling, Alp Studio, or Python Tan's explicit
`--plan-from` path. Normal Tan builds use the relocated equivalent in process.
"""

from __future__ import annotations

import os
from pathlib import Path
from typing import Any, Optional

import yaml

from . import cameras as _cameras
from .compiler import zephyr_compiler_defines
from .models import BoardProject, OrchestratorError, Slice
from .paths import REPO
from .secure import (emit_sysbuild_conf, psa_key_slot_count,
                      sysbuild_default_signing_key, sysbuild_family_base_conf)


def iter_buildable_slices(project: BoardProject):
    """Yield every non-`off` core's `Slice`, sorted by `core_id`.

    ADR-0020 Phase 1: the SINGLE source of WHICH cores build and in WHAT
    ORDER, so `emit_build_plan()` (the plan `tan` reads) always
    enumerates slices the same way.
    """
    for core_id in sorted(project.cores):
        slice_ = project.cores[core_id]
        if slice_.os == "off":
            continue
        yield slice_


def _slice_flash_recipe(
    slice_: Slice,
) -> tuple[Optional[str], Optional[dict[str, Any]]]:
    """Per-runtime default flash backend + args for a slice.

    Used by `Slice.to_manifest_entry` to record how an external flash
    step should program the slice's output artefact.

    Returns ``(None, None)`` for `os: off` slices (skipped at flash
    time) and unknown `os:` values; the manifest emitter drops keys
    with None values, so off slices stay tidy.
    """
    if slice_.os == "yocto":
        return ("yocto_wic_to_sd_or_emmc",
                {"target": slice_.machine or ""})
    if slice_.os == "zephyr":
        # No runner is forced here: not every in-tree board registers
        # an openocd runner (e.g. AEN's board.cmake sets
        # flash-runner: alif_flash), so `west flash --runner openocd`
        # FATAL-errors on those boards. Emit no runner and let `west
        # flash` fall back to the board.cmake default; an explicit
        # runner can still be set on flash_args downstream when one is
        # actually known.
        #
        # `jlink_flash_device` is added only when this slice's SoC
        # variant actually publishes one: it's the part-number J-Link
        # profile that arms Flow D's built-in Alif MRAM loader, a fact a
        # downstream consumer (tan) needs to pick that path over the
        # SETOOLS/SE-UART fallback. Absent for every non-AEN slice today,
        # so the args dict stays `{}` -- no shape change for them.
        #
        # `expect_dpidr` + `jlink_device` are the read-only SW-DP IDR
        # wrong-board preflight (#1355) and are emitted as ONE inseparable
        # pair: the expected debug-port ID, and the live-core attach profile
        # the read is performed with. Without them a real MRAM write can
        # proceed against whatever board answered -- measured on silicon
        # 2026-08-10, four transcripts, `ISSUES = []` and no guard -- because
        # `JLinkExe` selects a probe only by serial (`-SelectEmuBySN`) and
        # this bench has an OEM-cloned serial across two probes on different
        # boards. Emitting exactly one of the two is NOT a partial win: tan's
        # `validate_flow_d_preflight_args` refuses a half-armed pair at plan
        # time, so it would hard-fail every AEN flash including a dry run.
        # `loader._resolve_flow_d_preflight` guarantees the both-or-neither
        # shape upstream; the `and` here makes that guarantee locally
        # readable rather than assumed at a distance.
        #
        # `slot0_load_address` (tan-cli#353) is the AEN MRAM slot0-XIP
        # address the slice's application blob is linked at -- the fact
        # Flow D's auto-sign-via-SETOOLS path needs and, before this,
        # alp-sdk never emitted, so tan correctly armed Flow D and then
        # refused (`flash_args.slot0_load_address is required`), forcing a
        # customer to hand-edit `system-manifest.yaml`. Independent of the
        # `expect_dpidr`/`jlink_device` pair above -- see
        # `loader._resolve_slot0_load_address` for where it comes from.
        args: dict[str, Any] = {}
        # PRESENCE, not truthiness (#1295, tan-cli#734): a schema-declared
        # `jlink_flash_device: null` is a published "no known J-Link flash
        # profile" and must reach `flash_args` AS a present null, so the
        # consumer's presence-based check (tan's `flash_plan._fa_has_key`)
        # sees it and refuses loudly.  A truthiness test drops it, which
        # re-collapses declared-null into absent and silently downgrades
        # Flow D to the SE-UART Flow A path -- the exact failure the null
        # exists to prevent.  Absent still emits nothing.
        if slice_.jlink_flash_device_declared or slice_.jlink_flash_device is not None:
            args["jlink_flash_device"] = slice_.jlink_flash_device
        if slice_.expect_dpidr and slice_.jlink_device:
            args["expect_dpidr"] = slice_.expect_dpidr
            args["jlink_device"] = slice_.jlink_device
        if slice_.slot0_load_address:
            args["slot0_load_address"] = slice_.slot0_load_address
        return ("zephyr_west_flash", args)
    if slice_.os == "baremetal":
        return ("baremetal_cmake_flash", {})
    return (None, None)


# M-core "stock shim" app token (Zephyr side).  Accepted by the SoM-preset
# schema and defaulted into M-core slots (AEN m55_hp/he, V2N m33_sm).
# The token resolves to the SDK-owned app below rather than a
# project-local path.
STOCK_SHIM_APP = "alp-stock-shim"
STOCK_SHIM_DIR = REPO / "firmware" / "alp-stock-shim"

# A-core "stock image" app token (Yocto side).  Every shipped SoM preset's
# topology.<a-core-id> defaults `app:` to this value (see
# metadata/e1m_modules/*.yaml) -- unlike a customer's own `app:` (a
# filesystem path to their app source), this token IS already the real
# bitbake recipe name for the stock alp-image-edge image, so it is exempt
# from the `recipe:` requirement `_slice_command` enforces for a
# project-supplied app-only Yocto slice (issue #597).  That exemption
# assumes `bitbake <STOCK_IMAGE_APP>` is actually a buildable target for
# the slice's `machine:` -- see YOCTO_MACHINE_UNBUILDABLE below for the
# machines where that assumption is currently false (issue #1982).
STOCK_IMAGE_APP = "alp-image-edge"

# Yocto MACHINEs that cannot build today, keyed to the issue(s) that
# establish why -- consulted by `_slice_command` so the planner refuses
# these rather than hand a consumer a `bitbake` command guaranteed to
# fail.  This is the SAME dict `scripts/check_yocto_machine_tree_parity.py`
# consults (issue #1982 follow-up) -- do not fork a second list.  Be
# precise about what that gate does and does not buy you: it is a
# ONE-WAY absence check.  It fails the PR only for a `machine:` that
# has NO conf under `meta-alp-sdk/conf/machine/` AND no entry here, so
# a new SKU cannot fall through both unnoticed.  It does NOT fire when
# a conf ships for a MACHINE listed here, and it does NOT fire when a
# listed MACHINE's conf disappears -- a `.conf` merely existing is not
# proof the MACHINE builds (`e1m-aen801-a32.conf` and
# `e1m-aen701-a32.conf` both exist and are both still unbuildable).
# So this dict is NOT self-maintaining: removing an entry once its
# MACHINE genuinely builds is a human call, and nothing in CI will
# remind you.  Re-read the per-entry reasons below before trusting
# them; the gate's own docstring draws the same line.
#
# Five AEN A32-cluster carriers declare a `topology.a32_cluster.machine:`
# today (`metadata/e1m_modules/E1M-AEN{501,601,701,801,803}.yaml`); all
# five are unbuildable, split into two distinct failure classes -- do
# not conflate them:
#
#   * `e1m-aen801-a32.conf` has an ACTIVE, uncommented `require
#     conf/machine/devkit-e8.conf` -- and that file exists in NEITHER
#     branch of the public meta-alif-ensemble upstream (issue #1968), so
#     this MACHINE fails at BitBake's own parse step.
#   * `e1m-aen701-a32.conf`'s `require conf/machine/devkit-e7.conf` is
#     already commented out in-tree (its own header: "Until the layer is
#     vendored this require has no target ... intentional") -- unlike
#     AEN801, `devkit-e7.conf` DOES exist on meta-alif-ensemble's
#     `devkit-ex-b0` branch, but nothing here references it yet, so this
#     MACHINE parses with no DEFAULTTUNE / kernel provider / TF-A
#     platform set at all.
#   * `e1m-aen501-a32` / `e1m-aen601-a32` / `e1m-aen803-a32` ship NO
#     `meta-alp-sdk/conf/machine/*.conf` at all -- strictly MORE
#     unbuildable than the two above, since BitBake fails to find the
#     MACHINE before it can parse a single `require`. E1M-AEN803 is the
#     SoM issue #1982 names as the bench module.
#
# All five are unbuildable regardless of the above: meta-alif-ensemble
# declares `LAYERSERIES_COMPAT = "warrior zeus"` and is structurally
# incompatible with this repo's Scarthgap baseline (issue #1971:
# pre-honister override syntax, a stale 5.4 kernel pin, obsolete TF-A
# build knobs), so even a corrected/uncommented `require` (or a shipped
# conf, for the three missing ones) would not make any of them buildable
# on its own. Issue #264 is rebuilding this path on a real base; remove
# an entry here only once its MACHINE resolves against a
# Scarthgap-compatible layer.
YOCTO_MACHINE_UNBUILDABLE: dict[str, str] = {
    "e1m-aen801-a32": (
        "MACHINE 'e1m-aen801-a32' cannot build: its base `require "
        "conf/machine/devkit-e8.conf` names a file that exists in no "
        "branch of the public meta-alif-ensemble upstream (issue #1968), "
        "and that upstream layer's LAYERSERIES_COMPAT (\"warrior zeus\") "
        "is incompatible with this repo's Scarthgap baseline regardless "
        "(issue #1971). Tracked by issue #264."
    ),
    "e1m-aen701-a32": (
        "MACHINE 'e1m-aen701-a32' cannot build: its base `require "
        "conf/machine/devkit-e7.conf` is commented out pending "
        "meta-alif-ensemble being vendored (no DEFAULTTUNE / kernel "
        "provider / TF-A platform is set), and even once wired up that "
        "upstream layer's LAYERSERIES_COMPAT (\"warrior zeus\") is "
        "incompatible with this repo's Scarthgap baseline regardless "
        "(issue #1971). Tracked by issue #264."
    ),
    "e1m-aen501-a32": (
        "MACHINE 'e1m-aen501-a32' cannot build: meta-alp-sdk/conf/machine/ "
        "ships no conf for it at all, so BitBake fails before any `require` "
        "is even parsed -- strictly more unbuildable than 'e1m-aen801-a32' / "
        "'e1m-aen701-a32' above, and, like them, on a meta-alif-ensemble "
        "base that is Yocto-series-incompatible with this repo's Scarthgap "
        "baseline regardless (issue #1971). Tracked by issue #264."
    ),
    "e1m-aen601-a32": (
        "MACHINE 'e1m-aen601-a32' cannot build: meta-alp-sdk/conf/machine/ "
        "ships no conf for it at all, so BitBake fails before any `require` "
        "is even parsed -- strictly more unbuildable than 'e1m-aen801-a32' / "
        "'e1m-aen701-a32' above, and, like them, on a meta-alif-ensemble "
        "base that is Yocto-series-incompatible with this repo's Scarthgap "
        "baseline regardless (issue #1971). Tracked by issue #264."
    ),
    "e1m-aen803-a32": (
        "MACHINE 'e1m-aen803-a32' cannot build: meta-alp-sdk/conf/machine/ "
        "ships no conf for it at all, so BitBake fails before any `require` "
        "is even parsed -- strictly more unbuildable than 'e1m-aen801-a32' / "
        "'e1m-aen701-a32' above, and, like them, on a meta-alif-ensemble "
        "base that is Yocto-series-incompatible with this repo's Scarthgap "
        "baseline regardless (issue #1971). E1M-AEN803 is the bench module "
        "issue #1982 names. Tracked by issue #264."
    ),
}


class UnbuildableYoctoMachineError(ValueError):
    """Raised by `_slice_command` when a yocto slice's `machine:` is a
    known-non-buildable MACHINE (`YOCTO_MACHINE_UNBUILDABLE`, issue
    #1982): the planner refuses to emit `bitbake` for it rather than
    hand a consumer a command that cannot succeed -- see
    `YOCTO_MACHINE_UNBUILDABLE`'s own comment for why each listed
    MACHINE fails (not always the same proximate failure mode).
    Carries the machine name + reason so the caller can render both,
    same as `UnknownBoardTargetError` below.
    """

    def __init__(self, core_id: str, machine: str, reason: str) -> None:
        self.core_id = core_id
        self.machine = machine
        self.reason = reason
        super().__init__(f"core '{core_id}': {reason}")


class UnrootedPathError(ValueError):
    """Raised by `_tokenize` when a path resolves under neither
    `${PROJECT_ROOT}` nor `${SDK_ROOT}` (issue #865's split-brain guard).

    A single exception type raised from the ONE place paths get tokenized
    means every call site -- the five command-arg sites in `_slice_command`
    plus `buildplan.py`'s `appDir` -- is guarded uniformly by construction;
    nothing can add a sixth call site and forget the check. Callers catch
    this and turn it into a `warnings` entry (never a hard crash of the
    whole emit), matching the existing `no-command`/`yocto-recipe-missing`
    "block the one broken slice, keep going" convention.
    """


def _real_zephyr_board_names(repo: Path) -> set[str]:
    """Every Zephyr board name that actually has a tree under
    `zephyr/boards/alp/`, read from each tree's own `board.yml`
    `board: name:` field -- existence, not naming shape, is what makes a
    target buildable. Mirrors `check_board_target_tree_parity.py`'s
    `_load_real_board_names` (issue #999's own list of what's real),
    duplicated here rather than imported: that script is a CI gate over
    declared SoM presets, this is a runtime planner check over one
    resolved slice, and a ~10-line directory glob is cheaper than
    cross-importing a top-level gate script into the package.
    """
    boards_dir = repo / "zephyr" / "boards" / "alp"
    names: set[str] = set()
    if not boards_dir.is_dir():
        return names
    for board_yml in sorted(boards_dir.glob("*/board.yml")):
        doc = yaml.safe_load(board_yml.read_text(encoding="utf-8")) or {}
        name = (doc.get("board") or {}).get("name")
        if isinstance(name, str):
            names.add(name)
    return names


class UnknownBoardTargetError(ValueError):
    """Raised by `_slice_command` when a zephyr slice's `board:` target
    (resolved from the SoM preset's `topology.<core>.board:`) names no
    tree under `zephyr/boards/alp/` (issue #999 one layer down: the
    *declaration* gate `check_board_target_tree_parity.py` already
    flags this at the metadata level; this is the same fact checked at
    *emit* time, so the planner never hands a consumer -- `tan`, `west`
    itself -- a `west build -b <board>` command that is guaranteed to
    fail with Zephyr's own "No board named ... Invalid BOARD" error).

    Carries the SKU/core/board/what-exists facts so the caller can
    render them in the customer's own terms, same as `UnrootedPathError`
    above.
    """

    def __init__(self, sku: str, core_id: str, board: str,
                 real_boards: set[str]) -> None:
        self.sku = sku
        self.core_id = core_id
        self.board = board
        self.real_boards = real_boards
        super().__init__(
            f"SoM '{sku}' core '{core_id}' wants Zephyr board '{board}', "
            f"which has no tree under zephyr/boards/alp/ -- board bring-up "
            f"for this target has not happened yet."
        )


def _tokenize(path: Path, base_dir: Path, repo: Path) -> str:
    """Render an absolute path as a portable `${PROJECT_ROOT}`/`${SDK_ROOT}`
    token (issue #865) instead of baking in THIS checkout's absolute path.
    tan-cli's plan reader substitutes both tokens at materialise time, so a plan
    emitted on one machine/checkout can be materialised faithfully on
    another -- the split-brain risk a baked-in absolute path invites.

    Prefers the MORE SPECIFIC (deeper) root when both contain the path -- an
    SDK nested inside the project dir must tokenize an SDK-owned path as
    `${SDK_ROOT}`, not `${PROJECT_ROOT}/<sdk>/...` -- and `${PROJECT_ROOT}`
    on a tie (the family sysbuild base and the stock M-core shim app are
    SDK-owned; most other anchored paths are project-owned). Raises
    `UnrootedPathError` for a path under neither
    root -- never returns a bare absolute path, so a non-hermetic path can
    never silently reach a `planPathMode: tokened` plan.
    """
    path = Path(path)
    roots = ((base_dir, "${PROJECT_ROOT}"), (repo, "${SDK_ROOT}"))
    for root, token in sorted(roots, key=lambda r: -len(Path(r[0]).parts)):
        try:
            rel = path.relative_to(root)
        except ValueError:
            continue
        return token if rel == Path(".") else f"{token}/{rel.as_posix()}"
    raise UnrootedPathError(path.as_posix())


def project_build_root(build_root: Path, base_dir: Path) -> Optional[Path]:
    """`build_root` as a normalised path relative to `base_dir`, or None when
    it is outside the project.

    `${BUILD_ROOT}` (#3223) stands for the plan's `buildRoot` under the
    directory the consumer builds in, so it only has a value for a `buildRoot`
    that is relative and does not climb out with `..`; tan refuses the token
    with any other (`build.plan-invalid`).
    """
    base = Path(os.path.normpath(base_dir))
    try:
        return Path(os.path.normpath(base / build_root)).relative_to(base)
    except ValueError:
        return None


def _tokenize_generated(path: Path, slice_: Slice, base_dir: Path) -> str:
    """Render a planner-generated file or directory under the build root as
    `${BUILD_ROOT}/...` (#3223).

    `path` is `slice_.build_dir`'s parent (the build root) or below, relative
    to `base_dir` unless the build root is absolute. Only generated paths come
    here: a source path that happens to sit under the build root stays a
    `_tokenize` path, because it does not move with the consumer's build root.
    A build root outside the project has no `${BUILD_ROOT}` value and falls
    back to `_tokenize` (`${SDK_ROOT}/...`, or `UnrootedPathError`).
    """
    build_root = Path(slice_.build_dir).parent
    if project_build_root(build_root, base_dir) is None:
        return _tokenize((Path(base_dir) / path).resolve(), base_dir, REPO)
    return f"${{BUILD_ROOT}}/{path.relative_to(build_root).as_posix()}"


def _slice_command(
    project: BoardProject,
    slice_: Slice,
    base_dir: Path,
) -> Optional[list[str]]:
    """Resolve the build command for a slice.  Returns None when there is no
    buildable command yet -- the caller carries the slice as `skipped` /
    `no-command`, never dropped.  Raises `UnrootedPathError` /
    `UnknownBoardTargetError` / `UnbuildableYoctoMachineError` for a slice
    the plan must block rather than mis-emit.

    `base_dir` anchors every relative `app:` path -- the directory holding
    the project's `board.yaml` (or an equivalent explicit root), NEVER the
    caller's process CWD.  A relative `app:` means "relative to the project
    file that named it", so the same board.yaml must resolve identically no
    matter where the emitting process happens to be invoked from
    (issue #596).
    """
    # `cameras:` unbuildable for this core (none/ambiguous owner, missing
    # shield or overlay): block the command, whatever the OS.
    _cameras.check(project, slice_)
    if slice_.os == "zephyr":
        if not slice_.app or not slice_.board:
            return None
        real_boards = _real_zephyr_board_names(REPO)
        # `board:` may carry Zephyr's extended `board/soc/variant`
        # qualifier (e.g. AEN801's `alp_e1m_aen801_m55_hp/ae822fa0e5597ls0/
        # rtss_hp`) -- a tree's board.yml `name:` is always the bare board
        # only, so check existence on the bare form (same `bare =
        # raw.split()[0].split("/")[0]` normalisation
        # check_board_target_tree_parity.py uses); the full qualified
        # string still goes to `west build -b` unchanged below.
        bare_board = slice_.board.split()[0].split("/")[0]
        if bare_board not in real_boards:
            raise UnknownBoardTargetError(
                project.sku, slice_.core_id, slice_.board, real_boards)
        # NB: no explicit `-d`. west's default output is <cwd>/build (a
        # subdirectory of the command's cwd = buildDir), so the tree lands
        # at <buildDir>/build/. Adding `-d <buildDir>` here would
        # double-nest (west resolves a relative -d against its cwd,
        # already = buildDir) -- see finding M14.
        #
        # The consumer does NOT have to reconcile that nesting any more:
        # `_slice_artifacts` reports the `<buildDir>/build/...` paths west
        # actually writes (issue #1360). `-d .` was the alternative -- it
        # would move west's tree to <buildDir> itself and make the old
        # un-nested `artifacts` spelling true -- and was REJECTED: this
        # slice's `alp.conf` is materialised at <buildDir>/alp.conf and
        # handed to this very command via `-DEXTRA_CONF_FILE=`, so making
        # <buildDir> west's own build dir puts that file inside the tree
        # `west build -p` (or a `--pristine=auto` board/app change) wipes,
        # deleting the fragment the command line points at. Today it sits
        # one level ABOVE west's tree, where pristine cannot reach it.
        # Tokenized (issue #865): `_zephyr_app_dir` resolves an absolute
        # path (project-anchored for a customer app, SDK-anchored for the
        # stock M-core shim) -- see `_tokenize`.
        cmd = [
            "west", "build",
            "-b", slice_.board,
            _tokenize(_zephyr_app_dir(slice_.app, base_dir), base_dir, REPO),
        ]
        # ADR 0014 Phase-3 conf->build: wire the generated sysbuild
        # overlays into the build command itself.  `_shared_artefacts`
        # emits the top-level overlay at build_root/alp_sysbuild.conf.
        # Pass --sysbuild whenever a `boot:` block configures a sysbuild
        # image, and point sysbuild at that overlay.  TF-M is not a
        # sysbuild image on Zephyr v4.5.0: a `/ns` app image builds it
        # from CONFIG_BUILD_WITH_TFM in its alp.conf (#3217).  Absent a
        # `boot:` block, the stock per-family sysbuild defaults apply.
        #
        # Zephyr normally derives Python3_EXECUTABLE from the interpreter
        # that launched west (WEST_PYTHON). A pre-existing CMake cache can
        # already define Python3_EXECUTABLE, however, which prevents that
        # hand-off and can select a host Python without the west package.
        # The orchestrator itself runs under the intended workspace Python,
        # so pin it as an explicit CMake cache override (issue #787).
        # ${PYTHON} token, not `sys.executable` (issue #865): this plan is
        # emitted once by whichever Python ran the planner, but may be
        # materialised on a different host/checkout than that -- baking in
        # a concrete interpreter path here would pin THIS run's Python, not
        # the consumer's. tan-cli's `--plan-from` path substitutes ${PYTHON} with its
        # own resolved interpreter (forward-slashed for the same CMake
        # backslash-escape reason issue #787/#849 fixed: CMake parses
        # `\U`/`\N` etc. in a Windows path as an invalid character escape)
        # at materialise time; the SDK never emits a bare fallback here.
        defines = ["-DPython3_EXECUTABLE=${PYTHON}"]
        is_sysbuild = bool(emit_sysbuild_conf(project))
        if is_sysbuild:
            cmd.append("--sysbuild")
            # SB_CONF_FILE is the only supported way to name a
            # non-default top-level sysbuild overlay: `west build` is a
            # ZEPHYR extension command, and no Zephyr has ever had a
            # `--sysbuild-config` flag -- west forwarded the unknown
            # argument to CMake, which failed the configure step with
            # `Unknown argument --sysbuild-config` (issue #805).
            #
            # The path must be ABSOLUTE.  sysbuild resolves a relative
            # SB_CONF_FILE against APP_DIR, not the command's cwd
            # (share/sysbuild/cmake/modules/sysbuild_kconfig.cmake),
            # so the cwd-relative form this used to emit would silently
            # look for the overlay under the application's source dir.
            #
            # `${BUILD_ROOT}` (#3223), which the consumer resolves to an
            # absolute path: the overlay is a generated file at the root of
            # its build root, wherever that is.
            sb_conf = _tokenize_generated(
                Path(slice_.build_dir).parent / "alp_sysbuild.conf",
                slice_, base_dir)
            # LAYER, don't replace: SB_CONF_FILE accepts a `;`-joined
            # list, and sysbuild merges every listed file in order
            # (later files win on a repeated symbol).  When the SoM
            # family ships a curated zephyr/sysbuild/<family>/
            # sysbuild.conf, put it FIRST so the customer's `boot:`
            # overlay lands as deltas on top of the curated base
            # instead of forking family boot policy into two
            # divergent places (issue #807).
            family_base = sysbuild_family_base_conf(project)
            # Forward slashes: CMake's `cmake_path()` (which
            # sysbuild_kconfig.cmake uses to split the `;`-joined
            # SB_CONF_FILE list) only recognises `/` -- a native
            # Windows backslash path here dies the configure step
            # with "File ... not found", the same class of bug
            # #849 fixed for -DPython3_EXECUTABLE. `_tokenize` (#865)
            # already emits posix-form tokens, so this holds for both:
            # `sb_conf` is under the build root (`${BUILD_ROOT}/...`),
            # `family_base` is SDK-anchored (`${SDK_ROOT}/...`) -- the
            # `;`-joined list correctly carries both roots.
            sb_conf_files = (
                [_tokenize(family_base, base_dir, REPO), sb_conf]
                if family_base else [sb_conf]
            )
            defines.append(f"-DSB_CONF_FILE={';'.join(sb_conf_files)}")
            # The curated base carries no signing key (a conf file
            # cannot hold an absolute path; a relative one resolves
            # against MCUBOOT_DIR / WEST_TOPDIR, #2950), so pass the
            # shared dev key as an absolute, SDK-anchored -D.
            user_key = ((project.boot or {}).get("signing") or {}).get(
                "key_file")
            default_key = sysbuild_default_signing_key(project)
            if user_key:
                # board.schema.json: key_file is relative to the project
                # root.  Resolve it against the board.yaml directory and
                # pass an anchored absolute -D (never a bare-relative
                # path, which MCUboot/the signer resolve elsewhere).
                key_path = Path(user_key)
                if not key_path.is_absolute():
                    key_path = base_dir / key_path
                if not key_path.is_file():
                    raise OrchestratorError(
                        "boot.signing.key_file resolves to "
                        f"{key_path.as_posix()}, which is not a file; "
                        "key_file is relative to the board.yaml "
                        "directory (or give an absolute path)")
                try:
                    key_val = _tokenize(key_path, base_dir, REPO)
                except UnrootedPathError:
                    key_val = key_path.as_posix()
                defines.append(
                    f'-DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE="{key_val}"')
            elif default_key is not None:
                defines.append(
                    "-DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE="
                    f'"{_tokenize(default_key, base_dir, REPO)}"')
        # Wire the slice's materialised per-core Kconfig fragment
        # (`_slice_config_artefact` -> build_dir/alp.conf, carried in the
        # plan's `configArtefacts`) into the build command via
        # EXTRA_CONF_FILE -- Zephyr's supported extra-fragment merge point
        # (layered on prj.conf). The path is `${BUILD_ROOT}`-anchored
        # (#3223), never Path.cwd() (issue #596), so the plan is
        # byte-identical wherever it is emitted.
        #
        # A --sysbuild build scopes per-image variables as
        # -D<image>_VAR: a bare -DEXTRA_CONF_FILE would land on the
        # SYSBUILD image, not the application, silently dropping the
        # per-core alp.conf on boot:/OTA projects. The application image's
        # name IS derivable: sysbuild names it after the basename of the
        # app directory (`get_filename_component(app_name ${APP_DIR}
        # NAME)` in share/sysbuild/CMakeLists.txt), i.e. the directory
        # `west build` is handed above -- so emit the image-prefixed form
        # (#866, the plan-native replacement for the per-example
        # CMakeLists.txt bridge #870).
        #
        # CAVEAT: the prefix is the app directory's real basename, but the
        # command's app dir is a `${PROJECT_ROOT}` token. When the app dir
        # IS the project root (`app: ./src` falls back to the example
        # root), the image name is the project root's directory name, so a
        # tokened plan materialised under a differently-named root names a
        # stale image and Zephyr silently ignores the arg. A consumer that
        # relocates the project root must re-derive the prefix from the
        # substituted app dir (documented in docs/heterogeneous-builds.md).
        alp_conf = _tokenize_generated(
            Path(slice_.build_dir) / "alp.conf", slice_, base_dir)
        extra_var = "EXTRA_CONF_FILE"
        image = None
        if is_sysbuild:
            image = _zephyr_app_dir(slice_.app, base_dir).name
            extra_var = f"{image}_EXTRA_CONF_FILE"
        defines.append(f"-D{extra_var}={alp_conf}")
        # build.compiler (#3200): Clang for the application image only;
        # the same image-prefix CAVEAT as EXTRA_CONF_FILE above applies.
        defines.extend(zephyr_compiler_defines(slice_, image))
        # security.psa.persistent_slots (#3217): every Zephyr image gets
        # the requested count, and zephyr/cmake/alp_psa_guard.cmake fails
        # the configure of any image that resolves MBEDTLS_PSA_CRYPTO_C
        # with a different MBEDTLS_PSA_KEY_SLOT_COUNT -- including one the
        # planner could not predict builds PSA Crypto.  Unprefixed even
        # under sysbuild: the guard reads it with zephyr_get(... SYSBUILD
        # LOCAL), which hands it to the main image only (the
        # ALP_REQUESTED_COMPILER pattern); an image-prefixed form would
        # never reach the guard.  Always emitted, empty when the field is
        # unset: CMake caches a -D (in the image cache, or the sysbuild
        # cache copied into <image>_sysbuild_cache.txt on every rebuild),
        # so dropping `persistent_slots` and rebuilding in the same dir
        # would otherwise keep checking the stale count.
        slots = psa_key_slot_count(project)
        defines.append(
            f"-DALP_PSA_KEY_SLOTS={'' if slots is None else slots}")
        # `cameras:` -> ONE -DSHIELD (carrier + module shields), shared with
        # the cmake-args listing via cameras.zephyr_shield_define.
        # Sysbuild: `-D<image>_SHIELD` so MCUboot does not get the shields.
        shield = _cameras.shield_define_for_build(project, slice_, base_dir)
        if shield:
            defines.append(f"-D{shield}")
        cmd += ["--", *defines]
        return cmd
    if slice_.os == "yocto":
        # Refuse a known-non-buildable MACHINE before considering
        # image/app/recipe at all (issue #1982): none of those fields
        # matter if `bitbake`'s own MACHINE parse cannot succeed.
        if slice_.machine in YOCTO_MACHINE_UNBUILDABLE:
            raise UnbuildableYoctoMachineError(
                slice_.core_id, slice_.machine,
                YOCTO_MACHINE_UNBUILDABLE[slice_.machine])
        # `image:` always names a real recipe (e.g. `alp-image-edge`) --
        # safe to hand straight to bitbake.  `app:` is a filesystem path to
        # the app's source directory (mirrors the zephyr/baremetal `app:`
        # convention), NOT a recipe name -- `bitbake <path>` is never a
        # valid target (issue #597), so an app-only slice needs an explicit
        # `recipe:` naming the bitbake recipe that packages that source.
        if slice_.image:
            return ["bitbake", str(slice_.image)]
        if slice_.app == STOCK_IMAGE_APP:
            return ["bitbake", slice_.app]
        if slice_.app:
            if not slice_.recipe:
                return None
            return ["bitbake", str(slice_.recipe)]
        return None
    if slice_.os == "baremetal":
        if not slice_.app:
            return None
        # `-S` tokenized (issue #865) same as the zephyr app-dir arg above.
        app_path = _tokenize(_resolve_app_path(slice_.app, base_dir),
                              base_dir, REPO)
        # `-B .`, NOT `-B <slice_.build_dir>`: the plan pins this command's
        # `cwd` to the slice's buildDir (schema: "always equal to this
        # slice's buildDir"), and cmake resolves a relative `-B` against
        # its own cwd -- so the historical `-B build/<core>-baremetal`
        # double-nested the tree at `<buildDir>/build/<core>-baremetal/`,
        # where nothing that reads `artifacts`/`buildDir` would ever find
        # it (tan-cli#550). The zephyr branch avoids that SECOND level by
        # emitting no `-d` at all (finding M14, above); the one level west
        # still adds on its own is reported honestly by `_slice_artifacts`
        # rather than left for the reader to add back (issue #1360).
        return [
            "cmake", "-S", app_path, "-B", ".",
            # Every `-D` below is set BY THIS PLANNER, not by the customer,
            # and an app is free to consume none of them -- CMake would then
            # end each configure with `CMake Warning: Manually-specified
            # variables were not used by the project: ALP_SOM_FAMILY,
            # ALP_TOOLCHAIN, ...`, a warning about the planner's own
            # behaviour that the customer can neither act on nor silence.
            "--no-warn-unused-cli",
            # A best-effort IDE convenience, NOT a promise: CMake implements
            # `CMAKE_EXPORT_COMPILE_COMMANDS` "only by Makefile Generators
            # and Ninja Generators. It is ignored on other generators"
            # (CMake's own docs for the variable). This planner does not
            # choose the generator, so `artifacts.compileCommands` stays
            # null -- see `buildplan._slice_artifacts`.
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
            # Pins WHERE the slice's linked executables land
            # (`artifacts.outputDir`). The app's own CMakeLists.txt picks
            # the target NAMES -- not an SDK convention this planner may
            # invent -- so the directory is the strongest honest claim
            # available.
            #
            # ABSOLUTE (tokened, #865) on purpose: CMake resolves a RELATIVE
            # CMAKE_RUNTIME_OUTPUT_DIRECTORY against each target's own
            # CMAKE_CURRENT_BINARY_DIR, so a relative value would scatter a
            # multi-subdirectory app's outputs instead of pinning them.
            #
            # Wrapped in the no-op generator expression `$<1:...>` on
            # purpose too: "Multi-configuration generators (Visual Studio,
            # Xcode, Ninja Multi-Config) append a per-configuration
            # subdirectory to the specified directory UNLESS A GENERATOR
            # EXPRESSION IS USED" (CMake's own RUNTIME_OUTPUT_DIRECTORY
            # docs). Without it the plan says `<buildDir>/output` while the
            # binary is at `<buildDir>/output/Debug/` on every
            # multi-config generator -- measured on Ninja Multi-Config, and
            # the default generator on Windows (Visual Studio) is one.
            f"-DCMAKE_RUNTIME_OUTPUT_DIRECTORY=$<1:"
            f"{_tokenize_generated(Path(slice_.build_dir) / 'output', slice_, base_dir)}>",
            # tan-cli#551: the slice's `-DALP_SOM_SKU` / `-DALP_SOM_FAMILY`
            # / `-DALP_CORE_ID` / `-DALP_TOOLCHAIN` / NPU-dispatch cache
            # entries. They used to be rendered ONLY into a `cmake-args.txt`
            # nothing ever read, then dropped outright with that artefact
            # (#1278) -- the configure has never carried a single one of
            # them. The bare `#if defined(...)` guards from the same source
            # (`ALP_BOARD_<slug>`, `ALP_SOM_<SKU>`) CANNOT ride here (cmake
            # rejects a `-D` with no `=value`); they arrive as real compiler
            # definitions via -DCMAKE_PROJECT_INCLUDE below.
            *_baremetal_cache_args(project, slice_),
            *_baremetal_project_include_arg(project, slice_, base_dir),
        ]
    return None


#: Filename of the generated CMake include a baremetal slice's configure
#: pulls in via `-DCMAKE_PROJECT_INCLUDE`.  Shared by `_slice_command`
#: (which references it) and `buildplan._slice_config_artefact` (which
#: renders its contents) so the two cannot name different files.
BAREMETAL_PROJECT_INCLUDE = "alp-baremetal.cmake"


def _baremetal_alp_lines(project: BoardProject, slice_: Slice) -> list[str]:
    """The slice's `-D` lines, read from the SINGLE source that renders
    them -- `kconfig.py::_slice_cmake_args`, the same text
    `alp_project.py --emit cmake-args` prints -- so the plan's configure
    and that emit can never drift.

    That emit is a TEXT format, not an argv: it opens with a
    `# Auto-generated ...` banner, and `libraries.baremetal_cmake_args`
    contributes `# library <name>: <cmake hint>` lines that are prose FOR
    A HUMAN (no `-D` in them at all).  Only real flags survive here --
    handing cmake a `#`-prefixed line would make it a stray source-dir
    argument, not a define.
    """
    # Lazy: `kconfig` is a heavier sibling, and `buildplan` already imports
    # this module lazily for the same cycle-avoidance reason.
    from .kconfig import _slice_cmake_args

    return [line for line in _slice_cmake_args(project, slice_).splitlines()
            if line.startswith("-D")]


def _baremetal_cache_args(
    project: BoardProject,
    slice_: Slice,
) -> list[str]:
    """The `-DNAME=VALUE` subset of the slice's `-D` lines -- CMake CACHE
    entries, safe to pass on the configure command line verbatim.

    Split from the bare `-DNAME` guards on the one thing that actually
    distinguishes them: `cmake -D` REQUIRES `VAR[:type]=value` and exits
    1 with `Parse error in command line argument: ALP_BOARD_E1M_EVK /
    Should be: VAR:type=value` on anything else (measured, not assumed).
    `docs/board-config-emit.md` documents that split from the other side.
    """
    return [line for line in _baremetal_alp_lines(project, slice_)
            if "=" in line]


def _baremetal_compile_guards(
    project: BoardProject,
    slice_: Slice,
) -> list[str]:
    """The bare `-DNAME` subset of the slice's `-D` lines, `-D` stripped.

    These are compile-time `#if defined(...)` guards, NOT cache entries:
    `ALP_BOARD_<SLUG>` gates `include/alp/board.h`'s board facade and
    `ALP_SOM_<SKU>` gates the per-SKU override block in the generated
    `<alp/soc_caps.h>`.  A CMake cache variable of the same name is
    invisible to the preprocessor, so they only do their job as real
    compiler definitions -- which is what `_baremetal_project_include`
    turns them into.  Zephyr slices get the identical guards through
    `CONFIG_COMPILER_OPT="-D..."` in their alp.conf.
    """
    return [line[len("-D"):]
            for line in _baremetal_alp_lines(project, slice_)
            if "=" not in line]


def _baremetal_project_include(
    project: BoardProject,
    slice_: Slice,
) -> Optional[str]:
    """Contents of the slice's generated `alp-baremetal.cmake`, or None
    when the slice needs no compile-time guards.

    Wired into the configure as `-DCMAKE_PROJECT_INCLUDE=<abs path>`,
    which CMake includes at the end of every `project()` call (CMake
    3.15+, comfortably below the repo-wide `cmake_minimum_required(VERSION
    3.20)`).  Deliberately NOT `-DCMAKE_C_FLAGS=-DALP_BOARD_...`: setting
    that variable from the command line seeds the cache entry itself, so a
    firmware toolchain file's `CMAKE_C_FLAGS_INIT` (`-mcpu=cortex-m55
    -mfloat-abi=hard`, ...) would never be applied -- silently building the
    slice for the wrong core.  `add_compile_definitions` only ADDS, and
    cannot drop a flag.
    """
    guards = _baremetal_compile_guards(project, slice_)
    if not guards:
        return None
    lines = [
        "# Auto-generated by scripts/alp_orchestrate -- do not edit.",
        "# Pulled in by the slice's configure via -DCMAKE_PROJECT_INCLUDE.",
        "# Compile-time guards <alp/board.h> / <alp/soc_caps.h> test with",
        "# #if defined(...); a CMake cache variable would not reach the",
        "# preprocessor at all.",
        f"add_compile_definitions({' '.join(guards)})",
    ]
    return "\n".join(lines) + "\n"


def _baremetal_project_include_arg(
    project: BoardProject,
    slice_: Slice,
    base_dir: Path,
) -> list[str]:
    """`['-DCMAKE_PROJECT_INCLUDE=<abs tokened path>']`, or `[]` when the
    slice has no guards to carry (absence-emits-nothing: no dangling
    reference to a file `_slice_config_artefact` would not have written).

    ABSOLUTE once the token is resolved, never cwd-relative: CMake resolves a
    relative `CMAKE_PROJECT_INCLUDE` against the SOURCE dir of the
    `project()` that pulls it in, which is the app's tree, not the slice's
    build dir. Tokened like the zephyr branch's `-DEXTRA_CONF_FILE` (#3223).
    """
    if _baremetal_project_include(project, slice_) is None:
        return []
    inc = _tokenize_generated(
        Path(slice_.build_dir) / BAREMETAL_PROJECT_INCLUDE, slice_, base_dir)
    return [f"-DCMAKE_PROJECT_INCLUDE={inc}"]


def _slice_post_commands(slice_: Slice) -> list[list[str]]:
    """Argv steps that MUST run, in order, AFTER the slice's `command`.

    `west build` (zephyr) and `bitbake` (yocto) each configure AND build in
    one invocation, so they need none. `cmake -S ... -B ...` only
    CONFIGURES: without the `cmake --build` step below, a baremetal slice
    exits 0 having produced a `CMakeCache.txt` and no object file, no
    archive and no executable -- a green build over an empty output
    directory (tan-cli#550).

    `.` (not the build dir path) for the same cwd-relative reason
    `_slice_command`'s baremetal `-B .` uses; the caller pairs every step
    with the slice's buildDir as its `cwd`.

    No `--parallel`: job-count is the consumer's scheduling policy, the
    same reason the plan carries no `sequential` key.
    """
    if slice_.os == "baremetal":
        return [["cmake", "--build", "."]]
    return []


def _resolve_app_path(app: str, base_dir: Path) -> Path:
    """Resolve `./linux` or absolute paths from a slice.app.

    Relative paths resolve against `base_dir` (the project's board.yaml
    directory) -- never the process's current working directory, so the
    result is identical regardless of the caller's CWD (issue #596).

    `cores.<id>.app:` is a raw caller-supplied filesystem path -- like
    `--input` and `extra_libraries[].profile:` (#1961) -- and unlike
    `preset:`/`som.sku`, board.schema.json types it a bare `"string"`
    with no pattern, so it reaches this `.resolve()` unsanitised. A
    symlink loop (ELOOP) surfaces differently per platform: on POSIX,
    `Path.resolve()` detects the cycle itself and raises `RuntimeError`
    before returning; on Windows it returns without raising at all (the
    `.is_file()` calls in `_zephyr_app_dir` below are where the Windows
    crash actually surfaces for a zephyr slice) -- confirmed against a
    real symlink loop on both platforms, not a mock. Same `except`
    shape as `validate.py`'s `profile:` guard and `loader.py`'s
    `_load_yaml` (#1961/#1987): raise a clean `OrchestratorError`
    instead of letting the raw `RuntimeError`/`OSError` crash the CLI.
    """
    if app == STOCK_SHIM_APP:
        return STOCK_SHIM_DIR
    p = Path(app)
    if p.is_absolute():
        return p
    try:
        return (Path(base_dir) / p).resolve()
    except (OSError, RuntimeError) as e:
        raise OrchestratorError(
            f"app: '{app}' could not be resolved: {e}") from e


def _zephyr_app_dir(app: str, base_dir: Path) -> Path:
    """Resolve a Zephyr slice's `app:` to the directory holding the
    application `CMakeLists.txt` (what `west build` needs).

    `base_dir` anchors relative paths -- see `_resolve_app_path`.

    Two example conventions are supported:

      * multicore examples point `app:` straight at a self-contained
        Zephyr app directory (e.g. ``./m33_sm`` -- carries its own
        CMakeLists.txt + prj.conf); used verbatim.
      * single-core examples keep one CMakeLists.txt at the example
        root and point `app:` at the sources subdir (e.g. ``./src`` with
        ``target_sources(app PRIVATE src/main.c)``).  The sources dir has
        no CMakeLists.txt of its own, so fall back to its parent (the
        example root) which does.

    Same unguarded-path defect class as `_resolve_app_path` above
    (#1961/#1987): a symlink-loop `app:` reaches `.resolve()` clean on
    Windows (see there), then crashes HERE instead -- `Path.is_file()`
    raising a plain `OSError` (`WinError 1920`, "The file cannot be
    accessed by the system") -- confirmed by driving a real WSL-made
    symlink loop through the real CLI on Windows CPython 3.11.3, not a
    mock. Both `.is_file()` calls are wrapped the same way.
    """
    p = _resolve_app_path(app, base_dir)
    try:
        has_cmakelists = (p / "CMakeLists.txt").is_file()
    except (OSError, RuntimeError) as e:
        raise OrchestratorError(
            f"app: '{app}' could not be resolved: {e}") from e
    if has_cmakelists:
        return p
    try:
        parent_has_cmakelists = (p.parent / "CMakeLists.txt").is_file()
    except (OSError, RuntimeError) as e:
        raise OrchestratorError(
            f"app: '{app}' could not be resolved: {e}") from e
    if parent_has_cmakelists:
        return p.parent
    return p
