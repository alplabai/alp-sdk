# SPDX-License-Identifier: Apache-2.0
"""What bootstrap installs with pip, and in which order (issue #3188).

Zephyr v4.5.0's aggregate `scripts/requirements.txt` includes
`requirements-compliance.txt`, which lists `tree-sitter-cmake`. That package
has no Linux or macOS wheel, so pip compiles it, and bootstrap failed on every
clean host without a C compiler and Python.h. The compliance file holds
Zephyr's contributor checks, which nobody building with alp-sdk needs.

The same release made `west zephyr-export` import `jsonschema`, so the export
has to run after the Python installs.

Run locally:

    python -m pytest tests/scripts/test_bootstrap_python_requirements.py -q
"""
from __future__ import annotations

import json
import os
import re
import subprocess
import sys
from pathlib import Path, PurePosixPath

import pytest

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "scripts"))
import check_bootstrap_manifest as gate  # noqa: E402

MANIFEST = json.loads((REPO / "metadata/bootstrap.json").read_text(encoding="utf-8"))
REQUIREMENTS_PATH = PurePosixPath(MANIFEST["zephyr"]["requirementsPath"])

COMPLIANCE = "requirements-compliance.txt"
_INCLUDE_RE = re.compile(r"^\s*(?:-r|--requirement)[\s=]+(\S+)", re.MULTILINE)


def _included_files(read, path: PurePosixPath) -> set[str]:
    """`path` plus every file it includes with `-r`, recursively."""
    seen: set[str] = set()
    todo = [path]
    while todo:
        current = todo.pop()
        if str(current) in seen:
            continue
        seen.add(str(current))
        todo += [current.parent / inc for inc in _INCLUDE_RE.findall(read(current))]
    return seen


def test_requirements_path_is_not_the_aggregate_or_the_compliance_file():
    """Needs no Zephyr checkout, so it runs everywhere."""
    assert REQUIREMENTS_PATH.name not in {"requirements.txt", COMPLIANCE}, (
        f"zephyr.requirementsPath is {REQUIREMENTS_PATH}, which installs {COMPLIANCE}. "
        "Its tree-sitter-cmake has no Linux or macOS wheel, so bootstrap fails on a "
        "host without a C compiler and Python.h (#3188)."
    )


def test_requirements_path_does_not_include_the_compliance_file_in_pinned_zephyr():
    """Follows the real `-r` chain, in case a Zephyr bump changes it."""
    zephyr_dir = gate._resolve_zephyr_dir()
    version = MANIFEST["zephyr"]["version"]

    def read(path: PurePosixPath) -> str:
        in_zephyr = path.relative_to("zephyr")
        result = subprocess.run(
            ["git", "-C", str(zephyr_dir), "show", f"{version}:{in_zephyr}"],
            capture_output=True, text=True, encoding="utf-8", timeout=15, check=True,
        )
        return result.stdout

    try:
        read(PurePosixPath("zephyr/VERSION"))
    except (OSError, subprocess.SubprocessError):
        missing = f"no Zephyr checkout at {zephyr_dir} with {version} as a reachable revision"
        # pr-twister.yml sets this in a job that has the checkout.
        if os.environ.get("ALP_REQUIRE_ZEPHYR_ORACLE") == "1":
            pytest.fail(f"ALP_REQUIRE_ZEPHYR_ORACLE=1 but {missing}")
        pytest.skip(missing)

    files = _included_files(read, REQUIREMENTS_PATH)
    assert not [f for f in files if f.endswith(COMPLIANCE)], files


def test_include_walk_finds_a_nested_compliance_file():
    """Positive control for the walk the test above depends on."""
    tree = {
        "zephyr/scripts/a.txt": "west\n-r b.txt\n",
        "zephyr/scripts/b.txt": f"-r {COMPLIANCE}\n-r a.txt\n",
        f"zephyr/scripts/{COMPLIANCE}": "tree-sitter-cmake\n",
    }
    files = _included_files(lambda p: tree[str(p)], PurePosixPath("zephyr/scripts/a.txt"))
    assert files == set(tree)


def test_sdk_extras_cover_what_twister_imports():
    """The base file has none of these, and twister exits with
    ModuleNotFoundError without them. Example READMEs and docs/testing.md tell
    users to run twister from the bootstrapped venv."""
    names = {re.split(r"[<>=!~\[; ]", spec)[0] for spec in MANIFEST["pip"]["sdkExtras"]}
    assert {"ply", "natsort", "junitparser", "pytest"} <= names


@pytest.mark.parametrize("rel, export, last_install", [
    ("scripts/bootstrap.sh", '"${WEST}" "${WEST_EXPORT_ARGS[@]}"', '-m pip install -q -e'),
    ("scripts/bootstrap.ps1", "& $West @WestExportArgs", "-m pip install -q -e"),
])
def test_bootstrap_exports_zephyr_after_the_pip_installs(rel, export, last_install):
    lines = (REPO / rel).read_text(encoding="utf-8").splitlines()
    text = "\n".join(line for line in lines if not line.lstrip().startswith("#"))
    assert text.count(export) == 1,f"{rel} should run `west zephyr-export` exactly once"
    assert text.index(export) > text.index(last_install), (
        f"{rel} runs `west zephyr-export` before the pip installs, but the command "
        "imports jsonschema since Zephyr v4.5.0 (#3188)"
    )


@pytest.mark.parametrize("rel, blocks", [
    ("docs/getting-started.md", 1),
    ("docs/cross-platform-setup.md", 3),
    ("docs/troubleshooting.md", 1),
])
def test_documented_export_steps_install_jsonschema_first(rel, blocks):
    text = (REPO / rel).read_text(encoding="utf-8")
    found = [
        body for body in re.findall(r"^```\w*\n(.*?)^```", text, re.MULTILINE | re.DOTALL)
        if re.search(r"^west zephyr-export", body, re.MULTILINE)
    ]
    assert len(found) == blocks, f"{rel}: expected {blocks} blocks running west zephyr-export"
    for body in found:
        before = re.split(r"^west zephyr-export", body, maxsplit=1, flags=re.MULTILINE)[0]
        assert re.search(r"^pip install .*\bjsonschema\b", before, re.MULTILINE), (
            f"{rel} runs `west zephyr-export` without installing jsonschema first:\n{body}"
        )
