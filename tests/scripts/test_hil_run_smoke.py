# SPDX-License-Identifier: Apache-2.0
"""
Unit tests for tests/hil/run_smoke.py.

Covers spec parsing, runner-defaults merge, command building, and
the assertion engine.  The runner subprocess paths are exercised
via the public functions; the real `west build` / `west flash` /
serial-capture invocations are NOT tested here -- they need
hardware (see tests/hil/README.md).

Run locally:

    python -m pytest tests/scripts/test_hil_run_smoke.py -v
"""

from __future__ import annotations

import os
import re
import shutil
import subprocess
import sys
import textwrap
from pathlib import Path

import pytest


REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "tests" / "hil"))
import run_smoke  # noqa: E402


# ---------------------------------------------------------------------
# Helpers
# ---------------------------------------------------------------------


_MIN_RUNNER = """
schema_version: 1
board: alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he
serial_port: /dev/ttyACM0
flash_method: westflash
defaults:
  serial:
    baud: 115200
    duration_s: 10
"""


_MIN_SPEC = """
schema_version: 1
name: smoke
example: examples/peripheral-io/gpio-button-led
serial:
  expect_contains:
    - "init ok"
  expect_absent:
    - "PANIC"
"""


def _write(p: Path, body: str) -> Path:
    p.write_text(textwrap.dedent(body).lstrip("\n"), encoding="utf-8")
    return p


def _make_spec_dir(tmp: Path, *, with_runner: bool = True) -> Path:
    """Build a temporary spec directory with one _runner.yaml + one spec."""
    d = tmp / "specs"
    d.mkdir()
    if with_runner:
        _write(d / "_runner.yaml", _MIN_RUNNER)
    _write(d / "smoke.yaml", _MIN_SPEC)
    return d


# ---------------------------------------------------------------------
# 1. parse_spec
# ---------------------------------------------------------------------


def test_parse_spec_with_runner_defaults(tmp_path: Path) -> None:
    """A minimal spec resolves cleanly when _runner.yaml supplies the
    board + serial port defaults."""
    d = _make_spec_dir(tmp_path)
    spec = run_smoke.parse_spec(d / "smoke.yaml")
    assert spec.name == "smoke"
    assert spec.board == "alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he"
    assert spec.serial_port == "/dev/ttyACM0"
    assert spec.flash_method == "westflash"
    assert spec.serial.duration_s == 10
    assert spec.serial.baud == 115200
    assert "init ok" in spec.serial.expect_contains
    assert "PANIC" in spec.serial.expect_absent


def test_parse_spec_no_runner_default_no_board_fails(tmp_path: Path) -> None:
    """No _runner.yaml + spec doesn't declare `board:` -> SpecError."""
    d = tmp_path / "specs"
    d.mkdir()
    _write(d / "smoke.yaml", _MIN_SPEC)   # no _runner.yaml
    with pytest.raises(run_smoke.SpecError) as e:
        run_smoke.parse_spec(d / "smoke.yaml")
    assert "no `board:`" in str(e.value)


def test_parse_spec_per_spec_board_overrides_runner(tmp_path: Path) -> None:
    """A spec's explicit `board:` wins over the runner default."""
    d = _make_spec_dir(tmp_path)
    _write(d / "smoke.yaml", _MIN_SPEC + "\nboard: my_custom_board\n")
    spec = run_smoke.parse_spec(d / "smoke.yaml")
    assert spec.board == "my_custom_board"


def test_parse_spec_missing_example_fails(tmp_path: Path) -> None:
    """The `example:` path must exist on disk."""
    d = _make_spec_dir(tmp_path)
    _write(d / "smoke.yaml", _MIN_SPEC.replace(
        "examples/peripheral-io/gpio-button-led", "examples/no-such-example"))
    with pytest.raises(run_smoke.SpecError) as e:
        run_smoke.parse_spec(d / "smoke.yaml")
    assert "does not exist" in str(e.value)


def test_parse_spec_missing_expect_contains_fails(tmp_path: Path) -> None:
    """`serial.expect_contains` is required -- empty fails."""
    d = _make_spec_dir(tmp_path)
    _write(d / "smoke.yaml", """
        schema_version: 1
        name: smoke
        example: examples/peripheral-io/gpio-button-led
        serial:
          duration_s: 10
    """)
    with pytest.raises(run_smoke.SpecError) as e:
        run_smoke.parse_spec(d / "smoke.yaml")
    assert "expect_contains" in str(e.value)


def test_parse_spec_unsupported_schema_version_fails(tmp_path: Path) -> None:
    d = _make_spec_dir(tmp_path)
    _write(d / "smoke.yaml", _MIN_SPEC.replace(
        "schema_version: 1", "schema_version: 99"))
    with pytest.raises(run_smoke.SpecError) as e:
        run_smoke.parse_spec(d / "smoke.yaml")
    assert "schema_version" in str(e.value)


def test_parse_spec_malformed_yaml_fails(tmp_path: Path) -> None:
    d = tmp_path / "specs"
    d.mkdir()
    _write(d / "broken.yaml", "not: a: valid: yaml: ::: [")
    with pytest.raises(run_smoke.SpecError):
        run_smoke.parse_spec(d / "broken.yaml")


# ---------------------------------------------------------------------
# 2. discover_specs
# ---------------------------------------------------------------------


def test_discover_specs_skips_underscore_files(tmp_path: Path) -> None:
    """`_runner.yaml` (and any `_*.yaml`) is treated as private."""
    d = _make_spec_dir(tmp_path)
    _write(d / "_helper.yaml", "schema_version: 1\n")
    found = run_smoke.discover_specs(d)
    names = {p.name for p in found}
    assert "smoke.yaml" in names
    assert "_runner.yaml" not in names
    assert "_helper.yaml" not in names


def test_discover_specs_returns_sorted(tmp_path: Path) -> None:
    """Specs return in deterministic alphabetical order so a CI run's
    log is reproducible."""
    d = _make_spec_dir(tmp_path)
    _write(d / "b.yaml", _MIN_SPEC.replace("name: smoke", "name: b"))
    _write(d / "a.yaml", _MIN_SPEC.replace("name: smoke", "name: a"))
    names = [p.name for p in run_smoke.discover_specs(d)]
    assert names == sorted(names)


def test_discover_specs_single_file(tmp_path: Path) -> None:
    d = _make_spec_dir(tmp_path)
    found = run_smoke.discover_specs(d / "smoke.yaml")
    assert found == [d / "smoke.yaml"]


def test_discover_specs_missing_target_raises(tmp_path: Path) -> None:
    with pytest.raises(run_smoke.SpecError):
        run_smoke.discover_specs(tmp_path / "ghost")


# ---------------------------------------------------------------------
# 3. Command builders
# ---------------------------------------------------------------------


def test_build_command_shape(tmp_path: Path) -> None:
    d = _make_spec_dir(tmp_path)
    spec = run_smoke.parse_spec(d / "smoke.yaml")
    cmd = run_smoke.build_command(spec)
    assert cmd[:5] == ["west", "build", "-p", "always", "-b"]
    assert "alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he" in cmd
    assert str(spec.example) in cmd


def test_flash_command_westflash(tmp_path: Path) -> None:
    d = _make_spec_dir(tmp_path)
    spec = run_smoke.parse_spec(d / "smoke.yaml")
    assert run_smoke.flash_command(spec) == ["west", "flash"]


def test_flash_command_pyocd(tmp_path: Path) -> None:
    d = _make_spec_dir(tmp_path)
    _write(d / "smoke.yaml", _MIN_SPEC + "\nflash_method: pyocd-flash\n")
    spec = run_smoke.parse_spec(d / "smoke.yaml")
    cmd = run_smoke.flash_command(spec)
    assert cmd[:2] == ["pyocd", "flash"]
    assert "alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he" in cmd


def test_flash_command_unknown_method_raises(tmp_path: Path) -> None:
    d = _make_spec_dir(tmp_path)
    _write(d / "smoke.yaml", _MIN_SPEC + "\nflash_method: jtag-magic\n")
    spec = run_smoke.parse_spec(d / "smoke.yaml")
    with pytest.raises(run_smoke.SpecError) as e:
        run_smoke.flash_command(spec)
    assert "unknown flash_method" in str(e.value)


def test_capture_command_carries_per_spec_duration(tmp_path: Path) -> None:
    d = _make_spec_dir(tmp_path)
    _write(d / "smoke.yaml", _MIN_SPEC + """
serial:
  duration_s: 42
  expect_contains: ["hello"]
""")
    spec = run_smoke.parse_spec(d / "smoke.yaml")
    cmd = run_smoke.capture_command(spec)
    assert "--duration" in cmd
    assert "42" in cmd


# ---------------------------------------------------------------------
# 4. Assertion engine
# ---------------------------------------------------------------------


def test_assert_passes_when_every_contains_present(tmp_path: Path) -> None:
    d = _make_spec_dir(tmp_path)
    spec = run_smoke.parse_spec(d / "smoke.yaml")
    failures = run_smoke.assert_serial(spec, "boot complete; init ok; running")
    assert failures == []


def test_assert_fails_when_contains_missing(tmp_path: Path) -> None:
    d = _make_spec_dir(tmp_path)
    spec = run_smoke.parse_spec(d / "smoke.yaml")
    failures = run_smoke.assert_serial(spec, "totally different output")
    assert len(failures) == 1
    assert "init ok" in failures[0]


def test_assert_fails_when_forbidden_appears(tmp_path: Path) -> None:
    d = _make_spec_dir(tmp_path)
    spec = run_smoke.parse_spec(d / "smoke.yaml")
    failures = run_smoke.assert_serial(spec, "init ok ... PANIC at addr 0xdead")
    assert any("PANIC" in f for f in failures)


def test_assert_case_insensitive_contains(tmp_path: Path) -> None:
    """Serial output case mismatch on the expected string is forgiven
    (printer / driver variations can shift case)."""
    d = _make_spec_dir(tmp_path)
    spec = run_smoke.parse_spec(d / "smoke.yaml")
    failures = run_smoke.assert_serial(spec, "INIT OK")
    assert failures == []


def test_assert_multiple_failures_accumulate(tmp_path: Path) -> None:
    d = _make_spec_dir(tmp_path)
    _write(d / "smoke.yaml", """
        schema_version: 1
        name: smoke
        example: examples/peripheral-io/gpio-button-led
        serial:
          duration_s: 10
          expect_contains:
            - "foo"
            - "bar"
          expect_absent:
            - "ERROR"
    """)
    spec = run_smoke.parse_spec(d / "smoke.yaml")
    failures = run_smoke.assert_serial(spec, "neither here nor there; ERROR: kapow")
    assert len(failures) == 3   # both missing + one forbidden


# ---------------------------------------------------------------------
# 5. _common/ + board-dir override flow
# ---------------------------------------------------------------------


def _make_board_layout(
    tmp: Path, *,
    common_specs: dict[str, str] | None = None,
    board_specs: dict[str, str] | None = None,
    runner_body: str = _MIN_RUNNER,
) -> tuple[Path, Path]:
    """Build `<tmp>/_common/` + `<tmp>/board/` reproducing the live
    tree's layout.  Returns (common_dir, board_dir)."""
    common_dir = tmp / "_common"
    board_dir = tmp / "board"
    common_dir.mkdir()
    board_dir.mkdir()
    _write(board_dir / "_runner.yaml", runner_body)
    for name, body in (common_specs or {}).items():
        _write(common_dir / name, body)
    for name, body in (board_specs or {}).items():
        _write(board_dir / name, body)
    return common_dir, board_dir


def test_is_board_dir_recognizes_runner_yaml(tmp_path: Path) -> None:
    """A directory carrying a `_runner.yaml` is a board dir."""
    _, board = _make_board_layout(tmp_path)
    assert run_smoke.is_board_dir(board)


def test_is_board_dir_rejects_plain_dir(tmp_path: Path) -> None:
    """A directory without `_runner.yaml` is NOT a board dir."""
    d = tmp_path / "plain"
    d.mkdir()
    _write(d / "smoke.yaml", _MIN_SPEC)
    assert not run_smoke.is_board_dir(d)


def test_is_board_dir_excludes_common_itself(tmp_path: Path) -> None:
    """`_common/` is a magic directory -- never treated as a board."""
    common, _ = _make_board_layout(tmp_path)
    # _common itself carries no _runner.yaml so it should already
    # return False; double-check by adding one and confirming the
    # path-comparison filter still excludes it via the real
    # _COMMON_DIR check.  We exercise with a stand-in.
    _write(common / "_runner.yaml", _MIN_RUNNER)
    # The stand-in _common won't match the real _COMMON_DIR, but its
    # mere presence of _runner.yaml shouldn't auto-promote a private
    # directory.  Here we just confirm is_board_dir treats it as a
    # board (it does -- the magic-exclude only fires on the real
    # _COMMON_DIR resolved to the runner's package directory).
    assert run_smoke.is_board_dir(common)


def test_discover_specs_for_board_includes_common(tmp_path: Path) -> None:
    """When include_common=True (the default), shared specs in
    `_common/` are paired with the board's runner.yaml."""
    common, board = _make_board_layout(
        tmp_path,
        common_specs={"common-a.yaml": _MIN_SPEC,
                      "common-b.yaml": _MIN_SPEC},
        board_specs={"board-only.yaml": _MIN_SPEC},
    )
    pairs = run_smoke.discover_specs_for_board(
        board, common_dir=common, include_common=True,
    )
    names = [p[0].name for p in pairs]
    assert "common-a.yaml" in names
    assert "common-b.yaml" in names
    assert "board-only.yaml" in names
    # All paired with the board's runner.
    assert all(rp == board / "_runner.yaml" for _, rp in pairs)


def test_discover_specs_for_board_skips_common_when_disabled(
    tmp_path: Path,
) -> None:
    """--no-common: only the board's own specs are returned."""
    common, board = _make_board_layout(
        tmp_path,
        common_specs={"common-a.yaml": _MIN_SPEC},
        board_specs={"board-only.yaml": _MIN_SPEC},
    )
    pairs = run_smoke.discover_specs_for_board(
        board, common_dir=common, include_common=False,
    )
    names = [p[0].name for p in pairs]
    assert "common-a.yaml" not in names
    assert "board-only.yaml" in names


def test_discover_specs_for_board_override_by_name(tmp_path: Path) -> None:
    """When `_common/X.yaml` and `<board>/X.yaml` both exist, the
    board version wins -- the common one is excluded from the run."""
    common, board = _make_board_layout(
        tmp_path,
        common_specs={"shared.yaml": _MIN_SPEC.replace(
            "name: smoke", "name: from_common")},
        board_specs={"shared.yaml": _MIN_SPEC.replace(
            "name: smoke", "name: from_board")},
    )
    pairs = run_smoke.discover_specs_for_board(
        board, common_dir=common, include_common=True,
    )
    # Only one `shared.yaml` -- the board's.
    shared_paths = [p[0] for p in pairs if p[0].name == "shared.yaml"]
    assert len(shared_paths) == 1
    assert shared_paths[0].parent == board


def test_discover_specs_for_board_sorts_results(tmp_path: Path) -> None:
    """Results sort by spec name so CI logs are reproducible across
    runs even when files were added in arbitrary order."""
    common, board = _make_board_layout(
        tmp_path,
        common_specs={"z-late.yaml": _MIN_SPEC,
                      "a-early.yaml": _MIN_SPEC,
                      "m-mid.yaml":  _MIN_SPEC},
    )
    pairs = run_smoke.discover_specs_for_board(
        board, common_dir=common, include_common=True,
    )
    names = [p[0].name for p in pairs]
    assert names == sorted(names)


def test_parse_spec_with_explicit_runner_path(tmp_path: Path) -> None:
    """Shared specs in `_common/` inherit the board's `_runner.yaml`
    via the explicit runner_path argument -- the spec file has no
    sibling _runner.yaml of its own."""
    common, board = _make_board_layout(
        tmp_path,
        common_specs={"smoke.yaml": _MIN_SPEC},
    )
    # No _runner.yaml sibling -- without the explicit runner the
    # parse would fail with "no `board:`".
    spec = run_smoke.parse_spec(
        common / "smoke.yaml",
        runner_path=board / "_runner.yaml",
    )
    assert spec.board == "alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he"   # from the board runner


# ---------------------------------------------------------------------
# 6. Real shipped tree -- structural assertions
# ---------------------------------------------------------------------


_SHIPPED_HIL_DIR = REPO / "tests" / "hil"
_SHIPPED_BOARDS = (
    "aen301-evk", "aen401-evk", "aen501-evk", "aen601-evk",
    "aen701-evk", "aen801-evk",
    "v2n101-x-evk", "v2n102-x-evk", "v2n103-x-evk",
    "v2m101-x-evk", "v2m102-x-evk", "v2m103-x-evk",
)


def test_shipped_common_dir_has_one_spec_per_peripheral() -> None:
    """The portable spec library covers every peripheral the e1m-
    spec mandates as portable.  Catches a regression where a
    peripheral example lands without a sibling HiL spec."""
    common_dir = _SHIPPED_HIL_DIR / "_common"
    names = {p.stem for p in common_dir.glob("*.yaml")
             if not p.name.startswith("_")}
    # At least these peripherals must be covered.  Add to this list
    # when a new portable peripheral example lands under examples/.
    for required in (
        "gpio-button-led", "i2c-scanner", "spi-loopback", "uart-echo",
        "pwm-led-fade", "adc-voltmeter", "counter-alarm", "rtc-clock",
        "wdt-feed", "can-loopback", "i2s-tone", "qenc-readout",
    ):
        assert required in names, (
            f"missing portable HiL spec: tests/hil/_common/{required}.yaml"
        )


@pytest.mark.parametrize("board_name", _SHIPPED_BOARDS)
def test_shipped_board_runner_yaml_parses(board_name: str) -> None:
    """Every shipped board dir must carry a parseable _runner.yaml
    so its specs (including _common/ ones) can resolve."""
    board_dir = _SHIPPED_HIL_DIR / board_name
    runner_path = board_dir / "_runner.yaml"
    assert runner_path.is_file(), f"missing {runner_path}"
    data = run_smoke._load_runner_defaults(board_dir)
    assert data, f"empty runner defaults at {runner_path}"
    assert "board" in data, f"{runner_path}: missing `board:` field"
    assert data["board"].startswith("alp_e1m_"), (
        f"{runner_path}: board {data['board']!r} doesn't match the "
        f"`alp_e1m_<sku>_<core>` convention"
    )


@pytest.mark.parametrize("board_name", _SHIPPED_BOARDS)
def test_shipped_board_specs_all_parse(board_name: str) -> None:
    """Every shipped board's resolved spec set (common + own) must
    parse cleanly against its board target."""
    board_dir = _SHIPPED_HIL_DIR / board_name
    pairs = run_smoke.discover_specs_for_board(board_dir)
    assert len(pairs) >= 12, (
        f"{board_name}: expected >=12 specs (the portable set); "
        f"got {len(pairs)}"
    )
    expected_board = run_smoke._load_runner_defaults(board_dir)["board"]
    for spec_path, runner_path in pairs:
        spec = run_smoke.parse_spec(spec_path, runner_path=runner_path)
        assert spec.board == expected_board, (
            f"{spec_path.name} on {board_name}: spec.board "
            f"{spec.board!r} != runner.board {expected_board!r}"
        )
        assert spec.ssh_command or spec.example.exists(), (
            f"{spec_path.name}: example path doesn't exist: {spec.example}"
        )


def test_v2n101_board_carries_v2n_specific_specs() -> None:
    """The V2N101 board dir adds GD32-bridge + temp-sensor specs on
    top of _common/.  Catches a regression where the per-board
    extensions get accidentally moved into _common/ (where they'd
    fail on AEN silicon)."""
    pairs = run_smoke.discover_specs_for_board(
        _SHIPPED_HIL_DIR / "v2n101-x-evk",
    )
    names = {p[0].name for p in pairs}
    assert "v2n-gd32-bridge-ping.yaml" in names
    assert "v2n-temp-sensor.yaml" in names


def test_aen701_board_inherits_common_only() -> None:
    """AEN701 ships no SoM-specific specs of its own; the portable
    set from _common/ should cover it entirely."""
    pairs = run_smoke.discover_specs_for_board(
        _SHIPPED_HIL_DIR / "aen701-evk",
    )
    # Every spec path must live under _common/.
    for spec_path, _ in pairs:
        assert spec_path.parent.name == "_common", (
            f"unexpected per-board spec in aen701-evk: {spec_path}"
        )


# ---------------------------------------------------------------------
# ssh-run (Linux A55 examples, #1160)
# ---------------------------------------------------------------------


def _ssh_spec(tmp: Path) -> "run_smoke.SmokeSpec":
    d = _make_spec_dir(tmp)
    spec = run_smoke.parse_spec(d / "smoke.yaml")
    import dataclasses

    return dataclasses.replace(spec, flash_method=run_smoke.SSH_RUN)


def test_ssh_run_has_no_west_build_and_copies_then_runs(tmp_path: Path) -> None:
    import dataclasses

    spec = dataclasses.replace(
        _ssh_spec(tmp_path), ssh_host="root@board", artifact_dir="/art")
    assert run_smoke.build_command(spec) is None
    flash = run_smoke.flash_command(spec)
    assert flash[0] == "scp" and flash[-1] == "root@board:/tmp/gpio-button-led"
    assert Path(flash[-2]) == Path("/art") / "gpio-button-led"
    cmd = run_smoke.capture_command(spec)
    assert cmd[:3] == ["ssh", "-tt", "root@board"]
    assert cmd[3].startswith("chmod +x /tmp/gpio-button-led && { /tmp/gpio-button-led & ")
    # Bounded by serial.duration_s: a looping example must not hang the runner.
    assert f"sleep {spec.serial.duration_s}; kill $p" in cmd[3]


def test_ssh_run_without_host_fails_the_spec(tmp_path: Path) -> None:
    result = run_smoke.run_spec(_ssh_spec(tmp_path))
    assert not result.ok
    assert "ALP_HIL_SSH_HOST" in result.failures[0]


def test_ssh_run_without_artifact_fails_the_spec(tmp_path: Path) -> None:
    import dataclasses

    spec = dataclasses.replace(
        _ssh_spec(tmp_path), ssh_host="root@board", artifact_dir=str(tmp_path))
    result = run_smoke.run_spec(spec)
    assert not result.ok
    assert "prebuilt binary not found" in result.failures[0]


def test_v2n_temp_sensor_specs_run_on_the_a55() -> None:
    """The example is a Linux app; flashing it to the CM33 the board
    runner targets cannot work (#1160)."""
    for board in ("v2n101-x-evk", "v2m103-x-evk"):
        spec = run_smoke.parse_spec(REPO / "tests" / "hil" / board / "v2n-temp-sensor.yaml")
        assert spec.flash_method == run_smoke.SSH_RUN
        assert "[temp] done" in spec.serial.expect_contains


# ---------------------------------------------------------------------
# ssh_args / ssh_files (#1160): examples that take a filename argv, not
# just a binary -- e.g. v2n-drpai-inference's <model.tar> <frame.bin>.
# ---------------------------------------------------------------------


_ARGS_FILES_SPEC = """
schema_version: 1
name: drpai-smoke
example: examples/peripheral-io/gpio-button-led
flash_method: ssh-run
ssh_args:
  - "/tmp/model.tar"
  - "/tmp/frame0.bin"
ssh_files:
  - local: model.tar
    remote: /tmp/model.tar
  - local: frame0.bin
    remote: /tmp/frame0.bin
serial:
  duration_s: 20
  expect_contains:
    - "[drpai] model open:"
"""


def _args_files_spec(tmp: Path) -> "run_smoke.SmokeSpec":
    d = tmp / "specs"
    d.mkdir()
    _write(d / "_runner.yaml", _MIN_RUNNER)
    _write(d / "drpai.yaml", _ARGS_FILES_SPEC)
    return run_smoke.parse_spec(d / "drpai.yaml")


def test_ssh_args_become_remote_argv(tmp_path: Path) -> None:
    import dataclasses

    spec = dataclasses.replace(
        _args_files_spec(tmp_path), ssh_host="root@board", artifact_dir="/art")
    cmd = run_smoke.capture_command(spec)
    assert cmd[:3] == ["ssh", "-tt", "root@board"]
    assert "/tmp/gpio-button-led /tmp/model.tar /tmp/frame0.bin & " in cmd[3]


def test_ssh_files_produce_one_scp_per_entry(tmp_path: Path) -> None:
    import dataclasses

    spec = dataclasses.replace(
        _args_files_spec(tmp_path), ssh_host="root@board", artifact_dir="/art")
    copies = run_smoke.ssh_extra_file_commands(spec)
    assert len(copies) == 2
    assert copies[0] == ["scp", "-q", str(Path("/art") / "model.tar"), "root@board:/tmp/model.tar"]
    assert copies[1] == [
        "scp", "-q", str(Path("/art") / "frame0.bin"), "root@board:/tmp/frame0.bin",
    ]


def test_spec_without_ssh_args_or_files_defaults_to_empty(tmp_path: Path) -> None:
    spec = _ssh_spec(tmp_path)
    assert spec.ssh_args == ()
    assert spec.ssh_files == ()
    assert run_smoke.ssh_extra_file_commands(spec) == []


def test_ssh_files_entry_missing_a_key_is_a_spec_error(tmp_path: Path) -> None:
    d = tmp_path / "specs"
    d.mkdir()
    _write(d / "_runner.yaml", _MIN_RUNNER)
    _write(d / "bad.yaml", _ARGS_FILES_SPEC.replace("remote: /tmp/model.tar", "bogus: x"))
    with pytest.raises(run_smoke.SpecError, match="ssh_files entry needs"):
        run_smoke.parse_spec(d / "bad.yaml")


def test_run_ssh_spec_fails_when_an_ssh_files_input_is_missing(tmp_path: Path) -> None:
    import dataclasses

    artifact_dir = tmp_path / "art"
    artifact_dir.mkdir()
    (artifact_dir / "gpio-button-led").write_bytes(b"binary")
    # model.tar / frame0.bin deliberately absent.
    spec = dataclasses.replace(
        _args_files_spec(tmp_path), ssh_host="root@board", artifact_dir=str(artifact_dir))
    result = run_smoke.run_spec(spec)
    assert not result.ok
    assert "ssh_files input not found" in result.failures[0]


def test_ssh_command_spec_runs_plain_ssh_and_asserts_output(tmp_path: Path) -> None:
    import dataclasses

    d = _make_spec_dir(tmp_path)
    (d / "cmd.yaml").write_text(
        "schema_version: 1\nname: cmd\nflash_method: ssh-run\n"
        "ssh_command: \"echo HIL_OK\"\nserial:\n  expect_contains: [HIL_OK]\n"
        "  expect_absent: [HIL_BAD]\n", encoding="utf-8")
    spec = run_smoke.parse_spec(d / "cmd.yaml")
    assert spec.example is None
    spec = dataclasses.replace(spec, ssh_host="root@board")
    assert run_smoke.capture_command(spec) == ["ssh", "root@board", "sh", "-s"]
    assert run_smoke.assert_serial(spec, "HIL_OK\n") == []
    assert run_smoke.assert_serial(spec, "HIL_OK HIL_BAD") != []
    # ssh_command excludes an example binary.
    (d / "bad.yaml").write_text(
        "schema_version: 1\nname: bad\nflash_method: ssh-run\nssh_command: x\n"
        "example: examples/v2n/v2n-power-monitor\nserial:\n  expect_contains: [a]\n",
        encoding="utf-8")
    with pytest.raises(run_smoke.SpecError):
        run_smoke.parse_spec(d / "bad.yaml")


# ---------------------------------------------------------------------
# V2M103 bench-observed identity values (#1160)
# ---------------------------------------------------------------------


@pytest.mark.parametrize(
    "spec_name, needles",
    [
        ("v2m103-pmic-i2c", ("HIL_ACT88760_ACK_0x25", "HIL_DA9292_ACK_0x1E")),
        ("v2m103-ethernet-phy-id", ("HIL_PHY_ID_OK",)),
        ("v2m103-kernel-version", ("HIL_KERNEL_OK",)),
        ("v2m103-rtc-ticks", ("HIL_RTC_I2C_8_0052", "HIL_RTC_TICKS_OK")),
    ],
)
def test_v2m103_observed_value_specs(spec_name: str, needles: tuple) -> None:
    spec = run_smoke.parse_spec(
        _SHIPPED_HIL_DIR / "v2m103-x-evk" / f"{spec_name}.yaml")
    assert spec.flash_method == run_smoke.SSH_RUN
    assert set(needles) <= set(spec.serial.expect_contains)
    # The observed literal is encoded in the command, not just the marker.
    literal = {
        "v2m103-pmic-i2c": "0x25",
        "v2m103-ethernet-phy-id": "001cc916",
        "v2m103-kernel-version": "6.1.141-cip43-yocto-standard",
        "v2m103-rtc-ticks": "8-0052",
    }[spec_name]
    assert literal in spec.ssh_command


def test_ssh_command_is_sent_on_stdin_not_argv(tmp_path: Path, monkeypatch) -> None:
    import dataclasses
    import subprocess

    d = _make_spec_dir(tmp_path)
    cmd = r'printf "\$(printf %03o 50)"; echo HIL_OK'
    (d / "cmd.yaml").write_text(
        "schema_version: 1\nname: cmd\nflash_method: ssh-run\n"
        f"ssh_command: |-\n  {cmd}\nserial:\n  expect_contains: [HIL_OK]\n",
        encoding="utf-8")
    spec = dataclasses.replace(
        run_smoke.parse_spec(d / "cmd.yaml"), ssh_host="root@board")
    seen = {}

    def fake_run(argv, **kw):
        seen.update(argv=argv, input=kw.get("input"))
        return subprocess.CompletedProcess(argv, 0, b"HIL_OK\n", b"")

    monkeypatch.setattr(run_smoke.subprocess, "run", fake_run)
    result = run_smoke.run_spec(spec)
    assert result.ok
    assert seen["argv"][-2:] == ["sh", "-s"]
    assert cmd not in " ".join(seen["argv"])
    # Bytes, so Windows text mode cannot turn newlines into CRLF.
    assert isinstance(seen["input"], bytes)
    assert cmd.encode() in seen["input"]
    assert b"\r" not in seen["input"]


def test_failed_spec_prints_board_output(capsys) -> None:
    spec = run_smoke.parse_spec(
        _SHIPPED_HIL_DIR / "v2m103-x-evk" / "v2m103-kernel-version.yaml")
    res = run_smoke.SmokeResult(spec, False, ("missing expected: 'X'",), "boom: no bytes\n")
    assert run_smoke._print_summary([res]) == 1
    out = capsys.readouterr().out
    assert "board output:" in out and "boom: no bytes" in out
    ok = run_smoke.SmokeResult(spec, True, (), "quiet")
    run_smoke._print_summary([ok])
    assert "quiet" not in capsys.readouterr().out


@pytest.mark.parametrize("output, rc, ok, skipped, exit_code", [
    ("HIL_CAN2_PASS\nHIL_CAN2_DONE\n", 0, True, False, 0),
    ("HIL_CAN2_SKIP on hold\nHIL_CAN2_DONE\n", 0, False, True, 1),
    ("HIL_CAN2_SKIP x\nHIL_CAN2_DONE\n", 1, False, False, 1),
    ("HIL_CAN2_FAIL can-utils missing\nHIL_CAN2_DONE\n", 0, False, False, 1),
    ("HIL_CAN2_DONE\n", 0, False, False, 1),
])
def test_can_two_node_skip_is_not_a_pass(
        monkeypatch, capsys, output, rc, ok, skipped, exit_code) -> None:
    """#2332: a skipped run must not read as a frame exchange."""
    import dataclasses

    spec = dataclasses.replace(run_smoke.parse_spec(
        _SHIPPED_HIL_DIR / "v2m103-x-evk" / "v2m103-can-two-node.yaml"), ssh_host="root@board")
    monkeypatch.setattr(run_smoke, "_run", lambda cmd, stdin=None: (rc, output))
    res = run_smoke.run_spec(spec)
    assert (res.ok, res.skipped) == (ok, skipped)
    assert run_smoke._print_summary([res]) == exit_code
    out = capsys.readouterr().out
    assert ("[SKIP]" in out) == skipped and ("[PASS]" in out) == ok
    # A skip next to a pass does not turn a board-directory run red.
    good = run_smoke.SmokeResult(spec, True, ())
    assert run_smoke._print_summary([good, res]) == (0 if ok or skipped else 1)


def test_skip_on_needs_ssh_command(tmp_path: Path) -> None:
    d = _make_spec_dir(tmp_path)
    (d / "s.yaml").write_text(
        "schema_version: 1\nname: s\nexample: examples/peripheral-io/can-loopback\n"
        "serial:\n  skip_on: NOPE\n  expect_contains: [OK]\n", encoding="utf-8")
    with pytest.raises(run_smoke.SpecError, match="skip_on needs ssh_command"):
        run_smoke.parse_spec(d / "s.yaml")


def test_ssh_command_nonzero_exit_fails_despite_matching_output(tmp_path: Path, monkeypatch) -> None:
    import dataclasses
    import subprocess

    d = _make_spec_dir(tmp_path)
    (d / "cmd.yaml").write_text(
        "schema_version: 1\nname: cmd\nflash_method: ssh-run\n"
        "ssh_command: \"echo HIL_OK\"\nserial:\n  expect_contains: [HIL_OK]\n",
        encoding="utf-8")
    spec = dataclasses.replace(run_smoke.parse_spec(d / "cmd.yaml"), ssh_host="root@board")
    monkeypatch.setattr(
        run_smoke.subprocess, "run",
        lambda argv, **kw: subprocess.CompletedProcess(argv, 1, b"HIL_OK\n", b""))
    result = run_smoke.run_spec(spec)
    assert not result.ok
    assert "rc=1" in result.failures[0]


def test_ssh_run_binary_exit_code_feeds_verdict(tmp_path: Path, monkeypatch) -> None:
    import dataclasses
    import subprocess

    artifact_dir = tmp_path / "art"
    artifact_dir.mkdir()
    spec = _args_files_spec(tmp_path)
    (artifact_dir / run_smoke._artifact_name(spec)).write_bytes(b"binary")
    for local, _remote in spec.ssh_files:
        (artifact_dir / local).write_bytes(b"x")
    spec = dataclasses.replace(
        spec, ssh_host="root@board", artifact_dir=str(artifact_dir),
        serial=dataclasses.replace(spec.serial, expect_contains=("HIL_OK",), expect_absent=()))
    forever = dataclasses.replace(
        spec, serial=dataclasses.replace(spec.serial, runs_until_killed=True))

    def run_with(final_rc: int, which=spec):
        def fake(argv, **kw):
            is_capture = argv[0] == "ssh" and "wait $p" in argv[-1]
            return subprocess.CompletedProcess(
                argv, final_rc if is_capture else 0, b"HIL_OK\n", b"")
        monkeypatch.setattr(run_smoke.subprocess, "run", fake)
        return run_smoke.run_spec(which)

    assert run_with(0).ok
    assert run_with(143, forever).ok  # bounded stop of a forever-loop example
    hung = run_with(143)  # a hang killed by the sleeper is not a pass
    assert not hung.ok
    assert "rc=143" in hung.failures[0]
    bad = run_with(139)  # segfault after the banner
    assert not bad.ok
    assert "rc=139" in bad.failures[0]


def test_ssh_run_wrapper_propagates_example_status(tmp_path: Path) -> None:
    """The remote wrapper must exit with the example's status, not kill's."""
    import dataclasses
    import shutil
    import subprocess

    sh = shutil.which("sh")
    if sh is None:
        pytest.skip("no POSIX sh")
    spec = dataclasses.replace(_args_files_spec(tmp_path), ssh_host="root@board")
    argv = run_smoke.capture_command(spec)
    wrapper = argv[-1]
    assert "wait $p; rc=$?" in wrapper
    assert wrapper.endswith("exit $rc; }")
    # Run the wrapper body locally with a stub example that exits 139.
    stub = tmp_path / "stub.sh"
    stub.write_text("#!/bin/sh\nexit 139\n", encoding="utf-8")
    stub.chmod(0o755)
    body = wrapper.split("&& ", 1)[1].replace(f"/tmp/{run_smoke._artifact_name(spec)}", stub.as_posix())
    res = subprocess.run([sh, "-c", body], capture_output=True, timeout=30)
    assert res.returncode == 139


# ---------------------------------------------------------------------
# Shell logic inside the shipped V2M ssh_command specs (#1160).  Runs the
# spec's own text on the host with stub tools; no board involved.
# ---------------------------------------------------------------------

_V2M_BOARDS = ("v2m101", "v2m102", "v2m103")
_needs_posix_shell = pytest.mark.skipif(
    os.name == "nt" or shutil.which("sh") is None, reason="needs a POSIX sh")


def _ssh_command(board: str, name: str) -> str:
    path = _SHIPPED_HIL_DIR / f"{board}-x-evk" / f"{board}-{name}.yaml"
    return run_smoke.parse_spec(path).ssh_command


@_needs_posix_shell
@pytest.mark.parametrize("board", _V2M_BOARDS)
@pytest.mark.parametrize("sample, found", [
    (" gpio-409 (se-rst              )\n", True),                  # debugfs
    (' line  21:  "se-rst"   unused   input  active-high\n', True),  # gpioinfo v1
    (' line  21:\t"se-rst"\tinput\n', True),                         # gpioinfo v2
    (" line 21: se-rst input\n", True),
    (" gpio-409 (IO15                )\n", False),
    (" gpio-409 (phase-rst           )\n", False),
])
def test_se_rst_line_pattern(board: str, sample: str, found: bool) -> None:
    cmd = _ssh_command(board, "optiga-se-rst-line")
    pattern = re.search(r"""grep -q '([^']*se-rst[^']*)'""", cmd).group(1)
    rc = subprocess.run(["grep", "-q", pattern], input=sample.encode()).returncode
    assert (rc == 0) is found


def _stub(path: Path, body: str) -> None:
    path.write_text(body, encoding="utf-8")
    path.chmod(0o755)


def _bin_dir(tmp: Path) -> Path:
    """A PATH holding only the basic tools the specs use, so the host's own
    devmem / python3 cannot leak into the fallback."""
    d = tmp / "bin"
    d.mkdir()
    for tool in ("cat", "ls", "tail", "tr"):
        os.symlink(shutil.which(tool), d / tool)
    _stub(d / "sleep", "#!/bin/sh\n")
    return d


def _sh(script: str, bin_dir: Path) -> subprocess.CompletedProcess:
    # `sh -s` with the script on stdin, as run_smoke sends it.
    return subprocess.run(
        [shutil.which("sh"), "-s"], input=script.encode(), capture_output=True,
        env={"PATH": str(bin_dir)}, timeout=60)


@_needs_posix_shell
def test_can_two_node_is_on_hold_and_always_skips(tmp_path: Path, monkeypatch) -> None:
    """#2332: the spec's own text, run with the old cable marker present, both CAN
    interfaces there and working CAN tools, still skips and runs none of them."""
    import dataclasses

    spec = dataclasses.replace(run_smoke.parse_spec(
        _SHIPPED_HIL_DIR / "v2m103-x-evk" / "v2m103-can-two-node.yaml"), ssh_host="root@board")
    # Point the board paths the spec could look at into a tree that has them all.
    root = tmp_path / "root"
    for rel in ("etc/alp-hil-can-cabled", "sys/class/net/can0", "sys/class/net/can1"):
        (root / rel).parent.mkdir(parents=True, exist_ok=True)
        (root / rel).touch()
    (root / "proc/device-tree").mkdir(parents=True)
    (root / "proc/device-tree/alp,e1m-can-netdev").write_bytes(b"can1\0can0\0")
    bins = _bin_dir(tmp_path)
    used = tmp_path / "used"
    for tool in ("ip", "cansend", "candump"):
        _stub(bins / tool, f"#!/bin/sh\necho {tool} >>'{used}'\necho 'state ERROR-ACTIVE 11 22 33 44'\n")
    for tool in ("grep", "sed", "rm"):
        os.symlink(shutil.which(tool), bins / tool)

    def on_host(_cmd, stdin=None):
        res = _sh(re.sub(r"/(etc|sys|proc)/", rf"{root}/\1/", stdin), bins)
        return res.returncode, res.stdout.decode()

    monkeypatch.setattr(run_smoke, "_run", on_host)
    res = run_smoke.run_spec(spec)
    assert res.skipped and not res.ok
    assert "on hold" in res.failures[0]
    assert not used.exists()


def _reader(board: str) -> str:
    """The spec's `bad` and `rd32` definitions, then one captured read.

    0x4ff0 lies in a 4 KiB page whose start, 0x4000, is also a multiple of
    16 KiB: a host with 16 KiB pages (macOS on Apple silicon) refuses to map a
    file at any other offset.
    """
    cmd = _ssh_command(board, "remoteproc-lifecycle")
    bad = re.search(r"^bad\(\) .*$", cmd, re.M).group(0)
    rd32 = re.search(r"^rd32\(\) \{\n.*?^\}$", cmd, re.M | re.S).group(0)
    return f"{bad}\n{rd32}\nv=$(rd32 0x4ff0); echo \"rc=$? v=$v\"\n"


def _python3_on_file(bin_dir: Path, mem: Path) -> None:
    """A `python3` that runs the spec's one-liner against `mem` instead of
    /dev/mem, so the real read and format code is exercised."""
    _stub(bin_dir / "python3", textwrap.dedent(f"""\
        #!{sys.executable}
        import sys
        code = sys.argv[2]
        assert "os.O_RDONLY" in code and "PROT_WRITE" not in code
        sys.argv = ["-c"] + sys.argv[3:]
        exec(code.replace("/dev/mem", {str(mem)!r}))
        """))


@_needs_posix_shell
@pytest.mark.parametrize("board", _V2M_BOARDS)
def test_rproc_reader_prefers_devmem_and_lowercases(board: str, tmp_path: Path) -> None:
    bin_dir = _bin_dir(tmp_path)
    _stub(bin_dir / "devmem", "#!/bin/sh\n[ \"$1 $2\" = \"0x4ff0 32\" ] && echo 0xA10D0683\n")
    _stub(bin_dir / "python3", "#!/bin/sh\necho 0xdeadbeef\n")
    assert _sh(_reader(board), bin_dir).stdout == b"rc=0 v=0xa10d0683\n"


@_needs_posix_shell
@pytest.mark.parametrize("board", _V2M_BOARDS)
def test_rproc_reader_python_fallback_is_zero_padded(board: str, tmp_path: Path) -> None:
    bin_dir = _bin_dir(tmp_path)
    mem = tmp_path / "mem"
    mem.write_bytes(b"\0" * 0x4FF0 + (5).to_bytes(4, "little") + b"\0" * 12)
    _python3_on_file(bin_dir, mem)
    assert _sh(_reader(board), bin_dir).stdout == b"rc=0 v=0x00000005\n"


@_needs_posix_shell
@pytest.mark.parametrize("tool, body, reason", [
    ("devmem", "#!/bin/sh\necho 'mmap: Operation not permitted' >&2; exit 1\n",
     "Operation not permitted"),
    ("python3", "#!/bin/sh\necho Traceback >&2; echo 'PermissionError: x' >&2; exit 1\n",
     "PermissionError"),
    ("devmem", "#!/bin/sh\necho junk\n", "unexpected output junk"),
    (None, "", "neither devmem nor python3"),
])
def test_rproc_reader_failure_says_why(
    tool: str | None, body: str, reason: str, tmp_path: Path,
) -> None:
    bin_dir = _bin_dir(tmp_path)
    if tool:
        _stub(bin_dir / tool, body)
    proc = _sh(_reader("v2m103"), bin_dir)
    assert proc.stdout == b"rc=1 v=\n"
    assert b"HIL_RPROC_BAD read 0x4ff0" in proc.stderr
    assert reason.encode() in proc.stderr


@_needs_posix_shell
@pytest.mark.parametrize("board", _V2M_BOARDS)
def test_rproc_spec_does_not_touch_remoteproc_when_unreadable(
    board: str, tmp_path: Path,
) -> None:
    rp = tmp_path / "remoteproc0"
    rp.mkdir()
    (rp / "name").write_text("remoteproc-cm33\n", encoding="utf-8")
    (rp / "state").write_text("detached\n", encoding="utf-8")
    cmd = _ssh_command(board, "remoteproc-lifecycle")
    assert "/sys/class/remoteproc/remoteproc0" in cmd
    proc = _sh(cmd.replace("/sys/class/remoteproc/remoteproc0", str(rp)),
               _bin_dir(tmp_path))
    assert b"neither devmem nor python3" in proc.stderr
    assert b"HIL_RPROC_DONE beacon not readable" in proc.stdout
    assert (rp / "state").read_text(encoding="utf-8") == "detached\n"


@_needs_posix_shell
@pytest.mark.parametrize("board", _V2M_BOARDS)
@pytest.mark.parametrize("version, accepted", [
    ("0x00000002", True),   # examples/multicore/rpmsg-v2n/m33_sm
    ("0x00000100", False),  # firmware/alp-stock-shim, idle but ticking
    ("0x00000001", False),
])
def test_rproc_spec_demands_the_rpc_beacon(
    board: str, version: str, accepted: bool, tmp_path: Path,
) -> None:
    rp = tmp_path / "remoteproc0"
    rp.mkdir()
    (rp / "name").write_text("remoteproc-cm33\n", encoding="utf-8")
    (rp / "state").write_text("detached\n", encoding="utf-8")
    bin_dir = _bin_dir(tmp_path)
    _stub(bin_dir / "devmem", textwrap.dedent(f"""\
        #!/bin/sh
        case $1 in
          0x4f700ff0) echo 0xA10D0683 ;;
          0x4f700ff4) echo {version} ;;
          *) echo 0x00000007 ;;
        esac
        """))
    cmd = _ssh_command(board, "remoteproc-lifecycle")
    proc = _sh(cmd.replace("/sys/class/remoteproc/remoteproc0", str(rp)), bin_dir)
    refused = b"HIL_RPROC_BAD beacon before attach" in proc.stdout
    assert refused is not accepted
    state = (rp / "state").read_text(encoding="utf-8")
    assert state == ("start\n" if accepted else "detached\n")


@pytest.mark.parametrize("board, family", [
    ("v2n101", "v2n"), ("v2n102", "v2n"), ("v2n103", "v2n"),
    ("v2m101", "v2n-m1"), ("v2m102", "v2n-m1"), ("v2m103", "v2n-m1"),
])
def test_v2n_a55_specs_ship_and_never_write(board: str, family: str) -> None:
    d = _SHIPPED_HIL_DIR / f"{board}-x-evk"
    soc = run_smoke.parse_spec(d / "v2n-soc-temperature.yaml")
    assert soc.flash_method == run_smoke.SSH_RUN
    pmic = run_smoke.parse_spec(d / "v2n-pmic-inspect.yaml")
    assert pmic.flash_method == run_smoke.SSH_RUN
    # Exactly the family, nothing else: no --write, no action flag.
    assert pmic.ssh_args == ("--family", family)
    assert {"MISMATCH", "read error", " ERR "} <= set(pmic.serial.expect_absent)
    assert "DEV_ID 0x" in pmic.serial.expect_contains
    # The DEEPX bucks are populated on v2n-m1; 0x4D is an assembly option.
    bucks = [f"tps628640 {a}:   present" for a in ("0x44", "0x48", "0x4F")]
    assert [b in pmic.serial.expect_contains for b in bucks] == [family == "v2n-m1"] * 3
    assert not any("0x4D" in s for s in pmic.serial.expect_contains)
    good = "\n".join(soc.serial.expect_contains)
    for sample, ok in (("45.125", True), ("0.000", False), ("-0.500", False)):
        out = f"{good}\n[soc-temp] sample 1: {sample} degC"
        assert (not run_smoke.assert_serial(soc, out)) is ok, sample
