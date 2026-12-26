# SPDX-License-Identifier: Apache-2.0
"""The build plan's `${BUILD_ROOT}` token and `boardYaml` anchor (#3223).

A consumer resolves `${BUILD_ROOT}` to `<its base directory>/<buildRoot>`.
tan refuses a plan that uses the token and still names a build-root path as
`${PROJECT_ROOT}/<buildRoot>/...` (`build.plan-mixed-build-root`), and one
whose `buildRoot` is absolute or climbs out with `..` (`build.plan-invalid`).

Run: python -m pytest tests/scripts/test_build_plan_build_root_token.py -q
"""

from __future__ import annotations

import json
import re
import sys
from pathlib import Path
from typing import Iterator

import pytest

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "scripts"))

from alp_orchestrate import OrchestratorError, emit_build_plan, load_board_yaml  # noqa: E402
from alp_orchestrate.orchestrator import project_build_root  # noqa: E402

SYSBUILD = "examples/connectivity/iot-fleet-ota/board.yaml"
MULTICORE = "examples/multicore/mproc-mailbox/board.yaml"
# m33_sm builds the SDK's own stock shim app, not one in the project.
SDK_APP = """
som:
  sku: E1M-V2N101
cores:
  a55_cluster:
    os: 'off'
  m33_sm:
    app: alp-stock-shim
"""
BAREMETAL = """
som:
  sku: E1M-AEN801
preset: e1m-evk
cores:
  a32_cluster:
    os: 'off'
  m55_hp:
    os: baremetal
    app: ./src
  m55_he:
    os: 'off'
"""
SIGNED = SDK_APP + """
boot:
  method: mcuboot
  signing:
    algorithm: ecdsa_p256
    key_file: build/keys/k.pem
"""


def _emit(board: Path, build_root: Path = Path("build")) -> dict:
    return json.loads(emit_build_plan(
        load_board_yaml(board), board_yaml=board, build_root=build_root))


def _write(tmp_path: Path, body: str) -> Path:
    src = tmp_path / "src"
    src.mkdir()
    (src / "CMakeLists.txt").write_text("project(app C)\n", encoding="utf-8")
    board = tmp_path / "board.yaml"
    board.write_text(body, encoding="utf-8")
    return board


def _strings(node: object, where: str = "") -> Iterator[tuple[str, str]]:
    if isinstance(node, dict):
        for key, value in node.items():
            yield from _strings(value, f"{where}.{key}")
    elif isinstance(node, list):
        for i, value in enumerate(node):
            yield from _strings(value, f"{where}[{i}]")
    elif isinstance(node, str):
        yield where, node


def _untokened_build_paths(plan: dict, project: Path) -> list[tuple[str, str]]:
    """Every plan string naming a path under the build root by any root other
    than `${BUILD_ROOT}`: the project token, the SDK token (a project inside
    the SDK), or an absolute path. A plain `build/...` value is the
    plan-relative form of `buildDir`, `cwd`, artefact and output paths."""
    roots = ["${PROJECT_ROOT}", project.resolve().as_posix(), str(project.resolve())]
    if project.resolve().is_relative_to(REPO):
        rel = project.resolve().relative_to(REPO).as_posix()
        roots.append("${SDK_ROOT}/" + rel)
    bad = re.compile("|".join(
        re.escape(r) + r"[/\\]" + re.escape(plan["buildRoot"]) + r"(?=[/\\;:,\"'>\s]|$)"
        for r in roots))
    return [(w, s) for w, s in _strings(plan) if bad.search(s)]


def _assert_build_root_tokened(plan: dict, project: Path) -> None:
    assert _untokened_build_paths(plan, project) == []
    assert any("${BUILD_ROOT}/" in s for _, s in _strings(plan["slices"]))
    # Every generated file a command names is one the plan carries.
    carried = {a["path"] for a in plan["sharedArtefacts"]}
    for slice_ in plan["slices"]:
        carried |= {a["path"] for a in slice_["configArtefacts"]}
    for _, value in _strings([s["command"] for s in plan["slices"]]):
        for rel in re.findall(r"\$\{BUILD_ROOT\}/([^;>]+)", value):
            if not rel.endswith("/output"):
                assert f"{plan['buildRoot']}/{rel}" in carried, value


def test_scan_finds_each_untokened_form(tmp_path: Path) -> None:
    """The scan below is not vacuous."""
    base = tmp_path.resolve().as_posix()
    plan = {"buildRoot": "build", "a": ["-DX=${PROJECT_ROOT}/build/alp.conf"],
            "b": {"c": f"{base}/build"}, "d": "${PROJECT_ROOT}/build-tools",
            "e": "${BUILD_ROOT}/alp.conf", "f": "build/m33_sm-zephyr"}
    assert [w for w, _ in _untokened_build_paths(plan, tmp_path)] == [".a[0]", ".b.c"]


def test_sysbuild_project() -> None:
    board = REPO / SYSBUILD
    plan = _emit(board)
    args = [a for s in plan["slices"] if s["command"] for a in s["command"]["args"]]

    assert "--sysbuild" in args
    assert any(a.endswith(";${BUILD_ROOT}/alp_sysbuild.conf") for a in args)
    assert "-Diot-fleet-ota_EXTRA_CONF_FILE=${BUILD_ROOT}/m55_hp-zephyr/alp.conf" in args
    _assert_build_root_tokened(plan, board.parent)


def test_multicore_project() -> None:
    board = REPO / MULTICORE
    plan = _emit(board)
    confs = [a for s in plan["slices"] if s["command"]
             for a in s["command"]["args"] if a.startswith("-DEXTRA_CONF_FILE=")]

    assert sorted(confs) == [
        "-DEXTRA_CONF_FILE=${BUILD_ROOT}/m55_he-zephyr/alp.conf",
        "-DEXTRA_CONF_FILE=${BUILD_ROOT}/m55_hp-zephyr/alp.conf",
    ]
    _assert_build_root_tokened(plan, board.parent)


def test_project_with_an_app_inside_the_sdk(tmp_path: Path) -> None:
    """The app is the SDK's, its generated files are still the project's."""
    board = _write(tmp_path, SDK_APP)
    plan = _emit(board)
    (slice_,) = plan["slices"]

    assert slice_["appDir"].startswith("${SDK_ROOT}/")
    _assert_build_root_tokened(plan, tmp_path)


def test_baremetal_project(tmp_path: Path) -> None:
    board = _write(tmp_path, BAREMETAL)
    _assert_build_root_tokened(_emit(board), tmp_path)


@pytest.mark.parametrize("spelling", ["absolute", "dotted", "nested"])
def test_build_root_spelling_never_reaches_the_plan(tmp_path: Path, spelling: str) -> None:
    """tan refuses the token with an absolute or `..` buildRoot."""
    board = _write(tmp_path, SDK_APP)
    root = tmp_path.resolve()
    given, want = {
        "absolute": (root / "build", "build"),
        "dotted": (Path("..") / root.name / "build", "build"),
        "nested": (Path("out/x/../build"), "out/build"),
    }[spelling]
    plan = _emit(board, given)

    assert plan["buildRoot"] == want
    assert plan["slices"][0]["buildDir"] == f"{want}/m33_sm-zephyr"
    _assert_build_root_tokened(plan, tmp_path)


def test_build_root_outside_the_project_uses_no_token() -> None:
    """Under the SDK but not the project there is no relative `buildRoot`, so
    `${BUILD_ROOT}` has no value: the plan must not use it."""
    board = REPO / MULTICORE
    assert project_build_root(REPO / "build", board.parent) is None

    plan = _emit(board, REPO / "build")

    assert not any("${BUILD_ROOT}" in s for _, s in _strings(plan))
    args = [a for s in plan["slices"] if s["command"] for a in s["command"]["args"]]
    assert "-DEXTRA_CONF_FILE=${SDK_ROOT}/build/m55_hp-zephyr/alp.conf" in args


@pytest.mark.parametrize("given", ["../out", "build/../../out"])
def test_relative_build_root_outside_project_and_sdk_is_refused(
        tmp_path: Path, given: str) -> None:
    """It used to emit `command: null` for every slice and exit 0."""
    project = tmp_path / "project"
    project.mkdir()
    board = _write(project, SDK_APP)
    with pytest.raises(OrchestratorError, match="outside both"):
        _emit(board, Path(given))


def test_relative_build_root_under_the_sdk_is_still_accepted() -> None:
    plan = _emit(REPO / MULTICORE, Path("../../../build"))
    args = [a for s in plan["slices"] if s["command"] for a in s["command"]["args"]]

    assert "-DEXTRA_CONF_FILE=${SDK_ROOT}/build/m55_hp-zephyr/alp.conf" in args
    assert not any("${BUILD_ROOT}" in s for _, s in _strings(plan))


def test_signing_key_under_the_build_root_stays_a_project_path(tmp_path: Path) -> None:
    """The user's key is a source: it does not move with the build root, so
    `${BUILD_ROOT}` would name a file that is not there. tan refuses this plan
    when it builds elsewhere (`build.plan-mixed-build-root`)."""
    board = _write(tmp_path, SIGNED)
    key = tmp_path / "build" / "keys" / "k.pem"
    key.parent.mkdir(parents=True)
    key.write_text("pem", encoding="utf-8")
    plan = _emit(board)

    untokened = [s for _, s in _untokened_build_paths(plan, tmp_path)]
    assert untokened == ['-DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE='
                         '"${PROJECT_ROOT}/build/keys/k.pem"']


def test_board_yaml_does_not_depend_on_the_emitters_cwd(
        tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    board = _write(tmp_path, SDK_APP)
    plans = [_emit(board)]
    monkeypatch.chdir(tmp_path)
    plans.append(_emit(Path("board.yaml")))
    monkeypatch.chdir(tmp_path / "src")
    plans.append(_emit(Path("../board.yaml")))

    assert [p["boardYaml"] for p in plans] == ["${PROJECT_ROOT}/board.yaml"] * 3


def test_board_yaml_keeps_the_input_file_name(tmp_path: Path) -> None:
    board = _write(tmp_path, SDK_APP)
    other = board.rename(tmp_path / "board-v2n.yaml")
    assert _emit(other)["boardYaml"] == "${PROJECT_ROOT}/board-v2n.yaml"
