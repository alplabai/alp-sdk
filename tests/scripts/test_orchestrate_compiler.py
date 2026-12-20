# SPDX-License-Identifier: Apache-2.0
"""
Project-wide `build.compiler: gnu | llvm` (issue #3200): loader validation,
the build-plan `-D` emission (image-scoped under sysbuild), the plan's
`toolchain.variant`/`toolchain.components` and
`executionPolicy.missingToolchainComponent`.

The compiler is one setting per project: there is no per-core
`cores.<id>.compiler` and no SoM `topology.<id>.compiler` default.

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
from alp_orchestrate.models import Slice  # noqa: E402
from alp_orchestrate.validate import _enforce_compiler_choice  # noqa: E402

_LLVM_COMPONENTS = ["minimal-sdk", "arm-zephyr-eabi-toolchain",
                    "llvm-toolchain"]


def _board(core_lines: str = "", compiler: str | None = None) -> str:
    body = ("som:\n  sku: E1M-TST002\n  hw_rev: r1\ncores:\n"
            "  delta_off:\n    os: 'off'\n" + core_lines)
    if compiler is not None:
        body += f"build:\n  compiler: {compiler}\n"
    return body


def _plan(tmp_path: Path, board_body: str, preset: str | None = None):
    path, meta = _write_multicore_fixture(tmp_path, board_body=board_body)
    if preset is not None:
        (meta / "e1m_modules" / "E1M-TST002.yaml").write_text(
            preset, encoding="utf-8")
    project = load_board_yaml(path, metadata_root=meta)
    plan = json.loads(emit_build_plan(
        project, board_yaml=path, build_root=Path("build")))
    return project, {s["coreId"]: s for s in plan["slices"]}, plan


def _fixture_plan(name: str) -> dict:
    path = REPO / "tests" / "fixtures" / name / "board.yaml"
    plan = json.loads(emit_build_plan(
        load_board_yaml(path), board_yaml=path, build_root=Path("build")))
    return {s["coreId"]: s for s in plan["slices"]}, plan


@pytest.mark.parametrize("compiler", [None, "gnu"])
def test_compiler_defaults_to_gnu(tmp_path: Path, compiler):
    project, slices, plan = _plan(tmp_path, _board(compiler=compiler))
    assert all(s.compiler == "gnu" for s in project.cores.values())
    assert "missingToolchainComponent" not in plan["executionPolicy"]
    for s in slices.values():
        assert set(s["toolchain"]) == {"targetTriple", "compiler",
                                       "sysroot", "id"}
        if s["command"] and s["backend"] == "zephyr":
            args = s["command"]["args"]
            assert not any("TOOLCHAIN_VARIANT" in a for a in args)
            assert args.count("-DALP_REQUESTED_COMPILER=gnu") == 1
        elif s["command"]:
            assert not any("REQUESTED_COMPILER" in a
                           for a in s["command"]["args"])


def test_project_wide_llvm_reaches_every_zephyr_core(tmp_path: Path):
    project, slices, plan = _plan(tmp_path, _board(compiler="llvm"))
    for core in ("alpha_zephyr", "bravo_zephyr"):
        assert project.cores[core].compiler == "llvm"
        s = slices[core]
        assert s["toolchain"] == {
            "targetTriple": "arm-zephyr-eabi",
            "compiler":     "clang",
            "sysroot":      None,
            "id":           "arm-zephyr-eabi",
            "variant":      "zephyr/llvm",
            "components":   _LLVM_COMPONENTS,
        }
        # Not sysbuild: the plain cache variable, never slice env.
        args = s["command"]["args"]
        assert "-DZEPHYR_TOOLCHAIN_VARIANT=zephyr/llvm" in args
        assert "-DALP_REQUESTED_COMPILER=llvm" in args
        assert "ZEPHYR_TOOLCHAIN_VARIANT" not in s["env"]
    assert plan["executionPolicy"]["missingToolchainComponent"] == "fail"


def test_project_wide_llvm_skips_non_zephyr_cores(tmp_path: Path):
    """No error: the Yocto core and a bare-metal core stay gnu."""
    project, slices, _ = _plan(tmp_path, _board(
        "  alpha_zephyr:\n    os: baremetal\n", compiler="llvm"))
    assert project.cores["zulu_yocto"].compiler == "gnu"
    assert project.cores["alpha_zephyr"].compiler == "gnu"
    assert project.cores["bravo_zephyr"].compiler == "llvm"
    for core in ("zulu_yocto", "alpha_zephyr"):
        assert "variant" not in slices[core]["toolchain"]
        if slices[core]["command"]:
            assert not any("COMPILER" in a or "TOOLCHAIN_VARIANT" in a
                           for a in slices[core]["command"]["args"])
    assert slices["bravo_zephyr"]["toolchain"]["variant"] == "zephyr/llvm"


def test_per_core_compiler_is_not_a_field(tmp_path: Path):
    """One compiler per project: `cores.<id>.compiler` is refused."""
    with pytest.raises(OrchestratorError,
                       match=r"cores/alpha_zephyr.*'compiler' was "
                             r"unexpected"):
        _plan(tmp_path, _board("  alpha_zephyr:\n    compiler: llvm\n"))


def test_som_topology_compiler_is_not_read(tmp_path: Path):
    """A SoM preset cannot pick the compiler (som-preset-v2 refuses the key;
    validate_metadata.py checks shipped presets).  The loader never reads it."""
    preset = _MULTICORE_SOM_PRESET.replace(
        "    board: alp_e1m_aen401_m55_hp\n",
        "    board: alp_e1m_aen401_m55_hp\n    compiler: llvm\n")
    assert preset != _MULTICORE_SOM_PRESET
    project, _, _ = _plan(tmp_path, _board(), preset)
    assert project.cores["alpha_zephyr"].compiler == "gnu"


@pytest.mark.parametrize("value", ["llvm", "LLVM", "clang", "zephyr/llvm"])
def test_toolchain_llvm_refused_with_compiler_hint(tmp_path: Path, value):
    with pytest.raises(OrchestratorError,
                       match=r"`build\.compiler: llvm`"):
        _plan(tmp_path, _board(f"  alpha_zephyr:\n    toolchain: '{value}'\n"))


def test_project_wide_compiler_rejected_by_schema(tmp_path: Path):
    with pytest.raises(OrchestratorError,
                       match=r"build/compiler: 'clang' is not one of "
                             r"\['gnu', 'llvm'\]"):
        _plan(tmp_path, _board(compiler="clang"))


@pytest.mark.parametrize("value", ["clang", "LLVM"])
def test_unknown_resolved_compiler_refused(value):
    """Defensive check for a caller that skipped schema validation."""
    with pytest.raises(OrchestratorError,
                       match=rf"core 'm55': compiler '{value}' is not gnu "
                             r"or llvm"):
        _enforce_compiler_choice(Slice(core_id="m55", os="zephyr",
                                       compiler=value))


def test_llvm_without_toolchain_has_clear_error(tmp_path: Path):
    preset = _MULTICORE_SOM_PRESET.replace(
        "    board: alp_e1m_aen401_m55_hp\n    toolchain: arm-zephyr-eabi\n",
        "    board: alp_e1m_aen401_m55_hp\n")
    assert preset != _MULTICORE_SOM_PRESET
    with pytest.raises(OrchestratorError,
                       match=r"alpha_zephyr.*build\.compiler is llvm but the "
                             r"core has no `toolchain`"):
        _plan(tmp_path, _board(compiler="llvm"), preset)


def test_llvm_sysbuild_scopes_variant_to_app_image():
    """MCUboot (`boot: method: mcuboot`) stays on GCC: the variant is the
    image-prefixed sysbuild cache var, and nothing global selects Clang."""
    slices, _ = _fixture_plan("compiler-llvm")
    (slice_,) = slices.values()
    args = slice_["command"]["args"]
    assert "--sysbuild" in args
    assert "-Daen-mcuboot-smoke_ZEPHYR_TOOLCHAIN_VARIANT=zephyr/llvm" in args
    assert "-DALP_REQUESTED_COMPILER=llvm" in args
    assert not any(a.startswith("-DZEPHYR_TOOLCHAIN_VARIANT") for a in args)
    assert slice_["toolchain"]["components"] == _LLVM_COMPONENTS


def test_dual_zephyr_project_wide_llvm():
    """AEN801 HP + HE under project-wide llvm: both cores build with Clang."""
    slices, plan = _fixture_plan("compiler-llvm-dual")
    for core in ("m55_hp", "m55_he"):
        args = slices[core]["command"]["args"]
        assert "-DZEPHYR_TOOLCHAIN_VARIANT=zephyr/llvm" in args
        assert "-DALP_REQUESTED_COMPILER=llvm" in args
        assert "-DALP_REQUESTED_COMPILER=gnu" not in args
        assert slices[core]["toolchain"]["components"] == _LLVM_COMPONENTS
    assert plan["executionPolicy"]["missingToolchainComponent"] == "fail"
