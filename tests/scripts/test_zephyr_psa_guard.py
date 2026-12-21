# SPDX-License-Identifier: Apache-2.0
"""`zephyr/cmake/alp_psa_guard.cmake` (alp-sdk#3217) must fail the configure
when a conf file asked for CONFIG_BUILD_WITH_TFM=y or a
CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT value and Kconfig did not keep it.

Runs the guard with `cmake -P`: the resolved CONFIG_* values and the conf
file lists come in as -D variables, the same names the guard reads inside a
real Zephyr configure.

Run locally:

    python -m pytest tests/scripts/test_zephyr_psa_guard.py -v
"""

from __future__ import annotations

import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
GUARD = ROOT / "zephyr" / "cmake" / "alp_psa_guard.cmake"

pytestmark = pytest.mark.skipif(shutil.which("cmake") is None,
                                reason="cmake not installed")


def _run(tmp_path: Path, conf: str, **defs: str) -> subprocess.CompletedProcess:
    alp_conf = tmp_path / "alp.conf"
    alp_conf.write_text(conf, encoding="utf-8")
    (tmp_path / "prj.conf").write_text("", encoding="utf-8")
    defs.setdefault("APPLICATION_SOURCE_DIR", tmp_path.as_posix())
    defs.setdefault("CONF_FILE", "prj.conf")
    defs.setdefault("EXTRA_CONF_FILE", alp_conf.as_posix())
    cmd = ["cmake"] + [f"-D{k}={v}" for k, v in defs.items()]
    cmd += ["-P", str(GUARD)]
    return subprocess.run(cmd, capture_output=True, text=True,
                          encoding="utf-8")


def _flat(r: subprocess.CompletedProcess) -> str:
    return " ".join(r.stderr.split())


def test_no_request_passes(tmp_path: Path) -> None:
    r = _run(tmp_path, "CONFIG_LOG=y\n")
    assert r.returncode == 0, r.stderr


def test_tfm_requested_and_kept_passes(tmp_path: Path) -> None:
    r = _run(tmp_path, "CONFIG_BUILD_WITH_TFM=y\n", CONFIG_BUILD_WITH_TFM="y")
    assert r.returncode == 0, r.stderr


def test_tfm_requested_and_dropped_fails(tmp_path: Path) -> None:
    """The `/ns` target without a TFM_BOARD port: Kconfig warns and drops
    BUILD_WITH_TFM; the guard turns that into a failed configure."""
    r = _run(tmp_path, "CONFIG_BUILD_WITH_TFM=y\n")
    assert r.returncode != 0
    assert "sets CONFIG_BUILD_WITH_TFM=y" in _flat(r)
    assert "no TF-M image would be built" in _flat(r)


def test_tfm_request_in_prj_conf_counts(tmp_path: Path) -> None:
    (tmp_path / "app").mkdir()
    (tmp_path / "app" / "prj.conf").write_text("CONFIG_BUILD_WITH_TFM=y\n",
                                               encoding="utf-8")
    r = _run(tmp_path, "", APPLICATION_SOURCE_DIR=(tmp_path / "app").as_posix())
    assert r.returncode != 0
    assert "sets CONFIG_BUILD_WITH_TFM=y" in _flat(r)


def test_key_slots_kept_passes(tmp_path: Path) -> None:
    r = _run(tmp_path, "CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT=32\n",
             CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT="32")
    assert r.returncode == 0, r.stderr


@pytest.mark.parametrize("resolved", ["", "16"])
def test_key_slots_dropped_or_changed_fails(tmp_path: Path,
                                            resolved: str) -> None:
    """Empty: MBEDTLS_PSA_CRYPTO_C off, the symbol does not exist.
    16: something later in the merge overrode the value."""
    r = _run(tmp_path, "CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT=32\n",
             CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT=resolved)
    assert r.returncode != 0
    assert "sets CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT=32" in _flat(r)
    assert f"has '{resolved}'" in _flat(r)
