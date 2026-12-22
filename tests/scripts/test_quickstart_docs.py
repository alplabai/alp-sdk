# SPDX-License-Identifier: Apache-2.0
"""The quickstart must survive being pasted, and install the toolchain once (#3261)."""
from __future__ import annotations

import re
from pathlib import Path

import pytest
import yaml

REPO = Path(__file__).resolve().parents[2]
QUICKSTART_DOCS = ("README.md", "docs/getting-started.md")
SETUP_DOCS = (*QUICKSTART_DOCS, "docs/cross-platform-setup.md", "docs/firmware-quickstart.md")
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


@pytest.mark.parametrize("rel", SETUP_DOCS)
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
    found = [b for b in blocks if re.search(r"\bwest\b", b)]
    assert not found, f"`west` needs the workspace venv; use `tan` in the README: {found}"


def test_clean_container_job_adds_nothing_the_quickstart_does_not():
    """A customer has no venv on PATH and no ZEPHYR_* variable when `tan build` runs."""
    workflow = yaml.safe_load((REPO / ONRAMP).read_text(encoding="utf-8"))
    job = workflow["jobs"]["full-quickstart-build"]
    runs = [step.get("run") or "" for step in job["steps"]]
    assert any("tan bootstrap" in run for run in runs), "the job never runs `tan bootstrap`"
    builds = [run for run in runs if run.startswith("tan build --project ")]
    assert len(builds) == 2, "expected the example build and the `tan init` project build"
    for run in runs:
        # tan's own venv is how this job installs `tan`; the workspace venv is not.
        checked = run.replace("tan-cli/.venv", "")
        for extra in ("west sdk install", "activate", "/.venv/", "ZEPHYR_"):
            assert extra not in checked, f"{extra!r} is not in the documented quickstart:\n{run}"
    for scope in (workflow, job, *job["steps"]):
        extra_env = [k for k in scope.get("env") or {} if k.startswith("ZEPHYR_")]
        assert not extra_env, f"{extra_env} is not in the documented quickstart"
