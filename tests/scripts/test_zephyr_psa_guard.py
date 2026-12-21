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
    assert ("alp.conf sets CONFIG_BUILD_WITH_TFM=y (board.yaml "
            "`security.psa.tfm: true`)") in _flat(r)
    assert "no TF-M image would be built" in _flat(r)


def test_tfm_request_in_prj_conf_counts_without_blaming_board_yaml(
    tmp_path: Path,
) -> None:
    (tmp_path / "app").mkdir()
    (tmp_path / "app" / "prj.conf").write_text("CONFIG_BUILD_WITH_TFM=y\n",
                                               encoding="utf-8")
    r = _run(tmp_path, "", APPLICATION_SOURCE_DIR=(tmp_path / "app").as_posix())
    assert r.returncode != 0
    assert "prj.conf sets CONFIG_BUILD_WITH_TFM=y, but" in _flat(r)
    assert "board.yaml" not in _flat(r)


def test_relative_conf_resolves_against_application_config_dir(
    tmp_path: Path,
) -> None:
    """Zephyr resolves a relative CONF_FILE against APPLICATION_CONFIG_DIR;
    the guard must read the same file."""
    (tmp_path / "cfg").mkdir()
    (tmp_path / "cfg" / "prj.conf").write_text("CONFIG_BUILD_WITH_TFM=y\n",
                                               encoding="utf-8")
    r = _run(tmp_path, "",
             APPLICATION_CONFIG_DIR=(tmp_path / "cfg").as_posix())
    assert r.returncode != 0
    assert "cfg/prj.conf sets CONFIG_BUILD_WITH_TFM=y" in _flat(r)


@pytest.mark.parametrize("later", ["CONFIG_BUILD_WITH_TFM=n\n",
                                   "# CONFIG_BUILD_WITH_TFM is not set\n"])
def test_later_tfm_n_wins_over_earlier_y(tmp_path: Path, later: str) -> None:
    """Merge order: prj.conf asks for TF-M, a later conf turns it off ->
    nothing was requested, no failure."""
    (tmp_path / "prj.conf").write_text("CONFIG_BUILD_WITH_TFM=y\n",
                                       encoding="utf-8")
    later_conf = tmp_path / "later.conf"
    later_conf.write_text(later, encoding="utf-8")
    alp_conf = tmp_path / "alp.conf"
    alp_conf.write_text("", encoding="utf-8")
    r = subprocess.run(
        ["cmake", f"-DAPPLICATION_SOURCE_DIR={tmp_path.as_posix()}",
         "-DCONF_FILE=prj.conf",
         f"-DEXTRA_CONF_FILE={alp_conf.as_posix()};{later_conf.as_posix()}",
         "-P", str(GUARD)],
        capture_output=True, text=True, encoding="utf-8")
    assert r.returncode == 0, r.stderr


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


@pytest.mark.parametrize("requested,resolved", [("0x20", "32"),
                                                ("32", "0x20")])
def test_key_slots_hex_compares_numerically(tmp_path: Path, requested: str,
                                            resolved: str) -> None:
    r = _run(tmp_path, f"CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT={requested}\n",
             CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT=resolved)
    assert r.returncode == 0, r.stderr


def test_board_slots_checked_on_unpredicted_psa_image(tmp_path: Path) -> None:
    """No slot line in any conf (the planner did not see this image build
    PSA Crypto), but it resolved MBEDTLS_PSA_CRYPTO_C=y at Zephyr's default
    16: the board.yaml value passed as ALP_PSA_KEY_SLOTS fails it."""
    r = _run(tmp_path, "", ALP_PSA_KEY_SLOTS="32",
             CONFIG_MBEDTLS_PSA_CRYPTO_C="y",
             CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT="16")
    assert r.returncode != 0
    assert "`security.psa.persistent_slots: 32`" in _flat(r)
    assert "CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT='16'" in _flat(r)


@pytest.mark.parametrize("board,crypto,resolved", [
    ("32", "", ""),      # image builds no PSA Crypto
    ("32", "y", "32"),   # counts agree
    ("", "y", "16"),     # field unset: the planner passes it empty
])
def test_board_slots_pass_without_psa_when_equal_or_unset(
    tmp_path: Path, board: str, crypto: str, resolved: str,
) -> None:
    r = _run(tmp_path, "", ALP_PSA_KEY_SLOTS=board,
             CONFIG_MBEDTLS_PSA_CRYPTO_C=crypto,
             CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT=resolved)
    assert r.returncode == 0, r.stderr


# zephyr_get(... SYSBUILD LOCAL) stand-ins, as in test_zephyr_compiler_guard.
_MCUBOOT = {"SYSBUILD": "ON", "SYSBUILD_NAME": "mcuboot",
            "SYSBUILD_MAIN_APP": ""}
_APP = {"SYSBUILD": "ON", "SYSBUILD_NAME": "app", "SYSBUILD_MAIN_APP": "True"}


def test_board_slots_skip_non_main_sysbuild_image(tmp_path: Path) -> None:
    """MCUboot builds its own crypto at its own count; the global
    ALP_PSA_KEY_SLOTS is the main image's only."""
    r = _run(tmp_path, "", ALP_PSA_KEY_SLOTS="32",
             CONFIG_MBEDTLS_PSA_CRYPTO_C="y",
             CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT="16", **_MCUBOOT)
    assert r.returncode == 0, r.stderr


def test_board_slots_checked_on_main_sysbuild_image(tmp_path: Path) -> None:
    r = _run(tmp_path, "", ALP_PSA_KEY_SLOTS="32",
             CONFIG_MBEDTLS_PSA_CRYPTO_C="y",
             CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT="16", **_APP)
    assert r.returncode != 0
    assert "`security.psa.persistent_slots: 32`" in _flat(r)


def test_board_slots_overridden_by_other_conf_names_it(tmp_path: Path) -> None:
    """An app EXTRA_CONF_FILE sets its own count and Kconfig keeps it: the
    error names that file and gives no prj.conf advice."""
    app_extra = tmp_path / "app-extra.conf"
    app_extra.write_text("CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT=8\n",
                         encoding="utf-8")
    alp_conf = tmp_path / "alp.conf"
    alp_conf.write_text("", encoding="utf-8")
    r = _run(tmp_path, "",
             EXTRA_CONF_FILE=f"{alp_conf.as_posix()};{app_extra.as_posix()}",
             ALP_PSA_KEY_SLOTS="32", CONFIG_MBEDTLS_PSA_CRYPTO_C="y",
             CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT="8")
    assert r.returncode != 0
    flat = _flat(r)
    assert "app-extra.conf sets CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT=8" in flat
    assert "`security.psa.persistent_slots: 32`" in flat
    assert "prj.conf" not in flat


@pytest.mark.parametrize("conf,defs", [
    ("", {"ALP_PSA_KEY_SLOTS": "1234567890"}),
    ("CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT=0x123456789\n", {}),
    ("", {"CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT": "99999999999999999999"}),
])
def test_oversized_slot_count_gets_guard_error(
    tmp_path: Path, conf: str, defs: dict,
) -> None:
    """More than 9 digits is refused by the guard itself, never a raw
    math(EXPR) overflow error."""
    r = _run(tmp_path, conf, **defs)
    assert r.returncode != 0
    assert "out of range" in _flat(r)
    assert "math" not in r.stderr.lower()
