# SPDX-License-Identifier: Apache-2.0
"""Unit tests for scripts/check_kconfig_symbols_defined.py (issue #3266).

Run locally:

    python3 -m pytest tests/scripts/test_check_kconfig_symbols_defined.py -q
"""

from __future__ import annotations

import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "scripts"))

from check_kconfig_symbols_defined import find_problems  # noqa: E402

KCONFIG = {
    "zephyr/Kconfig": "if ALP_SDK\nmenuconfig ALP_SDK_FOO\n\tbool\nendif\n",
    "zephyr/kconfigs/foo.kconfig": "config ALP_SDK_MAX_FOO_HANDLES\n\tint\n",
}


def _tree(root: Path, files: dict[str, str]) -> Path:
    for name, text in {**KCONFIG, **files}.items():
        path = root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")
    return root


def test_defined_symbols_pass(tmp_path: Path) -> None:
    source = "#if CONFIG_ALP_SDK_FOO\nint pool[CONFIG_ALP_SDK_MAX_FOO_HANDLES];\n#endif\n"
    assert find_problems(_tree(tmp_path, {"src/foo_dispatch.c": source})) == []


def test_fallback_does_not_hide_an_undefined_symbol(tmp_path: Path) -> None:
    source = (
        "#ifndef CONFIG_ALP_SDK_MAX_BAR_HANDLES\n"
        "#define CONFIG_ALP_SDK_MAX_BAR_HANDLES 2\n"
        "#endif\n"
    )
    problems = find_problems(_tree(tmp_path, {"src/bar_dispatch.c": source}))
    assert len(problems) == 1
    assert problems[0].startswith("src/bar_dispatch.c:1: CONFIG_ALP_SDK_MAX_BAR_HANDLES ")
    assert "zephyr/kconfigs/" in problems[0]


def test_symbol_named_only_in_a_public_header_comment_fails(tmp_path: Path) -> None:
    header = "/* Raise CONFIG_ALP_SDK_BAZ if you need more. */\n"
    problems = find_problems(_tree(tmp_path, {"include/alp/baz.h": header}))
    assert [p.split(" ")[1] for p in problems] == ["CONFIG_ALP_SDK_BAZ"]


def test_a_longer_defined_name_does_not_count(tmp_path: Path) -> None:
    source = "int n = CONFIG_ALP_SDK_MAX_FOO;\n"
    assert len(find_problems(_tree(tmp_path, {"chips/x/x.c": source}))) == 1


def test_help_text_is_not_a_definition(tmp_path: Path) -> None:
    files = {
        "zephyr/kconfigs/bar.kconfig": "config OTHER\n\thelp\n\t  See\n\t  config ALP_SDK_BAR\n",
        "src/x.c": "int n = CONFIG_ALP_SDK_BAR;\n",
    }
    assert len(find_problems(_tree(tmp_path, files))) == 1


def test_prefix_in_a_comment_is_skipped(tmp_path: Path) -> None:
    source = "/* see CONFIG_ALP_SDK_CC3501E_* */\n"
    assert find_problems(_tree(tmp_path, {"src/x.c": source})) == []


def test_the_repository_is_clean() -> None:
    assert find_problems(REPO) == []
