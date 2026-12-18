# Copyright 2026 Alp Lab AB
# SPDX-License-Identifier: Apache-2.0
"""Shared check: can a gate in `pr-metadata-validate.yml` be skipped? (#3186)

The `validate` job has no path filter, so a gate runs on every change to its
inputs as long as its step exists and nothing can skip the step or the job.
`skip_reasons()` lists everything that could; the tests assert it is empty.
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
    """Every way the workflow or its `validate` job could skip a change."""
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
        for key in ("if", "continue-on-error"):
            if key in step:
                out.append(f"the {script} step has `{key}:`")
    return out
