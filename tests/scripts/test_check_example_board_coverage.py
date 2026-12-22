# SPDX-License-Identifier: Apache-2.0
"""Tests for scripts/check_example_board_coverage.py (#3256)."""
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "scripts"))
import check_example_board_coverage as gate  # noqa: E402

BOARD = "alp_e1m_aen801_m55_hp/ae822fa0e5597ls0/rtss_hp"
APP = "examples/peripheral-io/demo"


def _app(root, testcase, cmake="find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})\n", rel=APP):
    d = root / rel
    d.mkdir(parents=True)
    (d / "CMakeLists.txt").write_text(cmake, encoding="utf-8")
    if testcase is not None:
        (d / "testcase.yaml").write_text(testcase, encoding="utf-8")


def test_app_with_a_board_scenario_passes(tmp_path):
    _app(tmp_path, f"tests:\n  demo.native:\n    platform_allow: [native_sim]\n"
                   f"  demo.aen:\n    platform_allow:\n      - {BOARD}\n    build_only: true\n")
    assert gate.find_problems(tmp_path, {}) == []


def test_common_platform_allow_counts(tmp_path):
    _app(tmp_path, f"common:\n  platform_allow: {BOARD}\ntests:\n  demo.a: {{}}\n")
    assert gate.find_problems(tmp_path, {}) == []


def test_missing_testcase_fails(tmp_path):
    _app(tmp_path, None)
    (problem,) = gate.find_problems(tmp_path, {})
    assert problem.startswith(f"{APP}: has no testcase.yaml.")


def test_native_sim_or_unbuilt_board_only_fails(tmp_path):
    _app(tmp_path, "tests:\n  demo.a:\n    platform_allow:\n      - native_sim/native/64\n"
                   "      - rzv2n_evk/r9a09g056n48gbg/cm33\n")
    (problem,) = gate.find_problems(tmp_path, {})
    assert "has no testcase.yaml scenario for a real board CI builds" in problem


def test_skipped_scenario_does_not_count(tmp_path):
    _app(tmp_path, f"tests:\n  demo.a:\n    skip: true\n    platform_allow: {BOARD}\n")
    assert len(gate.find_problems(tmp_path, {})) == 1


def test_comment_mentioning_zephyr_is_not_an_app(tmp_path):
    _app(tmp_path, None, cmake="# no find_package(Zephyr) here: this half runs Linux\n")
    assert gate.find_problems(tmp_path, {}) == []


def test_exemption_works_and_must_not_go_stale(tmp_path):
    _app(tmp_path, None)
    assert gate.find_problems(tmp_path, {APP: "no board"}) == []
    (tmp_path / APP / "testcase.yaml").write_text(
        f"tests:\n  demo.a:\n    platform_allow: {BOARD}\n", encoding="utf-8")
    assert "remove it from EXEMPT" in gate.find_problems(tmp_path, {APP: "no board"})[0]
    assert "remove the entry" in gate.find_problems(tmp_path, {"examples/gone": "x"})[0]


def test_repo_is_clean():
    assert gate.find_problems(REPO) == []
