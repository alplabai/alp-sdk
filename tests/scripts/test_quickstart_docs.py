# SPDX-License-Identifier: Apache-2.0
"""The quickstart must survive being pasted, and install the toolchain once (#3261)."""
from __future__ import annotations

import re
from pathlib import Path

import pytest
import yaml

REPO = Path(__file__).resolve().parents[2]
QUICKSTART_DOCS = ("README.md", "docs/getting-started.md")
ONRAMP = ".github/workflows/onramp-clean-container.yml"

# Indented too: a fence can sit inside a list item.
_SHELL_FENCE_RE = re.compile(
    r"^[ ]*```(?:bash|sh|shell|console|zsh)\n(.*?)^[ ]*```", re.MULTILINE | re.DOTALL
)
_COMMENT_RE = re.compile(r"(?:^|\s)#")


def _shell_blocks(text: str) -> list[str]:
    return _SHELL_FENCE_RE.findall(text)


def _commented_lines(text: str) -> list[str]:
    return [
        line.strip()
        for block in _shell_blocks(text)
        for line in block.splitlines()
        if _COMMENT_RE.search(line)
    ]


@pytest.mark.parametrize("line", ["# note", "tan doctor  # note", "    # note"])
def test_a_comment_is_detected(line):
    assert _commented_lines(f"```bash\n{line}\n```\n") == [line.strip()]


@pytest.mark.parametrize("rel", QUICKSTART_DOCS)
def test_shell_blocks_have_no_comments(rel):
    """Interactive zsh, the macOS default, does not treat `#` as a comment.

    A pasted comment runs as a command: an apostrophe in it opens a quote, a
    semicolon or backticks run part of it, and a trailing one becomes arguments.
    """
    text = (REPO / rel).read_text(encoding="utf-8")
    assert _shell_blocks(text), f"{rel}: no shell blocks found"
    assert not (found := _commented_lines(text)), (
        f"{rel}: move these comments out of the shell block, into the text:\n  "
        + "\n  ".join(found)
    )


@pytest.mark.parametrize("rel", QUICKSTART_DOCS)
def test_no_block_installs_the_toolchain_after_tan_bootstrap(rel):
    blocks = _shell_blocks((REPO / rel).read_text(encoding="utf-8"))
    assert any("tan bootstrap" in b for b in blocks), f"{rel}: no `tan bootstrap` block"
    for block in blocks:
        assert not ("tan bootstrap" in block and "west sdk install" in block), (
            f"{rel}: `tan bootstrap` already installs the toolchain:\n{block}"
        )


def test_readme_never_calls_west_itself():
    blocks = _shell_blocks((REPO / "README.md").read_text(encoding="utf-8"))
    assert not [b for b in blocks if re.search(r"\bwest\b", b)]


def test_clean_container_job_adds_nothing_the_quickstart_does_not():
    job = yaml.safe_load((REPO / ONRAMP).read_text(encoding="utf-8"))["jobs"][
        "full-quickstart-build"
    ]
    builds = [s for s in job["steps"] if (s.get("run") or "").startswith("tan build ")]
    assert len(builds) == 2
    for step in job["steps"]:
        run = step.get("run") or ""
        assert "west sdk install" not in run and "activate" not in run, step["name"]
        assert not [k for k in step.get("env") or {} if k.startswith("ZEPHYR_")], step["name"]
