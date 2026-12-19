# SPDX-License-Identifier: Apache-2.0
"""
board.yaml per-core build choices (#3204): `cores.<id>.build:` /
`cache:` / `runtime:`, `cores.<id>.memory.workqueue_stack_kib` and
`diagnostics.log_mode`.

For each field: a valid value emits the right Kconfig into the core's
alp.conf, an absent field emits nothing, and an invalid value is refused
(by the schema, or by the loader where JSON Schema cannot see the core).

Run locally:

    python -m pytest tests/scripts/test_board_build_choices.py -q
"""

from __future__ import annotations

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent))

from _orchestrate_support import _write_board  # noqa: E402

from alp_orchestrate import (                       # noqa: E402
    OrchestratorError,
    _slice_alp_conf,
    load_board_yaml,
)

# Every symbol a #3204 field can emit.  An absent field must emit none.
_FIELD_SYMBOLS = (
    "CONFIG_SIZE_OPTIMIZATIONS", "CONFIG_SPEED_OPTIMIZATIONS",
    "CONFIG_DEBUG_OPTIMIZATIONS", "CONFIG_NO_OPTIMIZATIONS",
    "CONFIG_LTO", "CONFIG_ISR_TABLES_LOCAL_DECLARATION",
    "CONFIG_DCACHE", "CONFIG_ICACHE",
    "CONFIG_CPP", "CONFIG_STD_CPP17", "CONFIG_STD_CPP20",
    "CONFIG_REQUIRES_FULL_LIBCPP", "CONFIG_CBPRINTF_FP_SUPPORT",
    "CONFIG_SHELL", "CONFIG_ASSERT", "CONFIG_SYSTEM_WORKQUEUE_STACK_SIZE",
    "CONFIG_LOG_MODE_",
)


def _aen_board(core_block: str = "", diagnostics: str = "",
               extra: str = "") -> str:
    """E1M-AEN801, M55-HP Zephyr app (a Cortex-M55: has both caches)."""
    indented = "".join(f"    {line}\n" for line in core_block.splitlines())
    diag = "".join(f"  {line}\n" for line in diagnostics.splitlines())
    return (
        "som:\n  sku: E1M-AEN801\n  hw_rev: r2\n"
        "cores:\n"
        "  m55_hp:\n    app: ./src\n" + indented +
        "  m55_he:\n    os: \"off\"\n"
        "  a32_cluster:\n    os: \"off\"\n"
        + (f"diagnostics:\n{diag}" if diag else "")
        + extra)


def _conf(tmp_path: Path, body: str, core: str = "m55_hp") -> str:
    project = load_board_yaml(_write_board(tmp_path, body))
    return _slice_alp_conf(project, project.cores[core])


def _live(conf: str) -> list[str]:
    return [line for line in conf.splitlines() if line.startswith("CONFIG_")]


# ---------------------------------------------------------------------
# Absent -> nothing
# ---------------------------------------------------------------------


def test_absent_fields_emit_nothing(tmp_path: Path) -> None:
    conf = _conf(tmp_path, _aen_board())
    for line in _live(conf):
        assert not line.startswith(_FIELD_SYMBOLS), line
    assert "build choices" not in conf


def test_empty_blocks_emit_nothing(tmp_path: Path) -> None:
    base = _conf(tmp_path, _aen_board())
    empty = _conf(tmp_path, _aen_board("build: {}\ncache: {}\nruntime: {}"))
    assert empty == base


# ---------------------------------------------------------------------
# build.optimization / build.lto
# ---------------------------------------------------------------------


@pytest.mark.parametrize("value, symbol", [
    ("size", "CONFIG_SIZE_OPTIMIZATIONS"),
    ("speed", "CONFIG_SPEED_OPTIMIZATIONS"),
    ("debug", "CONFIG_DEBUG_OPTIMIZATIONS"),
    ("none", "CONFIG_NO_OPTIMIZATIONS"),
])
def test_optimization_emits_one_choice_member(tmp_path: Path, value: str,
                                              symbol: str) -> None:
    live = _live(_conf(tmp_path, _aen_board(f"build: {{optimization: {value}}}")))
    assert f"{symbol}=y" in live
    assert [line for line in live if line.endswith("_OPTIMIZATIONS=y")] \
        == [f"{symbol}=y"]


def test_lto_true_brings_local_isr_tables(tmp_path: Path) -> None:
    live = _live(_conf(tmp_path, _aen_board("build: {lto: true}")))
    assert "CONFIG_LTO=y" in live
    assert "CONFIG_ISR_TABLES_LOCAL_DECLARATION=y" in live


def test_lto_false_emits_n_only(tmp_path: Path) -> None:
    live = _live(_conf(tmp_path, _aen_board("build: {lto: false}")))
    assert "CONFIG_LTO=n" in live
    assert not any(line.startswith("CONFIG_ISR_TABLES_LOCAL_DECLARATION")
                   for line in live)


@pytest.mark.parametrize("block", [
    "build: {optimization: fast}",
    "build: {optimization: O2}",
    "build: {lto: yes-please}",
    "build: {compiler: llvm}",
])
def test_build_invalid_rejected_by_schema(tmp_path: Path, block: str) -> None:
    with pytest.raises(OrchestratorError):
        load_board_yaml(_write_board(tmp_path, _aen_board(block)))


# ---------------------------------------------------------------------
# cache.dcache / cache.icache
# ---------------------------------------------------------------------


@pytest.mark.parametrize("key, symbol", [("dcache", "CONFIG_DCACHE"),
                                         ("icache", "CONFIG_ICACHE")])
@pytest.mark.parametrize("value, kc", [("true", "y"), ("false", "n")])
def test_cache_emits_when_set(tmp_path: Path, key: str, symbol: str,
                              value: str, kc: str) -> None:
    live = _live(_conf(tmp_path, _aen_board(f"cache: {{{key}: {value}}}")))
    assert f"{symbol}={kc}" in live


def test_cache_true_refused_on_core_without_cache(tmp_path: Path) -> None:
    """RZ/V2N M33: no D-cache, so CONFIG_DCACHE=y would be an unmet dep."""
    body = (
        "som:\n  sku: E1M-V2N101\n"
        "cores:\n"
        "  a55_cluster:\n    os: \"off\"\n"
        "  m33_sm:\n    app: ./m33\n    cache: {dcache: true}\n")
    with pytest.raises(OrchestratorError, match="no such cache"):
        load_board_yaml(_write_board(tmp_path, body))


def test_cache_false_allowed_on_core_without_cache(tmp_path: Path) -> None:
    body = (
        "som:\n  sku: E1M-V2N101\n"
        "cores:\n"
        "  a55_cluster:\n    os: \"off\"\n"
        "  m33_sm:\n    app: ./m33\n    cache: {dcache: false}\n")
    assert "CONFIG_DCACHE=n" in _live(_conf(tmp_path, body, core="m33_sm"))


_SHMEM_BOARD = (
    "som:\n  sku: E1M-AEN801\n  hw_rev: r2\n"
    "cores:\n"
    "  m55_hp:\n    app: ./src\n    cache: {{dcache: {dcache}}}\n"
    "  m55_he:\n    app: ./peer\n"
    "  a32_cluster:\n    os: \"off\"\n"
    "ipc:\n"
    "  - kind: raw_shmem\n    endpoints: [m55_hp, m55_he]\n"
    "    carve_out_kb: 4\n    name: alp_shmem0\n")


def test_dcache_true_conflicts_with_shared_memory(tmp_path: Path) -> None:
    """The ipc: emitter forces CONFIG_DCACHE=n; dcache: true must not undo it."""
    with pytest.raises(OrchestratorError, match="CONFIG_DCACHE=n"):
        _conf(tmp_path, _SHMEM_BOARD.format(dcache="true"))


def test_dcache_false_with_shared_memory_not_repeated(tmp_path: Path) -> None:
    live = _live(_conf(tmp_path, _SHMEM_BOARD.format(dcache="false")))
    assert live.count("CONFIG_DCACHE=n") == 1


def test_cache_invalid_rejected_by_schema(tmp_path: Path) -> None:
    with pytest.raises(OrchestratorError):
        load_board_yaml(_write_board(tmp_path, _aen_board("cache: {l2: true}")))


# ---------------------------------------------------------------------
# runtime.*
# ---------------------------------------------------------------------


@pytest.mark.parametrize("std, symbol", [("c++17", "CONFIG_STD_CPP17"),
                                         ("c++20", "CONFIG_STD_CPP20")])
def test_cpp_standard(tmp_path: Path, std: str, symbol: str) -> None:
    live = _live(_conf(tmp_path, _aen_board(f"runtime: {{cpp: \"{std}\"}}")))
    assert "CONFIG_CPP=y" in live
    assert f"{symbol}=y" in live
    assert "CONFIG_REQUIRES_FULL_LIBCPP=y" not in live


def test_cpp_full_libcpp(tmp_path: Path) -> None:
    live = _live(_conf(tmp_path, _aen_board(
        "runtime: {cpp: \"c++17\", full_libcpp: true}")))
    assert "CONFIG_REQUIRES_FULL_LIBCPP=y" in live


def test_cpp_off_emits_nothing(tmp_path: Path) -> None:
    base = _conf(tmp_path, _aen_board())
    assert _conf(tmp_path, _aen_board("runtime: {cpp: \"off\"}")) == base


@pytest.mark.parametrize("block", [
    "runtime: {full_libcpp: true}",
    "runtime: {cpp: \"off\", full_libcpp: true}",
    "runtime: {cpp: \"c++14\"}",
    "runtime: {printf_float: maybe}",
])
def test_runtime_invalid_rejected_by_schema(tmp_path: Path, block: str) -> None:
    with pytest.raises(OrchestratorError):
        load_board_yaml(_write_board(tmp_path, _aen_board(block)))


@pytest.mark.parametrize("key, symbol", [
    ("printf_float", "CONFIG_CBPRINTF_FP_SUPPORT"),
    ("shell", "CONFIG_SHELL"),
    ("assert", "CONFIG_ASSERT"),
])
@pytest.mark.parametrize("value, kc", [("true", "y"), ("false", "n")])
def test_runtime_bools(tmp_path: Path, key: str, symbol: str,
                       value: str, kc: str) -> None:
    live = _live(_conf(tmp_path, _aen_board(f"runtime: {{{key}: {value}}}")))
    assert f"{symbol}={kc}" in live


# ---------------------------------------------------------------------
# memory.workqueue_stack_kib
# ---------------------------------------------------------------------


def test_workqueue_stack(tmp_path: Path) -> None:
    live = _live(_conf(tmp_path, _aen_board("memory: {workqueue_stack_kib: 2}")))
    assert "CONFIG_SYSTEM_WORKQUEUE_STACK_SIZE=2048" in live


@pytest.mark.parametrize("value", ["0", "-1", "\"2k\""])
def test_workqueue_stack_invalid(tmp_path: Path, value: str) -> None:
    with pytest.raises(OrchestratorError):
        load_board_yaml(_write_board(
            tmp_path, _aen_board(f"memory: {{workqueue_stack_kib: {value}}}")))


# ---------------------------------------------------------------------
# diagnostics.log_mode
# ---------------------------------------------------------------------


@pytest.mark.parametrize("mode, symbol", [
    ("minimal", "CONFIG_LOG_MODE_MINIMAL"),
    ("immediate", "CONFIG_LOG_MODE_IMMEDIATE"),
    ("deferred", "CONFIG_LOG_MODE_DEFERRED"),
])
def test_log_mode(tmp_path: Path, mode: str, symbol: str) -> None:
    live = _live(_conf(tmp_path, _aen_board(diagnostics=f"log_mode: {mode}")))
    assert [line for line in live if line.startswith("CONFIG_LOG_MODE_")] \
        == [f"{symbol}=y"]


def test_log_mode_invalid(tmp_path: Path) -> None:
    with pytest.raises(OrchestratorError):
        load_board_yaml(_write_board(
            tmp_path, _aen_board(diagnostics="log_mode: async")))


# ---------------------------------------------------------------------
# Zephyr-only: refused on Yocto, ignored on an `off` core
# ---------------------------------------------------------------------


@pytest.mark.parametrize("block", [
    "build: {optimization: speed}",
    "cache: {dcache: false}",
    "runtime: {shell: true}",
    "memory: {workqueue_stack_kib: 2}",
])
def test_refused_on_yocto_core(tmp_path: Path, block: str) -> None:
    indented = "".join(f"    {line}\n" for line in block.splitlines())
    body = (
        "som:\n  sku: E1M-V2N101\n"
        "cores:\n"
        "  a55_cluster:\n    app: ./linux\n    image: alp-image-edge\n"
        + indented +
        "  m33_sm:\n    os: \"off\"\n")
    with pytest.raises(OrchestratorError, match="only a Zephyr slice"):
        load_board_yaml(_write_board(tmp_path, body))


def test_ignored_on_off_core(tmp_path: Path) -> None:
    body = (
        "som:\n  sku: E1M-AEN801\n  hw_rev: r2\n"
        "cores:\n"
        "  m55_hp:\n    app: ./src\n"
        "  m55_he:\n    os: \"off\"\n    build: {optimization: speed}\n"
        "  a32_cluster:\n    os: \"off\"\n")
    load_board_yaml(_write_board(tmp_path, body))
