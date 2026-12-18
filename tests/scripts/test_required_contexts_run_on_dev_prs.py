# Copyright 2026 Alp Lab AB
# SPDX-License-Identifier: Apache-2.0
"""A required context must not pass on a PR into `dev` without its real work (#3184).

`twister · native_sim/native/64` and `distro install · all` used to defer to
the merge queue's `merge_group` run. With the queue disabled that run never
came, and both reported success in seconds having tested nothing.

These tests evaluate the workflows' own job-level `if:` expressions for a
given event, and execute the aggregator's own shell script, instead of
grepping for text. A deferral written in any other words still fails here.
"""

from __future__ import annotations

import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

import pytest
import yaml

sys.path.insert(0, str(Path(__file__).resolve().parent))
from _metadata_validate_support import filter_reasons  # noqa: E402

REPO = Path(__file__).resolve().parents[2]
WORKFLOWS = REPO / ".github" / "workflows"

BASES = ("dev", "main")

_EXPR = re.compile(r"\$\{\{(.*?)\}\}", re.DOTALL)
_TOKEN = re.compile(r"\s*('(?:[^']|'')*'|&&|\|\||==|!=|\(|\)|[A-Za-z_][\w.-]*)")


def _load(name: str) -> dict:
    return yaml.safe_load((WORKFLOWS / name).read_text(encoding="utf-8"))


def _evaluate(expr: str, context: dict[str, str]):
    """Evaluate the small GitHub expression subset these workflows use.

    Supports string literals, context lookups, `always()`, `== != && ||` and
    parentheses. An unset context is the empty string, as on GitHub. Anything
    else raises, so an unsupported expression cannot be misread as a pass.
    """
    out, pos = [], 0
    expr = expr.strip()
    while pos < len(expr):
        m = _TOKEN.match(expr, pos)
        assert m, f"unsupported expression at {expr[pos:]!r}"
        tok, pos = m.group(1), m.end()
        if tok.startswith("'"):
            out.append(repr(tok[1:-1].replace("''", "'")))
        elif tok in ("(", ")", "==", "!="):
            out.append(tok)
        elif tok in ("&&", "||"):
            out.append({"&&": " and ", "||": " or "}[tok])
        elif tok == "always":
            assert expr.startswith("()", pos), "always must be called"
            pos += 2
            out.append("True")
        else:
            root = tok.split(".", 1)[0]
            assert root in ("github", "needs"), f"unsupported context {tok!r}"
            out.append(repr(context.get(tok, "")))
    # Safe: `out` holds only repr()'d strings and the fixed tokens above, and
    # the input is this repo's own workflow files.
    return eval("".join(out), {"__builtins__": {}})  # noqa: S307


def _job_runs(job: dict, context: dict[str, str]) -> bool:
    """Whether GitHub runs `job`, given its `if:` and its needs' results."""
    cond = str(job.get("if", "")).strip()
    m = _EXPR.fullmatch(cond)
    if m:
        cond = m.group(1)
    if "always()" not in cond:
        # Without a status function GitHub implies success(): any needed job
        # that did not succeed (skipped included) skips this one.
        needs = job.get("needs", [])
        for need in [needs] if isinstance(needs, str) else needs:
            if context.get(f"needs.{need}.result") != "success":
                return False
    return bool(_evaluate(cond, context)) if cond else True


def _verdict(
    job: dict, context: dict[str, str], prelude: str = ""
) -> subprocess.CompletedProcess:
    """Run the aggregator job's one shell step with its expressions filled in.

    `prelude` is shell run first, e.g. a function standing in for `gh`.
    """
    bash = shutil.which("bash")
    if bash is None:
        pytest.skip("bash not available")
    (step,) = [s for s in job["steps"] if "run" in s]

    def fill(text) -> str:
        return _EXPR.sub(lambda m: str(_evaluate(m.group(1), context)), str(text))

    env = dict(os.environ)
    names = []
    for key, value in (step.get("env") or {}).items():
        env[key] = fill(value)
        names.append(key)
    # A Windows `bash` may be WSL's, which imports only the names in WSLENV.
    env["WSLENV"] = ":".join([env.get("WSLENV", ""), *names]).strip(":")
    return subprocess.run(
        [bash, "-e"], input=(prelude + fill(step["run"])).encode("utf-8"), env=env,
        capture_output=True, check=False,
    )


def _pr(base: str, **needs: str) -> dict[str, str]:
    context = {"github.event_name": "pull_request", "github.base_ref": base}
    context.update(needs)
    return context


def _twister(base: str, select: str, scope: str, shards: str) -> dict[str, str]:
    return _pr(base, **{
        "needs.select.result": select,
        "needs.select.outputs.twister": scope,
        "needs.twister-shard.result": shards,
    })


def _distro(base: str, detect: str, manifest: str, matrix: str = "") -> dict[str, str]:
    return _pr(base, **{
        "needs.detect.result": detect,
        "needs.detect.outputs.manifest": manifest,
        "needs.distro-install.result": matrix,
    })


# --- twister · native_sim/native/64 -----------------------------------------


@pytest.mark.parametrize("base", BASES)
def test_twister_select_and_shards_run_on_a_pr(base: str) -> None:
    doc = _load("pr-twister.yml")
    assert base in doc.get("on", doc.get(True))["pull_request"]["branches"]
    jobs = doc["jobs"]
    assert _job_runs(jobs["select"], _pr(base))
    assert _job_runs(jobs["twister-shard"], _twister(base, "success", "full", ""))


@pytest.mark.parametrize("base", BASES)
def test_twister_context_fails_unless_select_and_shards_succeeded(base: str) -> None:
    job = _load("pr-twister.yml")["jobs"]["twister"]
    assert job["name"] == "twister · native_sim/native/64"
    assert _job_runs(job, _twister(base, "skipped", "", "skipped")), "must always report"
    for select, scope, shards in (
        ("skipped", "", "skipped"),  # the old deferral
        ("failure", "", "skipped"),
        ("cancelled", "", "skipped"),
        ("skipped", "", "success"),
        ("failure", "full", "success"),
        ("success", "full", "skipped"),
        ("success", "skip", "skipped"),  # shard 1 runs even on a proven skip
        ("success", "full", "failure"),
        ("success", "full", "cancelled"),
        ("success", "", "success"),
    ):
        done = _verdict(job, _twister(base, select, scope, shards))
        assert done.returncode != 0, f"passed on {(select, scope, shards)}: {done.stdout!r}"


@pytest.mark.parametrize("base", BASES)
@pytest.mark.parametrize("scope", ["full", "skip"])
def test_twister_context_passes_on_real_work_or_a_proven_skip(base: str, scope: str) -> None:
    job = _load("pr-twister.yml")["jobs"]["twister"]
    done = _verdict(job, _twister(base, "success", scope, "success"))
    assert done.returncode == 0, done.stdout + done.stderr


def test_twister_pr_scope_is_selected_against_the_base_branch() -> None:
    """`HEAD^1` (the base-branch tip) only exists with a depth-2 checkout."""
    steps = _load("pr-twister.yml")["jobs"]["select"]["steps"]
    run = next(s["run"] for s in steps if s.get("id") == "select")
    assert "pull_request) base=HEAD^1 ;;" in run
    checkout = next(s for s in steps if s.get("uses", "").startswith("actions/checkout@"))
    assert checkout["with"]["fetch-depth"] == 2


# --- distro install · all ---------------------------------------------------


@pytest.mark.parametrize("base", BASES)
def test_distro_detect_runs_and_the_matrix_follows_it(base: str) -> None:
    doc = _load("pr-bootstrap-distro-install.yml")
    assert base in doc.get("on", doc.get(True))["pull_request"]["branches"]
    jobs = doc["jobs"]
    assert _job_runs(jobs["detect"], _pr(base))
    matrix = jobs["distro-install"]
    assert _job_runs(matrix, _distro(base, "success", "true"))
    # fail closed: a broken detect runs the matrix, it does not skip it
    for detect in ("failure", "cancelled", "skipped"):
        assert _job_runs(matrix, _distro(base, detect, "")), detect
    assert not _job_runs(matrix, _distro(base, "success", "false"))


@pytest.mark.parametrize("base", BASES)
def test_distro_context_fails_on_an_unexplained_skip_or_failure(base: str) -> None:
    job = _load("pr-bootstrap-distro-install.yml")["jobs"]["summary"]
    assert job["name"] == "distro install · all"
    assert _job_runs(job, _distro(base, "skipped", "", "skipped")), "must always report"
    for detect, manifest, matrix in (
        ("skipped", "", "skipped"),  # the old deferral
        ("failure", "", "skipped"),
        ("cancelled", "", "skipped"),
        ("success", "true", "skipped"),
        ("success", "true", "failure"),
        ("success", "true", "cancelled"),
    ):
        done = _verdict(job, _distro(base, detect, manifest, matrix))
        assert done.returncode != 0, f"passed on {(detect, manifest, matrix)}: {done.stdout!r}"


@pytest.mark.parametrize("base", BASES)
@pytest.mark.parametrize("manifest,matrix", [("true", "success"), ("false", "skipped")])
def test_distro_context_passes_on_real_work_or_a_proven_skip(
    base: str, manifest: str, matrix: str
) -> None:
    job = _load("pr-bootstrap-distro-install.yml")["jobs"]["summary"]
    done = _verdict(job, _distro(base, "success", manifest, matrix))
    assert done.returncode == 0, done.stdout + done.stderr


# --- python-smoke · all: a macOS leg that never got a runner ----------------


_OK = {"ubuntu-latest": ("success", "r1"), "windows-latest": ("success", "r2")}
_NO_RUNNER = {"macos-latest": ("cancelled", "")}


def _smoke_verdict(
    rollup: str, legs: dict[str, tuple[str, str]], gh_exit: int = 0
) -> subprocess.CompletedProcess:
    """Verdict for {os: (conclusion, runner_name)} legs, with `gh` listing them."""
    rows = "\n".join(f"python-smoke ({os_})\t{c}\t{r}" for os_, (c, r) in legs.items())
    prelude = f"gh() {{ cat <<'LEGS'\n{rows}\nLEGS\nreturn {gh_exit}\n}}\n"
    job = _load("cross-platform-zephyr.yml")["jobs"]["summary"]
    assert job["name"] == "python-smoke · all"
    return _verdict(job, _pr("dev", **{
        "needs.detect.result": "success",
        "needs.detect.outputs.relevant": "true",
        "needs.python-smoke.result": rollup,
    }), prelude)


def test_a_macos_leg_without_a_runner_does_not_block() -> None:
    """GitHub rolls the matrix up to `abandoned` here, as in the first attempt
    of run 50326591647; #3158 matched only `failure` and `cancelled`."""
    done = _smoke_verdict("abandoned", {**_OK, **_NO_RUNNER})
    assert done.returncode == 0, done.stdout + done.stderr
    assert b"python-smoke (macos-latest) was cancelled before" in done.stdout


@pytest.mark.parametrize("legs", [
    {**_OK, "macos-latest": ("failure", "r3")},
    {**_OK, "macos-latest": ("failure", "")},
    {**_OK, "macos-latest": ("cancelled", "r3")},
    {**_OK, **_NO_RUNNER, "windows-latest": ("failure", "r2")},
    {**_OK, **_NO_RUNNER, "windows-latest": ("cancelled", "")},
    {**_OK, **_NO_RUNNER, "ubuntu-latest": ("skipped", "")},
])
def test_abandoned_still_fails_on_any_other_leg_problem(
    legs: dict[str, tuple[str, str]]
) -> None:
    done = _smoke_verdict("abandoned", legs)
    assert done.returncode != 0, done.stdout


@pytest.mark.parametrize("missing", [
    ("ubuntu-latest",), ("windows-latest",), ("macos-latest",),
    ("ubuntu-latest", "windows-latest"),
    ("ubuntu-latest", "windows-latest", "macos-latest"),
])
def test_abandoned_fails_on_an_incomplete_listing(missing: tuple[str, ...]) -> None:
    legs = {k: v for k, v in {**_OK, **_NO_RUNNER}.items() if k not in missing}
    done = _smoke_verdict("abandoned", legs)
    assert done.returncode != 0, done.stdout


def test_abandoned_fails_when_the_jobs_api_fails() -> None:
    done = _smoke_verdict("abandoned", {**_OK, **_NO_RUNNER}, gh_exit=1)
    assert done.returncode != 0, done.stdout


# --- metadata-validate · all: no filter, only success passes (#3186) --------


_MV_EVENTS = [
    _pr("dev"),
    _pr("main"),
    {"github.event_name": "push"},
    {"github.event_name": "merge_group"},
    {"github.event_name": "workflow_dispatch"},
]


@pytest.mark.parametrize("event", _MV_EVENTS, ids=lambda e: "-".join(e.values()))
def test_metadata_validate_runs_on_every_event(event: dict[str, str]) -> None:
    jobs = _load("pr-metadata-validate.yml")["jobs"]
    assert _job_runs(jobs["validate"], event)
    assert _job_runs(jobs["summary"], {**event, "needs.validate.result": "failure"})


def test_metadata_validate_has_no_path_filter() -> None:
    assert filter_reasons(_load("pr-metadata-validate.yml")) == []


@pytest.mark.parametrize("seed", [
    "paths", "paths-ignore", "branches-ignore", "dorny", "if", "needs",
])
def test_a_returning_metadata_validate_filter_is_caught(seed: str) -> None:
    doc = _load("pr-metadata-validate.yml")
    if seed == "dorny":
        doc["jobs"]["detect"] = {"steps": [{"uses": "dorny/paths-filter@v4"}]}
    elif seed in ("if", "needs"):
        doc["jobs"]["validate"][seed] = "detect"
    else:
        doc.get("on", doc.get(True))["pull_request"][seed] = ["docs/**"]
    assert filter_reasons(doc)


def test_only_the_pytest_steps_of_metadata_validate_are_conditional() -> None:
    """Both skip only on `merge_group`; every other step always runs."""
    steps = _load("pr-metadata-validate.yml")["jobs"]["validate"]["steps"]
    conditional = {s["run"].strip(): s["if"] for s in steps if "if" in s}
    assert conditional == {
        'python3 -m pytest tests/scripts/ -n auto -m "not repo_writes" -v --tb=short':
            "github.event_name != 'merge_group'",
        "python3 -m pytest tests/scripts/ -m repo_writes -v --tb=short":
            "${{ !cancelled() && github.event_name != 'merge_group' }}",
    }


@pytest.mark.parametrize("event", _MV_EVENTS, ids=lambda e: "-".join(e.values()))
def test_metadata_validate_context_passes_only_on_success(event: dict[str, str]) -> None:
    job = _load("pr-metadata-validate.yml")["jobs"]["summary"]
    assert job["name"] == "metadata-validate · all"
    done = _verdict(job, {**event, "needs.validate.result": "success"})
    assert done.returncode == 0, done.stdout + done.stderr
    for result in ("failure", "cancelled", "skipped", "abandoned", "timed_out", ""):
        done = _verdict(job, {**event, "needs.validate.result": result})
        assert done.returncode != 0, f"passed on {result!r}: {done.stdout!r}"


# --- changelog citations on a queue ref -------------------------------------


def _citation_step() -> tuple[dict, dict]:
    steps = _load("pr-metadata-validate.yml")["jobs"]["validate"]["steps"]
    cite = next(s for s in steps if "check_changelog_citations.py" in s.get("run", ""))
    checkout = next(s for s in steps if s.get("uses", "").startswith("actions/checkout@"))
    return cite, checkout


def test_citations_are_graded_on_merge_group_against_its_base_sha() -> None:
    """The dedicated queue workflow is gone (#3184), so this step covers it."""
    cite, checkout = _citation_step()
    assert "if" not in cite
    queue = {
        "github.event_name": "merge_group",
        "github.event.merge_group.base_sha": "abc123",
    }
    base = _EXPR.fullmatch(cite["env"]["DIFF_BASE"]).group(1)
    assert _evaluate(base, queue) == "abc123"
    assert _evaluate(base, _pr("dev")) == "HEAD^1"
    assert _evaluate(base, _pr("main")) == ""
    # Full history on the queue, so base_sha and the merge base resolve. 0 is
    # falsy in GitHub expressions: `merge_group && 0 || 2` would yield 2.
    depth = checkout["with"]["fetch-depth"]
    assert depth == "${{ github.event_name != 'merge_group' && 2 || 0 }}"
