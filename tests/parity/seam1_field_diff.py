#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Seam-1 comparator: live alp-sdk build-plan emit vs. the frozen oracle.

ADR-0020 (alp-sdk#855 amendment) requires a two-seam parity gate before the
`tan`-is-sole-executor migration can release. This is seam 1: **plan-shape**
parity -- does a live `--emit build-plan` from the alp-sdk checkout under test
still match the frozen oracle's command / env / appDir / skip-fail-decision
shape, field for field? Seam 2 (materialise byte-check + a real build + a
Renode smoke test) is not seeded in alp-sdk -- see `tests/parity/README.md`;
alp-sdk has no job for it. It IS implemented on the tan-cli side: tan-cli's
own `.github/workflows/parity.yml` `seam2` job runs `tan build --materialise`,
a real `west`/Zephyr build through `tan build`, and a Renode boot smoke test
against alp-sdk's pinned tag.

Seam-1 deliberately does NOT compare the materialised config-artefact
CONTENT (`slices[*].configArtefacts[*].contents` / `sharedArtefacts[*].
contents` -- the rendered alp.conf/local.conf/DTS-overlay/
sysbuild-conf bytes each slice carries): that content is covered
byte-for-byte by `tests/fixtures/emit-snapshots/*.{build-plan,zephyr-conf}.
snap` (every oracle board has a corresponding emit-snapshot case -- see
`tests/parity/README.md`'s coverage table) and, eventually, by seam-2's real
build. Diffing content here as well as there turned every intentional
emitter content change (a Kconfig-gating fix, a new peripheral default) into
a seam-1 failure requiring a bespoke strip in `normalize_plan` -- a
per-change treadmill that eroded the gate's actual job instead of doing it
(#874 follow-up). `_drop_artefact_contents` removes the content, keeping
each artefact's `path` in the shape check: an artefact appearing/vanishing/
moving is still a real seam-1 failure.

The oracle (`tests/parity/oracle/*.build-plan.json`) was captured at alp-sdk
`df312cec^` == `97ad481b` ("feat(build-plan): publish envAppendPath +
executionPolicy (ADR-0020 Phase 1, additive)", #847) -- the last SHA that
carries *both* `fan_out` (the retired in-repo executor, still alive as a
build oracle at that point) and the Phase-1 fields (`envAppendPath`,
`executionPolicy`) `tan` now depends on. `df312cec` (#848) retired `fan_out`
and every SDK-side executor, so nothing after it can be diffed against an
in-repo oracle again -- this is the last frame where that comparison exists.

Build plans are NOT hermetic: they embed the emitting checkout's absolute
root path (`env.ALP_SDK_ROOT`, `envAppendPath.*`, per-slice `appDir`), the
emitting commit (`sdkCommit`) and SDK release version (`sdkVersion`), and
the emitting host's Python interpreter path (each cmake/sysbuild slice's
`-DPython3_EXECUTABLE=<path>` arg, pinned by `orchestrator.py`'s
`sys.executable`). All four are real signal for a human but pure noise for
a parity diff -- normalize them before comparing:

  * any string carrying the checkout root as a prefix -> the root prefix is
    replaced with the literal token ``__SDKROOT__`` (root discovered from the
    plan's own ``slices[0].env.ALP_SDK_ROOT`` -- no path is hardcoded);
  * ``sdkCommit`` -> the literal token ``__SHA__``;
  * ``sdkVersion`` -> dropped entirely (it bumps every version-bump PR with
    zero shape change, so there is no stable token to normalize it to --
    unlike `sdkCommit`, whose oracle value stays pinned to 97ad481b forever);
  * a ``command.args`` entry matching ``-DPython3_EXECUTABLE=<path>`` -> the
    path is replaced with the literal token ``<PYEXE>``.

Issue #865 flips a LIVE plan's emit from those baked-in absolute paths to
literal ``${SDK_ROOT}``/``${PROJECT_ROOT}``/``${PYTHON}`` tokens (tan-cli,
PR #24, substitutes them at materialise time), and issue #3223 adds
``${BUILD_ROOT}`` and a ``${PROJECT_ROOT}``-anchored ``boardYaml``. The frozen
97ad481b oracle predates both and stays absolute -- `normalize_plan` reconciles the two
shapes onto the same normalized form; see its docstring for the mapping.

Four hand-reviewed deltas are allowed to pass without failing the gate.

The first is ``slices[*].debug.probe`` going from ``"openocd"`` (the oracle,
at 97ad481b)
to ``null`` (df312cec and later). That is #848's hand-reviewed, intentional
change: the SDK-side executor named a debug-probe runner because it drove
`west`/OpenOCD itself; post-ADR-0020 the SDK doesn't own flashing at all, so
`probe` is no longer a value it can honestly assert -- `tan` (or the caller)
picks the probe. `debug.probe` moving to `null` is a downgrade to "SDK is not
claiming" and not a hidden capability loss. See ADR-0020's Amendment: "the
only 97ad481b<->df312cec emit delta is `debug.probe` 'openocd'->null,
hand-reviewed."

The second is the pair of keys the oracle predates entirely --
``slices[*].postCommands`` and ``slices[*].artifacts.outputDir``, added by
#1344 (alplabai/tan-cli#550) -- and ONLY where the live plan carries their
inert non-baremetal default (``[]`` and ``null``). See
``_ALLOWED_ADDITIVE_KEYS`` for why that allowance is keyed on the exact
value and not on "the oracle didn't have this key" alone.

The third is a zephyr slice's six ``artifacts`` paths gaining the
``build/`` level ``west build`` actually writes -- ``<buildDir>/zephyr/
zephyr.elf`` (oracle) to ``<buildDir>/build/zephyr/zephyr.elf`` (live),
alp-sdk #1360. The oracle's spelling names a file west never creates: the
slice's ``command`` runs with cwd=``buildDir`` and no ``-d``, so west
appends its own default ``build`` level. Allowed ONLY for the six named
fields and ONLY for that exact one-segment insertion -- see
``_NESTED_ARTIFACT_TAILS``.

The fourth is a slice's ``configArtefacts`` list gaining the plan's rendered
reference artefacts AFTER the oracle's own entries -- ``alp.overlay`` and
``cmake-args.txt``, in that order (alp-sdk #2771). The oracle predates them.
Allowed ONLY when the live list is the oracle's list unchanged followed by
exactly ``[alp.overlay, cmake-args.txt]``, ``[cmake-args.txt]`` (a board with
no header) or ``[alp.overlay]``, matched by basename -- see
``_RENDERED_TAILS``. Any change to the oracle's own entries, any other extra
entry, a different order of these two, and extras placed before the oracle's
entries still FAIL.

alp-sdk #1982 (the AEN801/AEN701 ``a32_cluster`` MACHINE refusal) is
NOT a fourth allowance: it is the same class of change as alp-sdk#999
above (a doomed command the planner now refuses to emit) and is handled
the same way #999 was -- by re-freezing the two affected oracle
fixtures (``multicore_rpmsg-aen.build-plan.json`` and
``audio_i2s-tone.build-plan.json``, both ``a32_cluster`` slices)
directly, recorded in ``ORACLE-PROVENANCE.txt``, rather than by adding
a comparator tolerance. See ADR-0020's post-mortem of tan-cli's
``_ALLOWED_COMMAND_TO_NULL`` for why a permanent comparator allowance
standing in for a one-file oracle sync is the failure mode to avoid
here.

Any OTHER diff -- a changed command, a changed env value, a changed slice
count, a probe change to anything other than that exact openocd->null
transition, a new key with any other value, an artifact path that moved
anywhere but that one ``build/`` level -- FAILS the gate.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
from pathlib import Path
from typing import Any, Iterator

_SDKROOT_TOKEN = "__SDKROOT__"
_SHA_TOKEN = "__SHA__"
_PYEXE_TOKEN = "<PYEXE>"
_PYEXE_ARG_RE = re.compile(r"^-DPython3_EXECUTABLE=.*$")

# The one delta ADR-0020 hand-reviewed and allows through the gate:
# debug.probe "openocd" (oracle, 97ad481b) -> null (df312cec+, #848).
_ALLOWED_OLD_PROBE = "openocd"
_ALLOWED_NEW_PROBE = None

# The second hand-reviewed allowance: two keys the 97ad481b oracle predates
# entirely, added by alp-sdk PR #1344 (alplabai/tan-cli#550) so a baremetal
# slice can no longer report success without building anything.  On every
# NON-baremetal slice both keys carry an INERT default -- `postCommands`
# `[]` (`west build`/`bitbake` configure AND build in one invocation, so
# there is no follow-up step) and `artifacts.outputDir` `null` (a zephyr
# slice's five named artifact paths already index its output; a yocto
# slice's image lands outside the slice's build dir).  All five oracle
# boards are zephyr/yocto only, so this is the entire live-vs-oracle delta
# they produce.
#
# Deliberately keyed on BOTH the exact field path AND the exact inert
# value, not a blanket "oracle `<missing>` -> falsy live value is fine":
# a blanket additive rule would let ANY future key through as long as its
# first emitted value happened to be empty, which is the opposite of what
# this comparator exists for.  A baremetal slice's non-inert values (a real
# `cmake --build .` step, a real `<buildDir>/output`) therefore still FAIL
# here -- correctly: the frozen oracle emitted no build step at all, so a
# live plan that carries one against an oracle board is an unreviewed
# shape delta a human has to look at.
# KEEP IN LOCKSTEP with tan-cli's vendored copy of this comparator.
_ALLOWED_ADDITIVE_KEYS = {
    "postCommands":          [],
    "artifacts.outputDir":   None,
}
_ADDITIVE_SLICE_RE = re.compile(r"^slices\[\d+\]\.(.+)$")

# The third hand-reviewed allowance: alp-sdk #1360.  The 97ad481b oracle
# emitted a zephyr slice's artifact paths WITHOUT the `build/` level that
# `west build` -- run with cwd=<buildDir> and no `-d` -- actually creates,
# so the frozen oracle names files west never wrote.  The live planner now
# reports the real `<buildDir>/build/...` paths.  This is a CHANGED value,
# not an additive key, so it needs its own gate rather than riding
# `_ALLOWED_ADDITIVE_KEYS`.
#
# Keyed on the exact field path AND the exact one-segment transformation:
# each artifact has a fixed tail (Zephyr's own CMake layout picks the
# names, not this planner), the oracle value must end in that tail, and
# the live value must be the oracle value with exactly one `build/`
# inserted immediately before it.  A path that moved anywhere else, gained
# two levels, or changed filename still FAILS -- which is the point: this
# allows the one reviewed relocation, not "artifact paths may drift".
# KEEP IN LOCKSTEP with tan-cli's vendored copy of this comparator.
_NESTED_ARTIFACT_TAILS = {
    "artifacts.elf":             "zephyr/zephyr.elf",
    "artifacts.map":             "zephyr/zephyr.map",
    "artifacts.bin":             "zephyr/zephyr.bin",
    "artifacts.sizeReport":      "zephyr/zephyr.stat",
    "artifacts.symbols":         "zephyr/zephyr.symbols",
    "artifacts.compileCommands": "compile_commands.json",
}


class ComparatorError(RuntimeError):
    """Raised for setup/emit failures (not diffs -- diffs are reported)."""


def _discover_sdk_root(plan: dict) -> str | None:
    """Find the checkout-root absolute path a plan embeds.

    Every slice's ``env.ALP_SDK_ROOT`` carries it; the first slice that has
    one is enough (`buildplan.py` derives it once, from the module's own
    file location, so it is constant across slices in a single plan).
    """
    for slice_ in plan.get("slices", []):
        root = slice_.get("env", {}).get("ALP_SDK_ROOT")
        if root:
            return root
    return None


def _normalize_strings(node: Any, sdk_root: str | None,
                        project_token: str | None = None,
                        build_token: str = "") -> Any:
    """Deep-copy `node`, replacing every checkout-root occurrence in any
    string, and tokenizing any `-DPython3_EXECUTABLE=<path>` command arg.

    A plain prefix check isn't enough: some fields embed the root
    mid-string alongside other content (e.g. a sysbuild `-DSB_CONF_FILE=
    <root>/a;<root>/b` arg carries the root twice, neither at index 0), so
    this does a global substring replace rather than a prefix-only one.

    `-DPython3_EXECUTABLE=<path>` is a second, unrelated non-hermetic field:
    it carries the emitting host's interpreter path (`sys.executable`, not
    the checkout root), so it needs its own match -- tokenizing the whole
    arg, not just a substring, keeps the shape check (the arg must still be
    present) while dropping the host-specific value. This also already
    covers a tokened live plan's literal `${PYTHON}` (issue #865): the
    regex matches on the `-DPython3_EXECUTABLE=` prefix alone, so it fires
    regardless of what follows.

    `project_token`, when set (a #865 tokened plan -- see `normalize_plan`),
    substitutes the `${PROJECT_ROOT}`/`${BUILD_ROOT}`/`${SDK_ROOT}` literal
    tokens; a `;`-joined value (e.g. `SB_CONF_FILE`) can legitimately carry
    more than one, so every substitution always runs rather than branching on
    which is present.
    """
    if isinstance(node, dict):
        return {k: _normalize_strings(v, sdk_root, project_token, build_token)
                for k, v in node.items()}
    if isinstance(node, list):
        return [_normalize_strings(v, sdk_root, project_token, build_token)
                for v in node]
    if isinstance(node, str):
        if _PYEXE_ARG_RE.match(node):
            return f"-DPython3_EXECUTABLE={_PYEXE_TOKEN}"
        if project_token is not None:
            return (node.replace("${PROJECT_ROOT}", project_token)
                        .replace("${BUILD_ROOT}", build_token)
                        .replace("${SDK_ROOT}", _SDKROOT_TOKEN))
        if sdk_root:
            return node.replace(sdk_root, _SDKROOT_TOKEN)
    return node


def _project_relpath(plan: dict, board_yaml: str | None) -> str:
    """The project directory relative to the SDK root, e.g.
    `examples/audio/i2s-tone`.

    `board_yaml` is the repo-relative path the plan was emitted for. A live
    plan's own `boardYaml` cannot give it: since #3223 it is
    `${PROJECT_ROOT}/<file>`. Without `board_yaml` the plan's own value is
    used, which only a pre-#3223 (as-passed) plan carries usefully. Every
    harness fixture lives UNDER the SDK root, so once `${SDK_ROOT}` is
    substituted in, `${PROJECT_ROOT}` == `__SDKROOT__/<this relpath>`.
    """
    return os.path.dirname(board_yaml or plan.get("boardYaml") or "")


# The #863/#871 planner change adds a `-DEXTRA_CONF_FILE=<per-core alp.conf>`
# arg to each NON-sysbuild Zephyr slice's command that the frozen 97ad481b
# oracle predates -- the intended, hand-reviewed ADR-0020 delta (see the
# ADR-0020 amendment), analogous to the debug.probe openocd->null allowance.
# This is a COMMAND-SHAPE delta (an arg present/absent), not a content delta,
# so it stays even after content dropped out of scope below.
#
# Detected the same way the emitter itself decides
# (`orchestrator.py::_slice_command`): a sysbuild slice's `command.args`
# carries the literal `--sysbuild` flag. A NON-sysbuild slice carries the
# bare `-DEXTRA_CONF_FILE=`; a sysbuild slice carries the image-scoped
# `-D<image>_EXTRA_CONF_FILE=` instead (#866), where <image> is the basename
# of the slice's west app-dir arg. A bare arg on a sysbuild slice (lands on
# the sysbuild image, not the app) or a prefix naming another image (e.g.
# mcuboot) is a regression and must still fail, so each form is stripped
# only on the slice kind -- and, for sysbuild, the image -- it belongs to.
# KEEP IN LOCKSTEP with tan-cli's vendored copy of this comparator.
def _is_image_scoped_extra_conf(arg, image):
    """`-D<image>_EXTRA_CONF_FILE=...` for exactly the app image `image`."""
    return arg.split("=", 1)[0] == f"-D{image}_EXTRA_CONF_FILE"


def _west_app_dir_basename(args):
    """Basename of the `west build` app-dir arg (first non-option arg after
    `build`), or None. Tokened paths use `/`."""
    try:
        i = args.index("build") + 1
    except ValueError:
        return None
    while i < len(args) and args[i].startswith("-"):
        i += 2 if args[i] in ("-b", "-d", "-p") else 1
    if i >= len(args):
        return None
    return args[i].replace("\\", "/").rstrip("/").rsplit("/", 1)[-1]


def _strip_863_extra_conf_file_arg(plan):
    """Remove the intended #863/#866/#871 per-core EXTRA_CONF_FILE command
    arg from every slice: bare on non-sysbuild, `-D<app image>_` on sysbuild."""
    for slice_ in plan.get("slices", []) or []:
        cmd = slice_.get("command")
        if not (isinstance(cmd, dict) and isinstance(cmd.get("args"), list)):
            continue
        # A sysbuild slice carries the image-scoped form
        # `-D<image>_EXTRA_CONF_FILE=` (#866); a bare `-DEXTRA_CONF_FILE=`
        # there is the Option-A regression and must still fail.
        sysbuild = "--sysbuild" in cmd["args"]
        image = _west_app_dir_basename(cmd["args"]) if sysbuild else None
        cmd["args"] = [a for a in cmd["args"]
                       if not (isinstance(a, str) and (
                           _is_image_scoped_extra_conf(a, image) if sysbuild
                           else a.startswith("-DEXTRA_CONF_FILE=")))]
    return plan


# alp-sdk #3200 adds `-DALP_REQUESTED_COMPILER=<gnu|llvm>` to every Zephyr
# slice's command (the configure guard's input), the same class of
# command-shape delta as the #863 EXTRA_CONF_FILE arg above.  Every oracle
# board is a default-compiler project, so only the exact `=gnu` form on a
# `west` command is stripped: `=llvm`, or the arg on a non-Zephyr command,
# still fails.  KEEP IN LOCKSTEP with tan-cli's vendored copy.
_REQUESTED_GNU_ARG = "-DALP_REQUESTED_COMPILER=gnu"


def _strip_3200_requested_compiler_arg(plan):
    """Remove the intended #3200 `-DALP_REQUESTED_COMPILER=gnu` arg from
    every `west` slice command."""
    for slice_ in plan.get("slices", []) or []:
        cmd = slice_.get("command")
        if not (isinstance(cmd, dict) and cmd.get("tool") == "west"
                and isinstance(cmd.get("args"), list)):
            continue
        cmd["args"] = [a for a in cmd["args"] if a != _REQUESTED_GNU_ARG]
    return plan


# alp-sdk #3217 adds `-DALP_PSA_KEY_SLOTS=<n>` to every Zephyr slice's
# command (the PSA guard's input), empty when board.yaml sets no
# `security.psa.persistent_slots`.  Same class of command-shape delta as
# #3200 above.  No oracle board sets that field, so only the exact empty
# form on a `west` command is stripped: a non-empty count still fails.
# KEEP IN LOCKSTEP with tan-cli's vendored copy.
_PSA_KEY_SLOTS_UNSET_ARG = "-DALP_PSA_KEY_SLOTS="


def _strip_3217_psa_key_slots_arg(plan):
    """Remove the intended #3217 empty `-DALP_PSA_KEY_SLOTS=` arg from
    every `west` slice command."""
    for slice_ in plan.get("slices", []) or []:
        cmd = slice_.get("command")
        if not (isinstance(cmd, dict) and cmd.get("tool") == "west"
                and isinstance(cmd.get("args"), list)):
            continue
        cmd["args"] = [a for a in cmd["args"]
                       if a != _PSA_KEY_SLOTS_UNSET_ARG]
    return plan


def _drop_artefact_contents(plan):
    """Drop the materialised CONTENT of every artefact, keeping only its
    `path` in the shape check.

    Config-artefact content (`slices[*].configArtefacts[*].contents`) and
    shared-artefact content (`sharedArtefacts[*].contents`) are covered
    byte-for-byte by the emit-snapshot goldens instead (see this module's
    docstring) -- seam-1 only needs to know an artefact still exists at the
    same path, not what it says.
    """
    for slice_ in plan.get("slices", []) or []:
        for art in slice_.get("configArtefacts", []) or []:
            art.pop("contents", None)
    for art in plan.get("sharedArtefacts", []) or []:
        art.pop("contents", None)
    return plan


def normalize_plan(plan: dict, board_yaml: str | None = None) -> dict:
    """Return a checkout/host-independent, content-free copy of a build-plan
    dict, ready for the seam-1 SHAPE diff. `board_yaml` is the repo-relative
    path a live plan was emitted for (see `_project_relpath`).

    Replaces the embedded checkout-root absolute path with ``__SDKROOT__``,
    ``sdkCommit`` with ``__SHA__``, and any ``-DPython3_EXECUTABLE=<path>``
    command arg's path with ``<PYEXE>`` -- the three fields that legitimately
    differ between the oracle's capture checkout/host and whatever
    checkout/host the live SDK is emitted from, without being a real parity
    break. Also drops every artefact's materialised content
    (``_drop_artefact_contents``) -- that's the emit-snapshot goldens' job.

    Issue #865 flipped a LIVE plan's emit to carry literal
    ``${SDK_ROOT}``/``${PROJECT_ROOT}``/``${PYTHON}`` tokens instead of this
    checkout's absolute paths (tan-cli, PR #24, substitutes them at
    materialise time -- KEEP THIS RECONCILIATION IN LOCKSTEP with tan-cli's
    vendored twin of this comparator). The frozen 97ad481b oracle predates
    that and still carries real absolute paths, so a tokened live plan is
    mapped to the SAME normalized form the oracle collapses to rather than
    diffed as a foreign shape:

      * ``${SDK_ROOT}``     -> ``__SDKROOT__`` (the oracle's own absolute
        checkout root also collapses here, via ``_discover_sdk_root``).
      * ``${PROJECT_ROOT}`` -> ``__SDKROOT__/<project relpath>``, where
        ``<project relpath>`` is the board.yaml's own directory (see
        ``_project_relpath``) -- the harness fixtures live under the SDK
        root, so this lands on the identical string the oracle's absolute
        ``sdk_root/<project relpath>/...`` prefix collapses to.
      * ``${BUILD_ROOT}``   -> ``__SDKROOT__/<project relpath>/<buildRoot>``
        (#3223), the oracle's spelling of the same generated files.
      * ``boardYaml``       -> repo-relative again: the oracle records it as
        passed (#3223 anchors the live one on ``${PROJECT_ROOT}``).
      * ``${PYTHON}``       -> already handled by the existing
        ``-DPython3_EXECUTABLE=`` regex match in `_normalize_strings`
        (it matches on the prefix alone, regardless of what follows).

    Gated on ``planPathMode == "tokened"`` -- a legacy (non-tokened) plan
    keeps the pre-#865 absolute-path normalization untouched.
    """
    if plan.get("planPathMode") == "tokened":
        relpath = _project_relpath(plan, board_yaml)
        project_token = f"{_SDKROOT_TOKEN}/{relpath}".rstrip("/")
        normalized = _normalize_strings(
            plan, sdk_root=None, project_token=project_token,
            build_token=f"{project_token}/{plan.get('buildRoot')}")
        if (plan.get("boardYaml") or "").startswith("${PROJECT_ROOT}/"):
            normalized["boardYaml"] = normalized["boardYaml"].removeprefix(
                f"{_SDKROOT_TOKEN}/")
    else:
        sdk_root = _discover_sdk_root(plan)
        normalized = _normalize_strings(plan, sdk_root)
    if "sdkCommit" in normalized:
        normalized["sdkCommit"] = _SHA_TOKEN
    # `sdkVersion` is the same class of volatile identity field as
    # `sdkCommit`/`sdkCommit` above: it names the emitting checkout's SDK
    # release (`metadata/sdk_version.yaml`), not the plan's shape, and bumps
    # on every version-bump PR (e.g. 0.11.1 -> 0.12.0) with zero shape change
    # -- drop it rather than diff it, same treatment as `sdkCommit`.
    normalized.pop("sdkVersion", None)
    normalized = _strip_863_extra_conf_file_arg(normalized)
    normalized = _strip_3200_requested_compiler_arg(normalized)
    normalized = _strip_3217_psa_key_slots_arg(normalized)
    normalized = _drop_artefact_contents(normalized)
    # `planPathMode` is itself a #865 addition the oracle predates (like
    # the #863/#871 command-arg addition above) -- drop it rather than diff
    # it; the token-vs-absolute SHAPE it flags is already reconciled above.
    normalized.pop("planPathMode", None)
    # `deferredPlaceholders` (#2696) is another addition the oracle predates.
    # It is derived purely from config-artefact CONTENTS, which this
    # comparator deliberately no longer diffs (`_drop_artefact_contents`
    # above; the emit-snapshot goldens pin them), so drop it too.
    normalized.pop("deferredPlaceholders", None)
    return normalized


#: Basename sequences a slice's ``configArtefacts`` may GAIN, after the oracle's
#: own entries (alp-sdk #2771, #2777). Exact and ordered: the full tail is
#: ``alp.overlay, cmake-args.txt, alp_hw_info_build.h, alp-west-libs.yml``.
#: ``cmake-args.txt`` and ``alp-west-libs.yml`` are unconditional;
#: ``alp.overlay`` drops on a board with no header (``dts-overlay-unavailable``)
#: and ``alp_hw_info_build.h`` on a SKU outside the production families
#: (``hw-info-unavailable``), so those two subsets are legal independently.
_RENDERED_TAILS = (
    ("alp.overlay", "cmake-args.txt", "alp_hw_info_build.h", "alp-west-libs.yml"),
    ("cmake-args.txt", "alp_hw_info_build.h", "alp-west-libs.yml"),
    ("alp.overlay", "cmake-args.txt", "alp-west-libs.yml"),
    ("cmake-args.txt", "alp-west-libs.yml"),
)

#: Synthetic path suffix `_walk_diff` yields for an allowed rendered tail.
_RENDERED_SUFFIX = "[+rendered]"


def _is_rendered_append(path: str, old: list, new: list) -> bool:
    """True when `new` is `old` unchanged plus one `_RENDERED_TAILS` entry."""
    if not path.endswith(".configArtefacts") or len(new) <= len(old):
        return False
    if new[:len(old)] != old:
        return False
    tail = tuple(str(a.get("path", "")).rsplit("/", 1)[-1] for a in new[len(old):])
    return tail in _RENDERED_TAILS


def _walk_diff(path: str, old: Any, new: Any) -> Iterator[tuple[str, Any, Any]]:
    """Yield (path, old_value, new_value) for every leaf mismatch."""
    if isinstance(old, dict) and isinstance(new, dict):
        keys = sorted(set(old) | set(new))
        for key in keys:
            child_path = f"{path}.{key}" if path else key
            if key not in old:
                yield (child_path, "<missing>", new[key])
            elif key not in new:
                yield (child_path, old[key], "<missing>")
            else:
                yield from _walk_diff(child_path, old[key], new[key])
        return
    if isinstance(old, list) and isinstance(new, list):
        if len(old) != len(new):
            if _is_rendered_append(path, old, new):
                yield (path + _RENDERED_SUFFIX, [],
                       [a["path"].rsplit("/", 1)[-1] for a in new[len(old):]])
                return
            yield (f"{path}[len]", len(old), len(new))
            return
        for i, (old_item, new_item) in enumerate(zip(old, new)):
            yield from _walk_diff(f"{path}[{i}]", old_item, new_item)
        return
    if old != new:
        yield (path, old, new)


def _is_allowed_additive(path: str, old: Any, new: Any) -> bool:
    """True for an oracle-predates-it key whose live value is its exact
    inert default -- see `_ALLOWED_ADDITIVE_KEYS`.

    Requires ALL THREE to line up: the oracle really has no such key
    (`<missing>`, not a changed value), the path is one of the named
    per-slice keys, and the live value is that key's documented inert
    default.  Anything else -- a different key, a different value, an
    oracle that DID carry the key -- falls through to `failing`.
    """
    if old != "<missing>":
        return False
    m = _ADDITIVE_SLICE_RE.match(path)
    if m is None:
        return False
    key = m.group(1)
    if key not in _ALLOWED_ADDITIVE_KEYS:
        return False
    return new == _ALLOWED_ADDITIVE_KEYS[key]


def _is_allowed_west_nesting(path: str, old: Any, new: Any) -> bool:
    """True for a zephyr artifact path that gained exactly the one `build/`
    level west writes -- see `_NESTED_ARTIFACT_TAILS` (alp-sdk #1360).

    Requires ALL of: the path is one of the six named per-slice artifact
    fields, both sides are strings, the oracle value ends in that field's
    fixed Zephyr tail, and the live value is the oracle value with exactly
    one `build/` segment inserted immediately before that tail.
    """
    m = _ADDITIVE_SLICE_RE.match(path)
    if m is None:
        return False
    tail = _NESTED_ARTIFACT_TAILS.get(m.group(1))
    if tail is None:
        return False
    if not isinstance(old, str) or not isinstance(new, str):
        return False
    if not old.endswith("/" + tail):
        return False
    return new == old[:-len(tail)] + "build/" + tail


def diff_plans(oracle: dict, live: dict) -> tuple[list[tuple[str, Any, Any]], list[tuple[str, Any, Any]]]:
    """Split the normalized diff into (allowed, failing) delta lists."""
    allowed: list[tuple[str, Any, Any]] = []
    failing: list[tuple[str, Any, Any]] = []
    for path, old, new in _walk_diff("", oracle, live):
        is_probe_field = path.endswith(".debug.probe")
        if (is_probe_field and old == _ALLOWED_OLD_PROBE
                and new == _ALLOWED_NEW_PROBE):
            allowed.append((path, old, new))
        elif _is_allowed_additive(path, old, new):
            allowed.append((path, old, new))
        elif _is_allowed_west_nesting(path, old, new):
            allowed.append((path, old, new))
        elif path.endswith(_RENDERED_SUFFIX):
            allowed.append((path, old, new))
        else:
            failing.append((path, old, new))
    return allowed, failing


def emit_live_plan(sdk_root: Path, board_yaml: str) -> dict:
    """Run the live SDK planner and return the parsed build-plan JSON.

    Mirrors `board_yaml`'s working directory assumption: `ALP_SDK_ROOT` and
    every path the emitter anchors (`appDir`, config-artefact paths) are
    resolved relative to `cwd=sdk_root`, so `board_yaml` is passed as the
    same repo-relative path the oracle's own `boardYaml` field records.
    """
    env = {**os.environ, "PYTHONIOENCODING": "utf-8"}
    env["PYTHONPATH"] = str(sdk_root / "scripts")
    proc = subprocess.run(
        [sys.executable, "-m", "alp_orchestrate",
         "--input", board_yaml, "--emit", "build-plan"],
        cwd=sdk_root, env=env, capture_output=True, text=True, encoding="utf-8",
    )
    if proc.returncode != 0:
        raise ComparatorError(
            f"emit failed for {board_yaml!r} (exit {proc.returncode}): "
            f"{proc.stderr.strip()}")
    try:
        return json.loads(proc.stdout)
    except json.JSONDecodeError as e:
        raise ComparatorError(
            f"emit for {board_yaml!r} did not produce valid JSON: {e}") from e


def _discover_boards(oracle_dir: Path) -> list[str]:
    return sorted(p.stem.removesuffix(".build-plan")
                  for p in oracle_dir.glob("*.build-plan.json"))


def run(sdk: Path, oracle_dir: Path, boards: list[str]) -> bool:
    """Run the seam-1 comparison for `boards`; return True iff all pass."""
    all_ok = True
    for board in boards:
        oracle_path = oracle_dir / f"{board}.build-plan.json"
        if not oracle_path.is_file():
            print(f"FAIL {board}: no oracle fixture at {oracle_path}")
            all_ok = False
            continue

        oracle_plan = json.loads(oracle_path.read_text(encoding="utf-8"))
        board_yaml = oracle_plan.get("boardYaml")
        if not board_yaml:
            print(f"FAIL {board}: oracle fixture has no boardYaml field")
            all_ok = False
            continue

        try:
            live_plan = emit_live_plan(sdk, board_yaml)
        except ComparatorError as e:
            print(f"FAIL {board}: {e}")
            all_ok = False
            continue

        allowed, failing = diff_plans(normalize_plan(oracle_plan),
                                       normalize_plan(live_plan, board_yaml))

        if failing:
            print(f"FAIL {board}: {len(failing)} disallowed diff(s)")
            for path, old, new in failing:
                print(f"    {path}: oracle={old!r} live={new!r}")
            all_ok = False
        else:
            note = f" ({len(allowed)} allowed delta)" if allowed else ""
            print(f"PASS {board}{note}")
        for path, old, new in allowed:
            print(f"    (allowed) {path}: oracle={old!r} live={new!r}")

    return all_ok


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", required=True, type=Path,
                         help="Path to the alp-sdk checkout to emit live "
                              "build-plans from.")
    parser.add_argument("--oracle", type=Path,
                         default=Path(__file__).parent / "oracle",
                         help="Directory of frozen oracle *.build-plan.json "
                              "fixtures (default: tests/parity/oracle next "
                              "to this script).")
    parser.add_argument("--boards", nargs="+", default=None,
                         help="Board keys to check (oracle filename minus "
                              "'.build-plan.json', e.g. 'audio_i2s-tone'). "
                              "Default: every fixture in --oracle.")
    args = parser.parse_args(argv)

    sdk_root = args.sdk.resolve()
    if not (sdk_root / "scripts" / "alp_orchestrate").is_dir():
        print(f"error: {sdk_root} does not look like an alp-sdk checkout "
              f"(no scripts/alp_orchestrate)", file=sys.stderr)
        return 2

    oracle_dir = args.oracle.resolve()
    boards = args.boards or _discover_boards(oracle_dir)
    if not boards:
        print(f"error: no oracle fixtures found in {oracle_dir}", file=sys.stderr)
        return 2

    ok = run(sdk_root, oracle_dir, boards)
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
