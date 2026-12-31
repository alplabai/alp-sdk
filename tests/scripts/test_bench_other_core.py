# SPDX-License-Identifier: Apache-2.0
"""alp-sdk#3331 -- every script in scripts/bench/aen/ that writes MRAM through J-Link
holds the other M55 first, proves it, and ends in a state that it names.

No probe is touched: `_aen_port_support.py` stands in for the debug port. It shows
what the scripts do, not that the board does the same."""
from __future__ import annotations

import json
import os
import re
import shlex
import shutil
import signal
import subprocess
import sys
import time
from pathlib import Path

import pytest

from tests.scripts import _aen_port_support as model
from tests.scripts import test_bench_watchdog_off as wdt
from tests.scripts import test_flowd_review_round3 as r3

sys.path.insert(0, str(wdt.BENCH))
import other_core as oc  # noqa: E402

HP, HE = oc.PORTS["m55_hp"], oc.PORTS["m55_he"]
#: With the reset in the write session; in a session of its own; without one.
IN_WRITE, AFTER_WRITE = (r3.FJ, r3.HP, r3.MX, r3.NPU, r3.REL), (r3.DUAL, r3.FW)
HOLD = ["READ", "HOLD", "READ", "WRITE halted=True"]


# --- the lines ---------------------------------------------------------------

_OPEN = """si SWD|speed 1000|SWDSelect|SWDReadDP 0|ReadDP 1|WriteDP 0 0x0000001E|WriteDP 2 0x00000000
WriteDP 1 0x50000000|Sleep 50|ReadDP 1"""
_AIM = """WriteDP 2 0x00200D00|WriteDP 2 0x00200D00|WriteAP 0 0x03000002|WriteAP 0 0x03000002|ReadAP 0|ReadDP 3
WriteAP 1 0xE000EDF0|ReadAP 3|ReadDP 3|WriteAP 1 0xE000EDF0|WriteAP 1 0xE000EDF0|ReadAP 1|ReadDP 3"""
#: The lines of `tan flash` (tan-cli#1825) and of the board test. Another line needs
#: another board test.
LINES = {
    "read": f"""{_OPEN}|WriteDP 2 0x00200DF0|ReadAP 3|ReadDP 3|ReadAP 2|ReadDP 3|WriteDP 2 0x00200D00
ReadAP 0|ReadDP 3|WriteAP 0 0x03000002|ReadAP 0|ReadDP 3|WriteAP 1 0xE000ED00|ReadAP 1|ReadDP 3|ReadAP 3|ReadDP 3
WriteAP 1 0xE001E014|ReadAP 3|ReadDP 3|WriteAP 1 0xE000EDF0|ReadAP 1|ReadDP 3|ReadAP 3|ReadDP 3|ReadDP 1|exit""",
    "hold": f"""{_OPEN}|{_AIM}|WriteAP 3 0xA05F0003|ReadDP 3|ReadAP 3|ReadDP 3|Sleep 1000|ReadAP 3|ReadDP 3
ReadDP 1|exit""",
    "release": f"{_OPEN}|{_AIM}|WriteAP 3 0xA05F0000|ReadDP 3|ReadAP 3|ReadDP 3|ReadDP 1|exit",
}


@pytest.mark.parametrize("kind", LINES)
def test_the_lines(kind: str) -> None:
    assert oc.script(kind, HP).splitlines() == re.split(r"[|\n]", LINES[kind])
    assert oc.script(kind, HE) == oc.script(kind, HP).replace("0x00200D", "0x00300D")
    assert not re.search(r"connect|device|0x00040|RSetType", oc.script(kind, HP))


@pytest.mark.parametrize("kind", ["hold", "release"])
def test_the_key_reaches_no_other_register_when_a_line_has_no_effect(kind: str) -> None:
    """J-Link goes on after a failed line."""
    lines = oc.script(kind, HP).splitlines()
    for lost in range(len(lines)):
        for select, tar in ((0x00300D00, 0xE001E014), (0x00200D00, 0xE000ED04)):
            port = model.Port()
            port.select, port.tar = select, tar  # of the session before
            port.session(lines[:lost] + lines[lost + 1:])
            assert {at for at, _word in port.writes} <= {oc.DHCSR}, lines[lost]


def test_the_cores_are_those_of_the_soc_metadata() -> None:
    text = wdt.E8.read_text(encoding="utf-8")
    json.loads(text)
    for core in ("m55_hp", "m55_he"):
        found = re.search(rf'"SRAM\d_{core.upper()}_DTCM": (\d+)', text)
        assert found and int(found[1]) == oc.PORTS[core].dtcm_kb


# --- the verdicts ------------------------------------------------------------

def _run(port: model.Port, kind: str) -> str:
    return port.session(["exec DisableAutoUpdateFW", *oc.script(kind, HP).splitlines()])


def _port(*knobs: str) -> model.Port:
    return model.Port(set(knobs))


def test_read_hold_read_release() -> None:
    port = _port()
    assert oc.judge_look(HP, [(0, _run(port, "read"))]).state == "proven"
    assert oc.judge_held(HP, _run(port, "read"), 0).state == "free"
    hold = oc.judge_hold(HP, _run(port, "hold"), 0)
    assert (hold.state, hold.before) == ("halt-taken", 0x01150000)
    assert oc.judge_held(HP, _run(port, "read"), 0).state == "held"
    assert oc.judge_release(HP, _run(port, "release"), 0).state == "free"
    assert oc.judge_held(HP, _run(port, "read"), 0).state == "free"


def test_no_verdict_is_good_when_any_line_or_answer_is_lost_or_wrong() -> None:
    port = _port()
    _run(port, "hold")
    for kind, judge, good in (("read", oc.judge_held, "held"), ("hold", oc.judge_hold, "halt-taken")):
        lines = _run(port, kind).splitlines()
        first = lines.index("J-Link>SWDSelect")
        assert judge(HP, "\n".join(lines), 0).state == good
        for at in range(first, len(lines)):
            text = "\n".join(lines[:at] + lines[at + 1:])
            assert judge(HP, text, 0).state != good, lines[at]
            if " register " in lines[at]:
                for wrong in ("Reading failed.", re.sub(r"0x\w{8}", "0x12345678", lines[at])):
                    text = "\n".join(lines[:at] + [wrong] + lines[at + 1:])
                    before = lines[at - 1].endswith(("ReadDP 1", "SWDReadDP 0"))
                    after_write = lines[at - 2].startswith("Writing AP register 3")
                    if not after_write and (not before or wrong == "Reading failed."):
                        assert judge(HP, text, 0).state != good, (lines[at - 1], wrong)


def test_a_session_that_did_not_end_or_reset_the_board_proves_nothing() -> None:
    port = _port()
    _run(port, "hold")
    text = _run(port, "read")
    assert oc.judge_held(HP, text, 0).state == "held"
    assert oc.judge_held(HP, text, 1).state == "not-proven"
    assert oc.judge_held(HP, text + "Segmentation fault\n", 0).state == "not-proven"
    assert oc.judge_held(HP, text + text, 0).state == "not-proven"
    noisy = text.replace("J-Link>ReadDP 1\n", "J-Link>ReadDP 1\nExecuting connect under reset\n", 1)
    assert "reset the board" in oc.judge_held(HP, noisy, 0).reason
    unknown = re.sub(r"(?m)^(J-Link>.*)$", r"\1\nNote: a line of a later version, 0x12345678", text)
    assert oc.judge_held(HP, unknown, 0).state == "held"


def test_a_reset_after_the_hold_shows() -> None:
    port = _port("keeps")
    _run(port, "hold")
    port.restart()
    found = oc.judge_held(HP, _run(port, "read"), 0)
    assert (found.state, found.reason) == ("not-proven", "the core was reset")


@pytest.mark.parametrize("knob,state", [("off", "no-answer"), ("fail", "no-answer"),
                                        ("size", "not-proven"), ("part", "not-proven")])
def test_looks(knob: str, state: str) -> None:
    port = _port(knob)
    looks = [(0, _run(port, "read")) for _ in range(oc.LOOKS)]
    assert [oc.judge_look(HP, looks[:n]).state for n in range(1, oc.LOOKS)] == ["again"] * (oc.LOOKS - 1)
    assert oc.judge_look(HP, looks).state == state


def test_another_rom_table_is_not_this_core(monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setitem(model.IDENTITY, "2", 0xE00FE003)
    found = oc.judge_read(HP, _run(_port(), "read"), 0)
    assert (found.state, found.reason) == ("not-proven", "BASE is 0xE00FE003")


def _recorded() -> str:
    return (Path(__file__).parent / "fixtures" / "jlink" / "other-core-silent-v1016.txt").read_text(encoding="utf-8")


def test_the_recorded_silence_of_a_core_without_a_program() -> None:
    """The one real answer of this kind: `ReadAP` fails, but `ReadDP 3` gives 0x00000000."""
    text = _recorded()
    look = oc.judge_read(HP, text, 0)
    assert (look.state, look.was_reset) == ("silent-once", None)
    assert [oc.judge_look(HP, [(0, text)] * n).state for n in (1, 2, 3)] == ["again", "again", "no-answer"]
    # It is silence, but never a held or a halted core.
    assert oc.judge_held(HP, text, 0).state == "not-proven"


@pytest.mark.parametrize("at", range(oc.LOOKS))
@pytest.mark.parametrize("change", [
    lambda text: _run(_port("off"), "read"),
    lambda text: text.replace("Reading failed.", "Reading AP register 3 = 0x34770008 (0 read repetitions needed)", 1),
    lambda text: text.replace("Read DP register 0 = 0x4C013477", "Read DP register 0 = 0x4C013478"),
    lambda text: text.replace("Reading failed.\n", "", 1),
    lambda text: text.replace("Script processing completed.", ""),
], ids=["other silence", "one answer", "other chip", "lost line", "no end"])
def test_one_look_that_differs_from_the_recorded_silence(change, at: int) -> None:
    looks = [(0, _recorded())] * oc.LOOKS
    looks[at] = (0, change(_recorded()))
    assert looks[at] != looks[at - 1]
    assert oc.judge_look(HP, looks).state in ("not-proven", "again")


def test_looks_that_do_not_agree_prove_nothing() -> None:
    off, fail = (0, _run(_port("off"), "read")), (0, _run(_port("fail"), "read"))
    assert oc.judge_look(HP, [off, off, fail]).state == "not-proven"
    assert oc.judge_look(HP, [off, (0, ""), off]).state == "not-proven"
    assert oc.judge_look(HP, [off, off, (0, _run(_port(), "read"))]).state == "proven"


# --- the scripts -------------------------------------------------------------

IN_WRITE_ROWS = [row for row in wdt.FLOWD if row[0] in IN_WRITE]
_WITH_RESET = pytest.mark.parametrize("script,args,build", wdt.FLOWD[:-1], ids=[row[0] for row in wdt.FLOWD[:-1]])

def _writer(tmp_path: Path, script: str, args: list[str], build, **env: str) -> tuple[int, str, list[str], bool]:
    """Exit code, output, what the M55-HP saw, and whether it is halted at the end."""
    rc, out, _lines = wdt._flowd(tmp_path, script, args, build, **env)
    log, state = tmp_path / "port.log", tmp_path / "port.json"
    seen = log.read_text(encoding="utf-8").splitlines() if log.exists() else []
    return rc, out, seen, state.exists() and json.loads(state.read_text(encoding="utf-8"))["halted"]


def _refused(script: str) -> int:
    return 5 if script == r3.MX else 14


@r3._NEEDS_BASH
@wdt._ALL_FLOWD
def test_a_good_write(tmp_path: Path, script: str, args: list[str], build) -> None:
    rc, out, seen, halted = _writer(tmp_path, script, args, build)
    # 3/7: this stand-in has no beacon or console to read after a good flash.
    assert rc != 14 and "is held for the write (DHCSR 0x01130003)" in out, out
    if script == r3.ES:
        assert seen == HOLD and halted, "its old program must not write its data back"
        assert "stays halted, because this script sent no reset" in out and "CUT THE POWER" in out, out
    else:
        assert seen == [*HOLD, "RESET", "READ"] and not halted
        assert "the M55-HP is not halted after the reset" in out, out
    assert "STAYS HALTED" not in out, out


@r3._NEEDS_BASH
@wdt._ALL_FLOWD
@pytest.mark.parametrize("knob,seen", [
    ("size", ["READ"] * 3), ("part", ["READ"] * 3),  # nothing is written to a core that is not proven
    ("nohalt", ["READ", "HOLD", "READ"]), ("restart", ["READ", "HOLD", "READ", "READ"]),
    ("letsgo", ["READ", "HOLD", "FREED", "READ", "READ"])])
def test_no_write_without_a_proven_hold(
        tmp_path: Path, script: str, args: list[str], build, knob: str, seen: list[str]) -> None:
    rc, out, found, halted = _writer(tmp_path, script, args, build, PORT=knob)
    assert rc == _refused(script) and found == seen, out
    assert "STOPPED BEFORE THE WRITE -- NOTHING was written" in out and "the M55-HP, is halted" in out, out
    assert not halted and "STAYS HALTED" not in out and "CUT THE POWER" not in out, out


@r3._NEEDS_BASH
@wdt._ALL_FLOWD
@pytest.mark.parametrize("knob", ["off", "fail"])
def test_no_answer_is_a_warning(tmp_path: Path, script: str, args: list[str], build, knob: str) -> None:
    rc, out, seen, _halted = _writer(tmp_path, script, args, build, PORT=knob)
    assert rc != 14 and seen[:4] == ["READ", "READ", "READ", "WRITE halted=False"] and "HOLD" not in seen, out
    assert "gives no answer, so it is NOT held" in out and "does not prove that it is off" in out, out


@r3._NEEDS_BASH
def test_one_silent_look_is_not_enough(tmp_path: Path) -> None:
    _rc, out, seen, _halted = _writer(tmp_path, *wdt.FLOWD[0], PORT="flaky")
    assert seen[:5] == ["READ", *HOLD] and "NOT held" not in out, out


@r3._NEEDS_BASH
@wdt._ALL_FLOWD
def test_released_when_nothing_was_written(tmp_path: Path, script: str, args: list[str], build) -> None:
    rc, out, seen, halted = _writer(tmp_path, script, args, build, WDT="ctrl")
    assert rc == 14 and seen == ["READ", "HOLD", "READ", "READ", "RELEASE"], out
    assert not halted and "the M55-HP runs again" in out, out


@r3._NEEDS_BASH
@wdt._ALL_FLOWD
@pytest.mark.parametrize("env", [{"FAIL_LOAD": "1"}, {"WDT": "reset"}, {"LOST": "Verify successful"}])
def test_stays_halted_after_a_failed_or_unknown_write(
        tmp_path: Path, script: str, args: list[str], build, env: dict[str, str]) -> None:
    rc, out, seen, halted = _writer(tmp_path, script, args, build, **env)
    if "RESET" in seen:  # all output of the gates is lost, but J-Link went on to the reset
        assert "LOST" in env and script in IN_WRITE and rc == 14, out
        return
    looks = ["READ"] if "WDT" in env else []  # after a reset nobody knows, so the script looks
    assert rc in (3, 14) and seen == [*HOLD, *looks] and halted, "no RELEASE, and no session lets it go"
    end = out[out.index("THE M55-HP STAYS HALTED"):]
    assert "NEXT:" in end and "run this command again" in end, out
    assert "do not reset it" in end or script == r3.ES, out


@r3._NEEDS_BASH
@pytest.mark.parametrize("script,args,build", wdt.FLOWD[3:5], ids=AFTER_WRITE)
def test_the_read_back_before_the_reset_does_not_free_it(tmp_path: Path, script: str, args: list[str], build) -> None:
    ctx_env = {"OLD": "1"}  # the old program spoils the data: the read-back is bad
    rc, out, seen, halted = _writer(tmp_path, script, args, build, **ctx_env)
    assert "FREED" not in seen, out
    assert halted or "RESET" in seen, (rc, out)


@r3._NEEDS_BASH
@_WITH_RESET
def test_released_when_the_reset_pin_does_not_free_it(tmp_path: Path, script: str, args: list[str], build) -> None:
    rc, out, seen, halted = _writer(tmp_path, script, args, build, PORT="keeps")
    assert rc != 14 and not halted, out
    assert seen == [*HOLD, "RESET", "READ", "RELEASE", "READ"] and "the M55-HP runs again" in out, out


@r3._NEEDS_BASH
@_WITH_RESET
@pytest.mark.parametrize("knob,looks,said", [
    ("noreset", 1, "THE M55-HP STAYS HALTED. The write is good, but the reset did NOT come to it"),
    ("keeps,lose", 2, "THE M55-HP STAYS HALTED. The write is good, but it is not known if the reset came to it"),
    ("runs", 1, "THE OLD PROGRAM OF THE M55-HP MAY BE RUNNING"),
    ("lose", 2, "THE OLD PROGRAM OF THE M55-HP MAY BE RUNNING"),
    ("mixed", 3, "NOT KNOWN what the M55-HP does after the reset: the looks at the port do not agree"),
    ("half", 3, "NOT KNOWN what the M55-HP does after the reset")])
def test_a_good_write_without_a_proven_reset_ends_with_15(
        tmp_path: Path, script: str, args: list[str], build, knob: str, looks: int, said: str) -> None:
    """No RELEASE, no session that would let the core run on, and the next script still says it."""
    rc, out, seen, halted = _writer(tmp_path, script, args, build, PORT=knob)
    assert rc == 15 and seen == [*HOLD, "RESET", *["READ"] * looks], out
    assert halted == (knob in ("noreset", "keeps,lose")), out
    assert said in out and "reads nothing more from the board (exit 15)" in out, out
    note = _next_script()
    assert "MAY STILL BE HALTED" in note and "a power cycle ends this" in note, note
    assert "has no program in the new boot list" not in out, out
    assert "device Cortex-M55" not in (tmp_path / "all.log").read_text(encoding="utf-8").split(
        "savebin")[-1], "a read after the read-back"


#: By the boot list that the script writes: has it a program for the M55-HP?
_LISTED = {r3.FJ: "no", r3.MX: "no", r3.FW: "no", r3.HP: "yes", r3.DUAL: "yes", r3.NPU: "unknown", r3.REL: "unknown"}
_NO_PROGRAM = "the M55-HP has no program in the new boot list and does not run"
_HE_ONLY = [row for row in wdt.FLOWD if _LISTED.get(row[0]) == "no"]
_SILENT_ROWS = pytest.mark.parametrize("script,args,build", _HE_ONLY, ids=[row[0] for row in _HE_ONLY])


def _note(script: str, write: str, core: str = "held", older: str = "") -> Path:
    """A note as an earlier run of `script` left it."""
    res = wdt._bash(f"JLINK_DEVICE_FLASH=AE822_M55_HE AEN_OTHER_OWN={write} AEN_OTHER_EARLIER='{older}'; "
                    f"_bench_other_core_note_write {core}; _bench_other_core_note")
    note = Path(res.stdout.strip())
    lines = note.read_text(encoding="utf-8").splitlines()
    note.write_text("\n".join(["999999999", script, *lines[2:]]) + "\n", encoding="utf-8")
    return note


def _said(note: Path) -> list[str]:
    """Who wrote it, its write, the core, the other open writes."""
    lines = note.read_text(encoding="utf-8").splitlines()
    return [lines[1], *lines[4:]]


@r3._NEEDS_BASH
@_WITH_RESET
def test_no_answer_after_a_good_write(tmp_path: Path, script: str, args: list[str], build) -> None:
    """Good only if the script knows that its boot list has no program for the core."""
    rc, out, seen, _halted = _writer(tmp_path, script, args, build, PORT="gone")
    assert seen == [*HOLD, "RESET", *["READ"] * 3], out
    said = _next_script()
    if _LISTED[script] == "no":
        (tmp_path / "ok").mkdir()
        good, _out, _seen, _halted = _writer(tmp_path / "ok", script, args, build)
        assert rc == good != 15 and out.count(_NO_PROGRAM) == 1 and said == "", out
        assert not re.search(r"M55-HP (STAYS|MAY)|power-cycle|\(exit 15\)", out), out
        return
    assert rc == 15 and _NO_PROGRAM not in out and "a power cycle ends this" in said, out
    assert "NEXT: the MRAM is complete, so power-cycle the board" in out, out
    assert ("THE M55-HP GIVES NO ANSWER after the reset, but the new boot list has a program" in out) == (
        _LISTED[script] == "yes"), out
    assert ("does not know if the new boot list has a program" in out) == (_LISTED[script] == "unknown"), out


@r3._NEEDS_BASH
def test_a_flash_ends_with_0_on_a_core_without_a_program(tmp_path: Path) -> None:
    """The whole way: the core ran before, then the new list has no program for it, twice."""
    note = _note("flash-jlink.sh", "good")
    note.unlink()
    for number, knob in enumerate(("gone", "off")):
        (tmp_path / str(number)).mkdir()
        rc, out, _seen, _halted = _writer(tmp_path / str(number), *wdt.FLOWD[0], PORT=knob)
        assert rc == 0 and "MAY STILL BE HALTED" not in out and _next_script() == "", out
        # The second time nobody held it.
        assert _said(note) == ["flash-jlink.sh", "good", "reset-sent", ""] if knob == "gone" else not note.exists()


@r3._NEEDS_BASH
def test_a_batch_goes_on_when_a_program_has_nothing_for_the_other_core(tmp_path: Path) -> None:
    """flash-all-flowd.sh with the real flash-jlink.sh: held for the first program, silent for the second."""
    for name in ("one", "two"):
        r3._fake_build_dir(tmp_path, name)
    rc, out, seen, _halted = _writer(
        tmp_path, "flash-all-flowd.sh", ["--atoc-unqueryable", "one", "two"], lambda tp: [], PORT="gone")
    assert rc == 0 and seen == [*HOLD, "RESET", *["READ"] * 6, "WRITE halted=False", "RESET"], out
    assert "exit 15" not in out and "BATCH STOPPED" not in out and _next_script() == "", out


# --- the note ----------------------------------------------------------------

_RUN_FLASH, _RUN_ERASE = "run that flash again", "run that erase again"


@r3._NEEDS_BASH
@pytest.mark.parametrize("note,said,unsaid,held,flash", [
    # The table at `_bench_other_core_note` in bench-env.sh.
    (("flash-jlink.sh", "unknown", "held"), ["MAY STILL BE HALTED", _RUN_FLASH, "do not reset it"], ["ut the power"], 14, 14),
    (("flash-jlink.sh", "unknown", "runs"), ["The M55-HP is not halted", _RUN_FLASH], ["HALTED", "ut the power"], 0, 14),
    (("flash-jlink.sh", "unknown", "silent"), ["it gave no answer", _RUN_FLASH], ["HALTED", "ut the power"], 0, 14),
    (("flash-jlink.sh", "good", "runs", "flash-jlink-hp.sh"), ["The flash by flash-jlink-hp.sh may be"], ["HALTED"], 0, 14),
    (("flash-jlink.sh", "good", "reset-sent", "flash-jlink-hp.sh"), ["The flash by flash-jlink-hp.sh may"], ["HALTED"], 0, 14),
    (("flash-jlink.sh", "unknown", "held", "flash-jlink-hp.sh"),
     ["do not reset it", "run each of them again: flash-jlink.sh, flash-jlink-hp.sh."], [_RUN_FLASH], 14, 14),
    (("flash-jlink.sh", "unknown", "held", "erase-storage.sh"), ["by flash-jlink.sh may", _RUN_FLASH], ["ut the power"], 14, 14),
    (("erase-storage.sh", "unknown", "held"), ["MAY STILL BE HALTED", "cut the power", _RUN_ERASE], [_RUN_FLASH], 14, 0),
    (("flash-jlink.sh", "good", "runs", "erase-storage.sh"), ["not halted", "cut the power", _RUN_ERASE], ["HALTED"], 0, 0),
    (("flash-jlink.sh", "good", "held"), ["MAY STILL BE HALTED", "a power cycle ends this"], ["incomplete"], 14, 0),
    (("flash-jlink.sh", "nothing", "held"), ["MAY STILL BE HALTED", "wrote nothing, so a power cycle"], ["incomplete"], 14, 0),
    (("flash-jlink.sh", "good", "reset-sent"), [], [], 0, 0)])
def test_what_a_note_says_and_stops(note: tuple, said: list[str], unsaid: list[str], held: int, flash: int) -> None:
    _note(*note)
    out = _next_script()
    assert all(text in out for text in said) and bool(out) == bool(said), out
    assert not any(text in out for text in unsaid), out
    # openocd-ram-run.sh --debug-off, erase-storage.sh, ram-run.sh
    for kind, code in (("held", held), ("flash", flash), ("any", held or flash)):
        res = wdt._bash(f"bench_other_core_refuse_note x {kind} no")
        assert res.returncode == code and bool(res.stderr) == bool(code), res
        assert not any(text in res.stderr for text in unsaid), res
    res = wdt._bash("JLINK_DEVICE_FLASH=AE822_M55_HE; bench_read_connect_lines")
    assert ("Addr=0x00300000" in res.stdout) == ("MAY STILL BE HALTED" in out), res


@r3._NEEDS_BASH
@_WITH_RESET
@pytest.mark.parametrize("knob", ["", "keeps", "gone", "off"])
@pytest.mark.parametrize("earlier", ["flash-run.sh", "erase-storage.sh"])
def test_a_good_write_while_another_one_is_open(
        tmp_path: Path, script: str, args: list[str], build, knob: str, earlier: str) -> None:
    """Exit 15 however the M55-HP ends, and only the other script can close its write."""
    note = _note(earlier, "unknown")
    rc, out, seen, _halted = _writer(tmp_path, script, args, build, PORT=knob)
    assert rc == 15 and f"an earlier one by {earlier} was not proven good" in out, out
    end = out[out.index("an earlier one by"):]
    assert ("run that erase again" if earlier == "erase-storage.sh" else f"run {earlier} again") in end, out
    assert "the MRAM is complete" not in out and "A power cycle starts it" not in out, out
    assert "power-cycle the board" not in out.lower(), out
    # Two scripts reset in a session of their own: they stop before it, and the core stays halted.
    said, held = _next_script(), script in AFTER_WRITE or knob == "gone" and _LISTED[script] != "no"
    assert ("RESET" in seen) == (script in IN_WRITE)
    assert _said(note)[1] == "good" and _said(note)[3] == earlier, note.read_text(encoding="utf-8")
    assert ("HALTED" in said) == held and ("The M55-HP is not halted" in said) == (not held and knob in ("", "keeps")), said
    assert (_RUN_ERASE if earlier == "erase-storage.sh" else "The flash by flash-run.sh may be incomplete") in said, said


@r3._NEEDS_BASH
def test_a_release_without_a_reset_says_no_power_cycle_while_a_flash_is_open(tmp_path: Path) -> None:
    script, args, build = next(row for row in wdt.FLOWD if row[0] == r3.REL)
    _note("flash-run.sh", "unknown")
    rc, out, seen, _halted = _writer(tmp_path, script, args, lambda tp: [*build(tp), "--no-reset"])
    assert rc == 15 and seen == HOLD and "do not reset it, and run flash-run.sh again" in out, out
    assert "power-cycle" not in out.lower() and "power cycle" not in out.lower(), out


@r3._NEEDS_BASH
def test_two_other_open_flashes_are_both_named(tmp_path: Path) -> None:
    _note("flash-run.sh", "unknown", "held", "erase-storage.sh flash-probe.sh")
    rc, out, _seen, _halted = _writer(tmp_path, *wdt.FLOWD[0])
    assert rc == 15 and "do not reset it, and run each of them again: flash-run.sh, flash-probe.sh." in out, out
    assert "ut the power" not in out, out


@r3._NEEDS_BASH
def test_a_full_disk_does_not_empty_the_note() -> None:
    note = _note("flash-jlink.sh", "unknown")
    before = note.read_text(encoding="utf-8")
    res = wdt._bash("AEN_OTHER_OWN=good AEN_OTHER_TAG=t; printf() { echo part; return 1; }; _bench_other_core_note_write held")
    assert "?? t: cannot write" in res.stderr and note.read_text(encoding="utf-8") == before
    assert [one.name for one in note.parent.iterdir()] == [note.name], "no file is left over"


@r3._NEEDS_BASH
@pytest.mark.parametrize("change,script", [
    (lambda text: "", ""), (lambda text: "\n", ""), (lambda text: text[:text.index(".sh")], ""),
    (lambda text: text[:text.index("runs") + 2], "flash-jlink.sh"), (lambda text: text[:text.index("runs")], "flash-jlink.sh"),
    (lambda text: text.replace("runs", "other"), "flash-jlink.sh"),
    (lambda text: text.replace("\n", "\r\n"), "flash-jlink.sh")], ids=["empty", "line", "cut name", "cut", "no core", "word", "crlf"])
def test_a_note_that_is_not_whole_counts_as_open_and_halted(change, script: str) -> None:
    note = _note("flash-jlink.sh", "unknown", "runs")
    note.write_bytes(change(note.read_text(encoding="utf-8")).encode())
    said = _next_script()
    assert f"{script or 'an unknown script'} halted the" in said and "MAY STILL BE HALTED" in said, said
    assert (f"The flash by {script} may be incomplete" in said) if script else _damaged(said, note), said
    for kind in ("held", "flash", "any"):
        res = wdt._bash(f"bench_other_core_refuse_note x {kind} no")
        assert res.returncode == 14 and _damaged(res.stderr, note) == (not script), res


def _damaged(said: str, note: Path) -> bool:
    """The text of a note that names no script, with its path, and nothing that leads in a circle."""
    text = " ".join(said.split())
    return ("The note is damaged and does not say which flash. Keep the board switched on, do not reset it, and repeat "
            "the last flash." in text and text.count(f"If that was good, delete this note: {note}") == 1
            and "unknown-script" not in text and "ower cycle" not in text and "ower-cycle" not in text)


@r3._NEEDS_BASH
@pytest.mark.parametrize("name", ["", "flash-jli", "flash-jlink-old.sh", "../aen/flash-jlink.sh"])
@pytest.mark.parametrize("knob", ["", "gone"])
def test_a_good_write_over_a_damaged_note_leads_out(tmp_path: Path, name: str, knob: str) -> None:
    note = _note("flash-jlink.sh", "unknown")
    lines = note.read_text(encoding="utf-8").splitlines()
    note.write_text("\n".join([lines[0], name, *lines[2:]]) + "\n" if name else "", encoding="utf-8")
    rc, out, _seen, _halted = _writer(tmp_path, *wdt.FLOWD[0], PORT=knob)
    end = out[out.index("This write is good, but"):]
    assert rc == 15 and _damaged(end, note) and f"run {name} again" not in end, out
    assert _damaged(_next_script(), note), "still so for the next script"
    note.unlink()
    (tmp_path / "2").mkdir()
    rc, out, _seen, _halted = _writer(tmp_path / "2", *wdt.FLOWD[0])
    assert rc == 0 and _next_script() == "", out


@r3._NEEDS_BASH
def test_a_damaged_name_does_not_hide_the_others(tmp_path: Path) -> None:
    note = _note("flash-jlink-hp.sh", "unknown", "held", "erase-storage.sh flash-pro")
    said = _next_script()
    assert _damaged(said.replace("The note also names flashes that you must run again first: flash-jlink-hp.sh.", ""), note), said
    assert "again first: flash-jlink-hp.sh." in said and "ut the power" not in said, said


@r3._NEEDS_BASH
def test_every_writer_is_a_known_script() -> None:
    names = [row[0] for row in wdt.FLOWD]
    assert wdt._bash("for n in " + " ".join(names) + "; do _bench_other_core_is_script $n || exit 1; done").returncode == 0


@r3._NEEDS_BASH
def test_the_dual_script_looks_also_after_a_reset_that_is_not_proven(tmp_path: Path) -> None:
    rc, out, seen, _halted = _writer(tmp_path, *next(row for row in wdt.FLOWD if row[0] == r3.DUAL), PORT="off", LOST="^J-Link>r$")
    assert rc == 15 and seen == [*["READ"] * 3, "WRITE halted=False", *["READ"] * 3], out
    assert "THE M55-HP GIVES NO ANSWER after the reset" in out, out


@r3._NEEDS_BASH
@pytest.mark.parametrize("whole,dhcsr,code", [(True, "03150000", 0), (True, "01150000", 15), (False, "03150000", 15),
                                              (False, "01150000", 15), (False, "03130003", 15)])
def test_an_old_reset_of_a_silent_core_proves_nothing(tmp_path: Path, whole: bool, dhcsr: str, code: int) -> None:
    """Its bit 25 was never read, so without a proven reset it can be an old one."""
    boot = tmp_path / "boot.out"
    boot.write_text("J-Link>r\n" + "Script processing completed.\n" * whole, encoding="utf-8")
    bit = "yes" if dhcsr.startswith("03") else "no"
    res = wdt._bash(
        "JLINK_DEVICE_FLASH=AE822_M55_HE; AEN_OTHER_TAG=x; AEN_OTHER_OWN=unknown; AEN_OTHER_LISTED=yes; sleep() { :; }; "
        f"_bench_other_core_look() {{ AEN_OTHER_SAYS=proven AEN_OTHER_DHCSR={dhcsr} AEN_OTHER_RESET={bit}; }}; "
        f"_bench_other_core_release() {{ echo RELEASE; }}; bench_other_core_good booted {boot}")
    assert res.returncode == code and res.stdout == "", res


@r3._NEEDS_BASH
@pytest.mark.parametrize("how", ["fails", "is killed"])
@pytest.mark.parametrize("knob", ["", "off"])
def test_a_failed_flash_wins_over_the_note_of_an_erase(tmp_path: Path, how: str, knob: str) -> None:
    note = _note("erase-storage.sh", "unknown")
    if how == "fails":
        rc, _out, _seen, _halted = _writer(tmp_path, *wdt.FLOWD[0], FAIL_LOAD="1", PORT=knob)
        assert rc == 3
    else:
        _stopped(tmp_path, wdt.FLOWD[0], f"slow-write,{knob}", _group("SIGKILL"))
    said = _next_script()
    assert "The flash by flash-jlink.sh may be incomplete" in said and "ut the power" not in said, said
    assert ("MAY STILL BE HALTED" in said), "a silent core may still be the one that the erase halted"
    assert _said(note)[0::3] == ["flash-jlink.sh", "erase-storage.sh"]
    (tmp_path / "erase").mkdir()
    rc, out, seen, _halted = _writer(tmp_path / "erase", *wdt.FLOWD[-1])
    assert rc == 14 and seen == [] and "Nothing was erased" in out, out


@r3._NEEDS_BASH
@pytest.mark.parametrize("knob", ["", "gone", "off"])
def test_two_failed_flashes_close_only_by_themselves(tmp_path: Path, knob: str) -> None:
    rows = wdt.FLOWD[0], wdt.FLOWD[2]  # flash-jlink.sh, flash-jlink-mramxip.sh
    steps = [(0, "1", ""), (1, "1", ""), (0, "", rows[1][0]), (0, "1", ""), (1, "", rows[0][0]), (0, "", "")]
    note = _note("x.sh", "unknown")
    note.unlink()
    for number, (row, fail, left) in enumerate(steps):
        (tmp_path / str(number)).mkdir()
        rc, out, _seen, _halted = _writer(tmp_path / str(number), *rows[row], PORT=knob, FAIL_LOAD=fail)
        said = _next_script()
        if fail:
            assert rc == 3 and "may be incomplete" in said and all(rows[one][0] in said for one in range(2 if number else 1)), said
        else:
            assert (rc == 15) == bool(left) and (f"run {left} again" in out) == bool(left), out
            assert f"The flash by {left} may be incomplete" in said if left else said == "", said


@r3._NEEDS_BASH
@_WITH_RESET
def test_a_silent_core_is_looked_at_if_the_list_has_a_program_for_it(
        tmp_path: Path, script: str, args: list[str], build) -> None:
    rc, out, seen, _halted = _writer(tmp_path, script, args, build, PORT="off")
    looks = 3 if _LISTED[script] == "yes" else 0
    assert seen == [*["READ"] * 3, "WRITE halted=False", "RESET", *["READ"] * looks], out
    assert (rc == 15) == bool(looks) == ("THE M55-HP GIVES NO ANSWER after the reset" in out), out
    assert _next_script() == "", "nobody held it, and the flash is good"


@r3._NEEDS_BASH
@_WITH_RESET
def test_a_core_that_was_silent_and_starts_is_good(tmp_path: Path, script: str, args: list[str], build) -> None:
    rc, out, _seen, _halted = _writer(tmp_path, script, args, build, PORT="wakes")
    assert rc not in (14, 15) and _next_script() == "", out
    assert ("the M55-HP is not halted after the reset" in out) == (_LISTED[script] == "yes"), out


@r3._NEEDS_BASH
@_WITH_RESET
@pytest.mark.parametrize("knob", ["gone", "off", ""])
@pytest.mark.parametrize("earlier,write", [("", "unknown"), ("flash-run.sh", "good")])
def test_a_good_write_closes_its_own_note(
        tmp_path: Path, script: str, args: list[str], build, knob: str, earlier: str, write: str) -> None:
    _note(earlier or Path(script).name, write)
    rc, out, _seen, _halted = _writer(tmp_path, script, args, build, PORT=knob)
    said = _next_script()
    if knob == "gone" and _LISTED[script] != "no":
        assert rc == 15 and "a power cycle ends this" in said and "incomplete" not in said, said
    else:
        assert said == "" and (rc == 15) == (knob == "off" and _LISTED[script] == "yes"), (rc, said)


@r3._NEEDS_BASH
@pytest.mark.parametrize("knob", ["", "off"])
@pytest.mark.parametrize("before,left", [
    ((), []), (("flash-jlink.sh", "unknown"), ["unknown", ""]), (("flash-run.sh", "unknown"), ["nothing", "flash-run.sh"])])
def test_a_run_that_wrote_nothing_leaves_the_open_writes(tmp_path: Path, knob: str, before: tuple, left: list[str]) -> None:
    note = _note(*(before or ("x", "unknown")))
    if not before:
        note.unlink()
    rc, out, _seen, _halted = _writer(tmp_path, *wdt.FLOWD[0], PORT=knob, WDT="ctrl")
    assert rc == 14 and "NOTHING was written" in out, out
    assert (_said(note)[1::2] if note.exists() else []) == left
    if left and not knob:
        assert "The M55-HP is not halted" in _next_script()


@r3._NEEDS_BASH
def test_a_failed_flash_is_noted_also_if_the_core_runs(tmp_path: Path) -> None:
    rc, out, _seen, _halted = _writer(tmp_path, *wdt.FLOWD[0], BAD_READ="1")
    said = _next_script()
    assert rc == 3 and "the M55-HP is not halted after the reset" in out, out
    assert "The M55-HP is not halted" in said and _RUN_FLASH in said and "HALTED" not in said, said


@r3._NEEDS_BASH
def test_no_answer_is_good_only_after_a_reset_of_the_script(tmp_path: Path) -> None:
    whole = "J-Link>connect\nJ-Link>RSetType 2\nJ-Link>r\nJ-Link>g\nScript processing completed.\n"
    cases = {"": 0, "J-Link>r\n": 15, "Script processing completed.\n": 15, "AEN_SELF_RESET=1": 15,
             "AEN_OTHER_LISTED=yes": 15, "AEN_OTHER_LISTED=unknown": 15, "AEN_OTHER_EARLIER=x.sh": 15}
    boot = tmp_path / "boot.out"
    for case, want in cases.items():
        boot.write_text(whole.replace(case, "") if case.endswith("\n") else whole, encoding="utf-8")
        res = wdt._bash("JLINK_DEVICE_FLASH=AE822_M55_HE; AEN_OTHER_STATE=writing; AEN_OTHER_TAG=x; AEN_OTHER_LISTED=no; "
                        + (case if "=" in case else ":") +
                        "; _bench_other_core_look_after_reset() { AEN_OTHER_SAYS=no-answer; }; "
                        f"bench_other_core_good booted {boot}")
        assert res.returncode == want, (case, res)


_HE = {"binary": "a.bin", "cpu_id": "M55_HE", "flags": ["load", "boot"]}
_LIST = {"DEVICE": {"binary": "app-device-config.json", "version": "0.5.00"}, "HE": _HE}


@pytest.mark.parametrize("text,has", [
    (json.dumps(_LIST), False),
    (json.dumps({**_LIST, "HP": {**_HE, "cpu_id": "M55_HP"}}), True),
    (json.dumps({**_LIST, "HP": {**_HE, "cpu_id": "m55_hp", "flags": ["load"]}}), True),  # another core can start it
    (json.dumps({**_LIST, "HP": {**_HE, "cpu_id": "M55_HP", "disabled": True}}), False),
    (json.dumps({**_LIST, "HP": {**_HE, "cpu_id": "M55_HP", "disabled": "no"}}), True),
    (json.dumps({**_LIST, "A32": {**_HE, "cpu_id": "A32_0"}}), False),
    (json.dumps({**_LIST, "X": {**_HE, "cpu_id": "M55"}}), None),
    (json.dumps({**_LIST, "X": {"binary": "b.bin"}}), None),
    (json.dumps({"DEVICE": {}}), None), ("[]", None), ("{}", None), ("{", None), ('{"X": 1}', None)])
def test_what_a_boot_list_has_for_the_core(tmp_path: Path, capsys, text: str, has: bool | None) -> None:
    assert oc.listed("m55_hp", text) is has
    file = tmp_path / "list.json"
    file.write_text(text, encoding="utf-8")
    assert oc.main(["listed", "--core", "m55_hp", str(file)]) == 0
    assert oc.main(["listed", "--core", "m55_hp", str(tmp_path / "none.json")]) == 0
    assert capsys.readouterr().out.split() == [{True: "yes", False: "no", None: "unknown"}[has], "unknown"]


def test_every_boot_list_is_read_right_after_it_is_made() -> None:
    """From the same file; the note of the core and the verdict need nothing else."""
    for script in (row[0] for row in wdt.FLOWD):
        code = r3.EXAMPLES.get(script, wdt.BENCH / script).read_text(encoding="utf-8")
        made = re.findall(r"^[^#\n]*\./app-gen-toc -f (\S+)", code, re.M)
        read = re.findall(r"^bench_other_core_list (\S+)$", code, re.M)
        assert [name.strip('"') for name in made] == [name.strip('"') for name in read], script
        assert bool(read) == (_LISTED.get(script, "unknown") != "unknown"), script


@r3._NEEDS_BASH
@pytest.mark.parametrize("knob,pinned", [("", False), ("keeps", True), ("noreset", True), ("lose", True), ("gone", True)])
@pytest.mark.parametrize("script,args,build", IN_WRITE_ROWS, ids=IN_WRITE)
def test_the_read_back_names_a_core_unless_the_other_one_has_started(
        tmp_path: Path, script: str, args: list[str], build, knob: str, pinned: bool) -> None:
    _writer(tmp_path, script, args, build, PORT=knob)
    log = (tmp_path / "all.log").read_text(encoding="utf-8").split("SESSION\n")
    proof = [part for part in log if "/postread/" in part]
    assert len(proof) == 1 and ("Addr=0x00300000" in proof[0]) == pinned, proof


@r3._NEEDS_BASH
@wdt._ALL_FLOWD
def test_a_read_back_that_does_not_connect_is_no_bad_write(
        tmp_path: Path, script: str, args: list[str], build) -> None:
    rc, out, seen, _halted = _writer(tmp_path, script, args, build, NO_PROOF="1")
    said = out[out.index("COULD NOT READ BACK"):]
    assert rc == 15 and "does NOT match" not in out and "is NOT uniformly" not in out and "RELEASE" not in seen, out
    assert "session itself reported no error" in said, said
    if script != r3.ES:  # it writes only data, and its old program must be cut
        assert "run this command again" not in said and "power-cycle" not in said, said
        assert "do not reset it, and do not unplug the probe" in " ".join(said.split()), said


@r3._NEEDS_BASH
@wdt._ALL_FLOWD
def test_a_failed_loadbin_keeps_its_advice_when_the_read_back_does_not_connect(
        tmp_path: Path, script: str, args: list[str], build) -> None:
    rc, out, _seen, _halted = _writer(tmp_path, script, args, build, NO_PROOF="1", FAIL_LOAD="1")
    assert rc not in (0, 15) and "the write session ended early" in out, out
    said = " ".join(out[out.index("COULD NOT READ BACK"):].split())
    assert "reported no error" not in said and "do not unplug the probe. Find out" not in said, said
    assert "run this command again" in said, said


@r3._NEEDS_BASH
def test_an_erase_leaves_the_note_of_an_incomplete_flash(tmp_path: Path) -> None:
    row = wdt.FLOWD[-1]
    for number, note in enumerate((("flash-jlink.sh", "unknown", "held"), ("flash-jlink.sh", "unknown", "runs"),
                                   ("erase-storage.sh", "unknown", "held", "flash-jlink-hp.sh"))):
        file = _note(*note)
        before = file.read_text(encoding="utf-8")
        (tmp_path / f"no{number}").mkdir()
        rc, out, seen, _halted = _writer(tmp_path / f"no{number}", *row)
        assert rc == 14 and seen == [] and "Nothing was erased" in out and "run that flash again" in out, out
        assert file.read_text(encoding="utf-8") == before
    # A good flash does not stop it, and its own note neither.
    for number, note in enumerate((("flash-jlink.sh", "good"), ("erase-storage.sh", "unknown"))):
        _note(*note)
        (tmp_path / str(number)).mkdir()
        rc, out, seen, _halted = _writer(tmp_path / str(number), *row)
        assert rc == 0 and seen == HOLD, out
    assert "a power cycle ends this" in _next_script()


def test_the_bit_of_a_reset_over_all_looks() -> None:
    def looks(*knobs: str, spoil: str = "") -> bool | None:
        port = _port(*knobs)
        _run(port, "hold")
        _run(port, "read")
        port.pin()
        first = _run(port, "read")
        if spoil == "lost":
            first = re.sub(r"(?m)^(Reading .P register 3 = )0x0\w1\w{5} ", r"\1? ", first)
        elif spoil == "dtcmcr":
            first = first.replace("0x00000059", "0x00000049")
        sessions = [(int(spoil == "ended"), first)]
        if spoil:
            assert oc.judge_look(HP, sessions).state == "again"
            sessions.append((0, _run(port, "read")))
        found = oc.judge_look(HP, sessions)
        assert found.state == "proven"
        return found.was_reset

    assert looks() is True and looks("runs") is False and looks("noreset") is False
    assert looks(spoil="lost") is None and looks(spoil="ended") is None
    assert looks(spoil="dtcmcr") is True, "one look that saw the bit is enough"
    assert looks("runs", spoil="dtcmcr") is False


@r3._NEEDS_BASH
def test_a_read_while_the_note_exists_names_the_core() -> None:
    res = wdt._bash("JLINK_DEVICE_FLASH=AE822_M55_HE; AEN_OTHER_OWN=unknown; _bench_other_core_note_write runs; "
                    "bench_read_connect_lines; echo -; _bench_other_core_note_write held; bench_read_connect_lines")
    before, after = res.stdout.split("-\n", 1)
    assert before == "connect\n" and "Addr=0x00300000" in after and after.endswith("connect\n"), res.stdout
    for path in (r3.EXAMPLES[r3.NPU], r3.EXAMPLES[r3.REL], wdt.BENCH / "reread.sh", wdt.BENCH / "flash-all-flowd.sh",
                 wdt.BENCH / "read-update-log-proof.sh", wdt.BENCH / "ram-run.sh", wdt.BENCH / "flash-run.sh"):
        assert "bench_read_connect_lines" in wdt._code(path), path.name
    for name in ("reread.sh", "flash-all-flowd.sh", "read-update-log-proof.sh", "ram-run.sh", "flash-run.sh"):
        assert not re.search(r"^\s*(echo )?connect$", wdt._code(wdt.BENCH / name), re.M), name


@r3._NEEDS_BASH
@pytest.mark.parametrize("script,args,build", IN_WRITE_ROWS, ids=IN_WRITE)
@pytest.mark.parametrize("env,code", [({"BAD_READ": "1"}, 3), ({"RACE": "1"}, 11)])
@pytest.mark.parametrize("knob", ["keeps", ""])
def test_a_bad_write_with_a_reset_is_only_looked_at(
        tmp_path: Path, script: str, args: list[str], build, env: dict[str, str], code: int, knob: str) -> None:
    rc, out, seen, halted = _writer(tmp_path, script, args, build, PORT=knob, **env)
    assert rc == code and seen == [*HOLD, "RESET", "READ"] and halted == bool(knob), out
    assert ("THE M55-HP STAYS HALTED after the reset" in out) == bool(knob), out
    assert ("the M55-HP is not halted after the reset" in out) != bool(knob), out


@r3._NEEDS_BASH
@wdt._ALL_FLOWD
@pytest.mark.parametrize("late", ["", "1"])
def test_a_reset_that_j_link_made_in_the_write_session_proves_nothing(
        tmp_path: Path, script: str, args: list[str], build, late: str) -> None:
    rc, out, seen, _halted = _writer(tmp_path, script, args, build, SELF_RESET="Executing connect under reset",
                                     SELF_RESET_LATE=late)
    assert rc == 14 and seen[:5] == ["READ", "HOLD", "READ", "SELF-RESET", "WRITE halted=False"], out
    assert f"reset the board on its own {'during' if late else 'before'} the write" in out and "NOT PROVEN" in out, out
    assert "J-Link had started to write. The other core may have run during it." in out, out
    assert "STAYS HALTED" not in out and "RELEASE" not in seen and "is not halted after the reset" not in out, out
    # Bit 25 is set, but maybe by that reset: the core may run the old program or half of the new one.
    assert "MAY BE RUNNING" in out and "it is not known if the reset came to it" in out, out
    assert "It MAY STILL BE HALTED" in _next_script()


@r3._NEEDS_BASH
@wdt._ALL_FLOWD
@pytest.mark.parametrize("knob", ["", "keeps"])
def test_a_reset_by_j_link_without_a_write_gives_the_core_back(
        tmp_path: Path, script: str, args: list[str], build, knob: str) -> None:
    """`keeps`: the core is still halted after that reset."""
    rc, out, seen, halted = _writer(tmp_path, script, args, build, PORT=knob, WDT="ctrl",
                                    SELF_RESET="Executing connect under reset")
    assert rc == 14 and "NOTHING was written" in out and not halted, out
    assert seen == ["READ", "HOLD", "READ", "SELF-RESET", "READ", *(["RELEASE"] if knob else [])], out
    assert "changed MRAM" not in out and "HALTED" not in out and "the M55-HP runs" in out, out
    assert _next_script() == ""


@r3._NEEDS_BASH
@pytest.mark.parametrize("words", oc._RESETS)
@pytest.mark.parametrize("at,code", [(0, 14), (7, 14), (9, 14), (11, 0)])
@pytest.mark.parametrize("asked", [True, False])
def test_every_word_of_a_reset_counts_until_the_reset_of_the_script(
        tmp_path: Path, words: str, at: int, code: int, asked: bool) -> None:
    gates = [f"verifybin /x/watchdog-{name}.bin 0x{addr}" for name, addr in (("ctrl", "40100008"), ("load", "40100000"))]
    lines = [*gates, "mem32 0xE000EDF0, 0x1", "loadbin /x/a.bin 0x80000000, noreset",
             *(["RSetType 2", "r"] if asked else ["Sleep 1", "Sleep 1"]), "exit"]
    (tmp_path / "c").write_text("\n".join(lines) + "\n", encoding="utf-8")
    out = [f"J-Link>{gates[0]}", "Verify successful.", f"J-Link>{gates[1]}", "Verify successful.",
           "J-Link>mem32 0xE000EDF0, 0x1", "E000EDF0 = 00130003", f"J-Link>{lines[3]}", "O.K.",
           "J-Link>Sleep 1", *(f"J-Link>{line}" for line in lines[4:])]
    out.insert(at, words.upper())
    (tmp_path / "o").write_text("\n".join([*out, "Script processing completed."]) + "\n", encoding="utf-8")
    res = wdt._bash(f"bench_wdt_check t {tmp_path}/c {tmp_path}/o; echo $? $AEN_WDT_STATE $AEN_SELF_RESET")
    if not asked:
        code = 14
    assert res.stdout.split() == (["14", "unproven", "1"] if code else ["0", "good", "0"]), res.stderr


@r3._NEEDS_BASH
def test_a_core_that_was_halted_before_stays_so_if_nothing_was_written(tmp_path: Path) -> None:
    rc, out, seen, halted = _writer(tmp_path, *wdt.FLOWD[0], PORT="halted", WDT="ctrl")
    assert rc == 14 and halted and seen == ["READ", "HOLD", "READ"], out
    assert "was halted before this run, so it stays halted" in out, out


@r3._NEEDS_BASH
@_WITH_RESET
def test_the_same_command_again_after_a_failed_write(tmp_path: Path, script: str, args: list[str], build) -> None:
    """The sessions before the hold must not let the core run on."""
    rc, out, seen, halted = _writer(tmp_path, script, args, build, PORT="halted")
    assert rc != 14 and seen == [*HOLD, "RESET", "READ"] and not halted, out


@r3._NEEDS_BASH
def test_a_release_that_is_not_proven_is_said_loudly(tmp_path: Path) -> None:
    rc, out, seen, halted = _writer(tmp_path, *wdt.FLOWD[0], PORT="stuck", WDT="ctrl")
    assert rc == 14 and seen[-1] == "RELEASE" and halted, out
    assert "MAY STILL BE HALTED" in out and "power-cycle the board" in out[out.index("MAY STILL"):], out


@r3._NEEDS_BASH
@pytest.mark.parametrize("row", [0, -1], ids=[r3.FJ, r3.ES])
def test_a_device_that_is_no_m55_of_the_e8(tmp_path: Path, row: int) -> None:
    rc, out, seen, _halted = _writer(tmp_path, *wdt.FLOWD[row], JLINK_DEVICE_FLASH="SOME_M55")
    assert rc == 14 and seen == [] and "does not name an M55 of the Ensemble E8" in out, out


@r3._NEEDS_BASH
@wdt._ALL_FLOWD
def test_a_dry_run_shows_the_lines_and_sends_none(tmp_path: Path, script: str, args: list[str], build) -> None:
    _rc, out, seen, _halted = _writer(tmp_path, script, args, build, FLOWD_DRY_RUN="1")
    assert seen == [] and all(oc.script(kind, HP) in out for kind in oc.STEPS), out


@r3._NEEDS_BASH
def test_every_session_before_the_hold_names_the_core_that_writes() -> None:
    """The generic device attaches to the M55-HP if both cores are on."""
    want = ["exec CORESIGHT_AddAP = Index=0 Type=AHB-AP Addr=0x00300000", "exec CORESIGHT_SetIndexAHBAPToUse = 0"]
    assert wdt._bash("bench_write_core_pin_lines").stdout.splitlines() == want
    for script, _args, _build in wdt.FLOWD:
        if script in r3.EXAMPLES:
            continue  # test_the_same_command_again_after_a_failed_write runs them
        code = wdt._code(wdt.BENCH / script).split("bench_wdt_halt_check ")[0]
        generic = re.findall(r"device \$JLINK_DEVICE_READ\n(?:(?!EOF).*\n)*?connect\n", code)
        assert generic and all("$(bench_write_core_pin_lines)\n" in session for session in generic), script


def test_every_writer_ends_the_hold() -> None:
    """The hold itself is in bench_wdt_halt_check, which test_bench_watchdog_off.py demands."""
    env = (wdt.BENCH / "bench-env.sh").read_text(encoding="utf-8")
    check = env[env.index("\nbench_wdt_halt_check() {"):].split("\n}\n")[0]
    assert check.index("_bench_other_core_hold ") < check.index("bench_jlink_run") < check.index("_still_held")
    for script, _args, _build in wdt.FLOWD:
        code = wdt._code(r3.EXAMPLES.get(script, wdt.BENCH / script))
        assert code.count("bench_other_core_good || exit $?\n") == 1, script
        booted = re.findall(r'^bench_other_core_good booted "(\S+)" \|\| exit \$\?$', code, re.M)
        assert len(booted) == (script in AFTER_WRITE), script
        assert all(code.count(f'> "{name}" 2>&1') == 1 for name in booted), "the output of the reset session"
        assert code.count("bench_other_core_nothing_written") >= 2, script
        assert not re.search(r"^\s*trap ", code, re.M), f"{script}: bench_other_core_on_exit sets the traps"
        traps = re.findall(r"^bench_other_core_on_exit (\S+)", code, re.M)
        assert len(traps) == (script == r3.ES) and all("bench_other_core_end" in code[code.index(f"{name}() {{"):] for name in traps), script


@r3._NEEDS_BASH
def test_the_release_without_a_reset_leaves_it_halted(tmp_path: Path) -> None:
    script, args, build = next(row for row in wdt.FLOWD if row[0] == r3.REL)
    rc, out, seen, halted = _writer(tmp_path, script, args, lambda tp: [*build(tp), "--no-reset"])
    assert rc == 0 and seen == HOLD and halted, out
    assert "stays halted, because this script sent no reset" in out and "POWER-CYCLE" in out, out


@r3._NEEDS_BASH
def test_the_size_of_a_file_is_a_bare_number(tmp_path: Path) -> None:
    """`stat -c` does not exist on macOS, and `wc` there prints blanks first."""
    (tmp_path / "f f").write_bytes(b"x" * 1280)
    blanks = 'wc() { echo "    $(command wc "$@")"; }; '
    for start in ("", blanks):
        assert wdt._bash(f'{start}bench_file_size "{tmp_path}/f f"').stdout == "1280\n"
        assert wdt._bash(f'{start}bench_file_size "{tmp_path}/none"').returncode == 1


@r3._NEEDS_BASH
@pytest.mark.parametrize("what,code", [("exit 0", 0), ("exit 7", 7), ("sleep 30", 124), ("trap '' TERM; while :; do sleep 0.1; done", 137)])
def test_the_limit_without_timeout_gives_the_codes_of_timeout(what: str, code: int) -> None:
    """Also under `set -e`, and with the variables that stand before the call."""
    command = shlex.quote('echo "$FOO"; ' + what)
    res = wdt._bash(f'set -e; rc=0; FOO=bar _bench_limit 1 bash -c {command} || rc=$?; echo "rc=$rc"')
    assert res.stdout == f"bar\nrc={code}\n", res


# --- a script that is stopped ------------------------------------------------

def _stopped(tmp_path: Path, row, knob: str, stop, close: bool = False, **env: str) -> tuple[int, str, list[str], bool]:
    """Calls `stop` with the process when the slow session has started. `close`: nobody reads the output any more."""
    script, args, build = row
    ctx = r3._setup(tmp_path)
    Path(ctx["env"]["TRAP_STUB"]).write_text(wdt._STUB, encoding="utf-8")
    process = subprocess.Popen(
        ["bash", str(ctx["dir"] / script), *args, *build(tmp_path)], cwd=ctx["st"], text=True, encoding="utf-8",
        env={**ctx["env"], "PORT": knob, **env}, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        start_new_session=True)
    try:
        end = time.monotonic() + 60
        while not (tmp_path / "slow").exists():
            assert process.poll() is None and time.monotonic() < end, process.communicate()[0]
            time.sleep(0.02)
        if close:
            process.stdout.close()
            process.stdout = None
        stop(process)
        out = process.communicate(timeout=60)[0] or ""
    finally:
        if process.poll() is None:
            os.killpg(process.pid, signal.SIGKILL)
    log = tmp_path / "port.log"
    halted = json.loads((tmp_path / "port.json").read_text(encoding="utf-8"))["halted"]
    return process.returncode, out, log.read_text(encoding="utf-8").splitlines(), halted


def _group(name: str):
    """As Ctrl-C in a terminal, or `timeout`, does it."""
    return lambda process: os.killpg(process.pid, getattr(signal, name))


def _next_script() -> str:
    """What the next bench script says at its start."""
    return subprocess.run(["bash", "-c", "source ./bench-env.sh"], cwd=wdt.BENCH, capture_output=True, text=True,
                          encoding="utf-8", timeout=60, env={k: v for k, v in os.environ.items()
                                                             if not k.startswith("LG_")}).stderr


#: "MAY", because the probe can restart the chip after such a stop.
MAY = "THE M55-HP MAY STILL BE HALTED"


@r3._NEEDS_BASH
@pytest.mark.parametrize("row,name", [*((row, "SIGTERM") for row in wdt.FLOWD), (wdt.FLOWD[0], "SIGINT"),
                                      (wdt.FLOWD[0], "SIGHUP"), (wdt.FLOWD[-1], "SIGINT")],
                         ids=lambda x: x if isinstance(x, str) else x[0])
def test_a_stop_during_the_write_is_said_on_the_terminal(tmp_path: Path, row, name: str) -> None:
    rc, out, seen, halted = _stopped(tmp_path, row, "slow-write", _group(name))
    # Killed by the signal, not `exit 130`: else a loop around the script goes on.
    assert rc == -getattr(signal, name) and seen == ["READ", "HOLD", "READ"] and halted, (rc, out)
    said = out[out.index(MAY):]
    assert "the probe can" in said and "NEXT:" in said and "STAYS HALTED" not in out, out
    assert ("CUT THE POWER" in said) == (row[0] == r3.ES), out
    assert "MAY STILL BE HALTED" in _next_script()


@r3._NEEDS_BASH
def test_a_signal_to_the_script_alone_waits_for_j_link(tmp_path: Path) -> None:
    start = time.monotonic()
    rc, out, seen, _halted = _stopped(tmp_path, wdt.FLOWD[0], "slow-write",
                                      lambda process: process.send_signal(signal.SIGTERM))
    assert rc == -signal.SIGTERM and MAY in out and time.monotonic() - start > 2, out
    assert seen == [*HOLD, "RESET"], "J-Link came to its end, and no session ran beside it or after it"


@r3._NEEDS_BASH
def test_a_signal_before_the_hold_waits_for_j_link_too(tmp_path: Path) -> None:
    def stop(process: subprocess.Popen[str]) -> None:
        process.send_signal(signal.SIGTERM)
        process.wait(timeout=60)
        assert (tmp_path / "port.log").exists(), "the script ended before J-Link"

    rc, out, seen, _halted = _stopped(tmp_path, wdt.FLOWD[0], "slow-first", stop)
    assert rc == -signal.SIGTERM and seen == ["END"], (seen, out)


@r3._NEEDS_BASH
@pytest.mark.parametrize("name", ["SIGTERM", "SIGINT", "SIGHUP"])
@pytest.mark.parametrize("close", [False, True])
def test_nothing_stops_the_release(tmp_path: Path, name: str, close: bool) -> None:
    """The second Ctrl-C, also with an output that nobody reads any more."""
    rc, out, seen, halted = _stopped(tmp_path, wdt.FLOWD[0], "slow-release", _group(name), close, WDT="ctrl")
    assert rc == 14 and seen[-1] == "RELEASE" and not halted, out
    assert close or 0 < out.index("may be halted until") < out.index("the M55-HP runs again"), out
    assert "HALTED" not in _next_script()


@r3._NEEDS_BASH
def test_a_release_after_a_stop_waits_for_the_probe(tmp_path: Path) -> None:
    """Stopped in the halt check: nothing was written yet, so the core is given back."""
    ctx = "unset SECONDS; SECONDS=0 AEN_OTHER_STATE=held AEN_OTHER_TAG=t AEN_JLINK_STOPPED=0 AEN_OTHER_DIR=" + str(tmp_path)
    res = wdt._bash(f"{ctx}; sleep() {{ SECONDS=$((SECONDS + 1)); }}; bench_jlink_run() {{ echo at $SECONDS >&9; }}; "
                    "exec 9>&1; bench_other_core_end")
    assert res.stdout.split()[:2] == ["at", "10"] and "waiting for it" in res.stderr, res.stdout + res.stderr


@r3._NEEDS_BASH
@pytest.mark.parametrize("gone,back,end", [(99, 99, 10), (3, 5, 8), (3, 99, 16), (9, 11, 14)])
def test_the_wait_for_the_probe(tmp_path: Path, gone: int, back: int, end: int) -> None:
    usb = tmp_path / "usb"
    (usb / "1-1").mkdir(parents=True)
    res = wdt._bash(
        f"export BENCH_JLINK_SYSFS_ROOT={usb} LG_SWD_PATH=1-1; unset SECONDS; SECONDS=100; AEN_JLINK_STOPPED=100; "
        "sleep() { SECONDS=$((SECONDS + 1)); "
        f"[ $SECONDS != {100 + gone} ] || rmdir {usb}/1-1; [ $SECONDS != {100 + back} ] || mkdir {usb}/1-1; }}; "
        "_bench_probe_settle; echo $((SECONDS - 100)) [$AEN_JLINK_STOPPED]")
    assert res.stdout.split() == [str(end), "[]"], res.stdout + res.stderr


@r3._NEEDS_BASH
def test_an_output_that_nobody_reads_leaves_the_note(tmp_path: Path) -> None:
    rc, _out, seen, _halted = _stopped(tmp_path, wdt.FLOWD[0], "slow-write", lambda process: None, close=True)
    assert rc in (141, -signal.SIGPIPE) and seen[:4] == HOLD and "MAY STILL BE HALTED" in _next_script(), (rc, seen)


@r3._NEEDS_BASH
@pytest.mark.skipif(not hasattr(signal, "SIGKILL"), reason="no SIGKILL on this host")
def test_the_next_script_says_it_after_a_kill_9(tmp_path: Path) -> None:
    rc, out, _seen, halted = _stopped(tmp_path, wdt.FLOWD[0], "slow-write", _group("SIGKILL"))
    said = _next_script()
    assert rc == -signal.SIGKILL and halted and "HALTED" not in out, out
    assert "flash-jlink.sh halted the M55-HP" in said and "It MAY STILL BE HALTED" in said, said
    note = Path(re.findall(r"^ {3}(/\S+)$", said, re.M)[0])
    assert note.is_file()
    # The same command again ends it.
    (tmp_path / "again").mkdir()
    rc, out, _seen, halted = _writer(tmp_path / "again", *wdt.FLOWD[0])
    assert not halted and "It MAY STILL BE HALTED" in out and not note.exists() and _next_script() == "", out


@r3._NEEDS_BASH
def test_the_note_is_silent_while_its_script_runs() -> None:
    res = wdt._bash("JLINK_DEVICE_FLASH=AE822_M55_HE; AEN_OTHER_OWN=unknown; _bench_other_core_note_write held; bench_other_core_say_note; "
                    "f=$(_bench_other_core_note); { echo 999999999; tail -n +2 $f; } >$f.new; mv $f.new $f; "
                    "echo then >&2; bench_other_core_say_note")
    before, after = res.stderr.split("then\n")
    assert before == "" and "MAY STILL BE HALTED" in after, res.stderr


@r3._NEEDS_BASH
@pytest.mark.parametrize("what,limit,stopped", [("kill -TERM $$", "", "yes"), ("exit 1", "", "no"),
                                                ("trap '' TERM; while :; do sleep 0.1; done", "1", "yes")])
@pytest.mark.parametrize("tool", ["timeout", "none"])
def test_a_stopped_j_link_is_seen_and_the_last_step_does_not_hang(
        tmp_path: Path, what: str, limit: str, stopped: str, tool: str) -> None:
    """`none`: macOS has no `timeout`."""
    if tool == "timeout" and not shutil.which("timeout"):
        tool = "none"
    (tmp_path / "bin").mkdir()
    for name, text in (("unshare", what), ("JLinkExe", "exit 0")):
        r3_exe = tmp_path / "bin" / name
        r3_exe.write_text(f"#!/usr/bin/env bash\n{text}\n", encoding="utf-8")
        r3_exe.chmod(0o755)
    probe = tmp_path / "usb" / "1-1"
    probe.mkdir(parents=True)
    for name, text in (("serial", "1"), ("busnum", "1"), ("devnum", "2"), ("idVendor", "1366")):
        (probe / name).write_text(text, encoding="utf-8")
    (tmp_path / "c").write_text("exit\n", encoding="utf-8")
    hide = 'command() { [ "$2" != timeout ] && builtin command "$@"; }; ' if tool == "none" else ""
    start = time.monotonic()
    res = wdt._bash(
        f"PATH={tmp_path}/bin:$PATH JLINK_EXE={tmp_path}/bin/JLinkExe LG_SWD_PATH=1-1 BENCH_JLINK_LIMIT={limit}; "
        f"BENCH_JLINK_SYSFS_ROOT={tmp_path}/usb; {hide}bench_jlink_run -CommanderScript {tmp_path}/c; "
        "echo ${AEN_JLINK_STOPPED:+yes}")
    assert (res.stdout.strip() or "no") == stopped, res.stdout + res.stderr
    assert time.monotonic() - start < 20
