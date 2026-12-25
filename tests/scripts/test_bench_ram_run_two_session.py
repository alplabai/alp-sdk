# SPDX-License-Identifier: Apache-2.0
"""alp-sdk#2076 -- ram-run.sh must load+go and read back in SEPARATE JLinkExe
sessions, routed through the board-farm's per-probe isolation wrapper, with
no in-session halt/reset between `go` and `mem8`, and no silent decode of a
failed load or a failed read.

Bench-measured on two E1M-AEN803 modules, serial 2026W36-0001 and serial
2026W36-0002 (2026-09-13): an in-session second
`halt` issued after `go` + `Sleep` returned an incoherent core and the `mem8`
that followed it failed outright, on an app a separate, read-only attach
proved was still running cleanly. A later bench run (examples/peripheral-io/
blink, 6 of 6 clean, both boards) confirmed a plain `exit` after `go` leaves
the core running, AND surfaced two review-round-2 bugs on real hardware: the
`loadbin ... O.K.` success check was too narrow (a real transcript puts six
lines between the echoed command and `O.K.`, not "immediately after") and,
separately, too loose (a whole-transcript case-insensitive scan matches the
OPERATOR'S OWN build-dir path). Both are fixed here with a window anchored
on the exact echoed command, scoped to the next `J-Link>` prompt, requiring
an exact (not substring) `O.K.` line.

This file drives the REAL ram-run.sh end-to-end against a fake
`AEN_JLINK_RUN` wrapper (sharing jlink-run.sh's own "<place> [JLinkExe
args...]" contract, per review) and fake `arm-zephyr-eabi-{nm,readelf}` on
PATH, and inspects the CommandFile files it actually generates -- the same
discipline as test_bench_jlink_connect_guard.py's read-back derivation, just
for the two-session split instead of the connect guard.
"""

from __future__ import annotations

import os
import stat
import subprocess
import sys
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
RAM_RUN = REPO / "scripts" / "bench" / "aen" / "ram-run.sh"


def _bash_can_run_a_script() -> bool:
    """Same discipline as test_bench_jlink_connect_guard.py's helper of the
    same name: presence of `bash` on PATH is not enough (Windows CI resolves
    the WSL launcher with no distribution installed). Probe by RUNNING it."""
    try:
        probe = subprocess.run(
            ["bash", "-c", "printf ok"],
            capture_output=True, text=True, encoding="utf-8", timeout=30,
        )
    except (OSError, subprocess.SubprocessError):
        return False
    return probe.returncode == 0 and probe.stdout.strip() == "ok"


_NEEDS_BASH = pytest.mark.skipif(
    not _bash_can_run_a_script(),
    reason="no working `bash` on this host",
)

# ram-run.sh's own header declares it Linux/WSL2-only bench tooling (it
# drives JLinkExe via a board-farm wrapper that assumes labgrid + a Linux
# USB/mount-namespace stack). This file is the first thing to actually
# EXECUTE the real script rather than just its bench-env.sh helpers, and
# doing so surfaces two macOS-only breaks that predate this fix and are out
# of scope to chase here: BSD `date` has no `%N` (worked around below with
# `python3 -c 'import time; ...'` instead) and macOS's awk lacks
# `strtonum()`, which ram-run.sh's own LOAD-segment parsing depends on
# (scripts/bench/aen/ram-run.sh) -- review round 3 (alp-sdk#2076).
_NEEDS_LINUX = pytest.mark.skipif(
    not sys.platform.startswith("linux"),
    reason="ram-run.sh is Linux/WSL2-only bench tooling (its own header); "
           "this drives the real script end-to-end, which needs a Linux awk",
)


def _awk_has_strtonum() -> bool:
    """Probe by RUNNING it, same discipline as _bash_can_run_a_script -- a
    platform check alone is not enough (Linux ships mawk as `/usr/bin/awk`
    on some distros/containers, and mawk has no strtonum())."""
    try:
        probe = subprocess.run(
            ["awk", 'BEGIN{strtonum("0")}'],
            capture_output=True, text=True, encoding="utf-8", timeout=30,
        )
    except (OSError, subprocess.SubprocessError):
        return False
    return probe.returncode == 0


# ram-run.sh's own LOAD-segment derivation (BASE_RAW) needs gawk's
# strtonum() -- an awk lacking it (mawk) fails with "function strtonum
# never defined" and, pre-fix, that surfaced as the misleading "could not
# find a LOAD segment" (exit 4). Gate every test that reaches that
# derivation on a REAL strtonum probe, not just "this is Linux" (review
# round 3, finding 4).
_NEEDS_STRTONUM_AWK = pytest.mark.skipif(
    not _awk_has_strtonum(),
    reason="awk on this host has no strtonum() (e.g. mawk) -- ram-run.sh "
           "requires gawk; skip tests that reach the LOAD-segment parsing",
)


def _needs_bash_and_linux(func):
    """The six early-refusal tests (BENCH_PLACE/AEN_JLINK_RUN/sleep_ms) exit
    before ram-run.sh ever touches awk's strtonum() -- they must NOT be
    skipped just because this host's `awk` happens to be mawk (review round
    3, finding 4). Bash + Linux only, no strtonum probe."""
    return _NEEDS_BASH(_NEEDS_LINUX(func))


def _needs_e2e(func):
    """Every other test: bash + Linux + a real strtonum-capable awk."""
    return _NEEDS_BASH(_NEEDS_LINUX(_NEEDS_STRTONUM_AWK(func)))


_FAKE_READELF = """\
#!/usr/bin/env bash
if [ "$1" = "-h" ]; then
	cat <<'HDR'
ELF Header:
  Entry point address:               0x0000001d
HDR
elif [ "$1" = "-l" ]; then
	cat <<'PHDR'
Elf file type is EXEC (Executable file)
Entry point 0x1d

Program Headers:
  Type           Offset   VirtAddr   PhysAddr   FileSiz MemSiz  Flg Align
  LOAD           0x001000 0x00000000 0x00000000 0x000100 0x000100 R E 0x1000
PHDR
fi
"""

_FAKE_NM = """\
#!/usr/bin/env bash
echo "20000d00 D ram_console_buf"
"""

# Verbatim from a real JLinkExe V9.74 transcript through jlink-run.sh on
# E1M-AEN803 serial 2026W36-0001 (2026-09-13) -- SIX lines between the echoed `loadbin`
# command and `O.K.`, not "immediately after" (the bug a `grep -A3` window
# missed). Used as the fake wrapper's SUCCESSFUL loadbin reply so the
# ordinary happy-path tests below exercise the real shape, not a
# simplified one that would hide a regression back to the narrow check.
_REAL_LOADBIN_OK_BLOCK = """\
'loadbin': Performing implicit reset & halt of MCU.
Reset type: NORMAL (https://kb.segger.com/J-Link_Reset_Strategies)
Reset: ARMv8M core with Security Extension enabled detected. Switch to secure domain.
Reset: Halt core after reset via DEMCR.VC_CORERESET.
Reset: Reset device via AIRCR.SYSRESETREQ.
Downloading file [/some/path]...
O.K."""

# The fake AEN_JLINK_RUN wrapper: shares jlink-run.sh's own CLI shape
# (`<place> [JLinkExe args...]`) and its `-CommandFile <path>` flag (NOT
# `-CommanderScript` -- ram-run.sh must use the flag the real wrapper
# recognizes so it can inject its firmware-update guard ahead of the
# script). Records every call (in order, under CALL_LOG_DIR): the place
# name, a wall-clock timestamp (for the inter-session sleep test, via
# `python3 -c 'import time'` -- BSD `date` has no `%N`, review round 3), and
# a copy of the CommandFile content -- then echoes each command back with a
# J-Link> prompt (bench_jlink_assert_connected's prompt check) plus a DPIDR
# line (bench_jlink_assert_aen_dpidr) and a canned reply for `loadbin`/
# `mem8`, controllable per test via FAIL_CALL / FAIL_LOADBIN /
# FAIL_READ_NOMEM / FAIL_READ_NODUMP.
#
# `loadbin` handling replies with the REAL multi-line success block for
# every `loadbin` in the script EXCEPT THE LAST one, which fails (prints no
# `O.K.` at all) when FAIL_LOADBIN is set -- a preload file's own `loadbin`
# always precedes the script's main one in the generated CommandFile, so
# this lets one test prove the success/failure check is anchored on the
# SPECIFIC main-image command, not "any loadbin, anywhere".
#
# `go`'s default reply is the real one-line "Memory map ... is active"
# banner (verbatim from all 5 real captures) -- `setpc`'s default reply is
# nothing at all (also verbatim: real successful transcripts never print
# anything for `setpc`), so the ordinary happy-path tests below exercise
# the real empty-setpc/one-line-go shape, not a simplified one.
#
# Review round 3, finding 1/3/4 -- knobs, each reproducing a distinct way
# session 1 can end without a clean `exit`/`Script processing completed.`,
# or a distinct real JLinkExe V9.74 rejection string:
#   CRASH_BEFORE_LOADBIN -- prints a literal "Segmentation fault" and the
#     wrapper process itself exits (139, SIGSEGV's conventional code) right
#     after echoing `halt`, BEFORE `loadbin` is ever reached -- the real
#     bench evidence shape (JLinkExe crashing mid-session, around the
#     `S/N`/`License(s)` banner just after `connect`).
#   TRUNCATE_AFTER_LOADBIN_OK -- after the MAIN loadbin's real success
#     block, `exit 0` immediately -- no `setpc`/`go`/`exit` echo, no
#     "Script processing completed." -- simulating a transcript cut off
#     right after a genuine `O.K.`.
#   TRUNCATE_AFTER_GO -- after `go`'s real success line, `exit 0`
#     immediately -- no `exit` echo, no "Script processing completed." --
#     simulating a crash/kill AFTER the app is already running.
#   FAIL_SETPC -- `setpc` replies with JLinkExe's REAL rejection string
#     (`Syntax: SetPC <addr>`, a malformed/missing argument -- V9.74's OTHER
#     real one is `CPU is not halted !`) instead of the made-up "Unknown
#     command: 'setpc'." a review round found JLinkExe never actually
#     prints.
#   GO_REPLY -- the text that `go` prints instead of the V9.74 banner.
#   RECORDED_LOAD -- a file with the output of a real load session; only the paths
#     and the entry address of this run are put in.
_FAKE_JLINK_RUN = f"""\
#!/usr/bin/env bash
place="$1"; shift
script=""
prev=""
for a in "$@"; do
	[ "$prev" = "-CommandFile" ] && script="$a"
	prev="$a"
done

n=0
[ -f "$CALL_LOG_DIR/n" ] && n=$(cat "$CALL_LOG_DIR/n")
n=$((n + 1))
echo "$n" > "$CALL_LOG_DIR/n"
echo "$place" > "$CALL_LOG_DIR/place-$n"
python3 -c 'import time; print(time.time())' > "$CALL_LOG_DIR/ts-$n"
cp "$script" "$CALL_LOG_DIR/call-$n.jlink"

echo "jlink-run: place=$place port=fake (fake wrapper)"
echo "SEGGER J-Link Commander V9.50 (fake)"

if [ "$n" = "${{FAIL_CALL:-0}}" ]; then
	echo "J-Link>connect"
	echo "Connecting to J-Link ...FAILED: Cannot connect to the probe/programmer."
	echo "J-Link>exit"
	echo "Script processing completed."
	exit 0
fi

if [ -n "${{RECORDED_LOAD:-}}" ] && grep -qx go "$script"; then
	bin="$(sed -n 's/^loadbin \\(.*\\) 0x0$/\\1/p' "$script")"
	sed -e "s|@BIN@|$bin|" -e "s|@DIR@|$(dirname "$script")|" \\
		-e "s|setpc 0xE34|$(grep '^setpc ' "$script")|" "$RECORDED_LOAD"
	exit 0
fi

echo "Found SW-DP with ID 0x4C013477"
total_loadbins=$(grep -c '^loadbin' "$script")
idx=0
mem8_idx=0
while IFS= read -r line; do
	echo "J-Link>$line"
	case "$line" in
	halt)
		if [ -n "${{CRASH_BEFORE_LOADBIN:-}}" ]; then
			echo "Segmentation fault"
			exit 139
		fi
		;;
	loadbin*)
		idx=$((idx + 1))
		if [ "$idx" = "$total_loadbins" ] && [ -n "${{FAIL_LOADBIN:-}}" ]; then
			echo "Writing target memory failed."
		else
			cat <<'LOADBIN_OK_EOF'
{_REAL_LOADBIN_OK_BLOCK}
LOADBIN_OK_EOF
			if [ "$idx" = "$total_loadbins" ] && [ -n "${{TRUNCATE_AFTER_LOADBIN_OK:-}}" ]; then
				exit 0
			fi
		fi
		;;
	"mem32 0xE000EDF0"*)
		echo "E000EDF0 = 00130003 "
		;;
	verifybin*)
		echo "Verify successful."
		;;
	setpc*)
		if [ -n "${{FAIL_SETPC:-}}" ]; then
			echo "Syntax: SetPC <addr>"
		fi
		;;
	go)
		if [ -n "${{GO_REPLY:-}}" ]; then
			printf '%s\\n' "$GO_REPLY"
		else
			echo "Memory map 'after startup completion point' is active"
		fi
		if [ -n "${{FAIL_GO_EXTRA:-}}" ]; then
			echo "CPU is not halted !"
		fi
		if [ -n "${{TRUNCATE_AFTER_GO:-}}" ]; then
			exit 0
		fi
		;;
	mem8*)
		# Echo a dump line ADDRESSED AT THE REQUESTED CHUNK, not always the
		# same fixed address -- a real JLinkExe dump starts at the address
		# it was asked to read, and ram-run.sh's per-chunk dump-line guard
		# (alp-sdk#2313) checks each chunk's OWN start address, not just
		# "a dump line exists somewhere".
		_req_addr="$(printf '%s\\n' "$line" | sed -E 's/^mem8 0[xX]([0-9A-Fa-f]+),.*/\\1/' | tr '[:lower:]' '[:upper:]')"
		mem8_idx=$((mem8_idx + 1))
		if [ -n "${{FAIL_READ_NOMEM:-}}" ]; then
			echo "$_req_addr = 68 69 00 00"
			echo "Could not read memory."
		elif [ -n "${{FAIL_READ_NODUMP:-}}" ]; then
			:
		elif [ "$mem8_idx" = "${{FAIL_READ_NODUMP_CHUNK:-0}}" ]; then
			# alp-sdk#2313: stay silent for ONE chunk's mem8 only (the Nth
			# mem8 command overall, 1-indexed) while every other chunk still
			# dumps normally -- proves the per-chunk guard catches a single
			# dropped chunk, not just a whole-transcript-empty read.
			:
		else
			echo "$_req_addr = 68 69 00 00"
		fi
		;;
	esac
done <"$script"
echo "Script processing completed."
"""


def _write_exe(path: Path, body: str) -> None:
    path.write_text(body, encoding="utf-8")
    path.chmod(path.stat().st_mode | stat.S_IEXEC | stat.S_IXGRP | stat.S_IXOTH)


_UNSET = object()


def _run_ram_run(
    tmp_path: Path,
    sleep_ms: str = "10",
    fail_call: str | None = None,
    bench_place: str | None = "test-place",
    aen_jlink_run: object = _UNSET,
    bd_name: str = "build",
    preload: str | None = None,
    extra_env: dict[str, str] | None = None,
    create_elf: bool = True,
    size: str = "0x10",
) -> tuple[subprocess.CompletedProcess[str], Path, Path]:
    """Run the real ram-run.sh against a fake AEN_JLINK_RUN wrapper + fake
    toolchain.

    `aen_jlink_run`, left at its default (`_UNSET`), points AEN_JLINK_RUN at
    the fake wrapper -- ALWAYS explicitly, never by omission: a forgotten
    override on a real bench host would silently drive a real probe, which
    is exactly why ram-run.sh itself has no default for this var either
    (review round 3, finding 6). Pass `None` to leave it unset (for the
    dedicated "AEN_JLINK_RUN missing" test) or a string to point it
    somewhere else entirely.

    Returns (completed process, call-log directory, sandboxed TMPDIR) so a
    test can inspect the generated CommandFile files, per-call timestamps,
    and whatever ram-run.sh's own WORKDIR left behind under TMPDIR.
    """
    toolsdir = tmp_path / "tools"
    toolsdir.mkdir(exist_ok=True)
    _write_exe(toolsdir / "arm-zephyr-eabi-readelf", _FAKE_READELF)
    _write_exe(toolsdir / "arm-zephyr-eabi-nm", _FAKE_NM)

    wrapper = tmp_path / "jlink-run.sh"
    if not wrapper.exists():
        _write_exe(wrapper, _FAKE_JLINK_RUN)

    calls = tmp_path / "calls"
    calls.mkdir(exist_ok=True)

    sandbox_tmpdir = tmp_path / "tmpdir"
    sandbox_tmpdir.mkdir(exist_ok=True)

    bd = tmp_path / bd_name
    (bd / "zephyr").mkdir(parents=True, exist_ok=True)
    if create_elf:
        (bd / "zephyr" / "zephyr.elf").write_bytes(b"\x7fELF-fake")
        (bd / "zephyr" / "zephyr.bin").write_bytes(b"\x00" * 16)

    env = dict(os.environ)
    env["PATH"] = f"{toolsdir}{os.pathsep}{env.get('PATH', '')}"
    env["CALL_LOG_DIR"] = str(calls)
    env["TMPDIR"] = str(sandbox_tmpdir)
    env["ZEPHYR_SDK_INSTALL_DIR"] = ""
    env.pop("JLINK_SN", None)
    env.pop("JLINK_EXE", None)
    # alp-sdk#2064 review, Major 1: a unit test must NEVER be able to reach
    # real hardware. With AEN_JLINK_RUN unset (the fallback-to-in-tree-
    # bench_jlink_run path some tests exercise), an operator's OWN shell
    # profile exporting LG_PLACE/LG_COORDINATOR would otherwise make
    # bench-env.sh's `source` resolve a REAL labgrid reservation and a REAL
    # LG_SWD_PATH, and this script would then exec the REAL JLinkExe against
    # held hardware to `loadbin` this test's fake 16-byte zephyr.bin. Strip
    # every input that could route bench_jlink_run() at a real probe --
    # inheriting os.environ (above) is exactly what would otherwise leak
    # these in from whoever's shell runs pytest.
    env.pop("LG_PLACE", None)
    env.pop("LG_COORDINATOR", None)
    env.pop("LG_SWD_PATH", None)
    env.pop("ALP_JLINK_SEARCH_ROOT", None)
    env.pop("BENCH_JLINK_SYSFS_ROOT", None)
    if bench_place is None:
        env.pop("BENCH_PLACE", None)
    else:
        env["BENCH_PLACE"] = bench_place
    if aen_jlink_run is _UNSET:
        env["AEN_JLINK_RUN"] = str(wrapper)
    elif aen_jlink_run is None:
        env.pop("AEN_JLINK_RUN", None)
    else:
        env["AEN_JLINK_RUN"] = str(aen_jlink_run)
    if fail_call is not None:
        env["FAIL_CALL"] = fail_call
    else:
        env.pop("FAIL_CALL", None)
    if extra_env:
        env.update(extra_env)

    args = ["bash", str(RAM_RUN), str(bd), sleep_ms, size]
    if preload is not None:
        args.append(preload)

    res = subprocess.run(
        args, capture_output=True, text=True, encoding="utf-8", timeout=60, env=env,
    )
    return res, calls, sandbox_tmpdir


def _workdirs(sandbox_tmpdir: Path) -> list[Path]:
    return sorted(sandbox_tmpdir.glob("ram-run.*"))


# JLinkExe commands whose PRESENCE re-halts/resets the core -- forbidden
# from `go` onward in the load session and ANYWHERE in the read session.
# `h`/`r` are JLinkExe's own one-letter aliases for halt/reset, easy to miss
# with a bare `"halt" not in lines` check (review finding 7).
_HALT_OR_RESET_TOKENS = {"h", "halt", "r", "reset"}


def _assert_no_halt_or_reset(lines: list[str], where: str) -> None:
    for ln in lines:
        token = ln.split()[0] if ln.split() else ""
        assert token not in _HALT_OR_RESET_TOKENS, (
            f"'{ln}' re-halts/resets the core in {where} -- this is the exact "
            f"shape measured broken on two E1M-AEN803 bench modules (alp-sdk#2076): {lines}"
        )
        assert not ln.startswith("RSetType"), (
            f"'{ln}' issues a pin reset in {where}: {lines}"
        )


@_needs_e2e
def test_loadbin_go_and_mem8_are_in_separate_sessions(tmp_path: Path) -> None:
    res, calls, sandbox_tmpdir = _run_ram_run(tmp_path)
    assert res.returncode == 0, f"expected success:\n{res.stdout}\n{res.stderr}"

    call_files = sorted(calls.glob("call-*.jlink"), key=lambda p: int(p.stem.split("-")[1]))
    assert len(call_files) == 3, (
        f"expected 3 JLinkExe sessions (preflight, load+go, read), got "
        f"{len(call_files)}: {[p.name for p in call_files]}"
    )
    preflight, load_go, read_back = call_files
    # Compare whole COMMAND LINES, not raw substrings -- the fixture's own
    # tmp_path (derived from this test's name) contains the literal
    # substring "mem8", so a bare `"mem8" in body` false-positives on the
    # `loadbin <path-containing-mem8> ...` line in the load+go session.
    load_lines = [ln.strip() for ln in load_go.read_text(encoding="utf-8").splitlines()]
    read_lines = [ln.strip() for ln in read_back.read_text(encoding="utf-8").splitlines()]
    preflight_body = preflight.read_text(encoding="utf-8")

    assert any(ln.startswith("loadbin ") for ln in load_lines), load_lines
    assert "go" in load_lines, load_lines
    assert not any(ln.startswith("mem8") for ln in load_lines), (
        f"mem8 leaked into the load+go session: {load_lines}"
    )
    assert any(ln.startswith("mem8 ") for ln in read_lines), read_lines
    assert not any(ln.startswith("loadbin ") for ln in read_lines), (
        f"loadbin leaked into the read session: {read_lines}"
    )

    # The key assertion: no halt/reset command anywhere from `go` onward in
    # the load session, and none anywhere in the read session -- covers the
    # one-letter `h`/`r` aliases and `RSetType`, not just the literal word
    # "halt" (review finding 7).
    _assert_no_halt_or_reset(load_lines[load_lines.index("go"):], "the load+go session")
    _assert_no_halt_or_reset(read_lines, "the read session")

    # The preflight stays a minimal, read-only connect check -- it must
    # never itself carry the load or the read.
    assert "loadbin" not in preflight_body and "mem8" not in preflight_body

    # BENCH_PLACE actually reached the wrapper -- the whole point of routing
    # through it (review finding 2).
    for i in (1, 2, 3):
        assert (calls / f"place-{i}").read_text(encoding="utf-8").strip() == "test-place"

    # The decoder must still work unchanged against session 2's transcript.
    assert "hi" in res.stdout
    assert "RAM console (decoded)" in res.stdout

    # WORKDIR removed on a successful exit (review finding 11).
    assert _workdirs(sandbox_tmpdir) == [], (
        f"WORKDIR left behind after a successful run: {_workdirs(sandbox_tmpdir)}"
    )


@_needs_e2e
def test_read_session_chunks_a_size_above_the_jlink_cap(tmp_path: Path) -> None:
    """alp-sdk#2313: JLinkExe's own `mem8` caps NumBytes at 0x10000. A
    buffer size above that must produce TWO `mem8` lines in the read
    session's CommandFile (0x10000 + the remainder), routed through the
    shared `bench_mem8_chunks()`, not a single oversized line JLinkExe
    would silently reject."""
    res, calls, _ = _run_ram_run(tmp_path, size="0x14000")
    assert res.returncode == 0, f"expected success:\n{res.stdout}\n{res.stderr}"

    call_files = sorted(calls.glob("call-*.jlink"), key=lambda p: int(p.stem.split("-")[1]))
    assert len(call_files) == 3, [p.name for p in call_files]
    _preflight, _load_go, read_back = call_files
    read_lines = [ln.strip() for ln in read_back.read_text(encoding="utf-8").splitlines()]
    mem8_lines = [ln for ln in read_lines if ln.startswith("mem8 ")]
    assert len(mem8_lines) == 2, f"expected 2 chunked mem8 lines, got: {mem8_lines}"


@_needs_e2e
def test_session_two_a_dropped_chunk_is_a_hard_error(tmp_path: Path) -> None:
    """alp-sdk#2313: the per-chunk dump-line guard (ram-run.sh, the loop
    right after the whole-transcript 'any dump line at all' check) must
    catch ONE chunk's mem8 going silently missing while every OTHER chunk
    still dumps normally -- the whole-transcript check above it would not
    notice this at all (it only asks "any dump line anywhere"). size=0x14000
    chunks into two mem8 lines (0x10000 + 0x4000, bench_mem8_chunks());
    FAIL_READ_NODUMP_CHUNK=2 silences only the second."""
    res, calls, _ = _run_ram_run(
        tmp_path, size="0x14000", extra_env={"FAIL_READ_NODUMP_CHUNK": "2"},
    )

    assert res.returncode == 9, f"expected exit 9:\n{res.stdout}\n{res.stderr}"
    assert "RAM console (decoded)" not in res.stdout

    call_files = sorted(calls.glob("call-*.jlink"), key=lambda p: int(p.stem.split("-")[1]))
    _preflight, _load_go, read_back = call_files
    read_lines = [ln.strip() for ln in read_back.read_text(encoding="utf-8").splitlines()]
    mem8_lines = [ln for ln in read_lines if ln.startswith("mem8 ")]
    assert len(mem8_lines) == 2, f"expected 2 chunked mem8 lines, got: {mem8_lines}"
    second_chunk = mem8_lines[1]
    assert f"no dump line for chunk '{second_chunk}'" in res.stderr, res.stderr


@_needs_e2e
def test_a_real_time_gap_separates_the_two_sessions(tmp_path: Path) -> None:
    """The host must actually sleep between sessions -- a deleted `sleep`
    call (review finding 7) would leave call 2 and call 3 back to back."""
    res, calls, _ = _run_ram_run(tmp_path, sleep_ms="500")
    assert res.returncode == 0, f"expected success:\n{res.stdout}\n{res.stderr}"

    ts2 = float((calls / "ts-2").read_text(encoding="utf-8").strip())
    ts3 = float((calls / "ts-3").read_text(encoding="utf-8").strip())
    gap = ts3 - ts2
    assert gap >= 0.4, (
        f"only {gap:.3f}s between the load+go session and the read session "
        f"for sleep_ms=500 -- the host-side sleep looks deleted or too short"
    )


@_needs_e2e
def test_session_two_connect_failure_is_a_hard_error_not_an_empty_console(tmp_path: Path) -> None:
    """alp-sdk#1318 in the new two-session shape: a session-2 connect failure
    must fail the script with the infrastructure exit code (7), never fall
    through to print an empty 'RAM console (decoded)' block that reads as a
    crashed app."""
    res, calls, sandbox_tmpdir = _run_ram_run(tmp_path, fail_call="3")

    assert res.returncode == 7, f"expected exit 7:\n{res.stdout}\n{res.stderr}"
    assert "RAM console (decoded)" not in res.stdout, (
        "printed the console header despite a failed session-2 connect -- "
        "this decodes as an empty (crashed-looking) console for an "
        "infrastructure reason, exactly the alp-sdk#1318 defect"
    )
    assert "could NOT connect" in res.stderr
    # bench-env.sh's own hint is accurate now (alp-sdk#2064 review) -- no
    # local ram-run.sh correction/dangling JLINK_SN advice needed any more.
    assert "export LG_PLACE=" in res.stderr
    assert "JLINK_SN" not in res.stderr

    # A failing run KEEPS its WORKDIR (review finding 2/11) -- exactly one.
    left = _workdirs(sandbox_tmpdir)
    assert len(left) == 1, f"expected exactly one WORKDIR kept on failure, got {left}"


@_needs_e2e
def test_session_one_connect_failure_is_also_a_hard_error(tmp_path: Path) -> None:
    """Same guard, session 1: a load+go that never reached the probe must
    not proceed to sleep and attempt a session-2 read at all."""
    res, calls, _ = _run_ram_run(tmp_path, fail_call="2")

    assert res.returncode == 7, f"expected exit 7:\n{res.stdout}\n{res.stderr}"
    call_files = list(calls.glob("call-*.jlink"))
    assert len(call_files) == 2, (
        "session 2 must never run after a session-1 connect failure, got "
        f"{len(call_files)} calls"
    )


@_needs_e2e
def test_session_two_could_not_read_memory_is_a_hard_error(tmp_path: Path) -> None:
    """Review finding 1: a CONNECTED session-2 whose `mem8` itself reports
    'Could not read memory.' must not decode as an (empty) console -- this
    is exactly the silent failure mode #2076 is about, and with no root
    cause established a no-halt read can still fail this way. The fake here
    prints a DUMP LINE first (review finding 10) so this exercises the
    Could-not-read-memory check itself, not just the "no dump line" branch."""
    res, _, _ = _run_ram_run(tmp_path, extra_env={"FAIL_READ_NOMEM": "1"})

    assert res.returncode == 9, f"expected exit 9:\n{res.stdout}\n{res.stderr}"
    assert "RAM console (decoded)" not in res.stdout
    assert "Could not read memory" in res.stderr


@_needs_e2e
def test_session_two_no_dump_line_is_a_hard_error(tmp_path: Path) -> None:
    """Same finding, the quieter half: a session-2 transcript with no
    'ADDR = HH HH ...' dump line at all (mem8 silently produced nothing)
    must also refuse to decode, not just the explicit-error case."""
    res, _, _ = _run_ram_run(tmp_path, extra_env={"FAIL_READ_NODUMP": "1"})

    assert res.returncode == 9, f"expected exit 9:\n{res.stdout}\n{res.stderr}"
    assert "RAM console (decoded)" not in res.stdout


@_needs_e2e
def test_session_one_loadbin_failure_is_a_hard_error(tmp_path: Path) -> None:
    """Review finding 4/1: a CONNECTED session-1 whose `loadbin` itself
    fails must not proceed to sleep + read -- DTCM survives the reset
    `loadbin` triggers, so a stale image from an earlier run can boot and
    its console would be read back as if THIS load had succeeded."""
    res, calls, _ = _run_ram_run(tmp_path, extra_env={"FAIL_LOADBIN": "1"})

    assert res.returncode == 8, f"expected exit 8:\n{res.stdout}\n{res.stderr}"
    call_files = list(calls.glob("call-*.jlink"))
    assert len(call_files) == 2, (
        "session 2 must never run after a failed loadbin, got "
        f"{len(call_files)} calls"
    )
    assert "RAM console (decoded)" not in res.stdout


@_needs_e2e
def test_a_real_successful_loadbin_transcript_passes(tmp_path: Path) -> None:
    """Review finding 1, the too-narrow direction: bench-measured 2026-09-13
    that a real successful loadbin puts SIX lines between the echoed command
    and 'O.K.', not immediately after -- a `grep -A3` window exited 8 on 6 of
    6 clean bench runs. The fake wrapper's default loadbin reply IS that real
    block (see _REAL_LOADBIN_OK_BLOCK), so plain success (already exercised
    by test_loadbin_go_and_mem8_are_in_separate_sessions) already covers
    this; this test exists to name the regression explicitly."""
    res, _, _ = _run_ram_run(tmp_path)
    assert res.returncode == 0, (
        f"a real (6-line-then-O.K.) successful loadbin transcript must pass:\n"
        f"{res.stdout}\n{res.stderr}"
    )


@_needs_e2e
def test_a_failed_loadbin_with_ok_in_the_build_path_still_fails(tmp_path: Path) -> None:
    """Review finding 1, the too-loose direction: the reviewer's own
    reproduction -- a build directory literally named so its path contains
    the substring "O.K." case-insensitively ("demo.k.build" contains
    "o.k.") -- combined with a GENUINE loadbin failure ("Writing target
    memory failed.", no true O.K. reply) must still exit 8. A whole-window
    case-insensitive scan (the pre-fix shape) would find "O.K." inside the
    ECHOED COMMAND LINE itself (which embeds the operator's own path) and
    wrongly pass."""
    assert "o.k." in "demo.k.build".lower()
    res, calls, _ = _run_ram_run(
        tmp_path, bd_name="demo.k.build", extra_env={"FAIL_LOADBIN": "1"}
    )
    assert res.returncode == 8, (
        f"a build path containing 'O.K.' as a substring must not mask a "
        f"real loadbin failure:\n{res.stdout}\n{res.stderr}"
    )


@_needs_e2e
def test_a_preload_loadbin_success_does_not_mask_the_main_loadbin_failure(tmp_path: Path) -> None:
    """Review finding 1: a preload file's OWN successful `loadbin` (a
    legitimate use -- e.g. clearing a SoC integration register via a small
    load) must not satisfy the check for the SCRIPT's main image load. The
    fake always answers every `loadbin` but the LAST one with a real success
    block, and fails only the last -- since the preload's commands are
    spliced in before the main `loadbin $BIN $BASE` line in the generated
    CommandFile, the main one is always last."""
    preload_file = tmp_path / "preload.jlink"
    preload_file.write_text("loadbin /some/other/preload.bin 0x02000000\n", encoding="utf-8")

    res, calls, _ = _run_ram_run(
        tmp_path, preload=str(preload_file), extra_env={"FAIL_LOADBIN": "1"}
    )
    assert res.returncode == 8, (
        f"the preload's own successful loadbin masked the main image's "
        f"failure:\n{res.stdout}\n{res.stderr}"
    )
    # Count LINES starting with "loadbin ", not a substring scan -- the
    # tmp_path this test itself runs under can embed "loadbin" inside the
    # build directory name it derives from this test's own name, which a
    # bare substring count would double-count (the same class of
    # self-interference as the "mem8"-in-tmp_path trap elsewhere in this
    # file).
    load_lines = (sorted(calls.glob("call-*.jlink"))[1]).read_text(encoding="utf-8").splitlines()
    n_loadbins = sum(1 for ln in load_lines if ln.strip().startswith("loadbin "))
    assert n_loadbins == 2, f"expected exactly 2 loadbin lines (preload + main): {load_lines}"


@_needs_e2e
def test_a_same_path_preload_loadbin_success_does_not_mask_the_main_loadbin_failure(
    tmp_path: Path,
) -> None:
    """Review finding 2 (minor): the existing preload test above uses a
    DIFFERENT preload path (`/some/other/preload.bin`), so it can't see a
    FIRST-match bug -- its preload window never matches the main image's
    exact echo line at all. This test's preload loads the SAME $BIN at the
    SAME $BASE the main image does (a real-world preload use, e.g. warming
    a cache) and succeeds; the main load then genuinely fails. A
    first-match check would lock onto the preload's own successful window
    (same echo line) and wrongly pass; the fix scans the LAST matching
    window instead."""
    bin_path = tmp_path / "build" / "zephyr" / "zephyr.bin"
    preload_file = tmp_path / "preload.jlink"
    preload_file.write_text(f"loadbin {bin_path} 0x0\n", encoding="utf-8")

    res, calls, _ = _run_ram_run(
        tmp_path, preload=str(preload_file), extra_env={"FAIL_LOADBIN": "1"}
    )
    assert res.returncode == 8, (
        f"a same-path preload's own successful loadbin masked the main "
        f"image's failure:\n{res.stdout}\n{res.stderr}"
    )
    load_lines = (sorted(calls.glob("call-*.jlink"))[1]).read_text(encoding="utf-8").splitlines()
    n_loadbins = sum(1 for ln in load_lines if ln.strip().startswith("loadbin "))
    assert n_loadbins == 2, f"expected exactly 2 loadbin lines (preload + main): {load_lines}"


@_needs_e2e
def test_session_one_crash_before_loadbin_names_the_crash_not_loadbin(tmp_path: Path) -> None:
    """Review finding 1 (MAJOR), real bench evidence: a JLinkExe process
    crashing mid-session -- around the 'S/N:'/'License(s):' banner lines,
    just after 'Connecting to J-Link ...O.K.' and BEFORE the 'halt' echo,
    let alone 'loadbin' -- must not be reported as "loadbin did not report
    'O.K.'" -- the session never attempted the load, so that message would
    send an operator chasing the wrong thing (and, on silicon, risks
    reading a stale prior console as this run's output). The message must
    name the crash/truncation instead (review round 3 finding 5: no local
    path, no claim about how far the session got)."""
    res, calls, sandbox_tmpdir = _run_ram_run(
        tmp_path, extra_env={"CRASH_BEFORE_LOADBIN": "1"}
    )

    assert res.returncode == 10, f"expected exit 10:\n{res.stdout}\n{res.stderr}"
    assert "loadbin did not report" not in res.stderr, (
        f"a pre-loadbin crash must not be blamed on loadbin:\n{res.stderr}"
    )
    assert "crashed" in res.stderr
    assert "RAM console (decoded)" not in res.stdout
    # Session 2 must never run after session 1 crashed.
    call_files = list(calls.glob("call-*.jlink"))
    assert len(call_files) == 2, (
        f"session 2 must never run after a session-1 crash, got "
        f"{len(call_files)} calls"
    )
    left = _workdirs(sandbox_tmpdir)
    assert len(left) == 1, f"expected exactly one WORKDIR kept on failure, got {left}"


@_needs_e2e
def test_session_one_truncated_right_after_go_is_a_hard_error(tmp_path: Path) -> None:
    """Review finding 3 (MAJOR): a transcript cut right after the real
    `J-Link>go` echo (and its "Memory map ... is active" line) -- no `exit`
    echoed, no 'Script processing completed.' -- must not pass just because
    loadbin/setpc/go all individually looked fine. This is the exact shape
    a teardown crash (JLinkExe killed right after starting the app) leaves,
    and pre-fix it exited 0 and decoded a stale console."""
    res, calls, sandbox_tmpdir = _run_ram_run(tmp_path, extra_env={"TRUNCATE_AFTER_GO": "1"})

    assert res.returncode == 10, f"expected exit 10:\n{res.stdout}\n{res.stderr}"
    assert "RAM console (decoded)" not in res.stdout
    call_files = list(calls.glob("call-*.jlink"))
    assert len(call_files) == 2, (
        f"session 2 must never run after a session-1 truncated right after "
        f"go, got {len(call_files)} calls"
    )
    left = _workdirs(sandbox_tmpdir)
    assert len(left) == 1, f"expected exactly one WORKDIR kept on failure, got {left}"


@_needs_e2e
def test_session_one_truncated_right_after_loadbin_ok_is_a_hard_error(tmp_path: Path) -> None:
    """Review finding 1 (MAJOR): a transcript that genuinely got a real
    'O.K.' for loadbin, then ends (no `setpc`/`go`/`exit` echoed, no
    'Script processing completed.') must NOT be judged a success just
    because the loadbin window alone looked fine -- on silicon the core
    never receives setpc/go, stays halted at the reset vector, and
    session 2's read-back would decode whatever was ALREADY in
    ram_console_buf from a previous run as if this run had produced it."""
    res, calls, sandbox_tmpdir = _run_ram_run(
        tmp_path, extra_env={"TRUNCATE_AFTER_LOADBIN_OK": "1"}
    )

    assert res.returncode == 10, f"expected exit 10:\n{res.stdout}\n{res.stderr}"
    assert "loadbin did not report" not in res.stderr, (
        f"a session truncated AFTER a genuine 'O.K.' must not be blamed on "
        f"loadbin itself:\n{res.stderr}"
    )
    assert "RAM console (decoded)" not in res.stdout
    call_files = list(calls.glob("call-*.jlink"))
    assert len(call_files) == 2, (
        f"session 2 must never run after a truncated session 1, got "
        f"{len(call_files)} calls"
    )
    left = _workdirs(sandbox_tmpdir)
    assert len(left) == 1, f"expected exactly one WORKDIR kept on failure, got {left}"


@_needs_e2e
def test_session_one_setpc_rejected_is_a_hard_error(tmp_path: Path) -> None:
    """Review finding 1/4 (MAJOR): loadbin succeeding is not enough --
    `setpc $ENTRY` itself can be rejected, and judging success on the
    loadbin window alone let this pass silently. Uses JLinkExe V9.74's REAL
    rejection string (`Syntax: SetPC <addr>`) -- an earlier version of this
    check used a made-up `Unknown command: 'setpc'.` that real JLinkExe
    never prints, so it could never actually fire."""
    res, calls, sandbox_tmpdir = _run_ram_run(tmp_path, extra_env={"FAIL_SETPC": "1"})

    assert res.returncode == 11, f"expected exit 11:\n{res.stdout}\n{res.stderr}"
    assert "setpc" in res.stderr.lower()
    assert "RAM console (decoded)" not in res.stdout
    call_files = list(calls.glob("call-*.jlink"))
    assert len(call_files) == 2, (
        f"session 2 must never run after a rejected setpc, got "
        f"{len(call_files)} calls"
    )
    left = _workdirs(sandbox_tmpdir)
    assert len(left) == 1, f"expected exactly one WORKDIR kept on failure, got {left}"


@_needs_e2e
def test_session_one_go_with_unexpected_output_is_a_hard_error(tmp_path: Path) -> None:
    """Review finding 4 (MAJOR): `go`'s window must contain ONLY the real
    'Memory map ... is active' banner and 'OK' (V10.16) -- any other content (e.g.
    JLinkExe's real 'CPU is not halted !' rejection, appearing here as
    trailing noise after the banner) is a rejection, not a pass."""
    res, calls, sandbox_tmpdir = _run_ram_run(tmp_path, extra_env={"FAIL_GO_EXTRA": "1"})

    assert res.returncode == 11, f"expected exit 11:\n{res.stdout}\n{res.stderr}"
    assert "RAM console (decoded)" not in res.stdout
    call_files = list(calls.glob("call-*.jlink"))
    assert len(call_files) == 2, (
        f"session 2 must never run after a rejected go, got "
        f"{len(call_files)} calls"
    )
    left = _workdirs(sandbox_tmpdir)
    assert len(left) == 1, f"expected exactly one WORKDIR kept on failure, got {left}"


#: What `go` prints, copied from tan-cli python/tests/fixtures/jlink_transcripts/.
_GO_V974 = "Memory map 'after startup completion point' is active"  # V9.74/ram-start-core-pc.txt
_GO_V1016 = "Memory map 'after startup completion point' is active\nOK"  # V10.16/ram-start-core-pc.txt
_GO_V1016_SHORT = "OK"  # a core that already runs or is locked up: V10.16/ram-go-while-running.txt, ram-start-locked-up.txt
_GO_REFUSED_V974 = "\n****** Error: CPU is not halted"  # V9.74/ram-go-while-running.txt


@_needs_e2e
@pytest.mark.parametrize("reply", [_GO_V974, _GO_V1016], ids=["v974", "v1016"])
def test_a_good_go_of_both_j_link_versions_is_accepted(tmp_path: Path, reply: str) -> None:
    res, calls, _tmpdir = _run_ram_run(tmp_path, extra_env={"GO_REPLY": reply})
    assert res.returncode == 0, f"{res.stdout}\n{res.stderr}"
    assert "RAM console (decoded)" in res.stdout
    assert len(list(calls.glob("call-*.jlink"))) == 3, "the read session ran"


@_needs_e2e
def test_a_recorded_load_session_of_v1016_is_accepted(tmp_path: Path) -> None:
    """All checks of session 1 over the output of a real board run."""
    recorded = Path(__file__).parent / "fixtures" / "jlink" / "ram-run-load-v1016.txt"
    res, calls, _tmpdir = _run_ram_run(tmp_path, extra_env={"RECORDED_LOAD": str(recorded)})
    assert res.returncode == 0, f"{res.stdout}\n{res.stderr}"
    assert len(list(calls.glob("call-*.jlink"))) == 3, "the read session ran"


@_needs_e2e
@pytest.mark.parametrize("reply", [
    _GO_REFUSED_V974, f"{_GO_V1016}\n{_GO_REFUSED_V974}", _GO_V1016_SHORT, "\n",
    # `OK` counts only as the whole line. "OK (returned: 0)" is V10.16's answer to `exec`.
    "OK (returned: 0)", "OK\nCPU is not halted !", "Syntax: SetPC <addr>",
])
def test_any_other_answer_to_go_is_refused(tmp_path: Path, reply: str) -> None:
    res, calls, _tmpdir = _run_ram_run(tmp_path, extra_env={"GO_REPLY": reply})
    assert res.returncode == 11, f"{res.stdout}\n{res.stderr}"
    assert "'go' did not report 'Memory map ... is active'" in res.stderr
    assert len(list(calls.glob("call-*.jlink"))) == 2, "the read session must not run"


@_needs_e2e
def test_missing_build_dir_names_itself_not_the_uart_console_advice(tmp_path: Path) -> None:
    """Review finding 9 (nit): a missing/mistyped build dir must say so
    plainly, not fall through to exit 3's 'rebuild with the RAM console'
    advice -- `readelf -h` on a nonexistent ELF fails, but under this
    script's `set -e` (no `pipefail`) the pipeline's exit status is awk's
    (0, empty output), so BUF_SYM comes back empty too and pre-fix this hit
    the UART-console message for a build that was never built at all.
    Also exercises review finding 6: this exit must leave NO WORKDIR behind
    (it fires before WORKDIR is ever created)."""
    res, calls, sandbox_tmpdir = _run_ram_run(tmp_path, create_elf=False)

    assert res.returncode == 1, f"expected exit 1:\n{res.stdout}\n{res.stderr}"
    assert "does not exist" in res.stderr
    assert "ram_console_buf" not in res.stderr, (
        f"a missing build dir must not be reported as a UART-console build:"
        f"\n{res.stderr}"
    )
    assert not list(calls.glob("call-*.jlink")), "no probe access for a missing build dir"
    assert _workdirs(sandbox_tmpdir) == [], (
        f"a pre-WORKDIR exit must leave no WORKDIR behind: {_workdirs(sandbox_tmpdir)}"
    )


def _descendants_comm(pid: int) -> list[str]:
    """`comm` of every process (in)directly rooted at `pid`, via /proc --
    used to confirm the script is actually blocked in the host-side `sleep`
    (not just that session 1 finished) before signalling it."""
    out: list[str] = []
    try:
        kids = Path(f"/proc/{pid}/task/{pid}/children").read_text(encoding="utf-8").split()
    except OSError:
        return out
    for k in kids:
        try:
            out.append(Path(f"/proc/{k}/comm").read_text(encoding="utf-8").strip())
        except OSError:
            pass
        out += _descendants_comm(int(k))
    return out


@_needs_e2e
def test_a_sigterm_to_the_pid_during_the_inter_session_sleep_keeps_the_workdir(
    tmp_path: Path,
) -> None:
    """Review finding 3 (minor)/round-3-followup finding 1 (BLOCKER)/finding 2
    (minor): SIGTERM during the host-side sleep between sessions must not
    reach the EXIT trap with an unexamined `$?=0` and silently delete
    WORKDIR -- that loses the transcript of exactly the hung/killed session
    an operator most needs it for.

    An earlier version of this test used a 20s sleep with a 10s
    `communicate` timeout and flaked ~5/10 runs with `TimeoutExpired`:
    MEASURED (this script's own signal harness, and a bare two-line `sleep`
    script with no traps at all) that bash defers an untrapped SIGTERM sent
    to just its own pid (not process group -- e.g. `kill <pid>`, as here)
    until the CURRENT foreground command -- here, the inter-session `sleep`
    -- returns; this is bash's own signal-checking granularity, present
    with or without a trap on this script's part, and is why an EARLIER fix
    round's `trap 'exit N' INT/TERM` didn't actually help (it still waited
    out the sleep) while regressing a calling loop's own Ctrl-C-abort logic
    (a `trap ... INT` that just calls `exit 130` looks like an ordinary
    non-signal exit to a `for` loop watching for a SIGINT-killed child, so
    the loop didn't stop) and misrouting a mid-`jlink_run` signal's
    "leaving transcripts" message into that call's own redirected output.
    Fixed by dropping the INT/TERM traps entirely (signals keep bash's
    default behaviour) and keying WORKDIR retention off a `$RUN_OK` flag
    set just before the final success output, not `$?`.

    Deterministic without depending on wall-clock luck: use a SHORT
    sleep_ms (the script's own second positional arg) so the unavoidable
    wait-for-the-foreground-`sleep` latency is short and bounded, poll
    `/proc` for the actual `sleep` child (not just that session 1 finished)
    before signalling, and use a `communicate` timeout comfortably above
    the sleep itself."""
    import signal
    import time as _time

    toolsdir = tmp_path / "tools"
    toolsdir.mkdir(exist_ok=True)
    _write_exe(toolsdir / "arm-zephyr-eabi-readelf", _FAKE_READELF)
    _write_exe(toolsdir / "arm-zephyr-eabi-nm", _FAKE_NM)
    wrapper = tmp_path / "jlink-run.sh"
    _write_exe(wrapper, _FAKE_JLINK_RUN)
    calls = tmp_path / "calls"
    calls.mkdir(exist_ok=True)
    sandbox_tmpdir = tmp_path / "tmpdir"
    sandbox_tmpdir.mkdir(exist_ok=True)
    bd = tmp_path / "build"
    (bd / "zephyr").mkdir(parents=True, exist_ok=True)
    (bd / "zephyr" / "zephyr.elf").write_bytes(b"\x7fELF-fake")
    (bd / "zephyr" / "zephyr.bin").write_bytes(b"\x00" * 16)

    env = dict(os.environ)
    env["PATH"] = f"{toolsdir}{os.pathsep}{env.get('PATH', '')}"
    env["CALL_LOG_DIR"] = str(calls)
    env["TMPDIR"] = str(sandbox_tmpdir)
    env["ZEPHYR_SDK_INSTALL_DIR"] = ""
    env.pop("JLINK_SN", None)
    env.pop("JLINK_EXE", None)
    # alp-sdk#2064 review, Major 1: a unit test must NEVER be able to reach
    # real hardware. With AEN_JLINK_RUN unset (the fallback-to-in-tree-
    # bench_jlink_run path some tests exercise), an operator's OWN shell
    # profile exporting LG_PLACE/LG_COORDINATOR would otherwise make
    # bench-env.sh's `source` resolve a REAL labgrid reservation and a REAL
    # LG_SWD_PATH, and this script would then exec the REAL JLinkExe against
    # held hardware to `loadbin` this test's fake 16-byte zephyr.bin. Strip
    # every input that could route bench_jlink_run() at a real probe --
    # inheriting os.environ (above) is exactly what would otherwise leak
    # these in from whoever's shell runs pytest.
    env.pop("LG_PLACE", None)
    env.pop("LG_COORDINATOR", None)
    env.pop("LG_SWD_PATH", None)
    env.pop("ALP_JLINK_SEARCH_ROOT", None)
    env.pop("BENCH_JLINK_SYSFS_ROOT", None)
    env["BENCH_PLACE"] = "test-place"
    env["AEN_JLINK_RUN"] = str(wrapper)
    env.pop("FAIL_CALL", None)

    SLEEP_MS = 3000
    proc = subprocess.Popen(
        ["bash", str(RAM_RUN), str(bd), str(SLEEP_MS), "0x10"],
        env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, encoding="utf-8",
    )
    deadline = _time.time() + 20
    while _time.time() < deadline and "sleep" not in _descendants_comm(proc.pid):
        _time.sleep(0.02)
    assert "sleep" in _descendants_comm(proc.pid), "never entered the inter-session sleep within 20s"

    proc.send_signal(signal.SIGTERM)
    # Comfortably above SLEEP_MS -- bash won't act on a pid-targeted signal
    # until the running `sleep` returns on its own (see docstring).
    stdout, stderr = proc.communicate(timeout=SLEEP_MS / 1000 + 15)

    # Untrapped SIGTERM kills bash BY the signal (no explicit `exit N`) --
    # Python reports that as a negative returncode, not an ordinary exit
    # code. This is also what proves the loop-Ctrl-C regression is gone:
    # a calling loop's SIGINT-killed-child check needs exactly this shape.
    assert proc.returncode == -signal.SIGTERM, (
        f"expected the process to die BY SIGTERM itself (no INT/TERM trap):"
        f" got {proc.returncode}\n{stdout}\n{stderr}"
    )
    assert "leaving transcripts" in stderr, (
        f"the EXIT trap's keep-message must still reach stderr on a signal "
        f"death:\n{stderr}"
    )
    left = _workdirs(sandbox_tmpdir)
    assert len(left) == 1, (
        f"SIGTERM during the inter-session sleep must leave WORKDIR behind, "
        f"got {left}"
    )


@_needs_bash_and_linux
def test_missing_bench_place_refuses_before_any_probe_access(tmp_path: Path) -> None:
    res, calls, _ = _run_ram_run(tmp_path, bench_place=None)

    assert res.returncode == 2, f"expected exit 2:\n{res.stdout}\n{res.stderr}"
    assert "BENCH_PLACE" in res.stderr
    assert not list(calls.glob("call-*.jlink")), "no probe access without BENCH_PLACE"


@_needs_bash_and_linux
def test_missing_aen_jlink_run_falls_back_to_bench_jlink_run(tmp_path: Path) -> None:
    """alp-sdk#2064: AEN_JLINK_RUN is now OPTIONAL -- an operator opt-in for
    the board-farm's external wrapper (which also suppresses a probe
    firmware-update prompt). Omitting it no longer errors on this gate; it
    falls through to the in-tree bench_jlink_run() (bench-env.sh) instead,
    which has its own independent refuse-don't-guess gate (LG_SWD_PATH /
    JLinkExe resolution) -- neither path ever reaches this fake wrapper or
    touches a probe when the environment can't prove which one to use.

    JLINK_EXE is pointed at a stub THIS TEST writes (never a system path
    like /bin/true or /usr/bin/true -- macOS has no /bin/true at all, and a
    hardcoded path is the same class of host assumption either way, just
    waiting for a different runner image) so the SPECIFIC refusal under
    test -- bench_jlink_run()'s own "LG_SWD_PATH is unresolved" gate -- is
    the one actually reached, deterministically, regardless of whether the
    host running this test happens to have the real SEGGER JLinkExe
    installed. Without this override the assertion below is host-state-
    dependent: python-smoke on GitHub's ubuntu-latest/macos-latest runners
    (no SEGGER tools at all) hits bench_jlink_exe()'s OWN "'JLinkExe' not
    found" refusal first and never reaches LG_SWD_PATH's -- while a bench
    host with a real JLinkExe install passes vacuously. Measured: this test
    failed on both GitHub runners for exactly that reason before this
    override was added. This test is Linux-only (@_needs_bash_and_linux),
    so it did not itself hit the macOS /bin/true break, but the stub is
    used here too rather than leaving a second copy of the same fragile
    pattern in the file."""
    stub_true = tmp_path / "fake-jlinkexe"
    _write_exe(stub_true, "#!/usr/bin/env bash\nexit 0\n")
    res, calls, _ = _run_ram_run(
        tmp_path, aen_jlink_run=None, extra_env={"JLINK_EXE": str(stub_true)},
    )

    assert res.returncode != 0, f"expected a non-zero refusal:\n{res.stdout}\n{res.stderr}"
    # The SPECIFIC refusal, not just any non-zero exit: bench_jlink_run()'s
    # own "cannot establish which probe" gate, reached because _run_ram_run
    # strips LG_PLACE/LG_COORDINATOR/LG_SWD_PATH (Major 1) -- never
    # AEN_JLINK_RUN's old message (that path is not taken at all) and never
    # a real JLinkExe connect attempt (the JLINK_EXE stub above never
    # actually connects to anything; bench_jlink_run() refuses before it
    # would ever be exec'd).
    assert "bench_jlink_run: LG_SWD_PATH is unresolved" in res.stderr, res.stderr
    assert "AEN_JLINK_RUN" not in res.stderr
    assert not list(calls.glob("call-*.jlink")), (
        "no probe access via the fake AEN_JLINK_RUN wrapper once it is unset"
    )


@_needs_bash_and_linux
@pytest.mark.parametrize("bad_sleep", ["0x10", "abc", "-5", "1.5"])
def test_invalid_sleep_ms_refuses_before_any_probe_access(tmp_path: Path, bad_sleep: str) -> None:
    res, calls, _ = _run_ram_run(tmp_path, sleep_ms=bad_sleep)

    assert res.returncode == 2, f"expected exit 2 for sleep_ms={bad_sleep!r}:\n{res.stdout}\n{res.stderr}"
    assert not list(calls.glob("call-*.jlink")), (
        f"sleep_ms={bad_sleep!r} touched the probe before being rejected"
    )
