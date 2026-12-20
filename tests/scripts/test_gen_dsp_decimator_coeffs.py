"""Unit tests for scripts/gen_dsp_decimator_coeffs.py's --check mode (#2134).

Covers: the committed src/dsp_decimator.c tables match the generator's design
(the everyday case), and --check actually notices when they DON'T -- a check
that only ever exercises the "matches" path is exactly the proxy-check defect
class (a check that looks right but never watched the negative case fail).
"""

import os
import subprocess
import sys
from pathlib import Path

import pytest

pytest.importorskip("numpy")

import gen_dsp_decimator_coeffs as gen  # noqa: E402  (scripts/ on sys.path via conftest)

REPO = Path(__file__).resolve().parents[2]
SCRIPT = REPO / "scripts" / "gen_dsp_decimator_coeffs.py"


def test_check_passes_on_committed_dispatch_c():
    proc = subprocess.run(
        [sys.executable, str(SCRIPT), "--check"],
        capture_output=True,
        text=True,
        encoding="utf-8",
        env={**os.environ, "PYTHONIOENCODING": "utf-8"},
    )
    assert proc.returncode == 0, proc.stderr


def test_check_fails_when_a_tap_is_wrong(tmp_path):
    """Prove --check actually reads the tables, not just their presence:
    corrupt a single tap in the committed dsp_decimator.c (copied to a scratch
    dir) and confirm --check goes red on it."""
    src = REPO / "src" / "dsp_decimator.c"
    text = src.read_text(encoding="utf-8")
    corrupted = text.replace(
        f"_alp_dsp_decim_coeffs_r3[1u + ALP_DSP_DECIMATOR_TAPS] = {{\n{gen.PAD_LINE}\n\t1, 0, -2,",
        f"_alp_dsp_decim_coeffs_r3[1u + ALP_DSP_DECIMATOR_TAPS] = {{\n{gen.PAD_LINE}\n\t1, 0, -3,",
        1,
    )
    assert corrupted != text, "fixture string not found in src/dsp_decimator.c -- update the test"
    _assert_check_fails(tmp_path, corrupted)


def test_check_fails_when_the_pad_tap_is_not_zero(tmp_path):
    """The CMSIS-DSP path runs the leading pad tap as a real tap, so a
    non-zero pad must fail --check too."""
    src = REPO / "src" / "dsp_decimator.c"
    text = src.read_text(encoding="utf-8")
    corrupted = text.replace(
        f"_alp_dsp_decim_coeffs_r2[1u + ALP_DSP_DECIMATOR_TAPS] = {{\n{gen.PAD_LINE}",
        f"_alp_dsp_decim_coeffs_r2[1u + ALP_DSP_DECIMATOR_TAPS] = {{\n"
        f"{gen.PAD_LINE.replace('0,', '1,', 1)}",
        1,
    )
    assert corrupted != text, "fixture string not found in src/dsp_decimator.c -- update the test"
    _assert_check_fails(tmp_path, corrupted)


def test_check_fails_when_the_pad_tap_is_missing(tmp_path):
    """A table that lost its pad line still compiles (C zero-fills the
    last element) and still holds the 135 design taps, but every tap the
    portable path reads shifts by one -- --check must catch it."""
    src = REPO / "src" / "dsp_decimator.c"
    text = src.read_text(encoding="utf-8")
    corrupted = text.replace(
        f"_alp_dsp_decim_coeffs_r4[1u + ALP_DSP_DECIMATOR_TAPS] = {{\n{gen.PAD_LINE}\n",
        "_alp_dsp_decim_coeffs_r4[1u + ALP_DSP_DECIMATOR_TAPS] = {\n",
        1,
    )
    assert corrupted != text, "fixture string not found in src/dsp_decimator.c -- update the test"
    _assert_check_fails(tmp_path, corrupted)


def _assert_check_fails(tmp_path, corrupted):
    scratch = tmp_path / "src"
    scratch.mkdir()
    (scratch / "dsp_decimator.c").write_text(corrupted, encoding="utf-8")

    old_dispatch_c = gen.DECIMATOR_C
    gen.DECIMATOR_C = scratch / "dsp_decimator.c"
    try:
        assert gen.check() == 1
    finally:
        gen.DECIMATOR_C = old_dispatch_c


def test_check_reports_ok_for_every_supported_ratio(capsys):
    assert gen.check() == 0
    out = capsys.readouterr().out
    for ratio in gen.RATIOS:
        assert str(ratio) in out
