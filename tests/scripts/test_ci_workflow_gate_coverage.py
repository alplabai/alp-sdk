# SPDX-License-Identifier: Apache-2.0
"""Workflow gates must be reached, point at real inputs, and not splice secrets.

Pins four review findings against `.github/workflows/`:

* pr-metadata-validate.yml hosts `check_vendor_ext_tags.py` and
  `check_public_header_purity.py`; nothing may skip either gate, or a
  header-only PR never runs it.
* pr-alp-build.yml matrix cells must name examples that exist, and every cell
  must carry its own `som` so each leg builds its own SoM.
* coverity.yml must not splice `secrets.*` into `run:` shell source.
* pr-static-analysis.yml cppcheck must be able to fail the job.
"""

from __future__ import annotations

import ast
import re
import shutil
import subprocess
import sys
from pathlib import Path

import pytest
import yaml

sys.path.insert(0, str(Path(__file__).resolve().parent))
from _metadata_validate_support import filter_reasons, skip_reasons  # noqa: E402

_REPO_ROOT = Path(__file__).resolve().parents[2]
_WF = _REPO_ROOT / ".github" / "workflows"


def _load(name: str) -> dict:
    return yaml.safe_load((_WF / name).read_text(encoding="utf-8"))


def _pattern_to_regex(pattern: str) -> re.Pattern[str]:
    """GitHub Actions path glob -> regex. `**` crosses `/`; `*` does not."""
    out = ""
    i = 0
    while i < len(pattern):
        if pattern.startswith("**", i):
            out += ".*"
            i += 2
        elif pattern[i] == "*":
            out += "[^/]*"
            i += 1
        else:
            out += re.escape(pattern[i])
            i += 1
    return re.compile(rf"^{out}$")


def _covered(probe: str, patterns: list[str]) -> bool:
    return any(
        _pattern_to_regex(p).match(probe) for p in patterns if not p.startswith("!")
    )


def test_metadata_validate_runs_the_header_gates_on_every_change() -> None:
    data = _load("pr-metadata-validate.yml")
    for gate in (
        "scripts/check_vendor_ext_tags.py",
        "scripts/check_public_header_purity.py",
    ):
        assert skip_reasons(data, gate) == []


def _detect_filter(name: str) -> list[str]:
    step = next(
        s
        for s in _load(name)["jobs"]["detect"]["steps"]
        if s.get("uses", "").startswith("dorny/paths-filter@")
    )
    return list(yaml.safe_load(step["with"]["filters"])["relevant"])


def test_metadata_validate_runs_every_gate_on_every_change() -> None:
    """#3184, #3186: the job hosts two gates that scan every workflow, and one
    that scans every tracked file, so nothing may skip any gate it runs."""
    data = _load("pr-metadata-validate.yml")
    runs = " ".join(s.get("run", "") for s in data["jobs"]["validate"]["steps"])
    for gate in (
        "scripts/check_workflow_expressions.py",
        "scripts/check_apt_bounded.py",
        "scripts/check_local_paths.py",
    ):
        assert gate in runs, f"{gate} moved; update this test"
    gates = sorted(set(re.findall(r"scripts/check_\w+\.py", runs)))
    gates.append(_VALIDATE_METADATA)
    assert {g: r for g in gates if (r := skip_reasons(data, g))} == {}


_VALIDATE_METADATA = "scripts/validate_metadata.py"


def _metadata_validate_steps(data: dict, text: str) -> list[dict]:
    steps = data["jobs"]["validate"]["steps"]
    hits = [s for s in steps if text in s.get("run", "")]
    assert hits, f"no step runs {text}; update this test"
    return hits


@pytest.mark.parametrize("seed", ["deleted", "or-true", "if", "continue-on-error"])
def test_a_disarmed_validate_metadata_step_is_caught(seed: str) -> None:
    data = _load("pr-metadata-validate.yml")
    (step,) = _metadata_validate_steps(data, _VALIDATE_METADATA)
    if seed == "deleted":
        data["jobs"]["validate"]["steps"].remove(step)
    elif seed == "or-true":
        step["run"] += " || true"
    else:
        step[seed] = True
    assert skip_reasons(data, _VALIDATE_METADATA)


def test_continue_on_error_on_any_validate_step_is_caught() -> None:
    count = len(_load("pr-metadata-validate.yml")["jobs"]["validate"]["steps"])
    # The pytest steps are among them.
    _metadata_validate_steps(_load("pr-metadata-validate.yml"), "-m pytest")
    for i in range(count):
        data = _load("pr-metadata-validate.yml")
        step = data["jobs"]["validate"]["steps"][i]
        step["continue-on-error"] = True
        assert filter_reasons(data), f"not caught on {step.get('name')!r}"


@pytest.mark.parametrize("where,key", [
    ("step", "if"), ("step", "continue-on-error"), ("job", "continue-on-error"),
])
def test_a_disarmed_metadata_validate_summary_is_caught(where: str, key: str) -> None:
    data = _load("pr-metadata-validate.yml")
    summary = data["jobs"]["summary"]
    (summary["steps"][0] if where == "step" else summary)[key] = True
    assert filter_reasons(data)


def _import_closure(entries: list[str]) -> set[str]:
    """Repo-relative scripts/ files `entries` import, transitively, counting
    lazy (in-function) imports."""
    scripts = _REPO_ROOT / "scripts"
    seen: set[Path] = set()
    todo = [_REPO_ROOT / e for e in entries]
    while todo:
        path = todo.pop()
        if path in seen:
            continue
        seen.add(path)
        package = path.relative_to(scripts).parent.parts
        names = []
        for node in ast.walk(ast.parse(path.read_text(encoding="utf-8"))):
            if isinstance(node, ast.Import):
                names += [a.name for a in node.names]
            elif isinstance(node, ast.ImportFrom):
                base = list(package[: len(package) - node.level + 1]) if node.level else []
                base += [node.module] if node.module else []
                names += [".".join([*base, a.name]) for a in node.names]
        for name in names:
            parts = name.split(".")
            for i in range(1, len(parts) + 1):
                target = scripts.joinpath(*parts[:i])
                todo += [
                    c
                    for c in (target.with_suffix(".py"), target / "__init__.py")
                    if c.is_file()
                ]
    return {p.relative_to(_REPO_ROOT).as_posix() for p in seen}


def test_generated_files_filter_covers_every_generator_import() -> None:
    """#3184: a generator's output can change through any module it imports, so
    the filter must list those modules, not only the generator."""
    runs = " ".join(
        s.get("run", "") for s in _load("pr-generated-files.yml")["jobs"]["check"]["steps"]
    )
    generators = sorted(set(re.findall(r"scripts/gen_\w+\.py", runs)))
    assert "scripts/gen_portability_matrix.py" in generators
    # gen_portability_matrix.py runs alp_project.py as a subprocess.
    closure = _import_closure([*generators, "scripts/alp_project.py"])
    assert "scripts/alp_project_emit/dts.py" in closure, "import tracing is broken"
    patterns = _detect_filter("pr-generated-files.yml")
    assert sorted(f for f in closure if not _covered(f, patterns)) == []


def test_alp_build_matrix_cells_use_existing_examples_and_distinct_soms() -> None:
    job = _load("pr-alp-build.yml")["jobs"]["alp-build"]
    cells = job["strategy"]["matrix"]["include"]
    assert cells, "matrix has no cells"
    seen = set()
    for cell in cells:
        board = _REPO_ROOT / cell["example"] / "board.yaml"
        assert board.is_file(), f"{cell} points at a missing example"
        assert re.fullmatch(r"E1M-[A-Z0-9]+", cell["som"])
        key = (cell["som"], cell["scenario"])
        assert key not in seen, f"duplicate matrix cell {key}"
        seen.add(key)
    # The SoM must actually reach the orchestrator input.
    pick = next(s for s in job["steps"] if s.get("id") == "pick")
    assert pick["env"]["SOM"] == "${{ matrix.som }}"
    assert "E1M-AEN701" in {c["som"] for c in cells}


def test_alp_build_has_no_silent_skip_gate() -> None:
    text = (_WF / "pr-alp-build.yml").read_text(encoding="utf-8")
    assert "present=false" not in text
    assert "steps.gate.outputs.present" not in text


def test_coverity_does_not_splice_secrets_into_shell() -> None:
    jobs = _load("coverity.yml")["jobs"]
    assert jobs
    for name, job in jobs.items():
        for step in job["steps"]:
            run = step.get("run")
            if run:
                assert "${{ secrets." not in run, (
                    f"{name}: step {step.get('name')!r} splices a secret into run:"
                )


def _cppcheck_gate_tail() -> str:
    job = _load("pr-static-analysis.yml")["jobs"]["cppcheck"]
    run = next(s["run"] for s in job["steps"] if s.get("name") == "Run cppcheck")
    marker = "|| true\n"
    assert marker in run, "cppcheck invocation no longer ends in '|| true'"
    return run.split(marker, 1)[1]


def test_cppcheck_step_fails_on_error_severity(tmp_path: Path) -> None:
    bash = shutil.which("bash")
    if bash is None:
        pytest.skip("bash not available")
    tail = _cppcheck_gate_tail()
    head = '<?xml version="1.0"?><results><errors>'
    bad = head + '<error id="nullPointer" severity="error" msg="x"/></errors></results>'
    ok = (
        head
        + '<error id="unusedVariable" severity="style" msg="x"/></errors></results>'
    )

    def run(xml: str) -> int:
        (tmp_path / "cppcheck.xml").write_text(xml, encoding="utf-8")
        return subprocess.run(
            [bash, "-c", tail],
            cwd=tmp_path,
            capture_output=True,
            check=False,
        ).returncode

    assert run(bad) != 0
    assert run(ok) == 0
    # A crashed cppcheck leaves an empty (or no) report: that must fail too.
    assert run("") != 0
    (tmp_path / "cppcheck.xml").unlink()
    assert (
        subprocess.run(
            [bash, "-c", tail], cwd=tmp_path, capture_output=True, check=False
        ).returncode
        != 0
    )


def test_cppcheck_baseline_suppressions_are_scoped() -> None:
    job = _load("pr-static-analysis.yml")["jobs"]["cppcheck"]
    run = next(s["run"] for s in job["steps"] if s.get("name") == "Run cppcheck")
    for needed in (
        "syntaxError",
        "unknownMacro",
        "ctuOneDefinitionRuleViolation",
        "comparePointers",
    ):
        assert f"--suppress={needed}" in run, needed


def test_test_coverage_audit_uses_fail_on_gaps() -> None:
    jobs = _load("pr-metadata-validate.yml")["jobs"]
    hits = []
    for job in jobs.values():
        for step in job["steps"]:
            r = step.get("run", "")
            if "check_test_coverage.py" in r:
                hits.append(r)
    assert hits and all("--fail-on-gaps" in r for r in hits)


def test_metadata_validate_summary_is_requireable() -> None:
    """#2972: `metadata-validate · all` must report on pull_request, push and
    merge_group, so branch protection can require it without hanging the queue
    (#1415) or blocking PRs (#1474). #3186: `validate` runs on all of them.
    The verdict script itself is executed in
    test_required_contexts_run_on_dev_prs.py."""
    data = _load("pr-metadata-validate.yml")
    assert filter_reasons(data) == []

    jobs = data["jobs"]
    # No `detect` or other job whose result could excuse a skip.
    assert set(jobs) == {"validate", "summary"}
    summary = jobs["summary"]
    assert summary["name"] == "metadata-validate · all"
    assert "${{" not in summary["name"], "required context name must be static"
    assert summary["if"].replace(" ", "") == "always()"
    assert set(summary["needs"]) == {"validate"}

    (verdict,) = summary["steps"]
    assert verdict["env"] == {"VALIDATE_RESULT": "${{ needs.validate.result }}"}
    run = verdict["run"]
    assert "exit 1" in run
    # any result other than success falls through to exit 1
    assert re.search(r"\*\)\s+echo \"::error::validate concluded", run)


def test_doc_drift_summary_is_requireable() -> None:
    """#2972: `doc-drift · all` must report on pull_request, push and
    merge_group so branch protection can require it."""
    data = _load("pr-doc-drift.yml")
    triggers = data.get("on", data.get(True))
    assert "merge_group" in triggers
    for t in ("pull_request", "push"):
        assert "paths" not in triggers[t]

    jobs = data["jobs"]
    summary = jobs["summary"]
    assert summary["name"] == "doc-drift · all"
    assert "${{" not in summary["name"]
    assert summary["if"].replace(" ", "") == "always()"
    assert set(summary["needs"]) == {"doc-drift"}
    # the gate job must not be skipped on merge_group
    assert "if" not in jobs["doc-drift"]
    run = summary["steps"][0]["run"]
    assert "exit 1" in run
    assert re.search(r"\*\)\s+echo \"::error::doc-drift concluded", run)



def test_python_smoke_runs_in_the_merge_queue() -> None:
    """`python-smoke · all` is required on dev (#2972): the queue runs the
    ubuntu pytest leg on the rebased content, and the summary fails a
    merge_group skip instead of passing it."""
    jobs = _load("cross-platform-zephyr.yml")["jobs"]
    smoke = jobs["python-smoke"]
    assert "!= 'merge_group'" not in smoke["if"]
    assert "needs.detect.outputs.relevant == 'true'" in smoke["if"]
    # The queue leg is capped to ubuntu-latest.
    os_expr = smoke["strategy"]["matrix"]["os"]
    assert "github.event_name == 'merge_group'" in os_expr
    assert 'fromJSON(\'["ubuntu-latest"]\')' in os_expr
    verdict = " ".join(str(st.get("run", "")) for st in jobs["summary"]["steps"])
    skipped_branch = verdict[verdict.index("skipped)"):verdict.index("*)")]
    # A skip is legitimate only when detect succeeded and found nothing,
    # on pull_request / push / merge_group; anything else reaches `exit 1`.
    assert '= "merge_group"' in skipped_branch
    assert '"${DETECT_RESULT}" = "success"' in skipped_branch
    assert "exit 1" in skipped_branch


def _assert_requireable(
    name: str,
    ctx: str,
    *,
    not_in_needs: frozenset[str] = frozenset(),
    skip_on_merge_group: frozenset[str] = frozenset(),
    detect_on_merge_group: bool = True,
) -> tuple[dict, str]:
    """Shared #2972 shape check; returns (jobs, concatenated verdict script)."""
    data = _load(name)
    triggers = data.get("on", data.get(True))
    assert "merge_group" in triggers, f"{name}: no merge_group trigger (#1415)"
    for t in ("pull_request", "push"):
        if t in triggers:
            assert "paths" not in (triggers[t] or {}), f"{name}: {t} must be unfiltered"
    assert data["concurrency"]["group"].endswith("${{ github.ref }}")

    jobs = data["jobs"]
    summary = jobs["summary"]
    assert summary["name"] == ctx
    assert "${{" not in summary["name"], "required context name must be static"
    assert summary["if"].replace(" ", "") == "always()"
    gate_jobs = set(jobs) - {"summary", "detect"}
    assert set(summary["needs"]) == (gate_jobs - not_in_needs) | {"detect"}
    # detect carries the path list; real jobs run on merge_group.
    assert any(
        s.get("uses", "").startswith("dorny/paths-filter@")
        for s in jobs["detect"]["steps"]
    )
    for job in gate_jobs - skip_on_merge_group:
        cond = jobs[job]["if"]
        assert "== 'merge_group'" not in cond, f"{name}:{job} must be path-filtered in the queue"
        assert "needs.detect.outputs.relevant == 'true'" in cond
    if detect_on_merge_group:
        assert "merge_group" not in jobs["detect"]["if"].replace("!=", "")
        assert "merge_group.base_sha" in str(jobs["detect"]["steps"])
    run = " ".join(str(s.get("run", "")) for s in summary["steps"])
    assert "exit 1" in run and "failure|cancelled" in run
    return jobs, run


def test_generated_files_summary_is_requireable() -> None:
    _, run = _assert_requireable("pr-generated-files.yml", "generated-files · all")
    assert '= "merge_group"' in run and '"${DETECT_RESULT}" = "success"' in run


def test_doxygen_summary_is_requireable() -> None:
    _, run = _assert_requireable("pr-doxygen.yml", "doxygen · all")
    assert '= "merge_group"' in run and '"${DETECT_RESULT}" = "success"' in run


def test_tan_build_summary_is_requireable() -> None:
    _, run = _assert_requireable("pr-tan-build.yml", "tan-build · all")
    assert '= "merge_group"' in run and '"${DETECT_RESULT}" = "success"' in run


def test_plain_cmake_summary_is_requireable() -> None:
    jobs, run = _assert_requireable(
        "pr-plain-cmake.yml",
        "plain-cmake · all",
        # abidiff is advisory (docs/ci/README.md) and skipped in the queue.
        not_in_needs=frozenset({"abidiff"}),
        skip_on_merge_group=frozenset({"abidiff"}),
    )
    # a merge_group skip passes only when detect succeeded and found nothing
    assert '"merge_group"' in run and 'DETECT_RESULT"] == "success"' in run
    assert "!= 'merge_group'" in jobs["abidiff"]["if"]
    # queue cost cap: the add_subdirectory consumer runs only its `none` leg
    assert "merge_group" in jobs["consumer-add-subdirectory"]["strategy"]["matrix"]["som"]


def test_abi_snapshot_summary_is_requireable() -> None:
    jobs, run = _assert_requireable(
        "pr-abi-snapshot.yml",
        "abi-snapshot · all",
        skip_on_merge_group=frozenset({"snapshot-diff"}),
        detect_on_merge_group=False,  # PR-to-main diff only; see below
    )
    data = _load("pr-abi-snapshot.yml")
    triggers = data.get("on", data.get(True))
    # PR trigger keeps its main/release/** branch semantics.
    assert triggers["pull_request"]["branches"] == ["main", "release/**"]
    # The diff is PR-only; on merge_group the summary passes explicitly
    # ("not applicable") rather than hanging or silently skipping.
    assert "github.event_name == 'pull_request'" in jobs["snapshot-diff"]["if"]
    assert "not applicable on merge_group" in run


def test_every_push_or_queue_detect_checks_out_before_dorny() -> None:
    """dorny/paths-filter diffs with git on push/merge_group; with no checkout
    it dies with `not a git repository` (exit 128) and the required summary
    goes red on every push. Every `detect` that can run on those events must
    check out (full history) BEFORE the filter step; merge_group must also
    pass the queue's base_sha."""
    checked = set()
    for wf in sorted(_WF.glob("*.yml")):
        data = yaml.safe_load(wf.read_text(encoding="utf-8"))
        job = (data.get("jobs") or {}).get("detect")
        if not job:
            continue
        steps = job["steps"]
        idx = [
            i for i, s in enumerate(steps)
            if s.get("uses", "").startswith("dorny/paths-filter@")
        ]
        if not idx:
            continue
        triggers = data.get("on", data.get(True))
        cond = str(job.get("if", ""))
        runs_on_push = "push" in triggers
        # detect runs on the queue unless its `if:` excludes it (`== 'pull_request'`
        # only, or `!= 'merge_group'`).
        runs_on_queue = "merge_group" in triggers and (
            not cond or ("!=" in cond and "!= 'merge_group'" not in cond)
        )
        if not (runs_on_push or runs_on_queue):
            continue
        checked.add(wf.name)
        co = [
            s for s in steps[: idx[0]]
            if s.get("uses", "").startswith("actions/checkout@")
        ]
        assert co, f"{wf.name}: detect runs on push/merge_group without a checkout"
        assert co[0].get("with", {}).get("fetch-depth") == 0, wf.name
        assert "'pull_request'" not in co[0].get("if", "").replace("!= 'pull_request'", ""), wf.name
        with_ = steps[idx[0]]["with"]
        if runs_on_queue:
            assert "merge_group.base_sha" in str(with_), wf.name
        if runs_on_push:
            # an empty base on push diffs the default branch, false-passing main
            assert "github.event.before" in str(with_.get("base", "")), wf.name
    # pr-metadata-validate.yml has no detect job (#3186).
    assert checked >= {
        "cross-platform-zephyr.yml",
        "pr-doxygen.yml",
        "pr-generated-files.yml",
        "pr-plain-cmake.yml",
        "pr-tan-build.yml",
    }
