# SPDX-License-Identifier: Apache-2.0
"""Unit tests for scripts/check_delay_us_literal.py.

#1621: `alp_delay_us()` is a non-yielding busy-wait (Zephyr's backend
routes it to `k_busy_wait()`); a fixed literal >= 1000 under chips/
stalls every equal-or-lower-priority thread on that core for the whole
window instead of releasing the CPU via `alp_delay_ms()` / `k_msleep()`.
This gate is the regression lock: it fails on a chip driver that passes a
literal or a named constant >= 1000us and passes once that call is
`alp_delay_ms()`, and it does not false-positive on a sub-ms value. An
argument it cannot evaluate must be listed in REVIEWED (#3252).

Run locally:

    python -m pytest tests/scripts/test_check_delay_us_literal.py -q
"""
from __future__ import annotations

import sys
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "scripts"))
import check_delay_us_literal as gate  # noqa: E402


def _write_chip(root: Path, name: str, body: str) -> None:
    chip_dir = root / "chips" / name
    chip_dir.mkdir(parents=True, exist_ok=True)
    (chip_dir / f"{name}.c").write_text(body, encoding="utf-8")


def test_no_chips_dir_passes(tmp_path: Path) -> None:
    assert gate.find_problems(tmp_path) == []


def test_clean_tree_passes(tmp_path: Path) -> None:
    _write_chip(
        tmp_path,
        "widget",
        "alp_status_t widget_reset(widget_t *dev)\n"
        "{\n"
        "\talp_delay_us(200);\n"
        "\talp_delay_ms(150);\n"
        "\treturn ALP_OK;\n"
        "}\n",
    )
    assert gate.find_problems(tmp_path) == []


def test_millisecond_literal_fails(tmp_path: Path) -> None:
    _write_chip(
        tmp_path,
        "seeded",
        "alp_status_t seeded_power_on(seeded_t *dev)\n"
        "{\n"
        "\talp_delay_us(1500000);\n"
        "\treturn ALP_OK;\n"
        "}\n",
    )
    problems = gate.find_problems(tmp_path)
    assert len(problems) == 1
    assert "seeded.c:3" in problems[0]
    assert "alp_delay_us(1500000)" in problems[0]
    assert "alp_delay_ms(1500)" in problems[0]


def test_boundary_1000_fails(tmp_path: Path) -> None:
    _write_chip(
        tmp_path,
        "boundary",
        "\talp_delay_us(1000);\n",
    )
    problems = gate.find_problems(tmp_path)
    assert len(problems) == 1
    assert "alp_delay_us(1000)" in problems[0]


def test_sub_millisecond_literal_is_not_a_false_positive(tmp_path: Path) -> None:
    _write_chip(
        tmp_path,
        "bitbang",
        "\talp_delay_us(999);\n"
        "\talp_delay_us(1);\n",
    )
    assert gate.find_problems(tmp_path) == []


@pytest.mark.parametrize(
    ("definition", "argument"),
    [
        ("#define WAIT_US 1000u", "WAIT_US"),
        ("#define WAIT_US (5u * 1000u)", "WAIT_US"),
        ("#define STEP_US 500\n#define WAIT_US (STEP_US * 2)", "WAIT_US"),
        ("#define WAIT_US \\\n\t2000u", "WAIT_US"),
        ("#define WAIT_US 0x3E8u", "WAIT_US"),
        ("#define WAIT_US 200u", "WAIT_US * 5u"),
        ("#define WAIT_US 5000u", "(uint32_t)WAIT_US"),
        ("#define SHORT_US 2u\n#define LONG_US 1500u", "dev->slow ? LONG_US : SHORT_US"),
        ("#define SHORT_US 2u\n#define LONG_US 1500u", "dev->slow ? SHORT_US : LONG_US"),
        ("#if A\n#define WAIT_US 10u\n#else\n#define WAIT_US 9000u\n#endif", "WAIT_US"),
        ("static const uint32_t wait_us = 50000u;", "wait_us"),
    ],
)
def test_named_constant_of_a_millisecond_or_more_fails(
    tmp_path: Path, definition: str, argument: str
) -> None:
    _write_chip(tmp_path, "named", f"{definition}\n\talp_delay_us({argument});\n")
    problems = gate.find_problems(tmp_path)
    assert len(problems) == 1
    assert ">= 1ms spin" in problems[0]


@pytest.mark.parametrize(
    ("definition", "argument"),
    [
        ("#define WAIT_US 999u /* not 5000u */", "WAIT_US"),
        ("#define SHORT_US 2u\n#define LONG_US 450u", "dev->slow ? LONG_US : SHORT_US"),
        ("#define WAIT_US 5000u", "WAIT_US / 10u"),
        ("", "boot_us % 1000u"),
        ("", "opts->boot_us % 1000u"),
    ],
)
def test_short_constant_or_remainder_passes(
    tmp_path: Path, definition: str, argument: str
) -> None:
    _write_chip(tmp_path, "short", f"{definition}\n\talp_delay_us({argument});\n")
    assert gate.find_problems(tmp_path) == []


@pytest.mark.parametrize("header", ["include/alp/chips/widget.h", "chips/widget/widget_regs.h"])
def test_constant_from_a_header_is_seen(tmp_path: Path, header: str) -> None:
    _write_chip(tmp_path, "widget", "\talp_delay_us(WIDGET_BOOT_US);\n")
    path = tmp_path / header
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text("#define WIDGET_BOOT_US 50000u\n", encoding="utf-8")
    problems = gate.find_problems(tmp_path)
    assert len(problems) == 1
    assert "WIDGET_BOOT_US" in problems[0]
    assert "alp_delay_ms(50)" in problems[0]


def test_suggested_sleep_is_never_shorter_than_the_wait(tmp_path: Path) -> None:
    _write_chip(tmp_path, "rounding", "\talp_delay_us(1500);\n")
    assert "alp_delay_ms(2)" in gate.find_problems(tmp_path)[0]


@pytest.mark.parametrize(
    "argument", ["boot_us", "retry_us[attempt]", "ctx->wait_us", "UNDEFINED_US", "gap_us(cmd, 1000u)"]
)
def test_argument_it_cannot_evaluate_needs_a_review(tmp_path: Path, argument: str) -> None:
    # `boot_us` is the deepx_dxm1.c call that #3252 found.
    _write_chip(tmp_path, "param", f"\talp_delay_us({argument});\n")
    problems = gate.find_problems(tmp_path)
    assert len(problems) == 1
    assert "cannot tell how long" in problems[0]
    assert gate.find_problems(tmp_path, {("chips/param/param.c", argument): "why"}) == []


def test_review_does_not_excuse_a_known_long_wait(tmp_path: Path) -> None:
    _write_chip(tmp_path, "known", "\talp_delay_us(5000);\n")
    problems = gate.find_problems(tmp_path, {("chips/known/known.c", "5000"): "why"})
    assert any(">= 1ms spin" in p for p in problems)


def test_stale_review_entry_fails(tmp_path: Path) -> None:
    _write_chip(tmp_path, "gone", "\talp_delay_ms(5);\n")
    problems = gate.find_problems(tmp_path, {("chips/gone/gone.c", "boot_us"): "why"})
    assert len(problems) == 1
    assert "remove the entry" in problems[0]


def test_call_split_over_lines_is_seen_and_comments_are_not(tmp_path: Path) -> None:
    _write_chip(
        tmp_path,
        "layout",
        "/* alp_delay_us(5000)\n"
        "   alp_delay_us(5000) */\n"
        "// alp_delay_us(5000)\n"
        "\talp_delay_us(1); alp_delay_us(\n"
        "\t    2000u /* two */);\n",
    )
    problems = gate.find_problems(tmp_path)
    assert len(problems) == 1
    assert "layout.c:4" in problems[0]
    assert "alp_delay_us(2000u)" in problems[0]


def test_repository_is_clean() -> None:
    assert gate.find_problems(REPO, gate.REVIEWED) == []


def test_restoring_the_deepx_busy_wait_fails(tmp_path: Path) -> None:
    source = (REPO / "chips/deepx_dxm1/deepx_dxm1.c").read_text(encoding="utf-8")
    fixed = "alp_delay_us(boot_us % 1000u);"
    assert source.count(fixed) == 1
    _write_chip(tmp_path, "deepx_dxm1", source.replace(fixed, "alp_delay_us(boot_us);"))
    problems = gate.find_problems(tmp_path)
    assert len(problems) == 1
    assert "alp_delay_us(boot_us)" in problems[0]
