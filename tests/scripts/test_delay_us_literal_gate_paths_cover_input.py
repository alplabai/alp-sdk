# SPDX-License-Identifier: Apache-2.0
"""check_delay_us_literal.py must run on every change to its inputs.

`scripts/check_delay_us_literal.py` (#1621) walks `chips/**` looking for a
fixed-literal `alp_delay_us(N>=1000)`. Its step lives in the `validate` job
of `pr-metadata-validate.yml`.

That job used to have a path filter, which once listed `include/alp/chips/**`
but not `chips/**` itself, and not the gate script -- so a PR that
reintroduced the busy-wait in a chip driver, or edited the gate script alone,
never ran the gate. The filter is gone (#3186), so the property is now: the
step exists, and neither it nor the job can be skipped.

Same defect class as #1487/#1528/#1585 (a check that exists but is not
reached) -- see tests/scripts/test_doxygen_paths_cover_input.py.
"""

from __future__ import annotations

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent))
from _metadata_validate_support import REPO, load_workflow, skip_reasons  # noqa: E402

_GATE = "scripts/check_delay_us_literal.py"

_INPUTS = [
    "chips/st7789/st7789.c",
    _GATE,
]


def test_delay_us_gate_runs_on_every_change() -> None:
    for path in _INPUTS:
        assert (REPO / path).is_file(), f"{path} moved; update this test"
    assert skip_reasons(load_workflow(), _GATE) == []


@pytest.mark.parametrize("event", ["pull_request", "push"])
def test_detector_catches_a_seeded_gap(event: str) -> None:
    """Guard the guard: a filter without `chips/**` must be reported for
    either trigger."""
    doc = load_workflow()
    doc.get("on", doc.get(True))[event]["paths"] = ["include/alp/chips/**"]
    assert skip_reasons(doc, _GATE)
