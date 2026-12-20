# SPDX-License-Identifier: Apache-2.0
"""
Per-core `compiler: gnu | llvm` (issue #3200): loader validation, the
build-plan `-D` emission (image-scoped under sysbuild), the plan's
`toolchain.variant`/`toolchain.components` and
`executionPolicy.missingToolchainComponent`.

Run locally:

    python -m pytest tests/scripts/test_orchestrate_compiler.py -v
"""

from __future__ import annotations

import json
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent))

from _orchestrate_support import REPO  # noqa: E402
from test_orchestrate_buildplan import (  # noqa: E402
    _MULTICORE_SOM_PRESET,
    _write_multicore_fixture,
)

from alp_orchestrate import (  # noqa: E402
    OrchestratorError,
    emit_build_plan,
    load_board_yaml,
)

_LLVM_COMPONENTS = ["minimal-sdk", "arm-zephyr-eabi-toolchain",
                    "llvm-toolchain"]


def _board(core_lines: str) -> str:
    return ("som:\n  sku: E1M-TST002\n  hw_rev: r1\ncores:\n"
            "  delta_off:\n    os: 'off'\n" + core_lines)


def _plan(tmp_path: Path, board_body: str, preset: str | None = None):
    path, meta = _write_multicore_fixture(tmp_path, board_body=board_body)
    if preset is not None:
        (meta / "e1m_modules" / "E1M-TST002.yaml").write_text(
            preset, encoding="utf-8")
    project = load_board_yaml(path, metadata_root=meta)
    plan = json.loads(emit_build_plan(
        project, board_yaml=path, build_root=Path("build")))
    return project, {s["coreId"]: s for s in plan["slices"]}, plan


def test_compiler_defaults_to_gnu_and_plan_is_unchanged(tmp_path: Path):
    project, slices, plan = _plan(tmp_path, _board(""))
    assert all(s.compiler == "gnu" for s in project.cores.values())
    assert "missingToolchainComponent" not in plan["executionPolicy"]
    for s in slices.values():
        assert set(s["toolchain"]) == {"targetTriple", "compiler",
                                       "sysroot", "id"}
        if s["command"]:
            assert not any("TOOLCHAIN_VARIANT" in a or "REQUESTED_COMPILER"
                           in a for a in s["command"]["args"])


def test_compiler_llvm_on_zephyr_core(tmp_path: Path):
    _, slices, plan = _plan(
        tmp_path, _board("  alpha_zephyr:\n    compiler: llvm\n"))
    alpha = slices["alpha_zephyr"]
    assert alpha["toolchain"] == {
        "targetTriple": "arm-zephyr-eabi",
        "compiler":     "clang",
        "sysroot":      None,
        "id":           "arm-zephyr-eabi",
        "variant":      "zephyr/llvm",
        "components":   _LLVM_COMPONENTS,
    }
    # Not sysbuild: the plain cache variable, never slice env.
    args = alpha["command"]["args"]
    assert "-DZEPHYR_TOOLCHAIN_VARIANT=zephyr/llvm" in args
    assert "-DALP_REQUESTED_COMPILER=llvm" in args
    assert "ZEPHYR_TOOLCHAIN_VARIANT" not in alpha["env"]
    assert plan["executionPolicy"]["missingToolchainComponent"] == "fail"
    # The sibling core is untouched.
    bravo = slices["bravo_zephyr"]
    assert "variant" not in bravo["toolchain"]
    assert not any("TOOLCHAIN_VARIANT" in a
                   for a in bravo["command"]["args"])


def test_compiler_som_default_and_board_override(tmp_path: Path):
    preset = _MULTICORE_SOM_PRESET.replace(
        "    board: alp_e1m_aen401_m55_hp\n",
        "    board: alp_e1m_aen401_m55_hp\n    compiler: llvm\n")
    assert preset != _MULTICORE_SOM_PRESET
    project, _, _ = _plan(tmp_path / "a", _board(""), preset)
    assert project.cores["alpha_zephyr"].compiler == "llvm"
    project, _, _ = _plan(
        tmp_path / "b", _board("  alpha_zephyr:\n    compiler: gnu\n"),
        preset)
    assert project.cores["alpha_zephyr"].compiler == "gnu"


def test_compiler_llvm_refused_on_yocto_core(tmp_path: Path):
    with pytest.raises(OrchestratorError,
                       match=r"zulu_yocto.*os: yocto.*compiler: llvm"):
        _plan(tmp_path, _board("  zulu_yocto:\n    compiler: llvm\n"))


def test_compiler_llvm_refused_on_baremetal_core(tmp_path: Path):
    with pytest.raises(OrchestratorError,
                       match=r"alpha_zephyr.*os: baremetal.*compiler: llvm"):
        _plan(tmp_path, _board(
            "  alpha_zephyr:\n    os: baremetal\n    compiler: llvm\n"))


@pytest.mark.parametrize("value", ["llvm", "LLVM", "clang", "zephyr/llvm"])
def test_toolchain_llvm_refused_with_compiler_hint(tmp_path: Path, value):
    with pytest.raises(OrchestratorError, match=r"compiler: llvm"):
        _plan(tmp_path, _board(f"  alpha_zephyr:\n    toolchain: '{value}'\n"))


def test_compiler_rejected_by_schema(tmp_path: Path):
    with pytest.raises(OrchestratorError):
        _plan(tmp_path, _board("  alpha_zephyr:\n    compiler: clang\n"))


def test_compiler_llvm_sysbuild_scopes_variant_to_app_image():
    """MCUboot (`boot: method: mcuboot`) stays on GCC: the variant is the
    image-prefixed sysbuild cache var, and nothing global selects Clang."""
    path = REPO / "tests" / "fixtures" / "compiler-llvm" / "board.yaml"
    plan = json.loads(emit_build_plan(
        load_board_yaml(path), board_yaml=path, build_root=Path("build")))
    (slice_,) = plan["slices"]
    args = slice_["command"]["args"]
    assert "--sysbuild" in args
    assert "-Daen-mcuboot-smoke_ZEPHYR_TOOLCHAIN_VARIANT=zephyr/llvm" in args
    assert "-DALP_REQUESTED_COMPILER=llvm" in args
    assert not any(a.startswith("-DZEPHYR_TOOLCHAIN_VARIANT") for a in args)
    assert slice_["toolchain"]["components"] == _LLVM_COMPONENTS
