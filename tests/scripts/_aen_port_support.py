# SPDX-License-Identifier: Apache-2.0
"""A stand-in for the debug port of the M55-HP (alp-sdk#3331), for the tests that run
the real writer scripts of scripts/bench/aen/ against a stand-in for JLinkExe.

    python3 _aen_port_support.py <JLinkExe stand-in> <JLinkExe arguments>

A session with `SWDSelect` is one of other_core.py: this file answers it, in the form
recorded with J-Link V10.16. Every other session goes to the stand-in, and changes the
M55-HP as follows. None of that is measured with a halted M55-HP on a board:
  - the reset pin (`RSetType 2`, `r`) starts the core again;
  - the end of a session with the generic device lets the core run on, unless the
    session names the port of the M55-HE.

State and log are in $TMPDIR: port.json, port.log. Knobs, in $PORT, several with `,`:
  off        every read gives 0           fail     every access fails
  part       the port identifies itself, but every read of the core's memory fails
  size       DTCMCR of the M55-HE         nohalt   the core takes no halt
  halted     halted before the script     letsgo   a session of the other core frees it
  restart    the chip restarts after HOLD keeps    the reset pin does not free the core
  stuck      RELEASE has no effect        flaky    the first READ gives nothing
  noreset    the reset pin has no effect  runs     the pin frees the core without a reset
  lose       the first READ after the reset loses DHCSR, and clears its bit 25
  gone       no answer after the reset
  mixed      no answer after the reset, but the second look is silent in another way
  wakes      no answer until the reset
  half       after the reset the port identifies itself, but no memory read works
  slow-write, slow-release, slow-first (any session with `connect`)       that session takes 2 s and shows its start with
             the file `slow` in $TMPDIR. A signal can end it, as it ends J-Link"""
from __future__ import annotations

import json
import os
import re
import subprocess
import sys
import time
from pathlib import Path

IDENTITY = {"3": 0x34770008, "2": 0xE00FF003}
MEMORY = {0xE000ED00: 0x411FD220, 0xE001E014: 0x00000059}
DHCSR = 0xE000EDF0


class Port:
    """The M55-HP behind its port."""

    def __init__(self, knobs: set[str] = frozenset(), state: dict | None = None) -> None:
        self.knobs = knobs
        self.halted = "halted" in knobs
        self.debug = self.halted
        self.was_reset = False
        self.pulled = 0  # READs since the reset pin, plus 1
        self.reads = 0
        for name, value in (state or {}).items():
            setattr(self, name, value)
        self.select, self.tar, self.csw, self.buffer = 0, 0, 0x43800042, 0
        self.writes: list[tuple[int, int]] = []

    def state(self) -> dict:
        return {name: getattr(self, name) for name in ("halted", "debug", "was_reset", "reads", "pulled")}

    def restart(self) -> None:
        self.halted = self.debug = "keeps" in self.knobs and self.halted
        self.was_reset = True

    def pin(self) -> None:
        self.pulled = 1
        if "noreset" in self.knobs:
            return
        self.restart()
        if "runs" in self.knobs:
            self.was_reset = False

    def dhcsr(self) -> int:
        word = 0x01130003 if self.halted else 0x01150000 | self.debug
        word |= self.was_reset << 25
        self.was_reset = False
        return word

    def fails(self) -> bool:
        return "fail" in self.knobs or "mixed" in self.knobs and self.pulled == 3

    def silent(self) -> bool:
        gone = bool({"gone", "mixed"} & self.knobs) and self.pulled > 0
        return "off" in self.knobs or gone or "wakes" in self.knobs and self.pulled == 0 or "flaky" in self.knobs and self.reads == 1

    def access(self, line: str) -> str:
        """One command, answered as J-Link does."""
        what, register, *value = line.split()
        port = "DP" if "DP" in what else "AP"
        if what == "SWDReadDP":
            return "Read DP register 0 = 0x4C013477"
        if "Write" in what:
            word = int(value[0], 16)
            if port == "DP" and register == "2":
                self.select = word
            elif port == "AP" and self.fails():
                return "Writing failed."
            elif port == "AP":
                self.write(register, word)
            return f"Writing {port} register {register} = 0x{word:08X} (0 write repetitions needed)"
        if port == "DP":
            if register == "3" and self.buffer is None:
                return "Reading failed."
            word = {"1": 0xF0000040, "3": self.buffer}[register]
        else:
            word = self.buffer = self.read(register)
            if word is None:
                return "Reading failed."
        return f"Reading {port} register {register} = 0x{word:08X} (0 read repetitions needed)"

    def write(self, register: str, word: int) -> None:
        if self.select != 0x00200D00:
            if register == "3":
                self.writes.append((self.select, word))
        elif register == "0":
            self.csw = 0x03800042 if word == 0x03000002 else word
        elif register == "1":
            self.tar = word
        elif register == "3":
            self.writes.append((self.tar, word))
            if self.tar == DHCSR and word == 0xA05F0003 and "nohalt" not in self.knobs:
                self.halted = self.debug = True
            elif self.tar == DHCSR and word == 0xA05F0000 and "stuck" not in self.knobs:
                self.halted = self.debug = False

    def read(self, register: str) -> int | None:
        if self.fails():
            return None
        if self.silent():
            return 0
        if self.select == 0x00200DF0:
            return IDENTITY[register]
        if self.select != 0x00200D00:
            return 0
        if register == "3":
            if "part" in self.knobs or "half" in self.knobs and self.pulled > 0:
                return None
            if self.tar == 0xE001E014 and "size" in self.knobs:
                return 0x00000049
            return self.dhcsr() if self.tar == DHCSR else MEMORY.get(self.tar, 0)
        return {"0": self.csw, "1": self.tar}[register]

    def session(self, lines: list[str]) -> str:
        out = ["SEGGER J-Link Commander (port stand-in)", "Processing script file..."]
        for line in lines:
            out.append(f"J-Link>{line}")
            if re.match(r"(SWDRead|Read|Write)[AD]P ", line):
                out.append(self.access(line))
        return "\n".join([*out, "Script processing completed."]) + "\n"


def _command_file(argv: list[str]) -> list[str]:
    at = next(i for i, word in enumerate(argv) if word in ("-CommandFile", "-CommanderScript"))
    return Path(argv[at + 1]).read_text(encoding="utf-8").splitlines()


def _slow(folder: Path) -> None:
    (folder / "slow").write_text(str(os.getpid()), encoding="utf-8")
    time.sleep(2)


def main(stub: str, argv: list[str]) -> int:
    folder = Path(os.environ["TMPDIR"])
    knobs = set(filter(None, os.environ.get("PORT", "").split(",")))
    saved = folder / "port.json"
    port = Port(knobs, json.loads(saved.read_text(encoding="utf-8")) if saved.exists() else None)
    lines = _command_file(argv)
    code, said = 0, []
    if "SWDSelect" in lines:
        keys = {"WriteAP 3 0xA05F0003": "HOLD", "WriteAP 3 0xA05F0000": "RELEASE"}
        kind = next((name for line, name in keys.items() if line in lines), "READ")
        if kind == "RELEASE" and "slow-release" in knobs:
            _slow(folder)
        port.reads += 1
        port.pulled += port.pulled > 0
        text = port.session(lines)
        if "lose" in knobs and port.pulled == 2:
            text = re.sub(r"(?m)^(Reading .P register 3 = )0x0\w1\w{5} ", r"\1? ", text)
        sys.stdout.write(text)
        said.append(kind)
        if kind == "HOLD" and "restart" in knobs:
            port.restart()
    else:
        if "slow-write" in knobs and any(line.startswith("loadbin ") for line in lines):
            _slow(folder)
        if "slow-first" in knobs and not (folder / "slow").exists():
            _slow(folder)
            said.append("END")
        run = subprocess.run([sys.executable, stub, *argv], capture_output=True, text=True, encoding="utf-8")
        sys.stdout.write(run.stdout)
        sys.stderr.write(run.stderr)
        code = run.returncode
        ran = [line[len("J-Link>"):] for line in run.stdout.splitlines() if line.startswith("J-Link>")]
        if os.environ.get("SELF_RESET", "?") in run.stdout:
            port.restart()
            said.append("SELF-RESET")
        if any(line.startswith("loadbin ") for line in ran):
            said.append(f"WRITE halted={port.halted}")
        generic = any(line.startswith("device Cortex-M55") for line in lines) and "connect" in lines
        named = any(line.startswith("exec CORESIGHT_AddAP") and line.endswith("0x00300000") for line in lines)
        if "RSetType 2" in ran and "r" in ran:
            port.pin()
            said.append("RESET")
        elif port.halted and (generic and not named or "letsgo" in knobs):
            port.halted = port.debug = False
            said.append("FREED")
    saved.write_text(json.dumps(port.state()), encoding="utf-8")
    with (folder / "port.log").open("a", encoding="utf-8") as log:
        log.writelines(f"{line}\n" for line in said)
    return code


if __name__ == "__main__":
    sys.exit(main(sys.argv[1], sys.argv[2:]))
