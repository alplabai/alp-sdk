# SPDX-License-Identifier: Apache-2.0
"""Per-core build choices from board.yaml (#3204) -> Kconfig.

Covers `cores.<id>.build:` / `cache:` / `runtime:`, plus the conflict checks
for `cores.<id>.memory.workqueue_stack_kib` and `diagnostics.log_mode` (those
two lines are emitted by `kconfig._emit_memory` / `kconfig._emit_baseline`).

Every key is optional.  With none set, `emit_build_choices` returns nothing
and reads no file, so a board.yaml without them renders a byte-identical
`alp.conf`.

Precedence: the generated alp.conf is merged AFTER the app's prj.conf, so a
board.yaml value would silently win over an app conf.  Instead, a value that
contradicts an explicit assignment in the app's conf files (or a line already
in the fragment) is refused with an OrchestratorError.  Agreement is fine.
"""
from __future__ import annotations

import re
from pathlib import Path
from typing import TYPE_CHECKING, Any, Optional

from .models import OrchestratorError, Slice

if TYPE_CHECKING:
    from .models import BoardProject  # noqa: F401

# `build.optimization` -> member of Zephyr's COMPILER_OPTIMIZATIONS choice.
# Omitted emits nothing: zephyr/Kconfig defaults that choice to
# SPEED_OPTIMIZATIONS for every image with CONFIG_ALP_SDK=y (#3205), which
# also covers apps built without this emitter (tan, an app's own prj.conf).
# `size` is the documented opt-out.
OPTIMIZATION_KCONFIG = {
    "size": "SIZE_OPTIMIZATIONS",
    "speed": "SPEED_OPTIMIZATIONS",
    "debug": "DEBUG_OPTIMIZATIONS",
    "none": "NO_OPTIMIZATIONS",
}

# `runtime.cpp` -> member of the STD_CPP choice (CONFIG_CPP=y goes with it).
CPP_STD_KCONFIG = {"c++17": "STD_CPP17", "c++20": "STD_CPP20"}

# `diagnostics.log_mode` -> member of the LOG_MODE choice.
LOG_MODE_KCONFIG = {
    "minimal": "LOG_MODE_MINIMAL",
    "immediate": "LOG_MODE_IMMEDIATE",
    "deferred": "LOG_MODE_DEFERRED",
}

# Every member of each Kconfig choice a field selects into (Zephyr v4.5.0:
# Kconfig.zephyr COMPILER_OPTIMIZATIONS, lib/cpp/Kconfig STD_CPP,
# subsys/logging/Kconfig.mode LOG_MODE, Kconfig.tfm TFM_CMAKE_BUILD_TYPE).
# Selecting one member while another is `=y` elsewhere is a contradiction
# even though the symbol names differ.
_CHOICES = (
    ("SIZE_OPTIMIZATIONS", "SIZE_OPTIMIZATIONS_AGGRESSIVE",
     "SPEED_OPTIMIZATIONS", "DEBUG_OPTIMIZATIONS", "NO_OPTIMIZATIONS"),
    ("STD_CPP98", "STD_CPP11", "STD_CPP14", "STD_CPP17", "STD_CPP2A",
     "STD_CPP20", "STD_CPP2B", "STD_CPP23", "STD_CPP26"),
    ("LOG_MODE_DEFERRED", "LOG_MODE_IMMEDIATE", "LOG_MODE_MINIMAL"),
    # modules/trusted-firmware-m/Kconfig.tfm (security.psa.tfm, #3217).
    ("TFM_CMAKE_BUILD_TYPE_RELEASE", "TFM_CMAKE_BUILD_TYPE_RELWITHDEBINFO",
     "TFM_CMAKE_BUILD_TYPE_MINSIZEREL", "TFM_CMAKE_BUILD_TYPE_DEBUG"),
)
_CHOICE_OF = {member: group for group in _CHOICES for member in group}

# (symbol, value) a field asks for -> assignments elsewhere that stop it from
# taking effect, with the reason.  Zephyr would only warn and drop the value.
_BLOCKERS: dict[tuple[str, str], tuple[tuple[str, str, str], ...]] = {
    ("LTO", "y"): (
        ("USERSPACE", "y", "ISR_TABLES_LOCAL_DECLARATION_SUPPORTED depends "
                           "on !USERSPACE, and LTO needs it"),
        ("CODE_DATA_RELOCATION", "y", "LTO depends on !CODE_DATA_RELOCATION"),
        ("NATIVE_LIBRARY", "y", "LTO depends on !NATIVE_LIBRARY"),
    ),
    ("CBPRINTF_FP_SUPPORT", "y"): (
        ("CBPRINTF_NANO", "y", "CBPRINTF_FP_SUPPORT depends on "
                               "CBPRINTF_COMPLETE"),
    ),
}

_ASSIGN_RE = re.compile(r"^\s*CONFIG_([A-Za-z0-9_]+)\s*=\s*(.*?)\s*$")
_NOT_SET_RE = re.compile(r"^\s*#\s*CONFIG_([A-Za-z0-9_]+) is not set\s*$")


def _parse_conf(text: str) -> dict[str, str]:
    """`SYMBOL -> value` for a Kconfig fragment; the last assignment wins."""
    out: dict[str, str] = {}
    for line in text.splitlines():
        m = _NOT_SET_RE.match(line)
        if m:
            out[m.group(1)] = "n"
            continue
        if line.lstrip().startswith("#"):
            continue
        m = _ASSIGN_RE.match(line)
        if m:
            out[m.group(1)] = m.group(2).split("#", 1)[0].strip()
    return out


def _app_conf_files(project: "BoardProject", slice_: Slice) -> list[Path]:
    """The app's own Kconfig fragments: prj.conf, prj_*.conf, boards/*.conf.

    Best effort, like `kconfig._app_ram_console_size`: no source dir, no app
    or an unresolvable app dir reads as "no app conf".  A board-specific
    fragment is read for every board, because alp.conf would override it on
    the board it applies to.
    """
    if project.source_dir is None or not slice_.app:
        return []
    from .orchestrator import _zephyr_app_dir  # lazy: orchestrator imports kconfig
    try:
        app_dir = _zephyr_app_dir(slice_.app, project.source_dir)
    except (OSError, OrchestratorError):
        return []
    files = [app_dir / "prj.conf", *sorted(app_dir.glob("prj_*.conf")),
             *sorted((app_dir / "boards").glob("*.conf"))]
    return [f for f in files if f.is_file()]


def _same(a: str, b: str) -> bool:
    """Kconfig value equality; ints compare numerically (0x.. is hex)."""
    if a == b:
        return True
    try:
        return int(a, 16 if a[:2].lower() == "0x" else 10) == \
            int(b, 16 if b[:2].lower() == "0x" else 10)
    except ValueError:
        return False


def _wanted(project: "BoardProject", slice_: Slice) -> list[tuple[str, str, str]]:
    """(symbol, value, board.yaml key) for every #3204 field set on the slice."""
    build = slice_.build or {}
    cache = slice_.cache or {}
    runtime = slice_.runtime or {}
    core = f"cores.{slice_.core_id}"
    out: list[tuple[str, str, str]] = []

    def _bool(symbol: str, value: Any, key: str) -> None:
        if value is not None:
            out.append((symbol, "y" if value else "n", key))

    log_mode = LOG_MODE_KCONFIG.get((project.diagnostics or {}).get("log_mode"))
    if log_mode is not None:
        out.append((log_mode, "y", "diagnostics.log_mode"))
    wq = (slice_.memory or {}).get("workqueue_stack_kib")
    if wq:
        out.append(("SYSTEM_WORKQUEUE_STACK_SIZE", str(int(wq) * 1024),
                    f"{core}.memory.workqueue_stack_kib"))
    optimization = OPTIMIZATION_KCONFIG.get(build.get("optimization"))
    if optimization is not None:
        out.append((optimization, "y", f"{core}.build.optimization"))
    if build.get("lto") is True:
        out.append(("LTO", "y", f"{core}.build.lto"))
        out.append(("ISR_TABLES_LOCAL_DECLARATION", "y", f"{core}.build.lto"))
    elif build.get("lto") is False:
        out.append(("LTO", "n", f"{core}.build.lto"))
    _bool("DCACHE", cache.get("dcache"), f"{core}.cache.dcache")
    _bool("ICACHE", cache.get("icache"), f"{core}.cache.icache")
    std = CPP_STD_KCONFIG.get(runtime.get("cpp"))
    if std is not None:
        out.append(("CPP", "y", f"{core}.runtime.cpp"))
        out.append((std, "y", f"{core}.runtime.cpp"))
        if runtime.get("full_libcpp") is True:
            out.append(("REQUIRES_FULL_LIBCPP", "y", f"{core}.runtime.full_libcpp"))
    _bool("CBPRINTF_FP_SUPPORT", runtime.get("printf_float"),
          f"{core}.runtime.printf_float")
    shell = runtime.get("shell")
    _bool("SHELL", shell, f"{core}.runtime.shell")
    if shell is False:
        # zephyr/kconfigs/core.kconfig: ALP_SDK_CONSOLE (default y) selects
        # SHELL, so SHELL=n alone would be overridden.  ALP_SDK_CONSOLE is
        # only the shell-backed `alp` command tree, so it goes off too.
        out.append(("ALP_SDK_CONSOLE", "n", f"{core}.runtime.shell"))
    _bool("ASSERT", runtime.get("assert"), f"{core}.runtime.assert")
    return out


def _refuse(slice_: Slice, key: str, symbol: str, value: str,
            where: str, what: str) -> OrchestratorError:
    return OrchestratorError(
        f"core '{slice_.core_id}': {key} asks for CONFIG_{symbol}={value}, "
        f"but {where} {what}.  board.yaml must agree with the app's Kconfig: "
        f"change or remove one of them.")


def _check_lto_target(project: "BoardProject", slice_: Slice, key: str,
                      sources: list[tuple[str, dict[str, str]]]) -> None:
    """Refuse `lto: true` where the target is known to keep LTO off."""
    board = (slice_.board or "").lower()
    if board.startswith(("native_sim", "native_posix")) or "posix" in board:
        raise OrchestratorError(
            f"core '{slice_.core_id}': {key} is true, but the slice builds "
            f"for `{slice_.board}`, where LTO depends on !NATIVE_LIBRARY and "
            f"local ISR tables need a non-POSIX arch.  Drop {key}.")
    family = str((project.som_preset or {}).get("family") or "").lower()
    if not family.startswith("alif"):
        return
    merged: dict[str, str] = {}
    for _, assigned in sources:
        merged.update(assigned)
    if merged.get("NETWORKING") != "y":
        return
    if any(merged.get(sym) == "n" for sym in (
            "ETH_DWMAC_ALIF_NET_BUF_IN_DMA_REGION", "ETH_DWMAC_ALIF",
            "ETH_DRIVER")):
        return
    raise OrchestratorError(
        f"core '{slice_.core_id}': {key} is true, but this Alif Ensemble "
        f"slice enables CONFIG_NETWORKING, and the Ethernet glue's "
        f"ETH_DWMAC_ALIF_NET_BUF_IN_DMA_REGION (default y) selects "
        f"CODE_DATA_RELOCATION, which LTO depends on being off.  Set "
        f"CONFIG_ETH_DWMAC_ALIF_NET_BUF_IN_DMA_REGION=n in prj.conf, or drop "
        f"{key}.")


def emit_build_choices(project: "BoardProject", slice_: Slice,
                       existing_lines: list[str]) -> list[str]:
    """Kconfig lines for the slice's `build:` / `cache:` / `runtime:` fields.

    Only Zephyr slices reach here; `validate._enforce_zephyr_build_choices`
    refuses the blocks on any other OS and refuses `cache.<x>: true` on a core
    without that cache.

    Refused (OrchestratorError), each naming the field:

    - a value that contradicts the fragment built so far (the inference or
      `ipc:` emitters force CONFIG_DCACHE=n on an Ethos-U or shared-memory
      core; `_emit_inference` sets CONFIG_STD_CPP17=y) or the app's conf
      files, including another member of the same Kconfig choice;
    - `runtime.shell: false` with `ota.provider: hawkbit` (the emitted
      CONFIG_HAWKBIT_SHELL=y depends on SHELL);
    - `build.lto: true` where LTO is known not to apply: USERSPACE,
      CODE_DATA_RELOCATION or NATIVE_LIBRARY set, a native_sim / POSIX
      slice board, or an Alif Ensemble slice with networking (the Ethernet
      glue selects CODE_DATA_RELOCATION);
    - `runtime.printf_float: true` with CONFIG_CBPRINTF_NANO=y.

    What is emitted with a symbol to meet its dependency: `lto: true` adds
    CONFIG_ISR_TABLES_LOCAL_DECLARATION=y (every Cortex-M slice generates ISR
    tables); `cpp` adds CONFIG_CPP=y; `shell: false` adds
    CONFIG_ALP_SDK_CONSOLE=n.  Not checked, because it depends on the board
    or toolchain the build picks later: the toolchain support behind
    ISR_TABLES_LOCAL_DECLARATION_SUPPORTED, `--board native_sim` passed at
    build time, and a `select SHELL` from outside the SDK.  Zephyr then
    keeps the value off and prints a Kconfig warning.

    A value the fragment already carries is not repeated.
    """
    wanted = _wanted(project, slice_)
    if not wanted:
        return []

    sources = _conf_sources(project, slice_, existing_lines)
    fragment = sources[0][1]

    ota = project.ota if isinstance(project.ota, dict) else {}
    if (slice_.runtime or {}).get("shell") is False \
            and str(ota.get("provider") or "").lower() == "hawkbit":
        raise OrchestratorError(
            f"core '{slice_.core_id}': cores.{slice_.core_id}.runtime.shell "
            f"is false, but ota.provider: hawkbit emits CONFIG_HAWKBIT_SHELL=y, "
            f"which depends on CONFIG_SHELL.  Drop runtime.shell or use "
            f"another OTA provider.")

    _check_wanted(project, slice_, wanted, sources)

    body = [f"CONFIG_{symbol}={value}" for symbol, value, _ in wanted
            if symbol not in fragment]
    if not body:
        return []
    return ["# Per-slice build choices (board.yaml cores.<id>.build: / "
            "cache: / runtime:)", *body, ""]


def _conf_sources(project: "BoardProject", slice_: Slice,
                  existing_lines: list[str]
                  ) -> list[tuple[str, dict[str, str]]]:
    """(label, assignments) for the fragment so far, then each app conf."""
    sources: list[tuple[str, dict[str, str]]] = [
        ("this core's generated alp.conf already sets",
         _parse_conf("\n".join(existing_lines)))]
    root = project.source_dir
    for path in _app_conf_files(project, slice_):
        try:
            text = path.read_text(encoding="utf-8")
        except (OSError, UnicodeDecodeError):
            continue
        shown = path
        if root is not None:
            try:
                shown = path.relative_to(Path(root))
            except ValueError:
                pass
        sources.append((f"{shown.as_posix()} sets", _parse_conf(text)))
    return sources


def _check_wanted(project: "BoardProject", slice_: Slice,
                  wanted: list[tuple[str, str, str]],
                  sources: list[tuple[str, dict[str, str]]]) -> None:
    """Refuse a wanted value that contradicts any source (see module doc)."""
    for symbol, value, key in wanted:
        for where, assigned in sources:
            prior = assigned.get(symbol)
            if prior is not None and not _same(prior, value):
                raise _refuse(slice_, key, symbol, value, where,
                              f"CONFIG_{symbol}={prior}")
            if value == "y":
                for other in _CHOICE_OF.get(symbol, ()):
                    if other != symbol and assigned.get(other) == "y":
                        raise _refuse(slice_, key, symbol, value, where,
                                      f"CONFIG_{other}=y (same Kconfig choice)")
            for blocker, bval, why in _BLOCKERS.get((symbol, value), ()):
                if assigned.get(blocker) == bval:
                    raise _refuse(slice_, key, symbol, value, where,
                                  f"CONFIG_{blocker}={bval} ({why})")
        if symbol == "LTO" and value == "y":
            _check_lto_target(project, slice_, key, sources)


def check_against_app_conf(project: "BoardProject", slice_: Slice,
                           lines: list[str], key: str,
                           existing_lines: list[str]) -> None:
    """Run the `build:` contradiction checks on other board.yaml-driven lines.

    @p lines are `CONFIG_X=v` lines (comments ignored) that board.yaml @p key
    asks for, e.g. the `security.psa` TF-M and key-slot lines (#3217).
    """
    wanted = [(sym, val, key) for sym, val in _parse_conf("\n".join(lines)).items()]
    if wanted:
        _check_wanted(project, slice_, wanted,
                      _conf_sources(project, slice_, existing_lines))
