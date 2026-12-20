# SPDX-License-Identifier: Apache-2.0
"""`zephyr/cmake/alp_compiler_guard.cmake` (alp-sdk#3200) must fail the
configure when an image's compiler is not the one board.yaml requested, and
when a non-main sysbuild image (MCUboot) configured Clang unrequested.

Runs the guard with `cmake -P`: there is no `zephyr_get` or `sysbuild_cache`
target in script mode, so the inputs come in as -D variables (the guard's
documented script-mode path).  The real configure path was measured on
a real Zephyr v4.5.0 build (see the #3200 PR); this pins the decision table so a mutation of
the guard goes red.

Run locally:

    python -m pytest tests/scripts/test_zephyr_compiler_guard.py -v
"""

from __future__ import annotations

import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
GUARD = ROOT / "zephyr" / "cmake" / "alp_compiler_guard.cmake"

pytestmark = pytest.mark.skipif(shutil.which("cmake") is None,
                                reason="cmake not installed")

_GCC = {"COMPILER": "gcc", "ZEPHYR_TOOLCHAIN_VARIANT": "zephyr",
        "TOOLCHAIN_VARIANT_COMPILER": "gnu"}
_CLANG = {"COMPILER": "clang", "ZEPHYR_TOOLCHAIN_VARIANT": "zephyr",
          "TOOLCHAIN_VARIANT_COMPILER": "llvm"}
_MCUBOOT = {"SYSBUILD": "ON", "SYSBUILD_NAME": "mcuboot",
            "SYSBUILD_MAIN_APP": ""}
_APP = {"SYSBUILD": "ON", "SYSBUILD_NAME": "app", "SYSBUILD_MAIN_APP": "True"}


def _run(**defs: str) -> subprocess.CompletedProcess:
    cmd = ["cmake"] + [f"-D{k}={v}" for k, v in defs.items()]
    cmd += ["-P", str(GUARD)]
    return subprocess.run(cmd, capture_output=True, text=True,
                          encoding="utf-8")


def _ok(**defs: str) -> None:
    r = _run(**defs)
    assert r.returncode == 0, r.stderr


def _fatal(match: str, **defs: str) -> None:
    r = _run(**defs)
    assert r.returncode != 0
    assert match in " ".join(r.stderr.split()), r.stderr


_SKIP_WARNING = "alp-sdk's compiler check (board.yaml `build.compiler`, " \
                "alp-sdk#3200) does not cover the"


def test_no_request_gcc_passes():
    _ok(**_GCC)


def test_requested_matches_passes():
    _ok(**_GCC, ALP_REQUESTED_COMPILER="gnu")
    _ok(**_CLANG, ALP_REQUESTED_COMPILER="llvm")
    _ok(**_CLANG, **_APP, ALP_REQUESTED_COMPILER="llvm")


def test_requested_llvm_configured_gnu_fails():
    _fatal("requested compiler 'llvm' (build.compiler, "
           "ALP_REQUESTED_COMPILER) for image 'app', but this image "
           "configured 'gnu'",
           **_GCC, **_APP, ALP_REQUESTED_COMPILER="llvm")


def test_requested_gnu_against_cached_clang_fails():
    """The llvm -> gnu stale-cache case."""
    _fatal("requested compiler 'gnu' (build.compiler, "
           "ALP_REQUESTED_COMPILER) for image '', but this image "
           "configured 'llvm'",
           **_CLANG, ALP_REQUESTED_COMPILER="gnu")


def test_mismatch_message_names_wrong_image_prefix_cause():
    _fatal("-D<image>_ZEPHYR_TOOLCHAIN_VARIANT whose <image> is not this "
           "image ('app')", **_GCC, **_APP, ALP_REQUESTED_COMPILER="llvm")


def test_bad_request_value_fails():
    _fatal("ALP_REQUESTED_COMPILER='clang' is not gnu or llvm",
           **_GCC, ALP_REQUESTED_COMPILER="clang")


@pytest.mark.parametrize("compiler, variant", [("host-gcc", "host"),
                                               ("armclang", "armclang")])
def test_bad_request_value_checked_before_skips(compiler, variant):
    """The host return and the other-compiler warning must not swallow a
    bad request value."""
    _fatal("ALP_REQUESTED_COMPILER='clang' is not gnu or llvm",
           COMPILER=compiler, ZEPHYR_TOOLCHAIN_VARIANT=variant,
           ALP_REQUESTED_COMPILER="clang")


def test_non_main_image_on_clang_fails():
    _fatal("sysbuild non-main image 'mcuboot' configured Clang",
           **_CLANG, **_MCUBOOT)


def test_non_main_image_on_gcc_passes():
    _ok(**_GCC, **_MCUBOOT)


def test_main_image_on_clang_unrequested_passes():
    _ok(**_CLANG, **_APP)


def test_skip_opt_out_for_non_main_image():
    _ok(**_CLANG, **_MCUBOOT, ALP_SKIP_COMPILER_CHECK="ON")


@pytest.mark.parametrize("variant", ["host", "host/llvm"])
def test_host_toolchains_are_out_of_scope(variant):
    """native_sim: a gnu or absent request against host-gcc / host clang
    passes silently."""
    for compiler in ("host-gcc", "clang"):
        for request in ("gnu", ""):
            r = _run(COMPILER=compiler, ZEPHYR_TOOLCHAIN_VARIANT=variant,
                     ALP_REQUESTED_COMPILER=request)
            assert r.returncode == 0, r.stderr
            assert "does not cover" not in r.stderr


def test_llvm_request_on_host_gcc_fails():
    """The host early return must not swallow an llvm request: native_sim
    on host-gcc would otherwise build with GCC."""
    _fatal("requested compiler 'llvm' (build.compiler, "
           "ALP_REQUESTED_COMPILER) for image '', but this image "
           "configured 'gnu'",
           COMPILER="host-gcc", ZEPHYR_TOOLCHAIN_VARIANT="host",
           ALP_REQUESTED_COMPILER="llvm")


def test_llvm_request_on_host_llvm_passes():
    _ok(COMPILER="clang", ZEPHYR_TOOLCHAIN_VARIANT="host/llvm",
        ALP_REQUESTED_COMPILER="llvm")


@pytest.mark.parametrize("compiler, variant", [("armclang", "armclang"),
                                               ("iar", "iar")])
def test_other_compilers_warn_and_skip(compiler, variant):
    """A customer's non-GCC/Clang Zephyr toolchain keeps building: a gnu or
    absent request only warns, also for a non-main sysbuild image."""
    for request in ("gnu", ""):
        r = _run(COMPILER=compiler, ZEPHYR_TOOLCHAIN_VARIANT=variant,
                 ALP_REQUESTED_COMPILER=request, **_MCUBOOT)
        assert r.returncode == 0, r.stderr
        assert _SKIP_WARNING in " ".join(r.stderr.split()), r.stderr
        assert f"the '{compiler}' compiler" in r.stderr


def test_llvm_request_on_other_compiler_fails():
    _fatal("but this image configured 'armclang'",
           COMPILER="armclang", ZEPHYR_TOOLCHAIN_VARIANT="armclang",
           ALP_REQUESTED_COMPILER="llvm")
