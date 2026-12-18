#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""
Load + validate a board.yaml project config and emit the per-backend
native config it compiles down to.

Usage:

    # Emit a Zephyr Kconfig fragment from ./board.yaml to stdout:
    python3 scripts/alp_project.py

    # Same, explicit:
    python3 scripts/alp_project.py --input board.yaml --emit zephyr-conf

    # Plain-CMake -D args:
    python3 scripts/alp_project.py --emit cmake-args

    # Yocto local.conf snippet:
    python3 scripts/alp_project.py --emit yocto-conf

    # Per-core natural-vs-effective OS facts (JSON; for IDEs / tooling):
    python3 scripts/alp_project.py --emit os-topology

    # Write to a file (typical Zephyr usage: included by prj.conf):
    python3 scripts/alp_project.py --emit zephyr-conf \\
        --output build/generated/alp.conf

The loader resolves:
  - The SoM SKU preset under metadata/e1m_modules/<SKU>.yaml
  - The shared board definition under metadata/boards/<preset>.yaml
    (when board.yaml uses `preset:`), OR the inline top-level
    `populated:` + `e1m_routes:` block (when board.yaml defines
    its board inline)

Then emits the appropriate native config.  For Zephyr this is a
.conf file the build appends to prj.conf; for plain CMake a
sequence of `-D` args; for Yocto a local.conf snippet.

Errors are reported with a one-line summary + the underlying
schema / file path so failures are debuggable.

Dependencies (standard CPython 3.10+ stdlib + two well-established
pip packages):
  - PyYAML  (yaml parser)
  - jsonschema  (already used by validate_metadata.py)
"""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path
from typing import Any

try:
    import yaml  # type: ignore[import-untyped]
except ImportError:
    sys.exit("alp_project: PyYAML is required.  Install via `pip install pyyaml`.")

try:
    import jsonschema  # type: ignore[import-untyped]
except ImportError:
    sys.exit("alp_project: jsonschema is required.  Install via `pip install jsonschema`.")

# ---------------------------------------------------------------------
# Loader + emitter modules (issue #459 split)
# ---------------------------------------------------------------------
#
# `alp_project.py` stays the CLI entry point + the byte-stable import
# surface (`import alp_project` / `from alp_project import <name>`):
# CMakeLists.txt invokes this file by path, and the west commands +
# `alp_orchestrate/` + the test suite import internals straight off the
# `alp_project` module name.  The re-exports below are that surface --
# every name a caller outside this file reaches for lives in one of the
# two seams and is re-exported here unchanged, so moving the
# implementation into `alp_project_loader.py` / `alp_project_emit.py` is
# a structural split only (no behaviour change; see check_emit_snapshots.py
# and the emit-mode tests for the byte-identical-output pin).
from alp_project_loader import (  # noqa: F401  (compat re-export)
    METADATA_ROOT,
    _compose_route,
    _load_yaml,
    _resolve_board,
    _resolve_inline_or_preset_board,
    _resolve_pad_routes,
    _resolve_silicon_variant,
    _resolve_sku,
    _sku_family,
    _validate_and_load,
    resolve_capabilities,
    resolve_memory_map,
    resolve_soc_path,
    silicon_to_kconfig,
    som_unpopulated_capabilities,
)
from alp_project_emit import (  # noqa: F401  (compat re-export)
    _CHIP_SUBSYSTEMS,
    _SOC_FAMILY_TOKEN,
    _emit_carrier_netlist,
    _emit_composed_route_table,
    _emit_dts_overlay,
    _emit_hw_info_h,
    _emit_library_hw_backends,
    _emit_native_sim_overlay,
    _emit_west_libraries,
)


# ---------------------------------------------------------------------
# v2 emit shims
# ---------------------------------------------------------------------
#
# The orchestrator (scripts/alp_orchestrate/) owns the v2 board.yaml
# loader + carve-out resolver + system-manifest emitter.  These shims
# route the v2-only `--emit` modes (and the per-core
# `--emit zephyr-conf --core <id>`) through the orchestrator.


def _write_or_print(out: str, target: Path | None) -> int:
    if target is not None:
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(out, encoding="utf-8", newline="")
        try:
            rel = target.relative_to(Path.cwd())
        except ValueError:
            rel = target
        print(f"alp_project: wrote {rel} ({len(out)} bytes)",
              file=sys.stderr)
    else:
        sys.stdout.write(out)
    return 0


def _parse_cores_arg(raw: str) -> dict[str, str]:
    """`--cores` (issue #1652): `core_id:os[,core_id:os...]` -- the
    topology an IDE wizard already knows (which cores it's targeting
    and which OS each runs), NOT a directory. `--cores` is a SELECTOR
    over the catalog's existing templates (see
    `alp_template.find_template_by_cores`'s docstring for why this
    stops short of an arbitrary core -> app-dir renderer): the
    directory each core lands in is whatever the matched template
    already uses, same as picking that template by `--template` would
    give.
    """
    cores: dict[str, str] = {}
    for entry in raw.split(","):
        entry = entry.strip()
        if not entry:
            continue
        if ":" not in entry:
            raise ValueError(
                f"--cores entry {entry!r} must be core_id:os (e.g. "
                f"m55_hp:zephyr)")
        core_id, _, os_name = entry.partition(":")
        core_id, os_name = core_id.strip(), os_name.strip()
        if not core_id or not os_name:
            raise ValueError(
                f"--cores entry {entry!r} must be core_id:os (e.g. "
                f"m55_hp:zephyr)")
        if core_id in cores:
            raise ValueError(
                f"--cores names {core_id!r} more than once")
        cores[core_id] = os_name
    if not cores:
        raise ValueError("--cores must name at least one core_id:os pair")
    return cores


def _run_scaffold_emit(args: argparse.Namespace) -> int:
    """`--emit scaffold --template <id> --sku <SKU>` (issue #864), or
    `--emit scaffold --cores <core_id:os,...> --sku <SKU>` (issue
    #1652): print the `[{path, contents}, ...]` envelope for a NEW
    project's `files.user_owned` -- no board.yaml required (there is
    no project yet), so this never touches `_validate_and_load`/
    `--input` at all.

    `--cores` is an ALTERNATIVE way to pick the template -- a selector
    by core/OS topology instead of by id (`alp_template.
    find_template_by_cores`) -- resolved to the same `template_id`
    `--template` would name, then handed to the exact same
    `render_to_envelope()` call below. `--template` keeps working
    unchanged; this is an additional input mode, not a replacement.

    Delegates to `alp_template.render_to_envelope()`, the same
    planning + read/substitute path `alp_template.py render` uses to
    write to disk, so a scaffold a customer gets via this CLI and one
    written by `alp_template.py render --param ...` can never disagree
    on a byte. This is the single source of the scaffold's build-
    integration conventions Python Tan's relocated scaffold renderer keeps in
    parity with this SDK reference.
    """
    if args.template and args.cores:
        print("alp_project: --emit scaffold takes --template OR --cores, "
              "not both", file=sys.stderr)
        return 1
    if not args.template and not args.cores:
        print("alp_project: --emit scaffold requires --template <id> or "
              "--cores <core_id:os,...>", file=sys.stderr)
        return 1
    if not args.sku:
        print("alp_project: --emit scaffold requires --sku <SKU>",
              file=sys.stderr)
        return 1

    import alp_template
    template_id = args.template
    if args.cores:
        try:
            cores = _parse_cores_arg(args.cores)
        except ValueError as e:
            print(f"alp_project: {e}", file=sys.stderr)
            return 1
        try:
            record = alp_template.find_template_by_cores(
                alp_template.load_catalog(), cores)
        except alp_template.TemplateError as e:
            print(f"alp_project: {e}", file=sys.stderr)
            return 1
        template_id = record["id"]

    try:
        envelope = alp_template.render_to_envelope(
            template_id, args.sku, metadata_root=args.metadata_root)
    except alp_template.TemplateError as e:
        print(f"alp_project: {e}", file=sys.stderr)
        return 1

    out = json.dumps(
        [{"path": p, "contents": c} for p, c in envelope], indent=2) + "\n"
    return _write_or_print(out, args.output)


def _run_v2_emit(args: argparse.Namespace) -> int:
    """Handle the three project-level v2 emit modes."""
    if args.core is not None:
        print(f"alp_project: --core is ignored for --emit {args.emit} "
              f"(project-level emit)", file=sys.stderr)
    try:
        # Imported here so the v1 path doesn't pay the import cost when
        # the orchestrator module is being modified in-tree.
        from alp_orchestrate import (
            OrchestratorError,
            emit_dts_reservations,
            emit_ipc_contract_h,
            emit_os_topology,
            emit_system_manifest,
            load_board_yaml,
        )
        from alp_orchestrate.linux_ownership import emit_linux_ownership_dts
    except ImportError as e:
        print(f"alp_project: failed to import alp_orchestrate: {e}",
              file=sys.stderr)
        return 1

    try:
        project = load_board_yaml(args.input,
                                  metadata_root=args.metadata_root)
        if args.emit == "system-manifest":
            out = emit_system_manifest(project)
        elif args.emit == "ipc-contract-h":
            out = emit_ipc_contract_h(project)
        elif args.emit == "dts-reservations":
            out = emit_dts_reservations(project)
        elif args.emit == "os-topology":
            out = emit_os_topology(project)
        elif args.emit == "linux-ownership-dts":
            out = emit_linux_ownership_dts(project)
        else:
            print(f"alp_project: unknown v2 emit '{args.emit}'",
                  file=sys.stderr)
            return 1
    except OrchestratorError as e:
        print(f"alp_project: {e}", file=sys.stderr)
        return 1

    return _write_or_print(out, args.output)


def _run_v2_per_core_emit(args: argparse.Namespace) -> int:
    """v2 board.yaml + per-core --emit zephyr-conf / yocto-conf, plus the
    project-wide legacy emit modes (`dts-overlay`, `hw-info-h`,
    `west-libraries`) re-fitted for the v2 schema.

    The orchestrator owns the per-slice config emitters; this shim
    delegates after resolving the requested core (or summing across
    cores when `--core` is unset).
    """
    try:
        from alp_orchestrate import (
            OrchestratorError,
            _slice_alp_conf,
            _slice_cmake_args,
            _slice_dts_overlay,
            _slice_hw_info_h,
            _slice_local_conf,
            _slice_west_libraries,
            _v1_shaped_project,
            load_board_yaml,
        )
        from alp_orchestrate.ownership import project_m33_overlay
    except ImportError as e:
        print(f"alp_project: failed to import alp_orchestrate: {e}",
              file=sys.stderr)
        return 1

    try:
        project = load_board_yaml(args.input,
                                  metadata_root=args.metadata_root)
    except OrchestratorError as e:
        print(f"alp_project: {e}", file=sys.stderr)
        return 1

    # Validate --core if supplied (used by every emit path).
    if args.core is not None and args.core not in project.cores:
        print(f"alp_project: --core {args.core} not present in "
              f"board.yaml (known: {sorted(project.cores.keys())})",
              file=sys.stderr)
        return 1

    # Build a dict in the legacy "board:"-wrapper shape that the
    # in-file emitters still consume internally (dts-overlay,
    # hw-info-h, west-libraries).  The public board.yaml schema no
    # longer uses this wrapper, but it's a convenient internal
    # representation for the emitters' read paths.
    project_v1_shaped: dict[str, Any] = _v1_shaped_project(project)

    # --- zephyr-board: writes a directory of files, not a single stream --
    if args.emit == "zephyr-board":
        if args.core is None:
            print("alp_project: --emit zephyr-board requires --core "
                  "(it generates one core's board tree)", file=sys.stderr)
            return 1
        if args.output is None:
            print("alp_project: --emit zephyr-board requires --output "
                  "<dir> (it writes a board-tree directory, not a stream)",
                  file=sys.stderr)
            return 1
        from gen_zephyr_board import ZephyrBoardEmitError, emit_zephyr_board
        try:
            from alp_project_loader import _resolve_inline_or_preset_board
            board = _resolve_inline_or_preset_board(
                project.raw, args.metadata_root)
            # The carrier revision's routes, as every other route surface
            # applies them (#3163).
            from gen_board_header import board_rev_routes
            files = emit_zephyr_board(project.sku, args.core, args.metadata_root,
                                      board_rev_routes(board, project.board_hw_rev))
        except ZephyrBoardEmitError as e:
            print(f"alp_project: {e}", file=sys.stderr)
            return 1
        # `--output` names the board DIRECTORY itself (matching
        # docs/porting-new-som.md's `--output build/boards/<board>/`
        # example, then `west build --board-root build/boards`), so the
        # generator's `<board_dir>/<file>` keys have their board_dir
        # prefix stripped before joining against `--output`.
        for relpath, content in files.items():
            _, fname = relpath.split("/", 1)
            target = args.output / fname
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text(content, encoding="utf-8", newline="")
            print(f"alp_project: wrote {target} ({len(content)} bytes)",
                  file=sys.stderr)
        return 0

    # --- legacy project-wide emits, v2-flavoured -------------------------
    if args.emit == "dts-overlay":
        # The DTS overlay is shaped by the board header (bus aliases +
        # alp,pin-array) which is a SoM-mounting fact, not a per-core
        # fact.  v2 contributes only the peripherals list: union across
        # Zephyr/baremetal cores (or one core when --core is set).
        if args.core is not None:
            # Single source shared with the build plan's `alp.overlay`
            # configArtefact (ADR-0026 §D), M33-ownership nodes included.
            try:
                out = _slice_dts_overlay(project, project.cores[args.core])
            except OrchestratorError as e:
                print(f"alp_project: {e}", file=sys.stderr)
                return 1
            return _write_or_print(out, args.output)
        else:
            union: set[str] = set()
            zephyr_core_ids: list[str] = []
            for core_id, slice_ in project.cores.items():
                if slice_.os in ("zephyr", "baremetal"):
                    union.update(slice_.peripherals)
                    zephyr_core_ids.append(core_id)
            out = _emit_dts_overlay(
                project_v1_shaped, project.som_preset,
                project.board_preset,
                v2_peripherals=sorted(union),
                v2_core_ids=zephyr_core_ids,
            )
        # Per-product core ownership: enable the assignable nodes this
        # project assigned to the M33 (the board tree carries them disabled).
        try:
            own_dts, _ = project_m33_overlay(project, args.core)
        except OrchestratorError as e:
            print(f"alp_project: {e}", file=sys.stderr)
            return 1
        if own_dts:
            out += ("\n/* Assignable peripherals owned by the M33 "
                    "(board.yaml `ownership:`). */\n" + "\n".join(own_dts) + "\n")
        return _write_or_print(out, args.output)

    if args.emit == "native-sim-overlay":
        # native_sim GPIO emulation -- board-agnostic (the E1M pad map is a
        # SoM-mounting fact), so no --core / peripheral scoping applies.
        out = _emit_native_sim_overlay(project_v1_shaped)
        return _write_or_print(out, args.output)

    if args.emit == "hw-info-h":
        # hw-info-h is a project-level emit even under v2 -- consumers
        # `#include` it from any slice.  --core picks which slice's OS
        # lands in ALP_HW_BUILD_OS; absent --core, primary-core rules apply.
        if args.core is not None:
            # Single source shared with the build plan's
            # `alp_hw_info_build.h` configArtefact (ADR-0026 §D).
            out = _slice_hw_info_h(project, project.cores[args.core])
            return _write_or_print(out, args.output)
        v2_cores = {cid: s.os for cid, s in project.cores.items()}
        out = _emit_hw_info_h(
            project_v1_shaped, project.som_preset,
            project.board_preset,
            v2_cores=v2_cores,
            v2_selected_core=None,
            metadata_root=project.effective_metadata_root(),
        )
        return _write_or_print(out, args.output)

    if args.emit == "west-libraries":
        if args.core is not None:
            # Single source shared with the build plan's
            # `alp-west-libs.yml` configArtefact (ADR-0026 §D).
            out = _slice_west_libraries(project, project.cores[args.core])
            return _write_or_print(out, args.output)
        else:
            union_l: set[str] = set()
            for slice_ in project.cores.values():
                if slice_.os in ("zephyr", "baremetal"):
                    union_l.update(slice_.libraries)
            v2_libraries = sorted(union_l)
        out = _emit_west_libraries(
            project_v1_shaped, project.som_preset,
            project.board_preset,
            v2_libraries=v2_libraries,
            v2_project_libraries=sorted(project.libraries),
            metadata_root=project.effective_metadata_root(),
        )
        return _write_or_print(out, args.output)

    # --- per-core emits (zephyr-conf / yocto-conf / cmake-args) ----------
    #
    # If --core is unset, sum across cores.  Per spec §4.6, the new
    # per-core invocation is the canonical entry point; the unscoped
    # invocation is a sum-across-cores convenience for tools that
    # haven't moved off the v1 single-OS world yet.
    if args.core is not None:
        core_ids = [args.core]
    else:
        core_ids = sorted(project.cores.keys())

    # Resolve + compatibility-validate any top-level `libraries:` once, up
    # front, so an unknown name or a failed `requires:` constraint surfaces
    # as a clean one-line error (ADR 0018) rather than a traceback mid-emit.
    #
    # Gated on BOTH declaration channels (`libraries.scoped_names(project)`,
    # slice_=None -- the whole-project view), not just `project.libraries`:
    # a board.yaml with only a `cores:`-scoped selection (no project-wide
    # entry) used to skip this guard entirely, so its `resolve_selection`
    # failure surfaced later as an unhandled traceback out of the per-core
    # `zephyr-conf` loop below (which is not wrapped in a try/except)
    # instead of this function's clean one-line error contract (#1359
    # follow-up).
    from alp_orchestrate.libraries import resolve_selection, scoped_names
    if scoped_names(project):
        try:
            resolve_selection(project, args.metadata_root)
        except OrchestratorError as e:
            print(f"alp_project: {e}", file=sys.stderr)
            return 1

    # #605: the os class(es) each per-core `--emit` mode is valid for.
    # `zephyr-conf` / `yocto-conf` are OS-SPECIFIC -- they hand a Kconfig
    # fragment / local.conf snippet to a build system that only makes
    # sense for that one runtime.  `cmake-args` is GENERIC across the two
    # runtimes that actually consume raw CMake args (baremetal + zephyr).
    # An explicit `--core` naming a core outside its emit mode's classes
    # used to warn-and-emit-anyway (zephyr-conf/yocto-conf) or emit
    # silently with no warning at all (cmake-args) -- automation reading
    # the output got valid-looking config for the wrong consumption path.
    # That is now a hard error; the unscoped (`--core` omitted) sum-
    # across-cores path keeps silently skipping incompatible cores, since
    # it is explicitly a "give me everything applicable" query.
    _EMIT_OS_CLASSES: dict[str, tuple[str, ...]] = {
        "zephyr-conf": ("zephyr",),
        "yocto-conf": ("yocto",),
        "cmake-args": ("baremetal", "zephyr"),
    }

    parts: list[str] = []
    for cid in core_ids:
        slice_ = project.cores[cid]
        if slice_.os == "off":
            continue
        allowed_os = _EMIT_OS_CLASSES.get(args.emit)
        if allowed_os is not None and slice_.os not in allowed_os:
            if args.core is None:
                continue
            print(f"alp_project: --core {cid} has os: {slice_.os}, which "
                  f"--emit {args.emit} does not support (supported os: "
                  f"{', '.join(allowed_os)})", file=sys.stderr)
            return 1
        if args.emit == "zephyr-conf":
            # `--core <id>` (the canonical, CMakeLists.txt-driven per-core
            # path) emits `_slice_alp_conf(project, slice_)` VERBATIM --
            # byte-identical to what the planner's build-plan
            # `configArtefacts` materialises for the same core (both call
            # the same function; `_emit_library_hw_backends` is folded
            # inside it now, not appended here) -- so a `west build`
            # driven by this file's CMakeLists.txt and a `west build`
            # driven from this SDK reference plan can never silently
            # diverge on Kconfig (docs/adr/0020-sdk-owns-build-execution.md
            # addendum). The unscoped, sum-across-cores case (`--core`
            # omitted) still needs the `# --- core: ... ---` section
            # marker to tell the concatenated cores apart.
            if args.core is not None:
                parts.append(_slice_alp_conf(project, slice_))
            else:
                parts.append(f"# --- core: {cid} ({slice_.os}) ---")
                parts.append(_slice_alp_conf(project, slice_))
        elif args.emit == "yocto-conf":
            parts.append(f"# --- core: {cid} ({slice_.os}) ---")
            parts.append(_slice_local_conf(project, slice_))
        elif args.emit == "cmake-args":
            try:
                body = _slice_cmake_args(project, slice_)
            except OrchestratorError as e:
                # e.g. a `cameras:` entry unbuildable for this core.
                print(f"alp_project: {e}", file=sys.stderr)
                return 1
            parts.append(f"# --- core: {cid} ({slice_.os}) ---")
            parts.append(body)
        else:
            print(f"alp_project: unknown --emit {args.emit} for v2 board.yaml",
                  file=sys.stderr)
            return 1

    out = "\n".join(parts) + ("\n" if parts and not parts[-1].endswith("\n") else "")
    return _write_or_print(out, args.output)


# ---------------------------------------------------------------------
# Driver
# ---------------------------------------------------------------------


def main() -> int:
    parser = argparse.ArgumentParser(description="Compile board.yaml -> per-backend native config.")
    parser.add_argument("--input", type=Path, default=Path("board.yaml"),
                        help="Path to the project's board.yaml (default: ./board.yaml).")
    parser.add_argument("--emit",
                        choices=["zephyr-conf", "cmake-args", "yocto-conf",
                                 "dts-overlay", "native-sim-overlay",
                                 "hw-info-h", "west-libraries",
                                 # v2 orchestration emits (Phase 2):
                                 "system-manifest", "dts-reservations",
                                 "ipc-contract-h", "linux-ownership-dts",
                                 # Per-core natural-vs-effective OS facts (issue #95).
                                 "os-topology",
                                 # Carrier routing / Studio handoff JSON.
                                 "composed-route-table",
                                 "carrier-netlist",
                                 # Zephyr board-tree generator (issue #523).
                                 "zephyr-board",
                                 # New-project scaffold envelope (issue #864).
                                 "scaffold"],
                        default="zephyr-conf",
                        help="Output format (default: zephyr-conf).")
    parser.add_argument("--output", type=Path, default=None,
                        help="Write to this path; default: stdout.")
    parser.add_argument("--metadata-root", type=Path, default=METADATA_ROOT,
                        help="Override the metadata search root.")
    parser.add_argument("--template", default=None,
                        help="metadata/templates/catalog-v1.json template "
                             "id; required for --emit scaffold (unless "
                             "--cores is given instead).")
    parser.add_argument("--cores", default=None,
                        help="core_id:os[,core_id:os...] topology (e.g. "
                             "'m55_hp:zephyr,m55_he:zephyr'); an "
                             "alternative to --template for --emit "
                             "scaffold -- selects whichever catalog "
                             "template's own cores: topology matches "
                             "exactly (issue #1652). Mutually exclusive "
                             "with --template.")
    parser.add_argument("--sku", default=None,
                        help="Target SoM SKU (e.g. E1M-V2N101); required "
                             "for --emit scaffold -- substitutes the "
                             "scaffolded board.yaml's som.sku/preset for "
                             "a SKU other than the template's own "
                             "canonical example (must be one of the "
                             "template's supported.som_skus).")
    parser.add_argument("--core", default=None,
                        help="When the project is v2, limit emits to this "
                             "core ID.  For per-core emit modes "
                             "(zephyr-conf, yocto-conf, cmake-args) this "
                             "picks the single slice to emit.  Required "
                             "for zephyr-board (which generates exactly "
                             "one core's board tree).  For "
                             "project-wide emit modes (dts-overlay, "
                             "hw-info-h, west-libraries) this scopes the "
                             "union calculation to a single slice (e.g. "
                             "ALP_HW_BUILD_OS reflects the selected core's "
                             "runtime).  Ignored for system-manifest, "
                             "ipc-contract-h, dts-reservations.")
    args = parser.parse_args()

    # scaffold has no board.yaml at all (it MATERIALISES a new project),
    # so it dispatches before --input is ever read.
    if args.emit == "scaffold":
        return _run_scaffold_emit(args)

    # Project-wide v2 emit modes (system-manifest, dts-reservations,
    # ipc-contract-h) route through alp_orchestrate/ directly.
    if args.emit in ("system-manifest", "dts-reservations",
                     "ipc-contract-h", "os-topology", "linux-ownership-dts"):
        return _run_v2_emit(args)

    project = _validate_and_load(args.input, args.metadata_root)

    # composed-route-table / carrier-netlist only need the SoM + board
    # definitions; they do not require the per-core slice machinery.
    if args.emit in ("composed-route-table", "carrier-netlist"):
        from alp_orchestrate import OrchestratorError
        try:
            sku_preset_rt = _resolve_sku(project["som"]["sku"], args.metadata_root)
            board_preset_rt = _resolve_inline_or_preset_board(
                project, args.metadata_root)
            if args.emit == "composed-route-table":
                out = _emit_composed_route_table(
                    project, sku_preset_rt, board_preset_rt, args.metadata_root
                )
            else:
                out = _emit_carrier_netlist(
                    project, sku_preset_rt, board_preset_rt, args.metadata_root
                )
        except OrchestratorError as e:
            print(f"alp_project: {e}", file=sys.stderr)
            return 1
        return _write_or_print(out, args.output)

    # board.yamls flow through the per-core / project-wide emit path
    # in _run_v2_per_core_emit.  Project-wide emits (system-manifest,
    # dts-reservations, ipc-contract-h) were already dispatched above.
    return _run_v2_per_core_emit(args)


if __name__ == "__main__":
    sys.exit(main())
