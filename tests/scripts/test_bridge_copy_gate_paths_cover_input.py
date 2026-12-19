# SPDX-License-Identifier: Apache-2.0
"""check_cc3501e_bridge_copies.py must run on every change to its inputs.

`scripts/check_cc3501e_bridge_copies.py` (#2163) grades every copy of the
`cc3501e_bridge.c` / `cc3501e_bridge.h` PAIR under `examples/**` against the
canonical pair. Its step lives in the `validate` job of
`pr-metadata-validate.yml`.

That job used to have a path filter, which listed `examples/**/*.c` but not
`examples/**/*.h`, and not the gate script itself -- so a PR that drifted a
`cc3501e_bridge.h` copy, or edited the gate alone, never ran the gate. The
filter is gone (#3186), so the property is now: the step exists, and neither
it nor the job can be skipped.

Same defect class as #1487/#1528/#1585/#1621 (a check that exists but is not
reached) -- see tests/scripts/test_delay_us_literal_gate_paths_cover_input.py.
"""

from __future__ import annotations

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent))
from _metadata_validate_support import REPO, load_workflow, skip_reasons  # noqa: E402

_GATE = "scripts/check_cc3501e_bridge_copies.py"

#: BOTH halves of the pair, plus the gate itself. The header is the one the
#: old filter missed.
_INPUTS = [
    "examples/aen/aen-cc3501e-bringup/src/cc3501e_bridge.h",
    "examples/aen/aen-cc3501e-bringup/src/cc3501e_bridge.c",
    "examples/peripheral-io/alp-console/src/cc3501e_bridge.h",
    _GATE,
]


def test_bridge_copy_gate_runs_on_every_change() -> None:
    for path in _INPUTS:
        assert (REPO / path).is_file(), f"{path} moved; update this test"
    assert skip_reasons(load_workflow(), _GATE) == []


@pytest.mark.parametrize("event", ["pull_request", "push"])
def test_detector_catches_a_seeded_gap(event: str) -> None:
    """Guard the guard: the exact gap that shipped, a filter listing only the
    .c half, must be reported for either trigger."""
    doc = load_workflow()
    doc.get("on", doc.get(True))[event]["paths"] = ["examples/**/*.c"]
    assert skip_reasons(doc, _GATE)
