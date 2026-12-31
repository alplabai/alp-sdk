# SPDX-License-Identifier: Apache-2.0
"""alp-sdk#3293 -- every script in scripts/bench/aen/ that writes MRAM or loads
RAM through a debugger switches off the watchdog of the old program after the
halt, and proves that before the first `loadbin` / `load_image`.

The real scripts run against a stand-in for JLinkExe that models the watchdog
registers, `verifybin` and `-ExitOnError`. No probe is touched."""
from __future__ import annotations

import json
import re
import shutil
import subprocess
from pathlib import Path

import pytest

from tests.scripts import test_bench_openocd_reset_check as ocd
from tests.scripts import test_bench_ram_run_two_session as ram
from tests.scripts import test_flowd_review_round3 as r3

REPO = Path(__file__).resolve().parents[2]
BENCH = REPO / "scripts" / "bench" / "aen"
E8 = REPO / "metadata" / "socs" / "alif" / "ensemble" / "e8.json"
MARKER = 0xF15A3C2D

OFF = [
    "mem32 0xE000EDF0, 0x1", "mem32 0x40100008, 0x1",
    "w4 0x40100C00 0x1ACCE551", "w4 0x40100008 0x0", "w4 0x4010000C 0x1",
    "w4 0xE000ED04 0x40000000", "w4 0x40100000 0xF15A3C2D", "Sleep 1000",
]
GATES = ["verifybin watchdog-ctrl.bin 0x40100008", "verifybin watchdog-load.bin 0x40100000", "mem32 0xE000EDF0, 0x1"]
WRITTEN = "mem32 0x40100000, 0x3"
RESTORE = "w4 0x40100000 0xFFFFFFFF"
KEEP = "exec SetRestartOnClose = 0"
#: Before `connect` in the read-back of erase-storage.sh: the access port of the M55-HE.
PIN = ["exec InhibitConnectRetries = 1", "exec CORESIGHT_AddAP = Index=0 Type=AHB-AP Addr=0x00300000",
       "exec CORESIGHT_SetIndexAHBAPToUse = 0"]
#: Behind the load of ram-run.sh, which resets the core.
AFTER = [
    *OFF[2:],
    "verifybin watchdog-ctrl-after.bin 0x40100008", "verifybin watchdog-load-after.bin 0x40100000", RESTORE,
]

#: Models: the lock of the watchdog, a `loadbin` without `noreset` (the old program
#: runs and starts its watchdog again), and J-Link's `exit`, which lets a halted core
#: run on unless SetRestartOnClose is 0.
#: Knobs: WDT=ctrl|load (that register keeps its value), WDT=reset|ran (a reset, or
#: counting, while J-Link writes), WDT=restart (the chip restarts in the wait behind
#: the load), HALT=v974|v1016 (`h` fails; V9.74 goes on), HALT=second (V9.74, only in
#: the write session), FAIL_LOAD=1|2 (this `loadbin` fails), RACE (a sector changes
#: behind the pre-read), NO_KEEP (J-Link refuses SetRestartOnClose), OLD (the old
#: program, when it runs after the write, writes its data back into the window),
#: LOST=<regex> (these output lines, and what follows them, are lost), BOTH (both M55
#: cores are on: the generic device attaches to the M55-HP), NO_PIN (J-Link refuses
#: the access port). `.core` is the state of the M55-HE.
_STUB = r'''
import os, re, sys
argv = sys.argv[1:]
cmd = next(argv[i + 1] for i, a in enumerate(argv) if a in ("-CommandFile", "-CommanderScript"))
stop = "-ExitOnError" in argv and argv[argv.index("-ExitOnError") + 1] == "1"
wdt, halt, lost = (os.environ.get(k, "") for k in ("WDT", "HALT", "LOST"))
M, SEC = os.environ["TRAP_MRAM"], 0x4000
LOAD, VALUE, CTRL, LOCK = 0x40100000, 0x40100004, 0x40100008, 0x40100C00
RUNNING = {LOAD: 0xF0A5C3D2, VALUE: 0xE36A3886, CTRL: 3, 0x4010000C: 0, LOCK: 1}
RESET = {LOAD: 0xFFFFFFFF, VALUE: 0xFFFFFFFF, CTRL: 0, 0x4010000C: 0, LOCK: 1}
reg = dict(RUNNING)
lines = open(cmd, encoding="utf-8").read().splitlines()
state = os.path.join(M, ".core")
halted, keep, loads = os.path.exists(state), False, 0
device, pin, hp = "", "", False
no_halt = halt in ("v974", "v1016") or halt == "second" and any(ln.startswith("w4 ") for ln in lines)
log = open(os.environ["TRAP_LOG"], "a", encoding="utf-8")
log.write("SESSION\n")
gone = False


def say(text):
    global gone
    if lost and re.search(lost, text):
        gone = True
    elif text.startswith("J-Link>") or text.startswith("Script"):
        gone = False
    if not gone:
        print(text)


def sector(a):
    f = os.path.join(M, "%08X.bin" % a)
    return open(f, "rb").read() if os.path.exists(f) else bytes(SEC)


print("SEGGER J-Link Commander (stub)")
for ln in lines:
    say("J-Link>" + ln)
    log.write("  " + ln + "\n")
    p = ln.replace(",", " ").split()
    bad = False
    if not p:
        continue
    if p[0] == "device":
        device = p[1]
    elif ln.startswith("exec CORESIGHT_AddAP"):
        if os.environ.get("NO_PIN"):
            say("ERROR: Command string 'CORESIGHT_AddAP': Unsupported value for 'Type' parameter")
        else:
            pin = ln.split("Addr=")[1]
            say("OK (returned: 0)")
    elif p[0] == "connect" and os.environ.get("NO_PROOF") and "flowd-proof" in cmd:
        say("Could not connect to the target device.")
    elif p[0] == "connect":
        say("Found SW-DP with ID 0x4C013477")
        if os.environ.get("SELF_RESET") and not os.environ.get("SELF_RESET_LATE") and any(x.startswith("loadbin") for x in lines):
            say(os.environ["SELF_RESET"])  # J-Link resets the board on its own
        if "_M55_" in device:
            say("AP map detection skipped. User specified AP map and usage.\nAP[4]: Core found")
        elif pin:
            say("AP map detection skipped. User specified AP map and usage.\nAP[0]: Core found")
            hp = pin == "0x00200000"
        else:
            hp = bool(os.environ.get("BOTH"))
            say("AP[2] (APAddr 0x00200000): AHB-AP (IDR: 0x34770008)\nAP[2]: Core found" if hp else
                "AP[3] (APAddr 0x00300000): AHB-AP (IDR: 0x34770008)\nAP[3]: Core found")
        halted = halted and not hp
        say("Cortex-M55 identified.")
    elif p[0] in ("h", "halt"):
        halted = not no_halt
        say("OK\nPC = 08001234, CycleCnt = 0" if halted else "WARNING: CPU could not be halted")
        if no_halt and halt == "v1016":
            say("ERROR: Failed to halt core(s): 'Connect' was not previously called on specified core(s)")
            bad = True
    elif ln == "exec SetRestartOnClose = 0":
        if os.environ.get("NO_KEEP"):
            say("ERROR: Command not found.")
        else:
            keep = True
            say("OK (returned: 1)")
    elif p[0] == "Sleep" and loads and wdt == "restart":
        reg = dict(RESET)
    elif p[0] == "w4":
        a, v = int(p[1], 0), int(p[2], 0)
        if a == LOCK:
            v = int(v != 0x1ACCE551)
        locked = reg[LOCK] and a in (LOAD, CTRL)
        if not (locked or wdt == "ctrl" and a == CTRL or wdt == "load" and a == LOAD):
            reg[a] = v
            if a == LOAD:
                reg[VALUE] = v
        say("Writing %08X -> %08X" % (v, a))
    elif p[0] == "mem32":
        a = int(p[1], 0)
        if a == 0x02401184:
            say("02401184 = 02500000")  # flash-release.sh: the A32 runs from SRAM1
        elif a == 0xE000EDF0:
            say("E000EDF0 = " + ("00130003 " if halted else "00110003 " if no_halt else "00110001 "))
        else:
            say("%08X = " % a + " ".join("%08X" % reg.get(a + 4 * i, 0) for i in range(int(p[2], 0))))
    elif p[0] == "verifybin":
        a = int(p[2], 0)
        say("Opening binary file for reading... [%s]" % p[1])
        bad = open(p[1], "rb").read() != reg[a].to_bytes(4, "little")
        say("Verify failed @ address 0x%08X.\nERROR: Verify failed." % a if bad else "Verify successful.")
    elif p[0] == "savebin":
        a, n = int(p[2], 0), int(p[3], 0)
        say("Opening binary file for writing... [%s]" % p[1])
        read = b"".join(sector(a + i) for i in range(0, n, SEC))[:n]
        if os.environ.get("BAD_READ") and "flowd-proof" in cmd:
            read = b"BAD" + read[3:]
        open(p[1], "wb").write(read)
        say("Reading %d bytes from addr 0x%08X into file...O.K." % (n, a))
    elif p[0] == "loadbin":
        a, data = int(p[2], 0), open(p[1], "rb").read()
        loads += 1
        if os.environ.get("SELF_RESET_LATE"):
            say(os.environ["SELF_RESET"])
        if os.environ.get("FAIL_LOAD") == str(loads):
            say("Downloading file [x]...\n****** Error: Programming failed @ address 0x%08X\n"
                "Failed to perform RAMCode-sided Prepare()" % a if loads == 2 else
                "Downloading file [x]...\n****** Error: Programming failed @ address 0x%08X" % a)
            bad = True
        else:
            say("Downloading file [%s]...\nO.K." % p[1])
        if "noreset" not in p:
            reg = dict(RUNNING)
        elif wdt == "reset":
            reg = dict(RESET)
        elif wdt == "ran":
            reg[VALUE] -= 1000
        if a >= 0x80000000 and not bad:
            log.write("  MRAM-WRITE\n")
            for i in range(0, len(data), SEC):
                open(os.path.join(M, "%08X.bin" % (a + i)), "wb").write(data[i:i + SEC])
    elif p[0] == "go":
        say("Memory map 'after startup completion point' is active\nOK")  # as V10.16 does
    elif p[0] == "mem8":
        say("%s = 68 69 00 00" % p[1][2:].upper())
    if bad and stop:
        break
say("Script processing completed.")
if hp:
    pass  # this session does not touch the M55-HE
elif halted and keep:
    open(state, "w").close()
else:
    if os.path.exists(state):
        os.remove(state)
    if loads and os.environ.get("OLD") or os.path.exists(state + "-old"):
        open(state + "-old", "w").close()
        open(os.path.join(M, "80560000.bin"), "wb").write(b"OLD" + bytes(SEC - 3))
if os.environ.get("RACE") and "flowd-read." in cmd:
    open(os.path.join(M, "8057C000.bin"), "wb").write(b"RACE" + bytes(SEC - 4))
'''

FLOWD = [
    (r3.FJ, ["--atoc-unqueryable"], lambda tp: [str(r3._fake_build_dir(tp, "app"))]),
    (r3.HP, ["--atoc-unqueryable"], lambda tp: [str(r3._fake_build_dir(tp, "hp"))]),
    (r3.MX, ["--atoc-unqueryable"], lambda tp: [str(r3._fake_build_dir(tp, "app", slot0=True))]),
    (r3.DUAL, ["--replace-atoc"], lambda tp: [str(r3._fake_build_dir(tp, "hp")), str(r3._fake_build_dir(tp, "he"))]),
    (r3.FW, ["--replace-atoc"], lambda tp: [str(r3._fake_build_dir(tp, "he", firewall_probe=True))]),
    (r3.NPU, ["write"], r3._npu_write),
    (r3.REL, ["write"], r3._release_write),
    (r3.ES, [], lambda tp: []),
]
_ALL_FLOWD = pytest.mark.parametrize("script,args,build", FLOWD, ids=[row[0] for row in FLOWD])
NO_RESET = (r3.DUAL, r3.FW, r3.ES)


def _flowd(tmp_path: Path, script: str, args: list[str], build, **env: str) -> tuple[int, str, list[str]]:
    """Exit code, output, and the lines of the write session that J-Link ran
    (empty without one)."""
    ctx = r3._setup(tmp_path)
    Path(ctx["env"]["TRAP_STUB"]).write_text(_STUB, encoding="utf-8")
    res = r3._run(ctx, script, [*args, *build(tmp_path)], extra_env=env)
    (tmp_path / "all.log").write_text(r3._sessions_log(ctx), encoding="utf-8")
    return res.returncode, res.stdout + res.stderr, _session_with(r3._sessions_log(ctx), "w4 ")


def _session_with(log: str, start: str) -> list[str]:
    for part in log.split("SESSION\n"):
        lines = [_short(ln.strip()) for ln in part.splitlines()]
        if any(ln.startswith(start) for ln in lines):
            return lines
    return []


def _short(line: str) -> str:
    """Without the folder of a gate file."""
    return re.sub(r"^verifybin \S*/(watchdog-)", r"verifybin \1", line)


def _assert_order(lines: list[str], halt: str = "h") -> None:
    first = next(i for i, ln in enumerate(lines) if ln.startswith("loadbin "))
    at = lines.index(halt)
    assert lines[at + 1:at + 1 + len(OFF)] == OFF, "the off lines stand right behind the halt"
    assert lines[first - len(GATES):first] == GATES, "the gates stand right before the first loadbin"
    assert at + len(OFF) < first - len(GATES) + 1


# --- the address and the lines -----------------------------------------------

def _env_value(name: str) -> str:
    found = re.search(rf"^{name}=(\S+)$", (BENCH / "bench-env.sh").read_text(encoding="utf-8"), re.M)
    assert found, name
    return found[1]


def test_the_address_is_that_of_the_soc_metadata() -> None:
    blocks = [core["watchdog"] for core in json.loads(E8.read_text(encoding="utf-8"))["cores"]
              if core["id"] in ("m55_hp", "m55_he")]
    assert len(blocks) == 2
    for block in blocks:
        assert (block["type"], block["base"]) == ("arm-cmsdk-apb", _env_value("AEN_WDT_BASE"))
    assert int(_env_value("AEN_WDT_MARKER"), 16) == MARKER


def test_no_secure_alias_of_the_watchdog() -> None:
    for path in BENCH.glob("*.sh"):
        assert not re.search(r"0x501[0-9A-Fa-f]{5}\b", path.read_text(encoding="utf-8")), path.name


# --- Flow D writers ----------------------------------------------------------

@r3._NEEDS_BASH
@_ALL_FLOWD
def test_writer_switches_off_and_checks_before_the_write(tmp_path: Path, script: str, args: list[str], build) -> None:
    rc, out, lines = _flowd(tmp_path, script, args, build)
    assert "the watchdog of the old program was off before the write" in out, out
    assert "J-Link ended early" not in out, out
    # 3/7: this stand-in has no beacon or console to read after a good flash.
    assert rc != 14 and "MRAM-WRITE" in lines, out
    _assert_order(lines)
    loads = [ln for ln in lines if ln.startswith("loadbin ")]
    assert all(ln.endswith(", noreset") for ln in loads), "a reset would start the old program again"
    behind = lines[max(i for i, ln in enumerate(lines) if ln.startswith("loadbin ")) + 2:]
    assert behind[0] == WRITTEN
    if script in NO_RESET:
        assert behind[1:] == [RESTORE, "exit"]
    else:
        assert behind[1] == "verifybin watchdog-load-written.bin 0x40100000", "a gate before the reset"
        assert behind[-4:] == ["RSetType 2", "r", "g", "exit"]
    # The session before it only halts and reads, on the same device, and resets nothing.
    sessions = [[ln.strip() for ln in part.splitlines()]
                for part in (tmp_path / "all.log").read_text(encoding="utf-8").split("SESSION\n")]
    write = next(i for i, part in enumerate(sessions) if any(ln.startswith("w4 ") for ln in part))
    assert sessions[write - 1] == [*lines[:4], "h", "mem32 0xE000EDF0, 0x1", "exit"]


@r3._NEEDS_BASH
@_ALL_FLOWD
@pytest.mark.parametrize("wrong", ["ctrl", "load"])
def test_writer_stops_on_a_wrong_register(tmp_path: Path, script: str, args: list[str], build, wrong: str) -> None:
    rc, out, lines = _flowd(tmp_path, script, args, build, WDT=wrong)
    assert rc == 14, out
    assert "NOTHING was written" in out and "power-cycle the board" in out, out
    assert lines and not any(ln.startswith(("loadbin ", "MRAM-WRITE", "RSetType")) for ln in lines), lines


@r3._NEEDS_BASH
@_ALL_FLOWD
@pytest.mark.parametrize("lost", ["Verify successful", "verifybin .*watchdog-load.bin", "^40100000 ="])
def test_writer_is_never_good_when_output_is_lost(tmp_path: Path, script: str, args: list[str], build, lost: str) -> None:
    rc, out, _lines = _flowd(tmp_path, script, args, build, LOST=lost)
    assert rc == 14, out
    assert "NOT PROVEN" in out and "NOTHING was written" not in out, out


@r3._NEEDS_BASH
@_ALL_FLOWD
@pytest.mark.parametrize("env", [{"HALT": "v974"}, {"HALT": "v1016"}, {"LOST": "E000EDF0 ="}])
def test_no_write_session_without_a_proven_halt(
        tmp_path: Path, script: str, args: list[str], build, env: dict[str, str]) -> None:
    rc, out, lines = _flowd(tmp_path, script, args, build, **env)
    assert rc == (5 if script == r3.MX else 14), out
    assert "NOTHING was written" in out and "CUT THE POWER" not in out, out
    log = (tmp_path / "all.log").read_text(encoding="utf-8")
    assert lines == [] and "loadbin" not in log and "RSetType" not in log


@r3._NEEDS_BASH
@_ALL_FLOWD
def test_a_halt_that_fails_only_in_the_write_session_is_reported(
        tmp_path: Path, script: str, args: list[str], build) -> None:
    """What is left with V9.74, in `tan flash` too: it writes."""
    rc, out, lines = _flowd(tmp_path, script, args, build, HALT="second")
    assert "MRAM-WRITE" in lines
    assert rc == (5 if script == r3.MX else 14), out
    assert "NOTHING was written" not in out, out


@r3._NEEDS_BASH
@_ALL_FLOWD
@pytest.mark.parametrize("wdt", ["reset", "ran"])
def test_a_reset_during_the_write_is_a_failure(
        tmp_path: Path, script: str, args: list[str], build, wdt: str) -> None:
    rc, out, lines = _flowd(tmp_path, script, args, build, WDT=wdt)
    assert rc == 14, out
    assert "WHILE J-Link wrote" in out and "may be incomplete" in out, out
    log = (tmp_path / "all.log").read_text(encoding="utf-8")
    assert log.count("MRAM-WRITE") == lines.count("MRAM-WRITE"), "the write is never repeated"
    if script in NO_RESET or wdt == "reset":  # the gate reads LOAD, which counting does not change
        assert "RSetType" not in log and "sent no reset" in out, out
    else:
        assert "may have been started" in out, out
    assert "NEXT:" in out


@r3._NEEDS_BASH
def test_a_reset_during_the_write_counts_when_the_read_is_lost(tmp_path: Path) -> None:
    rc, out, _lines = _flowd(tmp_path, *FLOWD[0], WDT="reset", LOST="^40100000 =")
    assert rc == 14 and "not read after the write" in out and "sent no reset" in out, out


@r3._NEEDS_BASH
def test_not_started_is_not_said_when_the_end_is_lost(tmp_path: Path) -> None:
    rc, out, _lines = _flowd(tmp_path, *FLOWD[0], WDT="reset", LOST="Script processing")
    assert rc == 14 and "may have been started" in out and "sent no reset" not in out, out


@r3._NEEDS_BASH
@pytest.mark.parametrize("env", [{"FAIL_LOAD": "2"}, {"FAIL_LOAD": "1"}, {"LOST": "."}])
def test_mramxip_does_not_say_nothing_was_written_after_a_loadbin(tmp_path: Path, env: dict[str, str]) -> None:
    """V9.74, the halt fails only in the write session; then the second `loadbin` fails too."""
    script, args, build = FLOWD[2]
    if "LOST" in env:
        env = {"LOST": "PC = |J-Link>loadbin|Downloading|Script processing"}
    rc, out, _lines = _flowd(tmp_path, script, args, build, HALT="second", **env)
    assert rc == 5 and "NOTHING was written" not in out and "may be incomplete" in out, out


@r3._NEEDS_BASH
@_ALL_FLOWD
def test_a_failed_loadbin_ends_the_session(tmp_path: Path, script: str, args: list[str], build) -> None:
    rc, out, lines = _flowd(tmp_path, script, args, build, FAIL_LOAD="1")
    assert rc == 3 and "the write session ended early" in out, out
    assert "NEXT:" in out[out.index("the write session ended early"):], out
    assert len([ln for ln in lines if ln.startswith("loadbin ")]) == 1, "the second image is not sent"
    assert "RSetType" not in (tmp_path / "all.log").read_text(encoding="utf-8")


@r3._NEEDS_BASH
def test_an_early_end_is_no_success_even_with_a_good_read_back(tmp_path: Path) -> None:
    """The MRAM already had the data, and J-Link ended before the reset."""
    _script, args, build = FLOWD[-1]
    rc, out, _lines = _flowd(tmp_path, r3.ES, args, build, FAIL_LOAD="1")  # the window is blank before
    assert "verified all-0x00" in out and rc == 3, out


@r3._NEEDS_BASH
@pytest.mark.parametrize("script,args,build", FLOWD[:3], ids=[row[0] for row in FLOWD[:3]])
@pytest.mark.parametrize("env,said,unsaid", [
    ({}, "HAS already been written and booted", "was not started"),
    ({"FAIL_LOAD": "1"}, "was not started", "written and booted")])
def test_race_text_says_if_the_board_was_booted(
        tmp_path: Path, script: str, args: list[str], build, env: dict[str, str], said: str, unsaid: str) -> None:
    rc, out, _lines = _flowd(tmp_path, script, args, build, RACE="1", **env)
    assert rc == 11 and "RACE DETECTED" in out, out
    assert said in out and unsaid not in out, out


# --- erase-storage.sh: the old program must not write its data back ----------

def _erase(tmp_path: Path, **env: str) -> tuple[int, str, bytes]:
    rc, out, lines = _flowd(tmp_path, r3.ES, [], FLOWD[-1][2], OLD="1", **env)
    if KEEP in lines:
        first = next(i for i, ln in enumerate(lines) if ln.startswith("loadbin "))
        assert lines.index("h") < lines.index(KEEP) < first, "it also holds after a failed loadbin"
    return rc, out, (tmp_path / "mram" / "80560000.bin").read_bytes()


@r3._NEEDS_BASH
def test_erase_leaves_the_old_program_halted(tmp_path: Path) -> None:
    rc, out, window = _erase(tmp_path)
    assert rc == 0 and "at the time of the read-back" in out, out
    assert "may have run between" not in out
    assert window == bytes(len(window)), "the old program wrote its data back"
    assert (tmp_path / "mram" / ".core").exists(), "the core runs after the read-back"


@r3._NEEDS_BASH
def test_erase_is_not_good_when_the_core_runs_on(tmp_path: Path) -> None:
    rc, out, window = _erase(tmp_path, NO_KEEP="1")
    assert rc == 3 and window.startswith(b"OLD"), out
    assert "may have run between the write and the read-back" in out, out


@r3._NEEDS_BASH
def test_erase_read_back_attaches_to_the_core_that_wrote(tmp_path: Path) -> None:
    rc, out, _window = _erase(tmp_path, BOTH="1")
    assert rc == 0 and "may have run between" not in out, out
    proof = next(part for part in (tmp_path / "all.log").read_text(encoding="utf-8").split("SESSION\n") if KEEP in part
                 and "loadbin" not in part)
    lines = [ln.strip() for ln in proof.splitlines()]
    at = lines.index("connect")
    assert lines[at - 3:at] == PIN


@r3._NEEDS_BASH
@pytest.mark.parametrize("env,core", [
    ({"BOTH": "1", "NO_PIN": "1"}, "the M55-HP"),
    ({"LOST": "^AP|User specified|AP.*Core found"}, "a core that the J-Link output does not identify"),
])
def test_erase_names_another_core_and_is_not_proven(tmp_path: Path, env: dict[str, str], core: str) -> None:
    rc, out, _window = _erase(tmp_path, **env)
    assert rc == 14 and f"the read-back session was on {core}." in out, out
    assert "NOT PROVEN that the core that wrote is still halted" in out and "LAST STEP: CUT THE POWER" in out, out
    for wrong in ("may have run between", "PROOF FAILED", "Do not treat the window as erased"):
        assert wrong not in out, out


#: The attach part of recorded J-Link output (tan-cli tests/fixtures/jlink_transcripts and
#: jlink_flowd_write_m55_he_v1016.txt); the scan of the M55-HP is put together from them.
_SCAN = ("J-Link>connect\nAP[0] (APAddr 0x00040000): AHB-AP (IDR: 0x34770008)\n"
         "AP[1] (APAddr 0x00050000): APB-AP (IDR: 0x24770006)\n"
         "AP[{n}] (APAddr {a}): AHB-AP (IDR: 0x34770008)\n"
         "AP[0]: Skipped. Could not read AHB ROM register\nAP[{n}]: Core found\n")
_PINNED = ("J-Link>exec InhibitConnectRetries = 1\n{ok}J-Link>exec CORESIGHT_AddAP = Index=0 Type=AHB-AP Addr={a}\n{ok}"
           "J-Link>exec CORESIGHT_SetIndexAHBAPToUse = 0\n{ok}J-Link>connect\n"
           "AP map detection skipped. User specified AP map and usage.\nAP[0]: Core found\n")
_HE, _HP, _OK = "0x00300000", "0x00200000", "OK (returned: 0)\n"


@r3._NEEDS_BASH
@pytest.mark.parametrize("transcript,ap", [
    (_SCAN.format(n=2, a=_HP), _HP), (_SCAN.format(n=3, a=_HE), _HE),
    (_PINNED.format(ok="", a=_HE), _HE), (_PINNED.format(ok=_OK, a=_HE), _HE),  # V9.74, V10.16
    (_PINNED.format(ok=_OK, a=_HP).replace("\n", "\r\n"), _HP),
    (_PINNED.format(ok="ERROR: Command not found.\n", a=_HE), ""),
    (_PINNED.format(ok=_OK, a=_HE).replace("AP map detection skipped. User specified AP map and usage.\n", ""), ""),
    (_PINNED.format(ok=_OK, a=_HE).replace("AP[0]: Core found\n", ""), ""),
    (_SCAN.format(n=2, a=_HP) + _SCAN.format(n=3, a=_HE), ""),
    ("J-Link>connect\nAP map detection skipped. User specified AP map and usage.\nAP[4]: Core found\n", ""),
])
def test_core_that_j_link_found(tmp_path: Path, transcript: str, ap: str) -> None:
    (tmp_path / "o").write_bytes(transcript.encode())
    assert _bash(f'_bench_wdt_core_ap "{tmp_path}/o"').stdout.strip() == ap


@r3._NEEDS_BASH
def test_the_access_port_follows_the_device_of_the_write_session() -> None:
    names = [("AE822FA0E5597LS0_M55_HE", _HE), ("AE822FA0E5597LS0_M55_HP", _HP), ("Cortex-M55", "")]
    for name, ap in names:
        assert _bash(f"JLINK_DEVICE_FLASH={name}; _bench_wdt_write_ap").stdout.strip() == ap


@r3._NEEDS_BASH
@pytest.mark.parametrize("env", [
    {}, {"NO_KEEP": "1"}, {"NO_PIN": "1", "BOTH": "1"}, {"WDT": "reset"}, {"FAIL_LOAD": "1"}, {"HALT": "second"},
    {"LOST": "Verify successful"}, {"LOST": "Reading "}])
def test_the_last_text_of_an_erase_says_cut_the_power(tmp_path: Path, env: dict[str, str]) -> None:
    rc, out, _lines = _flowd(tmp_path, r3.ES, [], FLOWD[-1][2], **env)
    if "loadbin" not in (tmp_path / "all.log").read_text(encoding="utf-8"):
        assert rc != 0 and "CUT THE POWER" not in out
        return
    last = out[out.index("LAST STEP: CUT THE POWER"):]
    assert "old storage data in RAM" in last and last.rstrip().endswith("the core runs on."), out
    assert "keep the board switched on" not in out


@r3._NEEDS_BASH
@_ALL_FLOWD
def test_dry_run_shows_the_lines(tmp_path: Path, script: str, args: list[str], build) -> None:
    rc, out, lines = _flowd(tmp_path, script, args, build, FLOWD_DRY_RUN="1")
    assert rc == (0 if script == r3.ES else 10), out
    assert lines == [], "no write session may run"
    halt, write = out[out.index("DRY RUN: nothing"):].split("--- write session, only if")
    assert "\nconnect\nh\nmem32 0xE000EDF0, 0x1\nexit\n" in halt
    _assert_order([_short(ln) for ln in write.splitlines()])


# --- the check itself --------------------------------------------------------

@r3._NEEDS_BASH
@pytest.mark.parametrize("transcript,code,said", [
    ("", 14, "NOT PROVEN"),
    # The end is lost: a write may have followed.
    ("J-Link>verifybin /t/watchdog-ctrl.bin 0x40100008\nERROR: Verify failed.\n", 14, "NOT PROVEN"),
    ("J-Link>verifybin /t/watchdog-ctrl.bin 0x40100008\r\nERROR: Verify failed.\r\n"
     "Script processing completed.\r\n", 14, "NOTHING was written"),
    ("J-Link>verifybin /t/watchdog-ctrl.bin 0x40100008\nERROR: Verify failed.\nDownloading file [x]\n"
     "Script processing completed.\n", 14, "NOT PROVEN"),
    ("J-Link>verifybin /t/watchdog-ctrl.bin 0x40100008\nVerify successful.\n"
     "J-Link>verifybin /t/watchdog-load.bin 0x40100000\nVerify successful.\n"
     "J-Link>mem32 0xE000EDF0, 0x1\nE000EDF0 = FFFFFFFF\nJ-Link>loadbin a 0x80010000, noreset\n", 14, "NOT PROVEN"),
    ("J-Link>verifybin /t/watchdog-ctrl.bin 0x40100008\nVerify successful.\n"
     "J-Link>verifybin /t/watchdog-load.bin 0x40100000\nVerify successful.\n"
     "J-Link>mem32 0xE000EDF0, 0x1\nE000EDF0 = 00130003\nJ-Link>loadbin a 0x80010000, noreset\nO.K.\n"
     "J-Link>mem32 0x40100000, 0x3\r\n40100000 = F15A3C2D F15A3C2D 00000000 \r\nJ-Link>exit\n", 0, "was off before the write"),
    # The registers are good, but the end behind the write is lost.
    ("J-Link>verifybin /t/watchdog-ctrl.bin 0x40100008\nVerify successful.\n"
     "J-Link>verifybin /t/watchdog-load.bin 0x40100000\nVerify successful.\n"
     "J-Link>mem32 0xE000EDF0, 0x1\nE000EDF0 = 00130003\nJ-Link>loadbin a 0x80010000, noreset\nO.K.\n"
     "J-Link>mem32 0x40100000, 0x3\n40100000 = F15A3C2D F15A3C2D 00000000 \n"
     "J-Link>verifybin /t/watchdog-load-written.bin 0x40100000\n", 14, "ended at the check of the watchdog behind"),
    # Good gates behind the load prove nothing.
    ("J-Link>loadbin a 0x80010000, noreset\nJ-Link>verifybin /t/watchdog-ctrl.bin 0x40100008\nVerify successful.\n"
     "J-Link>verifybin /t/watchdog-load.bin 0x40100000\nVerify successful.\n"
     "J-Link>mem32 0xE000EDF0, 0x1\nE000EDF0 = 00130003\nJ-Link>exit\n", 14, "NOT PROVEN"),
])
def test_check(tmp_path: Path, transcript: str, code: int, said: str) -> None:
    script = [*OFF, "verifybin /t/watchdog-ctrl.bin 0x40100008", "verifybin /t/watchdog-load.bin 0x40100000",
              "mem32 0xE000EDF0, 0x1", "loadbin a 0x80010000, noreset", WRITTEN, "exit"]
    (tmp_path / "s").write_text("\n".join(script) + "\n", encoding="utf-8")
    (tmp_path / "o").write_bytes(transcript.encode())
    res = _bash(f'bench_wdt_check t "{tmp_path}/s" "{tmp_path}/o"')
    assert (res.returncode, said in res.stderr) == (code, True), res.stderr


@r3._NEEDS_BASH
@_ALL_FLOWD
def test_an_error_word_in_a_folder_name_is_no_error(tmp_path: Path, script: str, args: list[str], build) -> None:
    folder = tmp_path / "failsafe-board" / "cannot-error" / "tmp"
    folder.mkdir(parents=True)
    rc, out, _lines = _flowd(tmp_path, script, args, build, TMPDIR=str(folder))
    # Two scripts read a beacon after the good flash, and this stand-in has none.
    beacon = script in (r3.DUAL, r3.FW)
    assert (rc, "magic mismatch" in out) == ((1, True) if beacon else (0, False)), out
    assert "J-Link ended early" not in out, out
    assert f"[{folder}/" in _transcripts(folder), "the test is only good if J-Link printed the folder"


@r3._NEEDS_BASH
def test_a_real_error_in_such_a_folder_still_counts(tmp_path: Path) -> None:
    folder = tmp_path / "failsafe-board" / "tmp"
    folder.mkdir(parents=True)
    rc, out, _lines = _flowd(tmp_path, *FLOWD[0], WDT="ctrl", TMPDIR=str(folder))
    assert rc == 14 and "NOTHING was written" in out and "ERROR: Verify failed." in out, out


_T = "/t/Failsafe-Board"


@r3._NEEDS_BASH
@pytest.mark.parametrize("said,code", [
    (f"Opening binary file for reading... [{_T}/watchdog-ctrl.bin]", 0),
    (f"Opening binary file for reading... [{_T.upper()}/WATCHDOG-CTRL.BIN]", 0),
    (f"Script file read: {_T}/s", 0),
    (f"Reading from {_T}/watchdog-ctrl.bin, then {_T}/watchdog-ctrl.bin", 0),
    ("Opening binary file for reading... [/images/no-error/app-fail.bin]", 0),  # an image of the user
    ("/images/no-error/app-fail.bin: opening /images/no-error/app-fail.bin", 0),
    # A real error in a line with the path, before, behind and between two.
    (f"ERROR: File [{_T}/watchdog-ctrl.bin]", 14),
    (f"Failed to open file [{_T}/watchdog-ctrl.bin]", 14),
    (f"[{_T}/watchdog-ctrl.bin] could not be read", 14),
    (f"{_T}/watchdog-ctrl.bin: cannot read {_T}/watchdog-ctrl.bin", 14),
    # Not the path of this run, and names that only begin or end like it.
    ("/other/fail.bin", 14), (f"{_T}-2/x", 14), (f"/x{_T}/x", 14),
    # The user can call a file or a folder like the word itself.
    ("Error", 14), ("fail", 14), ("Using fallback: reset pin.", 14),
])
def test_check_takes_only_the_known_paths_out(tmp_path: Path, said: str, code: int) -> None:
    script = [*OFF, f"verifybin {_T}/watchdog-ctrl.bin 0x40100008", f"verifybin {_T}/watchdog-load.bin 0x40100000",
              "mem32 0xE000EDF0, 0x1", "loadbin error 0x80010000, noreset",
              "loadbin /images/no-error/app-fail.bin 0x80020000, noreset", "exit"]
    scratch = "pin." if "pin." in said else "fail"
    (tmp_path / "s").write_text("\n".join(script) + "\n", encoding="utf-8")
    (tmp_path / "o").write_text(
        f"J-Link>{script[-6]}\n{said}\nVerify successful.\nJ-Link>{script[-5]}\nVerify successful.\n"
        f"J-Link>{script[-4]}\nE000EDF0 = 00130003\nJ-Link>{script[-3]}\nO.K.\nJ-Link>exit\n", encoding="utf-8")
    res = _bash(f'TMPDIR={_T}; FLOWD_SCRATCH="{scratch}"; bench_wdt_check t "{tmp_path}/s" "{tmp_path}/o"')
    assert res.returncode == code, res.stderr
    assert code == 0 or "NOT PROVEN" in res.stderr, res.stderr


def _transcripts(folder: Path) -> str:
    return "".join(f.read_text(encoding="utf-8", errors="replace") for f in folder.rglob("*.out"))


def _bash(command: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        ["bash", "-c", "unset LG_PLACE LG_COORDINATOR LG_SWD_PATH; source ./bench-env.sh >/dev/null 2>&1; " + command],
        cwd=BENCH, capture_output=True, text=True, encoding="utf-8", timeout=60)


# --- ram-run.sh --------------------------------------------------------------

def _ram(tmp_path: Path, preload: str | None = None, **env: str) -> tuple[int, str, list[str]]:
    stub, log = tmp_path / "wdt-stub.py", tmp_path / "wdt.log"
    stub.write_text(_STUB, encoding="utf-8")
    wrapper = tmp_path / "wdt-wrapper.sh"
    ram._write_exe(wrapper, f'#!/usr/bin/env bash\nshift\nexec python3 "{stub}" "$@"\n')
    res, _calls, _tmp = ram._run_ram_run(
        tmp_path, aen_jlink_run=str(wrapper), preload=preload,
        extra_env={"TRAP_LOG": str(log), "TRAP_MRAM": str(tmp_path), **env})
    return res.returncode, res.stdout + res.stderr, _session_with(log.read_text(encoding="utf-8"), "w4 ")


@ram._needs_e2e
def test_ram_run_order(tmp_path: Path) -> None:
    rc, out, lines = _ram(tmp_path)
    assert rc == 0, out
    _assert_order(lines, "halt")
    load = next(i for i, ln in enumerate(lines) if ln.startswith("loadbin "))
    assert lines[load + 1:load + 1 + len(AFTER)] == AFTER
    assert lines[load + 1 + len(AFTER)].startswith("setpc ") and lines[-2:] == ["go", "exit"]


@ram._needs_e2e
@pytest.mark.parametrize("end", ["", ", noreset"])
def test_ram_run_gates_stand_before_a_preload_with_its_own_loadbin(tmp_path: Path, end: str) -> None:
    (tmp_path / "x.bin").write_bytes(b"x")
    preload = tmp_path / "pre.jlink"
    preload.write_text(f"loadbin {tmp_path}/x.bin 0x02000000{end}\n", encoding="utf-8")
    rc, out, lines = _ram(tmp_path, preload=str(preload))
    assert rc == 0, out
    _assert_order(lines, "halt")


@ram._needs_e2e
@pytest.mark.parametrize("env,said", [
    ({"WDT": "ctrl"}, "NOTHING was written"), ({"WDT": "load"}, "NOTHING was written"),
    ({"WDT": "restart"}, "loaded but NOT started"), ({"LOST": "Verify successful"}, "NOT PROVEN"),
    ({"HALT": "v974"}, "NOT PROVEN"), ({"HALT": "v1016"}, "NOTHING was written")])
def test_ram_run_exits_14(tmp_path: Path, env: dict[str, str], said: str) -> None:
    rc, out, lines = _ram(tmp_path, **env)
    assert rc == 14 and said in out, out
    if "WDT" in env:
        assert "if an earlier flash of this board failed or was stopped, keep it switched on" in out, out
        assert "go" not in lines
        assert any(ln.startswith("loadbin ") for ln in lines) == (env["WDT"] == "restart")


@ram._needs_e2e
@pytest.mark.parametrize("write,core", [("unknown", "held"), ("good", "held"), ("unknown", "runs")])
def test_ram_run_loads_nothing_while_the_other_core_may_be_halted(tmp_path: Path, write: str, core: str) -> None:
    """alp-sdk#3331. Its load resets the board, so also not while a flash may be incomplete."""
    res = _bash(f"JLINK_DEVICE_FLASH=AE822_M55_HE; AEN_OTHER_OWN={write} _bench_other_core_note_write {core}; "
                "_bench_other_core_note")
    note = Path(res.stdout.strip())
    note.write_text(note.read_text(encoding="utf-8").replace("\nbash\n", "\nflash-jlink.sh\n", 1), encoding="utf-8")
    rc, out, lines = _ram(tmp_path)
    assert rc == 14 and lines == [] and "Nothing was loaded" in out, out
    refused = out[out.index("Nothing was loaded"):]
    assert "damaged" not in refused, refused
    assert ("a power cycle ends this" in refused) == (write == "good"), refused
    assert ("do not reset it" in refused) == (write != "good"), refused


@ram._needs_e2e
def test_ram_run_needs_the_second_stop(tmp_path: Path) -> None:
    """The reset of its `loadbin` lets the old program start the watchdog again: without
    the lines behind the load the image would run with it."""
    rc, out, lines = _ram(tmp_path)
    assert rc == 0, out
    load = next(i for i, ln in enumerate(lines) if ln.startswith("loadbin "))
    assert "noreset" not in lines[load]
    assert "w4 0x40100008 0x0" in lines[load:lines.index("go")]


# --- openocd-ram-run.sh ------------------------------------------------------

_TCL_DRIVER = """
array set R {0x40100000 0xFFFFFFFF 0x40100008 0x3 0x4010000C 0x0 0x40100C00 0x1 0xE000ED04 0x0 0xE000EDF0 %s}
proc echo {s} { puts $s }
proc shutdown {args} { puts "SHUTDOWN $args" }
proc sleep {ms} { puts "SLEEP $ms" }
proc mww {a v} { global R; puts "MWW $a $v"; if {$a ne "%s"} { set R($a) $v } }
proc mdw {a} { global R; if {$a eq "%s"} { error lost }; return "$a: [format %%08x $R($a)] " }
source [lindex $argv 0]
puts "RC [catch {alp_wdt_off; alp_wdt_check; alp_wdt_after}]"
"""


def _tcl(tmp_path: Path, stuck: str = "", unreadable: str = "", dhcsr: str = "0x00130003") -> list[str]:
    text = _bash("bench_openocd_wdt_tcl").stdout
    assert "REFUSE" not in text and "PASS" not in text, "OpenOCD echoes this text at debug_level 3"
    (tmp_path / "wdt.tcl").write_text(text, encoding="utf-8")
    (tmp_path / "driver.tcl").write_text(_TCL_DRIVER % (dhcsr, stuck, unreadable), encoding="utf-8")
    res = subprocess.run(["tclsh", str(tmp_path / "driver.tcl"), str(tmp_path / "wdt.tcl")],
                         capture_output=True, text=True, encoding="utf-8", timeout=60)
    assert res.returncode == 0, res.stderr
    return res.stdout.splitlines()


_NEEDS_TCLSH = pytest.mark.skipif(shutil.which("tclsh") is None, reason="needs tclsh")


@ocd._NEEDS_BASH
@_NEEDS_TCLSH
def test_openocd_procs_switch_off_and_check(tmp_path: Path) -> None:
    assert _tcl(tmp_path) == [
        "alp-wdt: before ctrl=0x00000003",
        "MWW 0x40100C00 0x1ACCE551", "MWW 0x40100008 0x00000000", "MWW 0x4010000C 0x00000001",
        "MWW 0xE000ED04 0x40000000", "MWW 0x40100000 0xF15A3C2D", "SLEEP 1000",
        "alp-wdt: PASS ctrl=0x00000000 load=0xF15A3C2D dhcsr=0x00130003",
        "MWW 0x40100000 0xFFFFFFFF", "RC 0"]


@ocd._NEEDS_BASH
@_NEEDS_TCLSH
@pytest.mark.parametrize("fault", [
    {"stuck": "0x40100008"}, {"stuck": "0x40100000"}, {"unreadable": "0x40100008"}, {"unreadable": "0x40100000"},
    {"dhcsr": "0x00110003"}, {"dhcsr": "0xFFFFFFFF"}])
def test_openocd_procs_refuse(tmp_path: Path, fault: dict[str, str]) -> None:
    out = _tcl(tmp_path, **fault)
    assert any(ln.startswith("alp-wdt: REFUSE ") for ln in out), out
    assert out[-2:] == ["SHUTDOWN error", "RC 1"], out
    assert not any(ln.startswith("alp-wdt: PASS") for ln in out)


@ocd._NEEDS_BASH
def test_openocd_script_order(tmp_path: Path) -> None:
    ocd._run_script(tmp_path, "pass")
    argv = (tmp_path / "argv.log").read_text(encoding="utf-8").splitlines()
    commands = [a for a in argv if a != "-c"]
    load = next(i for i, a in enumerate(commands) if a.startswith("load_image "))
    assert (commands[load - 1], commands[load + 1]) == ("alp_wdt_check", "alp_wdt_after")
    assert commands.index("alp_core_check") < commands.index("alp_wdt_off") < load - 1
    assert commands.index("alp_wdt_off") < commands.index("resume")


@ocd._NEEDS_BASH
def test_openocd_script_exit_codes(tmp_path: Path) -> None:
    (tmp_path / "a").mkdir()
    res = ocd._run_script(tmp_path / "a", "pass", extra="alp-wdt: REFUSE ctrl=0x00000003")
    assert res.returncode == 14 and "was NOT loaded" in res.stderr, res.stderr
    good = tmp_path / "t"
    good.write_text("alp-wdt: PASS ctrl=0x00000000 load=0xF15A3C2D dhcsr=0x00130003\n", encoding="utf-8")
    assert _bash(f'bench_openocd_wdt_verdict "{good}" t').returncode == 0
    lost = tmp_path / "l"
    lost.write_text("64 bytes written at address 0x00000000\n", encoding="utf-8")
    res = _bash(f'bench_openocd_wdt_verdict "{lost}" t')
    assert res.returncode == 14 and "WAS loaded" in res.stderr


# --- guard: no script can forget it ------------------------------------------

def _code(path: Path) -> str:
    return "\n".join(ln for ln in path.read_text(encoding="utf-8").splitlines() if not ln.lstrip().startswith("#"))


#: Files that name a command that writes a target, and why they need no hold of the
#: other M55 (alp-sdk#3331). A new file must use the helpers, or stand here.
NO_HOLD = {
    "examples/aen/aen-trace-runner/a32/stub/mkpayload.py": "loads RAM for the A32",
    "scripts/aen_atoc.py": "comments only",
    "scripts/alp_orchestrate/loader.py": "comments only",
    "scripts/bench/aen/bench-env.sh": "the helpers",
    "scripts/bench/aen/build.sh": "comments only",
    "scripts/bench/aen/flash-run.sh": "over the SE-UART: halts no core, docs/debugging-aen.md says so",
    "scripts/bench/aen/flash-run-dualcore.sh": "over the SE-UART: halts no core, docs/debugging-aen.md says so",
    "scripts/bench/aen/flowd_sector_pad.py": "comments only",
    "scripts/bench/aen/openocd-ram-run.sh": "writes RAM, no MRAM",
    "scripts/bench/aen/ram-run.sh": "writes RAM, no MRAM",
    "scripts/check_atoc_reservation.py": "comments and a message",
    "scripts/flash_backends/swd_probe.py": "not for the AEN: the GD32 and the flash of other boards",
    "scripts/flash_backends/zephyr_west_flash.py": "comments only",
    "scripts/gen_zephyr_board.py": "comments only",
    "scripts/provision/bench.py": "the GD32 of the V2N",
    "scripts/provision/console_target.py": "the GD32 of the V2N",
    "scripts/provision/steps.py": "the GD32 of the V2N",
    "scripts/provision/store_swd_probe.py": "the GD32 of the V2N",
    "scripts/west_commands/runners/alif_flash.py": "over the SE-UART: halts no core, docs/debugging-aen.md says so",
}
_WRITES = re.compile(r"\b(loadbin|loadfile|load_image|write_image|flash_file)\b|app-write-mram", re.I)


def test_no_file_writes_a_target_without_the_hold_or_a_reason() -> None:
    res = subprocess.run(["git", "ls-files", "*.sh", "*.py", "*.jlink"], cwd=r3.REPO, capture_output=True, text=True,
                         encoding="utf-8")
    if res.returncode:
        pytest.skip("not a git checkout")
    found = {name for name in res.stdout.splitlines()
             if not re.match(r"(.*/)?tests/", name) and (r3.REPO / name).is_file()
             and _WRITES.search((r3.REPO / name).read_text(encoding="utf-8", errors="replace"))}
    writers = {str(r3.EXAMPLES.get(row[0], BENCH / row[0]).relative_to(r3.REPO).as_posix()) for row in FLOWD}
    assert found == writers | set(NO_HOLD)


def test_every_script_that_loads_uses_the_helper() -> None:
    jlink, openocd = set(), set()
    # Every script that sources bench-env.sh, so that a new writer elsewhere cannot hide.
    sources = [path for top in ("scripts", "examples", "tools") for path in (r3.REPO / top).rglob("*.sh")
               if "bench-env.sh" in path.read_text(encoding="utf-8", errors="replace")]
    assert {*r3.EXAMPLES.values(), BENCH / r3.FJ} <= set(sources)
    for path in sources:
        if path.name == "bench-env.sh":
            continue
        code = _code(path)
        if re.search(r'"load_image ', code):
            openocd.add(path.name)
            assert all(word in code for word in ("alp_wdt_off", "alp_wdt_check", "bench_openocd_wdt_verdict")), path.name
        if re.search(r"loadbin|\bloadfile\b", code):
            jlink.add(path.name)
            words = ["bench_wdt_off_lines", "bench_wdt_gate_lines", "bench_wdt_check", "-ExitOnError 1"]
            if path.name != "ram-run.sh":  # it writes no MRAM
                words += ["bench_wdt_halt_check", "bench_wdt_written_lines", "bench_wdt_session_whole"]
            for word in words:
                assert word in code, f"{path.name} loads through J-Link without {word} (alp-sdk#3293)"
    assert jlink == {row[0] for row in FLOWD} | {"ram-run.sh"}
    assert openocd == {"openocd-ram-run.sh"}
