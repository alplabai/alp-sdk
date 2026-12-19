# Copyright 2026 Alp Lab AB
# SPDX-License-Identifier: Apache-2.0
"""Shared check: can a gate in `pr-metadata-validate.yml` be skipped? (#3186)

The `validate` job has no path filter, so a gate runs on every change to its
inputs as long as its step exists and nothing can skip the step or the job.

Detected: narrowed or missing triggers; a paths-filter / changed-files action;
`if`, `needs`, `strategy` or `continue-on-error` on `validate`;
`continue-on-error` on any of its steps, on `summary` or on its steps; `if` on
a summary step; and, for a given gate script, a missing step, an `if`, or
anything but the bare command.

NOT detected: shell logic. A step that computes a skip itself, such as an
inline `git diff` that writes a flag to `$GITHUB_ENV`, or a script that decides
to do nothing, passes these checks and needs review by a person.
"""

from __future__ import annotations

import re
from pathlib import Path

import yaml

REPO = Path(__file__).resolve().parents[2]
WORKFLOW = REPO / ".github" / "workflows" / "pr-metadata-validate.yml"


def load_workflow() -> dict:
    return yaml.safe_load(WORKFLOW.read_text(encoding="utf-8"))


def filter_reasons(doc: dict) -> list[str]:
    """Workflow- and job-level ways to skip a change or hide a failure (see
    the module docstring for what is not detected)."""
    out = []
    triggers = doc.get("on", doc.get(True))
    for event in ("pull_request", "push", "merge_group", "workflow_dispatch"):
        if event not in triggers:
            out.append(f"no {event} trigger")
    for event in ("pull_request", "push"):
        conf = triggers.get(event) or {}
        if conf != {"branches": ["main", "dev"]}:
            out.append(f"{event} is narrowed: {conf}")
    if triggers.get("merge_group"):
        out.append(f"merge_group is narrowed: {triggers['merge_group']}")
    for name, job in doc["jobs"].items():
        for step in job.get("steps", []):
            uses = step.get("uses", "")
            if re.search(r"paths-filter|changed-files", uses):
                out.append(f"job {name} uses a change filter: {uses}")
    for key in ("if", "needs", "continue-on-error", "strategy"):
        if key in doc["jobs"]["validate"]:
            out.append(f"validate has `{key}:`")
    summary = doc["jobs"]["summary"]
    if "continue-on-error" in summary:
        out.append("summary has `continue-on-error:`")
    for name, keys in (
        ("validate", ("continue-on-error",)),
        ("summary", ("if", "continue-on-error")),
    ):
        for step in doc["jobs"][name]["steps"]:
            label = step.get("name") or step.get("uses")
            out += [f"{name} step {label!r} has `{k}:`" for k in keys if k in step]
    return out


def skip_reasons(doc: dict, script: str) -> list[str]:
    """Why `script` might not run, or might not fail the job, on some change."""
    out = filter_reasons(doc)
    steps = [
        s for s in doc["jobs"]["validate"]["steps"] if script in s.get("run", "")
    ]
    if not steps:
        out.append(f"no validate step runs {script}")
    for step in steps:
        # The bare command, so nothing like `|| true` can hide a failure.
        command = rf"python3 {re.escape(script)}( --[\w-]+)*"
        if not re.fullmatch(command, step["run"].strip()):
            out.append(f"{script} is not run as a plain command: {step['run']!r}")
        # `continue-on-error` is caught for every step by filter_reasons().
        if "if" in step:
            out.append(f"the {script} step has `if:`")
    return out
