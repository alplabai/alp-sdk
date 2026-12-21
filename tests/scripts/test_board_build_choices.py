# SPDX-License-Identifier: Apache-2.0
"""
board.yaml per-core build choices (#3204): `cores.<id>.build:` /
`cache:` / `runtime:`, `cores.<id>.memory.workqueue_stack_kib` and
`diagnostics.log_mode`.

For each field: a valid value emits the right Kconfig into the core's
alp.conf, an absent field emits nothing, and an invalid value is refused
(by the schema, or by the loader / emitter where JSON Schema cannot see the
core, the generated fragment or the app's own prj.conf).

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
    "CONFIG_SHELL", "CONFIG_ALP_SDK_CONSOLE", "CONFIG_ASSERT",
    "CONFIG_SYSTEM_WORKQUEUE_STACK_SIZE", "CONFIG_LOG_MODE_",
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


def _with_app(tmp_path: Path, prj_conf: str = "",
              board_conf: tuple[str, str] | None = None) -> None:
    """A real ./src app dir so the emitter can read the app's conf files."""
    src = tmp_path / "src"
    src.mkdir(exist_ok=True)
    (src / "CMakeLists.txt").write_text("# test app\n", encoding="utf-8")
    (src / "prj.conf").write_text(prj_conf, encoding="utf-8")
    if board_conf is not None:
        (src / "boards").mkdir(exist_ok=True)
        (src / "boards" / board_conf[0]).write_text(board_conf[1],
                                                    encoding="utf-8")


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


def test_absent_fields_ignore_contradicting_app_conf(tmp_path: Path) -> None:
    """No field set -> the app's conf is not even consulted."""
    _with_app(tmp_path, "CONFIG_DCACHE=n\nCONFIG_SPEED_OPTIMIZATIONS=y\n")
    assert "build choices" not in _conf(tmp_path, _aen_board())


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
    assert [line for line in live if line.endswith("_OPTIMIZATIONS=y")] \
        == [f"{symbol}=y"]


def test_optimization_refused_against_other_choice_member(tmp_path: Path) -> None:
    _with_app(tmp_path, "CONFIG_SPEED_OPTIMIZATIONS=y\n")
    with pytest.raises(OrchestratorError,
                       match=r"build\.optimization.*SPEED_OPTIMIZATIONS=y "
                             r"\(same Kconfig choice\)"):
        _conf(tmp_path, _aen_board("build: {optimization: size}"))


def test_optimization_agreeing_with_app_conf_ok(tmp_path: Path) -> None:
    _with_app(tmp_path, "CONFIG_SPEED_OPTIMIZATIONS=y\n")
    live = _live(_conf(tmp_path, _aen_board("build: {optimization: speed}")))
    assert "CONFIG_SPEED_OPTIMIZATIONS=y" in live


def test_optimization_absent_leaves_speed_default_to_kconfig(
        tmp_path: Path) -> None:
    """#3205: omitted -> no optimisation line; the -O2 default is Kconfig's.

    The alp.conf emits CONFIG_ALP_SDK=y on every Zephyr slice, and
    zephyr/Kconfig defaults the COMPILER_OPTIMIZATIONS choice to
    SPEED_OPTIMIZATIONS for such images, so the slice still builds at -O2.
    """
    live = _live(_conf(tmp_path, _aen_board()))
    assert "CONFIG_ALP_SDK=y" in live
    assert not [line for line in live if "_OPTIMIZATIONS" in line]


_REPO = Path(__file__).resolve().parents[2]

# Zephyr v4.5.0 Kconfig.zephyr:458-463, parsed AFTER the module Kconfig as
# in a real build (Kconfig.zephyr sources modules/Kconfig at line 42).
_ZEPHYR_CHOICE = """
config DEBUG
\tbool "debug"
config COVERAGE
\tbool "coverage"
source "{alp_kconfig}"
choice COMPILER_OPTIMIZATIONS
\tprompt "Optimization level"
\tdefault NO_OPTIMIZATIONS    if COVERAGE
\tdefault DEBUG_OPTIMIZATIONS if DEBUG
\tdefault SIZE_OPTIMIZATIONS_AGGRESSIVE if "$(TOOLCHAIN_VARIANT_COMPILER)" = "llvm"
\tdefault SIZE_OPTIMIZATIONS
config SIZE_OPTIMIZATIONS
\tbool "size"
config SIZE_OPTIMIZATIONS_AGGRESSIVE
\tbool "size aggressive"
config SPEED_OPTIMIZATIONS
\tbool "speed"
config DEBUG_OPTIMIZATIONS
\tbool "debug"
config NO_OPTIMIZATIONS
\tbool "none"
endchoice
"""

# Preprocessor functions alp-sdk's Kconfig fragments call; Zephyr's real
# kconfigfunctions needs a devicetree, so these stubs answer "n".
_STUB_FUNCTIONS = '''
def _n(kconf, name, *args):
    return "n"
functions = {name: (_n, 0, 255) for name in (
    "dt_compat_enabled", "dt_compat_any_has_prop", "dt_alias_enabled",
    "dt_nodelabel_enabled", "dt_chosen_enabled", "dt_has_compat")}
'''


def _kconfiglib(monkeypatch: pytest.MonkeyPatch, tmp_path: Path):
    """Zephyr's bundled kconfiglib, or skip."""
    import importlib.util
    import os
    bases = [os.environ.get("ZEPHYR_BASE"), str(_REPO.parent / "zephyr")]
    for base in filter(None, bases):
        lib = Path(base) / "scripts" / "kconfig" / "kconfiglib.py"
        if lib.is_file():
            break
    else:
        why = "Zephyr's kconfiglib not found (set ZEPHYR_BASE)"
        if os.environ.get("ALP_REQUIRE_ZEPHYR_ORACLE") == "1":
            pytest.fail(f"ALP_REQUIRE_ZEPHYR_ORACLE=1 but {why}")
        pytest.skip(why)
    (tmp_path / "alp_stub_kconfigfunctions.py").write_text(
        _STUB_FUNCTIONS, encoding="utf-8")
    monkeypatch.syspath_prepend(str(tmp_path))
    monkeypatch.setenv("KCONFIG_FUNCTIONS", "alp_stub_kconfigfunctions")
    # The fragments `source` Zephyr templates (subsys/logging/...).
    monkeypatch.setenv("srctree", str(Path(base)))
    spec = importlib.util.spec_from_file_location("alp_kconfiglib", lib)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


@pytest.mark.parametrize("assign, expected", [
    ({"ALP_SDK": 2}, "SPEED_OPTIMIZATIONS"),
    ({"ALP_SDK": 2, "DEBUG": 2}, "DEBUG_OPTIMIZATIONS"),
    ({"ALP_SDK": 2, "COVERAGE": 2}, "NO_OPTIMIZATIONS"),
    ({"ALP_SDK": 2, "SIZE_OPTIMIZATIONS": 2}, "SIZE_OPTIMIZATIONS"),
    ({}, "SIZE_OPTIMIZATIONS"),
])
def test_zephyr_kconfig_speed_default(monkeypatch: pytest.MonkeyPatch,
                                      tmp_path: Path, assign: dict,
                                      expected: str) -> None:
    """#3205: zephyr/Kconfig's default, evaluated by Zephyr's kconfiglib.

    The SDK default comes first, so it must yield to Zephyr's DEBUG and
    COVERAGE defaults, to an explicit pin, and to an image without the SDK
    (MCUboot), which keeps -Os.
    """
    kconfiglib = _kconfiglib(monkeypatch, tmp_path)
    top = tmp_path / "Kconfig"
    top.write_text(_ZEPHYR_CHOICE.format(
        alp_kconfig=(_REPO / "zephyr" / "Kconfig").as_posix()), encoding="utf-8")
    kconf = kconfiglib.Kconfig(str(top), warn=False)
    for name, value in assign.items():
        kconf.syms[name].set_value(value)
    choice = kconf.named_choices["COMPILER_OPTIMIZATIONS"]
    assert choice.selection is not None
    assert choice.selection.name == expected


def test_size_opt_out_emits_size(tmp_path: Path) -> None:
    """The documented one-line opt-out: `optimization: size`."""
    live = _live(_conf(tmp_path, _aen_board("build: {optimization: size}")))
    assert "CONFIG_SIZE_OPTIMIZATIONS=y" in live
    assert "CONFIG_SPEED_OPTIMIZATIONS=y" not in live


def test_size_opt_out_agrees_with_app_size_pin(tmp_path: Path) -> None:
    """board.yaml `size` next to a prj.conf size pin is agreement, not a clash."""
    _with_app(tmp_path, "CONFIG_SIZE_OPTIMIZATIONS=y\n")
    live = _live(_conf(tmp_path, _aen_board("build: {optimization: size}")))
    assert live.count("CONFIG_SIZE_OPTIMIZATIONS=y") == 1


def test_speed_refused_against_app_size_pin(tmp_path: Path) -> None:
    """An app kept at -Os (prj.conf) refuses an explicit board.yaml `speed`."""
    _with_app(tmp_path, "CONFIG_SIZE_OPTIMIZATIONS=y\n")
    with pytest.raises(OrchestratorError,
                       match=r"build\.optimization.*SIZE_OPTIMIZATIONS=y "
                             r"\(same Kconfig choice\)"):
        _conf(tmp_path, _aen_board("build: {optimization: speed}"))


def test_lto_true_brings_local_isr_tables(tmp_path: Path) -> None:
    live = _live(_conf(tmp_path, _aen_board("build: {lto: true}")))
    assert "CONFIG_LTO=y" in live
    assert "CONFIG_ISR_TABLES_LOCAL_DECLARATION=y" in live


def test_lto_false_emits_n_only(tmp_path: Path) -> None:
    live = _live(_conf(tmp_path, _aen_board("build: {lto: false}")))
    assert "CONFIG_LTO=n" in live
    assert not any(line.startswith("CONFIG_ISR_TABLES_LOCAL_DECLARATION")
                   for line in live)


@pytest.mark.parametrize("prj, blocker", [
    ("CONFIG_USERSPACE=y\n", "USERSPACE"),
    ("CONFIG_CODE_DATA_RELOCATION=y\n", "CODE_DATA_RELOCATION"),
])
def test_lto_refused_by_app_conf(tmp_path: Path, prj: str, blocker: str) -> None:
    _with_app(tmp_path, prj)
    with pytest.raises(OrchestratorError, match=rf"build\.lto.*{blocker}=y"):
        _conf(tmp_path, _aen_board("build: {lto: true}"))


def test_lto_refused_on_alif_networking(tmp_path: Path) -> None:
    _with_app(tmp_path, "CONFIG_NETWORKING=y\n")
    with pytest.raises(OrchestratorError,
                       match=r"build\.lto.*ETH_DWMAC_ALIF_NET_BUF_IN_DMA_REGION"):
        _conf(tmp_path, _aen_board("build: {lto: true}"))


def test_lto_alif_networking_with_relocation_off_ok(tmp_path: Path) -> None:
    _with_app(tmp_path, "CONFIG_NETWORKING=y\n"
                        "CONFIG_ETH_DWMAC_ALIF_NET_BUF_IN_DMA_REGION=n\n")
    assert "CONFIG_LTO=y" in _live(
        _conf(tmp_path, _aen_board("build: {lto: true}")))


def test_lto_refused_on_native_sim_board(tmp_path: Path) -> None:
    """`board:` is a SoM-topology fact, not a board.yaml key; set it directly."""
    project = load_board_yaml(_write_board(
        tmp_path, _aen_board("build: {lto: true}")))
    slice_ = project.cores["m55_hp"]
    slice_.board = "native_sim/native/64"
    with pytest.raises(OrchestratorError, match=r"build\.lto.*native_sim"):
        _slice_alp_conf(project, slice_)


@pytest.mark.parametrize("block, field", [
    ("build: {optimization: fast}", "optimization"),
    ("build: {optimization: O2}", "optimization"),
    ("build: {lto: yes-please}", "lto"),
    ("build: {compiler: llvm}", "compiler"),
])
def test_build_invalid_rejected_by_schema(tmp_path: Path, block: str,
                                          field: str) -> None:
    with pytest.raises(OrchestratorError, match=rf"(?s)schema.*{field}"):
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
    with pytest.raises(OrchestratorError, match=r"cache\.dcache: true.*no such cache"):
        load_board_yaml(_write_board(tmp_path, body))


def test_cache_false_allowed_on_core_without_cache(tmp_path: Path) -> None:
    body = (
        "som:\n  sku: E1M-V2N101\n"
        "cores:\n"
        "  a55_cluster:\n    os: \"off\"\n"
        "  m33_sm:\n    app: ./m33\n    cache: {dcache: false}\n")
    assert "CONFIG_DCACHE=n" in _live(_conf(tmp_path, body, core="m33_sm"))


def test_dcache_true_refused_over_app_dcache_off(tmp_path: Path) -> None:
    """The E8 D-cache maintenance hang case: prj.conf turned it off."""
    _with_app(tmp_path, "CONFIG_DCACHE=n\n")
    with pytest.raises(OrchestratorError,
                       match=r"cache\.dcache.*src/prj\.conf sets CONFIG_DCACHE=n"):
        _conf(tmp_path, _aen_board("cache: {dcache: true}"))


def test_dcache_true_refused_over_board_conf(tmp_path: Path) -> None:
    _with_app(tmp_path, "", board_conf=("e1m_aen801_m55_hp.conf",
                                        "CONFIG_DCACHE=n\n"))
    with pytest.raises(OrchestratorError,
                       match=r"cache\.dcache.*boards/e1m_aen801_m55_hp\.conf"):
        _conf(tmp_path, _aen_board("cache: {dcache: true}"))


def test_dcache_true_refused_over_not_set_line(tmp_path: Path) -> None:
    _with_app(tmp_path, "# CONFIG_DCACHE is not set\n")
    with pytest.raises(OrchestratorError, match=r"cache\.dcache.*CONFIG_DCACHE=n"):
        _conf(tmp_path, _aen_board("cache: {dcache: true}"))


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
    with pytest.raises(OrchestratorError,
                       match=r"cache\.dcache.*generated alp\.conf.*CONFIG_DCACHE=n"):
        _conf(tmp_path, _SHMEM_BOARD.format(dcache="true"))


def test_dcache_false_with_shared_memory_not_repeated(tmp_path: Path) -> None:
    live = _live(_conf(tmp_path, _SHMEM_BOARD.format(dcache="false")))
    assert live.count("CONFIG_DCACHE=n") == 1


def test_dcache_true_conflicts_with_ethos_u(tmp_path: Path) -> None:
    """The Ethos-U inference emitter forces CONFIG_DCACHE=n on the NPU core."""
    body = _aen_board("inference: {default_arena_kib: 256}\n"
                      "cache: {dcache: true}")
    with pytest.raises(OrchestratorError,
                       match=r"cache\.dcache.*generated alp\.conf.*CONFIG_DCACHE=n"):
        _conf(tmp_path, body)


def test_cache_invalid_rejected_by_schema(tmp_path: Path) -> None:
    with pytest.raises(OrchestratorError, match=r"(?s)schema.*l2"):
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


def test_cpp20_refused_against_inference_cpp17(tmp_path: Path) -> None:
    """`_emit_inference` sets CONFIG_STD_CPP17=y for TFLM: another choice member."""
    body = _aen_board("inference: {default_arena_kib: 256}\n"
                      "runtime: {cpp: \"c++20\"}")
    with pytest.raises(OrchestratorError,
                       match=r"runtime\.cpp.*STD_CPP17=y \(same Kconfig choice\)"):
        _conf(tmp_path, body)


def test_cpp17_agrees_with_inference(tmp_path: Path) -> None:
    body = _aen_board("inference: {default_arena_kib: 256}\n"
                      "runtime: {cpp: \"c++17\"}")
    live = _live(_conf(tmp_path, body))
    assert live.count("CONFIG_STD_CPP17=y") == 1
    assert live.count("CONFIG_CPP=y") == 1


@pytest.mark.parametrize("block, field", [
    ("runtime: {full_libcpp: true}", "cpp"),
    ("runtime: {cpp: \"off\", full_libcpp: true}", "cpp"),
    ("runtime: {cpp: \"c++14\"}", "cpp"),
    ("runtime: {printf_float: maybe}", "printf_float"),
])
def test_runtime_invalid_rejected_by_schema(tmp_path: Path, block: str,
                                            field: str) -> None:
    with pytest.raises(OrchestratorError, match=rf"(?s)schema.*{field}"):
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


def test_printf_float_refused_with_cbprintf_nano(tmp_path: Path) -> None:
    _with_app(tmp_path, "CONFIG_CBPRINTF_NANO=y\n")
    with pytest.raises(OrchestratorError,
                       match=r"runtime\.printf_float.*CBPRINTF_NANO=y"):
        _conf(tmp_path, _aen_board("runtime: {printf_float: true}"))


def test_shell_false_turns_alp_console_off(tmp_path: Path) -> None:
    """ALP_SDK_CONSOLE (default y) selects SHELL, so SHELL=n alone loses."""
    live = _live(_conf(tmp_path, _aen_board("runtime: {shell: false}")))
    assert "CONFIG_SHELL=n" in live
    assert "CONFIG_ALP_SDK_CONSOLE=n" in live


def test_shell_true_leaves_alp_console_alone(tmp_path: Path) -> None:
    live = _live(_conf(tmp_path, _aen_board("runtime: {shell: true}")))
    assert "CONFIG_SHELL=y" in live
    assert not any(line.startswith("CONFIG_ALP_SDK_CONSOLE=") for line in live)


def test_shell_false_refused_with_app_alp_console(tmp_path: Path) -> None:
    _with_app(tmp_path, "CONFIG_ALP_SDK_CONSOLE=y\n")
    with pytest.raises(OrchestratorError,
                       match=r"runtime\.shell.*ALP_SDK_CONSOLE=y"):
        _conf(tmp_path, _aen_board("runtime: {shell: false}"))


def test_shell_false_refused_with_hawkbit(tmp_path: Path) -> None:
    extra = ("ota:\n  provider: hawkbit\n"
             "  server:\n    url: \"https://hawkbit.example.com\"\n")
    with pytest.raises(OrchestratorError,
                       match=r"runtime\.shell.*HAWKBIT_SHELL"):
        _conf(tmp_path, _aen_board("runtime: {shell: false}", extra=extra))


def test_assert_refused_against_app_conf(tmp_path: Path) -> None:
    _with_app(tmp_path, "CONFIG_ASSERT=n\n")
    with pytest.raises(OrchestratorError, match=r"runtime\.assert.*ASSERT=n"):
        _conf(tmp_path, _aen_board("runtime: {assert: true}"))


# ---------------------------------------------------------------------
# memory.workqueue_stack_kib
# ---------------------------------------------------------------------


def test_workqueue_stack(tmp_path: Path) -> None:
    live = _live(_conf(tmp_path, _aen_board("memory: {workqueue_stack_kib: 2}")))
    assert "CONFIG_SYSTEM_WORKQUEUE_STACK_SIZE=2048" in live


def test_workqueue_stack_refused_against_app_conf(tmp_path: Path) -> None:
    _with_app(tmp_path, "CONFIG_SYSTEM_WORKQUEUE_STACK_SIZE=4096\n")
    with pytest.raises(OrchestratorError,
                       match=r"workqueue_stack_kib.*SYSTEM_WORKQUEUE_STACK_SIZE=4096"):
        _conf(tmp_path, _aen_board("memory: {workqueue_stack_kib: 2}"))


def test_workqueue_stack_hex_agreement_ok(tmp_path: Path) -> None:
    _with_app(tmp_path, "CONFIG_SYSTEM_WORKQUEUE_STACK_SIZE=0x800\n")
    assert "CONFIG_SYSTEM_WORKQUEUE_STACK_SIZE=2048" in _live(
        _conf(tmp_path, _aen_board("memory: {workqueue_stack_kib: 2}")))


@pytest.mark.parametrize("value", ["0", "-1", "\"2k\""])
def test_workqueue_stack_invalid(tmp_path: Path, value: str) -> None:
    with pytest.raises(OrchestratorError, match=r"(?s)schema.*workqueue_stack_kib"):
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


def test_log_mode_refused_against_app_choice(tmp_path: Path) -> None:
    _with_app(tmp_path, "CONFIG_LOG_MODE_MINIMAL=y\n")
    with pytest.raises(OrchestratorError,
                       match=r"diagnostics\.log_mode.*LOG_MODE_MINIMAL=y"):
        _conf(tmp_path, _aen_board(diagnostics="log_mode: deferred"))


def test_log_mode_invalid(tmp_path: Path) -> None:
    with pytest.raises(OrchestratorError, match=r"(?s)schema.*log_mode"):
        load_board_yaml(_write_board(
            tmp_path, _aen_board(diagnostics="log_mode: async")))


# ---------------------------------------------------------------------
# Zephyr-only: refused on Yocto / bare metal, ignored on an `off` core
# ---------------------------------------------------------------------


@pytest.mark.parametrize("block, field", [
    ("build: {optimization: speed}", "build:"),
    ("cache: {dcache: false}", "cache:"),
    ("runtime: {shell: true}", "runtime:"),
    ("memory: {workqueue_stack_kib: 2}", "memory.workqueue_stack_kib"),
])
def test_refused_on_yocto_core(tmp_path: Path, block: str, field: str) -> None:
    indented = "".join(f"    {line}\n" for line in block.splitlines())
    body = (
        "som:\n  sku: E1M-V2N101\n"
        "cores:\n"
        "  a55_cluster:\n    app: ./linux\n    image: alp-image-edge\n"
        + indented +
        "  m33_sm:\n    os: \"off\"\n")
    with pytest.raises(OrchestratorError,
                       match=rf"os: yocto\) sets {field}.*only a Zephyr slice"):
        load_board_yaml(_write_board(tmp_path, body))


def test_refused_on_baremetal_core(tmp_path: Path) -> None:
    (tmp_path / "bm").mkdir()
    (tmp_path / "bm" / "CMakeLists.txt").write_text("# bm\n", encoding="utf-8")
    body = (
        "som:\n  sku: E1M-AEN801\n  hw_rev: r2\n"
        "cores:\n"
        "  m55_hp:\n    os: baremetal\n    app: ./bm\n"
        "    build: {optimization: speed}\n"
        "  m55_he:\n    os: \"off\"\n"
        "  a32_cluster:\n    os: \"off\"\n")
    with pytest.raises(OrchestratorError,
                       match=r"os: baremetal\) sets build:.*only a Zephyr slice"):
        load_board_yaml(_write_board(tmp_path, body))


def test_ignored_on_off_core(tmp_path: Path) -> None:
    body = (
        "som:\n  sku: E1M-AEN801\n  hw_rev: r2\n"
        "cores:\n"
        "  m55_hp:\n    app: ./src\n"
        "  m55_he:\n    os: \"off\"\n    build: {optimization: speed}\n"
        "  a32_cluster:\n    os: \"off\"\n")
    load_board_yaml(_write_board(tmp_path, body))
