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
AFTER = [
    "mem32 0x40100000, 0x3",
    "w4 0x40100C00 0x1ACCE551", "w4 0x40100008 0x0", "w4 0x4010000C 0x1",
    "w4 0xE000ED04 0x40000000", "w4 0x40100000 0xFFFFFFFF",
    "verifybin watchdog-ctrl-after.bin 0x40100008",
]

#: Knobs: WDT=ctrl|load (that register keeps its value), WDT=after (only the CTRL
#: check behind the load fails), HALT=fails (J-Link V9.74 goes on after it),
#: LOST=<regex> (these output lines, and what follows them, are lost).
_STUB = r'''
import os, re, sys
argv = sys.argv[1:]
cmd = next(argv[i + 1] for i, a in enumerate(argv) if a in ("-CommandFile", "-CommanderScript"))
stop = "-ExitOnError" in argv and argv[argv.index("-ExitOnError") + 1] == "1"
wdt, halt, lost = (os.environ.get(k, "") for k in ("WDT", "HALT", "LOST"))
M, SEC = os.environ["TRAP_MRAM"], 0x4000
reg = {0x40100000: 0xF0A5C3D2, 0x40100004: 0xE36A3886, 0x40100008: 3, 0x4010000C: 0, 0x40100C00: 1}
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
for ln in open(cmd, encoding="utf-8").read().splitlines():
    say("J-Link>" + ln)
    log.write("  " + ln + "\n")
    p = ln.replace(",", " ").split()
    bad = False
    if not p:
        continue
    if p[0] == "connect":
        say("Found SW-DP with ID 0x4C013477\nCortex-M55 identified.")
    elif p[0] in ("h", "halt"):
        say("WARNING: CPU could not be halted" if halt else "PC = 08001234, CycleCnt = 0")
    elif p[0] == "w4":
        a, v = int(p[1], 0), int(p[2], 0)
        if a == 0x40100C00:
            v = int(v != 0x1ACCE551)
        if not (wdt == "ctrl" and a == 0x40100008 or wdt == "load" and a == 0x40100000):
            reg[a] = v
        say("Writing %08X -> %08X" % (v, a))
    elif p[0] == "mem32":
        a = int(p[1], 0)
        if a == 0xE000EDF0:
            say("E000EDF0 = " + ("00110003 " if halt else "00130003 "))
        else:
            say("%08X = " % a + " ".join("%08X" % reg.get(a + 4 * i, 0) for i in range(int(p[2], 0))))
    elif p[0] == "verifybin":
        a = int(p[2], 0)
        bad = open(p[1], "rb").read() != reg[a].to_bytes(4, "little") or wdt == "after" and "after" in p[1]
        say("Verify failed @ address 0x%08X.\nERROR: Verify failed." % a if bad else "Verify successful.")
    elif p[0] == "savebin":
        a, n = int(p[2], 0), int(p[3], 0)
        open(p[1], "wb").write(b"".join(sector(a + i) for i in range(0, n, SEC))[:n])
        say("Reading %d bytes from addr 0x%08X into file...O.K." % (n, a))
    elif p[0] == "loadbin":
        a, data = int(p[2], 0), open(p[1], "rb").read()
        say("Downloading file [x]...\nO.K.")
        if a >= 0x80000000:
            log.write("  MRAM-WRITE\n")
            for i in range(0, len(data), SEC):
                open(os.path.join(M, "%08X.bin" % (a + i)), "wb").write(data[i:i + SEC])
    elif p[0] == "go":
        say("Memory map 'after startup completion point' is active")
    elif p[0] == "mem8":
        say("%s = 68 69 00 00" % p[1][2:].upper())
    if bad and stop:
        break
say("Script processing completed.")
'''

FLOWD = [
    (r3.FJ, ["--atoc-unqueryable"], lambda tp: [str(r3._fake_build_dir(tp, "app"))]),
    (r3.HP, ["--atoc-unqueryable"], lambda tp: [str(r3._fake_build_dir(tp, "hp"))]),
    (r3.MX, ["--atoc-unqueryable"], lambda tp: [str(r3._fake_build_dir(tp, "app", slot0=True))]),
    (r3.DUAL, ["--replace-atoc"], lambda tp: [str(r3._fake_build_dir(tp, "hp")), str(r3._fake_build_dir(tp, "he"))]),
    (r3.FW, ["--replace-atoc"], lambda tp: [str(r3._fake_build_dir(tp, "he", firewall_probe=True))]),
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
    if script in NO_RESET:
        assert lines[-1 - len(AFTER):] == [*AFTER, "exit"]
    else:
        assert lines[-4:] == ["RSetType 2", "r", "g", "exit"]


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
@pytest.mark.parametrize("lost", ["Verify successful", "verifybin .*watchdog-load.bin", "E000EDF0 ="])
def test_writer_is_never_good_when_output_is_lost(tmp_path: Path, script: str, args: list[str], build, lost: str) -> None:
    rc, out, _lines = _flowd(tmp_path, script, args, build, LOST=lost)
    assert rc == 14, out
    assert "NOT PROVEN" in out and "NOTHING was written" not in out, out


@r3._NEEDS_BASH
@_ALL_FLOWD
def test_writer_is_never_good_when_the_halt_failed(tmp_path: Path, script: str, args: list[str], build) -> None:
    """J-Link V9.74 goes on after a failed halt. flash-jlink-mramxip.sh has its own check for it (exit 5)."""
    rc, out, _lines = _flowd(tmp_path, script, args, build, HALT="fails")
    assert rc == (5 if script == r3.MX else 14), out


@r3._NEEDS_BASH
@_ALL_FLOWD
def test_dry_run_shows_the_lines(tmp_path: Path, script: str, args: list[str], build) -> None:
    rc, out, lines = _flowd(tmp_path, script, args, build, FLOWD_DRY_RUN="1")
    assert rc == (0 if script == r3.ES else 10), out
    assert lines == [], "no write session may run"
    _assert_order([_short(ln) for ln in out[out.index("DRY RUN: nothing"):].splitlines()])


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
     "J-Link>exit\n", 0, "was off before the write"),
    # Good gates behind the load prove nothing.
    ("J-Link>loadbin a 0x80010000, noreset\nJ-Link>verifybin /t/watchdog-ctrl.bin 0x40100008\nVerify successful.\n"
     "J-Link>verifybin /t/watchdog-load.bin 0x40100000\nVerify successful.\n"
     "J-Link>mem32 0xE000EDF0, 0x1\nE000EDF0 = 00130003\nJ-Link>exit\n", 14, "NOT PROVEN"),
])
def test_check(tmp_path: Path, transcript: str, code: int, said: str) -> None:
    script = [*OFF, "verifybin /t/watchdog-ctrl.bin 0x40100008", "verifybin /t/watchdog-load.bin 0x40100000",
              "mem32 0xE000EDF0, 0x1", "loadbin a 0x80010000, noreset", "exit"]
    (tmp_path / "s").write_text("\n".join(script) + "\n", encoding="utf-8")
    (tmp_path / "o").write_bytes(transcript.encode())
    res = _bash(f'bench_wdt_check t "{tmp_path}/s" "{tmp_path}/o"')
    assert (res.returncode, said in res.stderr) == (code, True), res.stderr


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
def test_ram_run_gates_stand_before_a_preload_with_its_own_loadbin(tmp_path: Path) -> None:
    (tmp_path / "x.bin").write_bytes(b"x")
    preload = tmp_path / "pre.jlink"
    preload.write_text(f"loadbin {tmp_path}/x.bin 0x02000000\n", encoding="utf-8")
    rc, out, lines = _ram(tmp_path, preload=str(preload))
    assert rc == 0, out
    _assert_order(lines, "halt")


@ram._needs_e2e
@pytest.mark.parametrize("env,said", [
    ({"WDT": "ctrl"}, "NOTHING was written"), ({"WDT": "load"}, "NOTHING was written"),
    ({"WDT": "after"}, "loaded but NOT started"), ({"LOST": "Verify successful"}, "NOT PROVEN"),
    ({"HALT": "fails"}, "NOT PROVEN")])
def test_ram_run_exits_14(tmp_path: Path, env: dict[str, str], said: str) -> None:
    rc, out, lines = _ram(tmp_path, **env)
    assert rc == 14 and said in out, out
    if "WDT" in env:
        assert "go" not in lines
        assert any(ln.startswith("loadbin ") for ln in lines) == (env["WDT"] == "after")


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


def test_every_script_that_loads_uses_the_helper() -> None:
    jlink, openocd = set(), set()
    for path in BENCH.glob("*.sh"):
        if path.name == "bench-env.sh":
            continue
        code = _code(path)
        if re.search(r'"load_image ', code):
            openocd.add(path.name)
            assert all(word in code for word in ("alp_wdt_off", "alp_wdt_check", "bench_openocd_wdt_verdict")), path.name
        if re.search(r"loadbin|\bloadfile\b", code):
            jlink.add(path.name)
            for word in ("bench_wdt_off_lines", "bench_wdt_gate_lines", "bench_wdt_check", "-ExitOnError 1"):
                assert word in code, f"{path.name} loads through J-Link without {word} (alp-sdk#3293)"
    assert jlink == {row[0] for row in FLOWD} | {"ram-run.sh"}
    assert openocd == {"openocd-ram-run.sh"}
