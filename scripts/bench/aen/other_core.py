#!/usr/bin/env python3
# Copyright 2026 Alp Lab AB
# SPDX-License-Identifier: Apache-2.0
"""The M55 that an MRAM write does not halt: hold it for the write (alp-sdk#3331).

A program on that core can restart the whole chip in the middle of the write. So
the writers in this directory halt it first, through its own debug port. The
J-Link sessions have no `connect`: a `connect` to a core that does not answer
makes J-Link reset the board, and its end lets a halted core run on.

    READ     which core answers at the port, and its DHCSR. Writes to the debug
             port only, not to memory or to a register of the core.
    HOLD     halts the core. Only after a good READ.
    RELEASE  lets it run again, with debug off.

This file is pure: it prints the lines and judges J-Link's output. bench-env.sh
(`bench_other_core_*`) runs the sessions. `tan flash` uses the same lines and the
same rules (tan-cli#1825, python/tan/core/other_core.py): change both together.

J-Link goes on after a failed `ReadAP` or `WriteAP` and returns 0, also with
`-ExitOnError 1` (measured with V10.16). So every answer is checked by its number.
A missing line is no proof; a line that is not known is ignored.

Only `held` proves that the core is halted. Reading DHCSR clears its mark of a
reset (bit 25), so nothing else may read it between HOLD and that READ.

    other_core.py lines read|hold|release --core m55_hp
    other_core.py judge look|held|hold|release --core m55_hp <exit code>:<output> ...
    other_core.py resets    what J-Link writes when it resets the board on its own
    other_core.py listed --core m55_hp <json>   `yes`, `no` or `unknown`: has the boot
                            list that app-gen-toc makes from it a program for the core?

`judge` prints `state=`, `reason=`, `dhcsr=`, `before=`, `reset=`, one per line. `look` takes
every READ so far and says `again` until they settle; the others take one."""
from __future__ import annotations

import argparse
import json
import re
import sys
from dataclasses import dataclass, field, replace
from pathlib import Path

# --------------------------------------------------------------------
# MEASURED, AND NOT MEASURED YET (alp-sdk#3331) -- the one place for it
# --------------------------------------------------------------------
# Measured on the M55-HP of an E1M-AEN803 with J-Link V10.16, without a write to the
# MRAM (319 sessions, J-Link returned 0 in all):
#
#   READ, HOLD and RELEASE as a whole.
#   A held core stays held: 20 of 20 with a program that sleeps, 5 of 5 with a running
#   watchdog, which stands still meanwhile.
#   A held core runs again after the reset pin (`r`), 10 of 10, and after the pin reset
#   of `tan reset`, 5 of 5.
#   Bit 25 (S_RESET_ST) is set in the first read of DHCSR after the reset, 15 of 15
#   (0x03150000), and gone in the next one. In 9 of them that read was the next session,
#   less than 1 s after the end of the reset session. In the other 6 a session with
#   `connect` to the M55-HE came first and did not clear the bit; the read came 6.5 to 7 s
#   after the reset session.
#   The port of the M55-HE answers 3 s or more after the boot text, 15 of 15. Nobody
#   looked earlier.
#
# Measured in two runs of flash-jlink.sh on the same board, also with V10.16:
#
#   One real write (16384 bytes, a boot list without a program for the M55-HP). The M55-HP
#   was halted in the READ right before it. After the reset its port gave no answer: every
#   `ReadAP` said "Reading failed." and `ReadDP 3` gave 0x00000000, the same in LOOKS looks
#   and in one more, 42 s after the write session. That is the recorded answer in
#   tests/scripts/fixtures/jlink. The read-back attached to the M55-HE then connected.
#   One write that J-Link skipped, because the MRAM had the same bytes already. The first
#   READ after the reset in that session was 0x03150000: bit 25 set, not halted.
#
# Measured with `tan flash` (tan-cli#1825) on an E1M-AEN803, with V10.16 and a program for
# both M55 cores in the boot list. It sends the same J-Link lines to the M55-HP, but it is
# not these scripts:
#
#   30 of 30 real writes: the M55-HP was halted right before the write session, and still
#   halted when J-Link had written and compared everything.
#   23 of 23 flashes with a reset: the reset alone let it run again. The first read of its
#   DHCSR after that had bit 25 set (0x03110000), and no RELEASE was needed.
#   5 flashes with `--no-reset` and 1 with `--raw` left it halted.
#
# NOT measured. It is from the Arm documents or from similar sessions, and a board test
# must confirm or change it:
#
#   J-Link V9.74, the other flash scripts, and other modules.
#   A real write by a script with a boot list that has a program for the M55-HP. A core
#   that answers needs bit 25 in the first READ after the reset, else exit 15.
#   A program that asks for a restart of the chip during a write.
#   The hold of the M55-HE, for a write with the M55-HP.
#   A write that failed, and exit 15.
SPEED_KHZ = 1000  #: the only speed that was tried; not $JLINK_SPEED.
#   How long after HOLD a restart that was asked for before can still come. In the
#   watchdog test of tan-cli#1754 it came up to 686 ms later.
HOLD_WAIT_MS = 1000
#   If every port without a program answers as the recorded one. A port that identifies
#   itself but whose memory reads all FAIL is `not-proven` here and stops the write.
LOOKS = 3
#   That the core is still halted after a write by a script: they do not read its DHCSR
#   between the write and the reset. With `tan flash` it was (above).
#   The pin lines of the generic device without `exec InhibitConnectRetries = 1`
#   (bench_write_core_pin_lines).
#   If the write session should have `exec InhibitConnectRetries = 1` too: without it
#   J-Link can reset the board at `connect`, and the other core runs again. Until then
#   bench_wdt_check only finds it afterwards.
#   If the read-back after the reset, attached to the core that writes, always connects as
#   well as the generic device did.
#   If the port of the M55-HE answers 3 s after the reset with an image for the M55-HP
#   only.
#   BASE on the M55-HE (0xE00FF003 is from the M55-HP).
#   What a stopped J-Link does to a core that HOLD halted.
#
# Every other text says it short, with the same words:
# `git grep "only one real write with a script"` finds them all.
# --------------------------------------------------------------------

IDR = 0x34770008
#: The ROM table of the port. Measured on the M55-HP only: if the M55-HE gives another
#: number, a write with the M55-HP is refused, and this needs one number for each core.
BASE = 0xE00FF003
M55_CPUID = 0x411FD220
CPUID, DTCMCR, DHCSR = 0xE000ED00, 0xE001E014, 0xE000EDF0
#: Written to DHCSR: the key, then halt and debug on, or both off.
HALT, GO = 0xA05F0003, 0xA05F0000
C_DEBUGEN, C_HALT, S_HALT, S_RESET_ST = 1 << 0, 1 << 1, 1 << 17, 1 << 25
#: The bits that DHCSR has. Another word is no answer of a core.
DHCSR_BITS = 0x07FF006F
#: What a port gives when nothing answers and J-Link calls the read good.
SILENT = (0x00000000, 0xFFFFFFFF)
#: CSW: 32 bit, no address step. It reads back with more bits.
CSW, CSW_CHECKED, CSW_GOOD = 0x03000002, 0xF7, 0x42
#: CTRL/STAT: debug and system power, asked for and there; three error bits.
POWER, ERRORS = 0xF0000000, 0x000000A2


@dataclass(frozen=True)
class Port:
    name: str
    #: CoreSight address of the core's own memory port.
    address: int
    #: The only thing here that tells the two cores apart (e8.json, `sram_banks_kb`).
    dtcm_kb: int


#: Ensemble E8.
PORTS = {
    "m55_hp": Port("M55-HP", 0x00200000, 1024),
    "m55_he": Port("M55-HE", 0x00300000, 256),
}

#: (line, name of its answer or None)
Step = tuple[str, "str | None"]
#: The probe's part of a script. bench_jlink_run puts `exec DisableAutoUpdateFW` before it.
HEAD = ("si SWD", f"speed {SPEED_KHZ}")
FIRST = "SWDSelect"


def _read(register: int, name: str) -> list[Step]:
    """The second line gives the same value again, from the debug port's buffer."""
    return [(f"ReadAP {register}", name), ("ReadDP 3", name)]


def _write(register: int, value: int) -> Step:
    return f"WriteAP {register} 0x{value:08X}", None


def _open() -> list[Step]:
    return [(FIRST, None), ("SWDReadDP 0", "dpidr"), ("ReadDP 1", "power-before"),
            ("WriteDP 0 0x0000001E", None), ("WriteDP 2 0x00000000", None),
            ("WriteDP 1 0x50000000", None), ("Sleep 50", None), ("ReadDP 1", "power")]


_CLOSE: list[Step] = [("ReadDP 1", "power-after"), ("exit", None)]


def read_steps(port: Port) -> list[Step]:
    return [
        *_open(), (f"WriteDP 2 0x{port.address + 0xDF0:08X}", None),
        *_read(3, "idr"), *_read(2, "base"),
        (f"WriteDP 2 0x{port.address + 0xD00:08X}", None), *_read(0, "csw-before"),
        _write(0, CSW), *_read(0, "csw"),
        _write(1, CPUID), *_read(1, "tar"), *_read(3, "cpuid"),
        _write(1, DTCMCR), *_read(3, "dtcmcr"),
        _write(1, DHCSR), *_read(1, "tar-dhcsr"), *_read(3, "dhcsr"), *_CLOSE]


def _at_dhcsr(port: Port, *steps: Step) -> list[Step]:
    """Any single line can have no effect. So the port, CSW and the address are sent
    twice, and no address but DHCSR is ever given: the key can reach nothing else."""
    tar = _write(1, DHCSR)
    return [*_open(), *[(f"WriteDP 2 0x{port.address + 0xD00:08X}", None)] * 2,
            *[_write(0, CSW)] * 2, *_read(0, "csw"),
            tar, *_read(3, "before"), tar, tar, *_read(1, "tar"), *steps, *_CLOSE]


def hold_steps(port: Port) -> list[Step]:
    return _at_dhcsr(port, _write(3, HALT), ("ReadDP 3", "after-write"), *_read(3, "at-once"),
                     (f"Sleep {HOLD_WAIT_MS}", None), *_read(3, "dhcsr"))


def release_steps(port: Port) -> list[Step]:
    return _at_dhcsr(port, _write(3, GO), ("ReadDP 3", "after-write"), *_read(3, "dhcsr"))


STEPS = {"read": read_steps, "hold": hold_steps, "release": release_steps}


def script(kind: str, port: Port) -> str:
    return "\n".join([*HEAD, *(line for line, _name in STEPS[kind](port))]) + "\n"


# --------------------------------------------------------------------
# J-Link's output
# --------------------------------------------------------------------

_PROMPT = "J-Link>"
_BANNER, _COMPLETED = "SEGGER J-Link Commander", "Script processing completed."
_VALUE = re.compile(r"\b(AP|DP) register (\d+)\s*=\s*0x([0-9A-Fa-f]{8})\b", re.I)
_ACCESS = re.compile(r"(?:SWD)?(?:Read|Write)(AP|DP) (\d)(?: 0x([0-9A-F]{8}))?")
#: J-Link's lines for an access that failed.
_FAILED = re.compile(
    r"(?:Reading|Writing) failed\.|Read (?:AP|DP) register \d+ = ERROR"
    r"|ERROR: Read from DP/AP register failed!|ERROR: Timeout while reading from DP/AP register!", re.I)
#: J-Link resets the board on its own.
_RESETS = ("connect under reset", "using fallback: reset pin", "via reset pin", "toggling reset pin")


@dataclass
class Answers:
    problem: str | None = None
    values: dict[str, list[int | None]] = field(default_factory=dict)
    #: Lines that J-Link did not confirm, or whose two answers differ.
    unconfirmed: list[str] = field(default_factory=list)
    #: Names of the reads that failed in known words.
    failed: list[str] = field(default_factory=list)
    #: Lines whose answer is neither a number nor such words.
    unreadable: list[str] = field(default_factory=list)

    def get(self, name: str) -> int | None:
        """None also if the answers under this name differ."""
        found = set(self.values.get(name, []))
        return found.pop() if len(found) == 1 else None


def _powered(status: int | None) -> bool:
    return status is not None and status & POWER == POWER and not status & ERRORS


def _word_access(csw: int | None) -> bool:
    return csw is not None and csw & CSW_CHECKED == CSW_GOOD


def _real(word: int | None) -> bool:
    return bool(word) and not word & ~DHCSR_BITS


def _halted(word: int | None) -> bool:
    wanted = C_DEBUGEN | C_HALT | S_HALT
    return _real(word) and word & wanted == wanted


def _hex(value: int | None) -> str:
    return "no value" if value is None else f"0x{value:08X}"


def _one_answer(line: str, said: list[str]) -> tuple[str, int | None]:
    """`good` with the number, `failed`, `unreadable`, or `none` for a line without an access."""
    access = _ACCESS.fullmatch(line)
    if access is None:
        return "none", None
    port, register, sent = access.groups()
    found = {int(word, 16) for text in said for which, at, word in _VALUE.findall(text)
             if (which.upper(), at) == (port, register)}
    failed = any(_FAILED.fullmatch(text) for text in said)
    if failed and not found:
        return "failed", None
    if failed or len(found) != 1 or sent is not None and found != {int(sent, 16)}:
        return "unreadable", None
    return "good", found.pop()


def answers(steps: list[Step], text: str, code: int) -> Answers:
    lines = [line.strip() for line in text.splitlines()]
    blocks: list[tuple[str, list[str]]] = []
    for line in lines:
        if line.startswith(_PROMPT):
            blocks.append((line[len(_PROMPT):].strip(), []))
        elif blocks and line:
            blocks[-1][1].append(line)
    last = next((line for line in reversed(lines) if line), "")
    if code != 0 or text.count(_BANNER) != 1 or text.count(_COMPLETED) != 1 or last != _COMPLETED:
        return Answers("J-Link did not end normally")
    sent = [command for command, _said in blocks]
    if sent[-len(steps):] != [line for line, _name in steps] or sent.count(FIRST) != 1:
        return Answers("J-Link's output does not show every line of the script once")
    if any(words in text.lower() for words in _RESETS):
        return Answers("J-Link reset the board")

    found = Answers()
    for (line, name), (_command, said) in zip(steps, blocks[-len(steps):]):
        how, value = _one_answer(line, said)
        if name is not None and None in found.values.get(name, []):
            value = None  # the buffer behind a failed read holds an older value
        elif how == "unreadable":
            found.unreadable.append(line)
        elif how == "failed" and name is not None:
            found.failed.append(name)
        if how != "none" and value is None:
            found.unconfirmed.append(line)
        if name is not None:
            found.values.setdefault(name, []).append(value)
            if len(set(found.values[name])) > 1:
                found.unconfirmed.append(f"{line} ({name})")
    if found.get("dpidr") in (None, *SILENT):
        found.problem = "the chip ID could not be read"
    elif not _powered(found.get("power")):
        found.problem = "the debug port has no power, or reports an error"
    return found


# --------------------------------------------------------------------
# What it proves
# --------------------------------------------------------------------

#: proven       READ: this core answers at the port
#: silent-once  one READ: nothing answered
#: no-answer    LOOKS READs agree on that. The core may still run, or start later:
#:              never call it "not running"
#: again        look again
#: halt-taken   HOLD: the core at the port has taken the halt. Which core: see `held`
#: held         READ after HOLD: this core is halted, and was not reset since
#: free         it runs
#: not-proven   none of these. After a HOLD the core may be halted all the same


@dataclass(frozen=True)
class Result:
    state: str
    reason: str = ""
    dhcsr: int | None = None
    before: int | None = None
    #: `silent-once`: what must be the same in every look.
    silence: tuple[int | None, str] | None = None
    #: S_RESET_ST: was the core reset since DHCSR was read the last time? None: not known.
    #: A read clears the bit, so a look that read DHCSR without a usable answer leaves None.
    was_reset: bool | None = None


_CORE_READS = ("cpuid", "dtcmcr", "dhcsr")
_ALL_READS = ("idr", "base", "csw-before", "csw", "tar", "cpuid", "dtcmcr", "tar-dhcsr", "dhcsr")


def _silence(found: Answers) -> str | None:
    """How the port was silent; None if it was not. A failed access leaves an error
    behind that blocks the later ones, so failures count only if every read failed."""
    if found.unreadable or any(line.startswith("WriteDP") for line in found.unconfirmed):
        return None
    if found.failed:
        return "failed" if set(_ALL_READS) <= set(found.failed) else None
    if found.unconfirmed or not _powered(found.get("power-after")):
        return None
    there = (found.get("idr") == IDR and _word_access(found.get("csw"))
             and (found.get("tar"), found.get("tar-dhcsr")) == (CPUID, DHCSR))
    said = {found.get(name) for name in (_CORE_READS if there else _ALL_READS)}
    return _hex(said.pop()) if len(said) == 1 and found.get("dhcsr") in SILENT else None


def _size_kb(dtcmcr: int | None) -> int | None:
    """SZ, bits 6:3: 3 is 4 KB, and each step doubles it."""
    size = (dtcmcr or 0) >> 3 & 0xF
    return 1 << (size - 1) if size >= 3 else None


def judge_read(port: Port, text: str, code: int) -> Result:
    found = answers(read_steps(port), text, code)
    if found.problem:
        return Result("not-proven", found.problem)
    word, dtcmcr = found.get("dhcsr"), found.get("dtcmcr")
    seen = _real(word) and word != dtcmcr and found.get("tar-dhcsr") == DHCSR
    was_reset = bool(word & S_RESET_ST) if seen else None
    silence = _silence(found)
    if silence:
        return Result("silent-once", f"nothing answered at 0x{port.address:08X}",
                      silence=(found.get("dpidr"), silence))
    good = {
        ("IDR", "idr"): found.get("idr") == IDR,
        ("BASE", "base"): found.get("base") == BASE,
        ("CSW", "csw"): _word_access(found.get("csw")),
        ("TAR", "tar"): found.get("tar") == CPUID,
        ("CPUID", "cpuid"): found.get("cpuid") == M55_CPUID,
        (f"DTCMCR of the {port.name}", "dtcmcr"): _size_kb(dtcmcr) == port.dtcm_kb,
        ("TAR", "tar-dhcsr"): found.get("tar-dhcsr") == DHCSR,
        ("DHCSR", "dhcsr"): _real(word) and word != dtcmcr,
        ("CTRL/STAT", "power-after"): _powered(found.get("power-after")),
    }
    wrong = [f"{what} is {_hex(found.get(name))}" for (what, name), ok in good.items() if not ok]
    wrong += [f"`{line}` was not confirmed" for line in found.unconfirmed]
    if wrong:
        return Result("not-proven", "; ".join(wrong), was_reset=was_reset)
    return Result("proven", dhcsr=word, was_reset=was_reset)


def judge_look(port: Port, sessions: list[tuple[int, str]]) -> Result:
    """All READs before a HOLD, or after the reset, together. The first read clears
    S_RESET_ST: one look that saw it set is enough, and all must have seen it clear."""
    looks = [judge_read(port, text, code) for code, text in sessions]
    if looks[-1].state == "proven":
        bits = {look.was_reset for look in looks}
        return replace(looks[-1], was_reset=True if True in bits else None if None in bits else False)
    if len(looks) < LOOKS:
        return Result("again", looks[-1].reason)
    if all(look.state == "silent-once" for look in looks) and len({look.silence for look in looks}) == 1:
        return Result("no-answer", looks[-1].reason)
    why = next((look.reason for look in reversed(looks) if look.state == "not-proven"), "")
    return Result("not-proven", why or "the looks at the port do not agree")


def judge_held(port: Port, text: str, code: int) -> Result:
    """The first READ after HOLD, or after the write session."""
    look = judge_read(port, text, code)
    if look.state != "proven":
        return Result("not-proven", look.reason)
    if look.dhcsr & S_RESET_ST:
        return Result("not-proven", "the core was reset", look.dhcsr)
    if _halted(look.dhcsr):
        return Result("held", dhcsr=look.dhcsr)
    state = "not-proven" if look.dhcsr & (C_HALT | S_HALT) else "free"
    return Result(state, f"DHCSR is {_hex(look.dhcsr)}", look.dhcsr)


def _written(steps: list[Step], text: str, code: int) -> tuple[Answers, str]:
    """HOLD or RELEASE: the answers, and why they prove nothing."""
    found = answers(steps, text, code)
    if found.problem:
        return found, found.problem
    if not _word_access(found.get("csw")):
        return found, f"CSW is {_hex(found.get('csw'))}"
    if found.get("tar") != DHCSR:
        return found, f"TAR is {_hex(found.get('tar'))}"
    if found.unconfirmed or not _powered(found.get("power-after")):
        return found, "J-Link did not confirm every access"
    for name in ("before", "at-once", "dhcsr"):
        if name in found.values and not _real(found.get(name)):
            return found, f"DHCSR is {_hex(found.get(name))}, which is no answer of a core"
    return found, ""


def _result(good: str, found: Answers, problem: str) -> Result:
    return Result("not-proven" if problem else good, problem, found.get("dhcsr"), found.get("before"))


def judge_hold(port: Port, text: str, code: int) -> Result:
    found, problem = _written(hold_steps(port), text, code)
    after = [found.get("at-once"), found.get("dhcsr")]
    if not problem and any(word & S_RESET_ST for word in after):
        problem = "the core was reset"
    if not problem and not all(_halted(word) for word in after):
        problem = " and ".join(f"DHCSR is {_hex(word)}" for word in dict.fromkeys(after))
    return _result("halt-taken", found, problem)


def judge_release(port: Port, text: str, code: int) -> Result:
    found, problem = _written(release_steps(port), text, code)
    if not problem and not _halted(found.get("before")):
        problem = f"the core was not held before: DHCSR was {_hex(found.get('before'))}"
    if not problem and found.get("dhcsr") & (C_DEBUGEN | C_HALT | S_HALT):
        problem = f"DHCSR is {_hex(found.get('dhcsr'))}"
    return _result("free", found, problem)


_JUDGES = {"held": judge_held, "hold": judge_hold, "release": judge_release}

#: The cores that `cpu_id` can name on the E8.
_CPU_IDS = {"m55_he", "m55_hp", "a32_0", "a32_1", "a32_2", "a32_3"}


def listed(core: str, text: str) -> bool | None:
    """Has a boot list a program for this core? `text`: the JSON that app-gen-toc gets.
    Also one that is only loaded counts: the program of another core can start it. None:
    not known, also when one entry is not understood."""
    try:
        entries = json.loads(text)
        used = {str(entry["cpu_id"]).lower() for name, entry in entries.items()
                if name != "DEVICE" and entry.get("disabled", False) is not True}
    except (ValueError, KeyError, AttributeError, TypeError):
        return None
    if core in used:
        return True
    return False if used and used <= _CPU_IDS else None


def _session(word: str) -> tuple[int, str]:
    code, _colon, path = word.partition(":")
    return int(code), Path(path).read_text(encoding="utf-8", errors="replace")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Lines and verdicts for the M55 that a write does not halt.")
    sub = parser.add_subparsers(dest="command", required=True)
    lines = sub.add_parser("lines")
    lines.add_argument("kind", choices=STEPS)
    sub.add_parser("resets")
    judge = sub.add_parser("judge")
    judge.add_argument("kind", choices=["look", *_JUDGES])
    in_list = sub.add_parser("listed")
    for one in (lines, judge, in_list):
        one.add_argument("--core", choices=PORTS, required=True)
    judge.add_argument("sessions", nargs="+", metavar="<exit code>:<output>")
    in_list.add_argument("json", type=Path)
    args = parser.parse_args(argv)
    if args.command == "resets":
        print("\n".join(_RESETS))
        return 0
    if args.command == "listed":
        try:
            found = listed(args.core, args.json.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            found = None
        print({True: "yes", False: "no", None: "unknown"}[found])
        return 0
    port = PORTS[args.core]
    if args.command == "lines":
        sys.stdout.write(script(args.kind, port))
        return 0
    try:
        sessions = [_session(word) for word in args.sessions]
    except (OSError, ValueError) as why:
        parser.error(str(why))
    if args.kind == "look":
        found = judge_look(port, sessions)
    elif len(sessions) == 1:
        code, text = sessions[0]
        found = _JUDGES[args.kind](port, text, code)
    else:
        parser.error(f"{args.kind} takes one session")
    print(f"state={found.state}\nreason={found.reason}\ndhcsr={_hex(found.dhcsr)}\nbefore={_hex(found.before)}")
    print("reset=" + {True: "yes", False: "no", None: "unknown"}[found.was_reset])
    return 0


if __name__ == "__main__":
    sys.exit(main())
