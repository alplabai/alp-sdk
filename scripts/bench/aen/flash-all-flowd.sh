#!/usr/bin/env bash
# scripts/bench/aen/flash-all-flowd.sh [--atoc-unqueryable] [app-name ...]
#
# Cross-platform scope: Linux-side bench helper (sources bench-env.sh;
# drives flash-jlink.sh = JLinkExe + the Alif SETOOLS). Runs under WSL2
# on Windows. See docs/aen-bench-bringup.md.
#
# Flash each AEN bench app over FLOW D (J-Link direct MRAM), boot it, and
# capture its RESULT line. Strictly serial (one board / one probe).
# Resilient: an app that fails before its write, or whose console cannot be read, is
# logged and the batch continues. It ends when a write failed or its result is not
# known (alp-sdk#3331): the next app would be written to the same board.
#
# App list: the names given on argv, else the committed apps.txt (one
# build-dir name per line, '#' comments ignored). Each name is a
# directory under $BENCH_ROOT/build/.
#
# --atoc-unqueryable is forwarded verbatim to every flash-jlink.sh call, for
# a bench slot with no SE-UART wired -- on such a slot Flow D is the ONLY
# load path. It is opt-in here for the same reason it is opt-in
# there: it acknowledges that the resident-ATOC check did not run, and the
# whole point of #2029/#2027 is that a human says that once, deliberately.
# Hardcoding it at the call site below would make the batch replace the ATOC
# blindly on every run with the acknowledgement nowhere -- re-entering the
# #2025 hazard through the batch runner. --replace-atoc is deliberately NOT
# forwarded: see flash-jlink.sh's header on why the two must never merge.
#
# SETOOLS is license-gated and is NOT redistributed by alp-sdk: export
# SETOOLS_DIR before running. See README.md.
set -e

HERE="$(cd "$(dirname "${BASH_SOURCE[0]:-$0}")" && pwd)"
# shellcheck source=scripts/bench/aen/bench-env.sh
source "$HERE/bench-env.sh"

OBJNM="$(bench_tool_prefix)-nm" || exit $?
# Routed through bench_jlink_run (bench-env.sh, alp-sdk#2064): masks every
# OTHER probe out of a private namespace so -SelectEmuBySN resolves
# unambiguously to the ONE probe LG_PLACE actually owns. The MRAM write
# itself happens inside flash-jlink.sh (invoked below), which now routes the
# same way; this array is only for the read_console() probe here.
JLINK_ARGS=(bench_jlink_run)
SIZE=0xB00

# Flag scan (alp-sdk#2189). Deliberately the same whole-argv `for` shape
# flash-jlink.sh uses for this exact flag, NOT flash-run.sh's while/shift
# loop: this script's positionals are a variable-length app list, so a parser
# that stops honouring flags at the first non-option token would silently
# ignore `flash-all-flowd.sh aen-wdt-feed --atoc-unqueryable` -- and silently
# ignoring THIS flag means every entry aborts with exit 8 again, which is the
# bug being fixed. Both Flow D flags keep one parsing convention across the
# two scripts; see flash-jlink.sh's PARSER SHAPE note before changing either.
ATOC_UNQUERYABLE=()
POSITIONAL=()
for arg in "$@"; do
	case "$arg" in
	--atoc-unqueryable) ATOC_UNQUERYABLE=(--atoc-unqueryable) ;;
	*) POSITIONAL+=("$arg") ;;
	esac
done
set -- "${POSITIONAL[@]}"

# App list: argv wins; otherwise read apps.txt (prefer the committed list).
if [ "$#" -gt 0 ]; then
	APPS=("$@")
else
	APPS=()
	while IFS= read -r line; do
		line="${line%%#*}"
		line="$(echo "$line" | xargs)"   # trim
		[ -n "$line" ] && APPS+=("$line")
	done < "$HERE/apps.txt"
fi

# Non-halting RAM-console read (generic device; does NOT leave the core halted).
read_console() {
  local BD="$1"
  local BUF; BUF=0x$($OBJNM "$BD/zephyr/zephyr.elf" 2>/dev/null | awk '/ ram_console_buf$/{print $1}')
  [ "$BUF" = "0x" ] && { echo "(no ram_console_buf in elf)"; return; }
  # SAFETY GATE (alp-sdk#813) -- confirm the AEN E8 answered BEFORE the mem8
  # read below. flash-jlink.sh (invoked earlier in the caller's loop) gates
  # its own MRAM write, but this is a SEPARATE JLinkExe session -- one of
  # this bench's probes shares OEM serial 603000869 with the GD32 bridge on
  # a DIFFERENT board, so this session needs its own DP ID proof too.
  cat > /tmp/rdc-preflight.jlink <<EOF
si SWD
speed $JLINK_SPEED
device $JLINK_DEVICE_READ
$(bench_read_connect_lines)
exit
EOF
  "${JLINK_ARGS[@]}" -nogui 1 -CommanderScript /tmp/rdc-preflight.jlink \
    > /tmp/rdc-preflight.out 2>&1 || true
  bench_jlink_assert_connected /tmp/rdc-preflight.out "Flow D console read preflight" || exit 7
  bench_jlink_assert_aen_dpidr /tmp/rdc-preflight.out "Flow D console read preflight" || exit 4
  cat > /tmp/rdc.jlink <<EOF
device $JLINK_DEVICE_READ
si SWD
speed $JLINK_SPEED
$(bench_read_connect_lines)
mem8 $BUF, $SIZE
exit
EOF
  "${JLINK_ARGS[@]}" -nogui 1 -CommanderScript /tmp/rdc.jlink 2>/dev/null > /tmp/rdc.out || true
  # JLinkExe exits 0 even when it never opened the probe, so `|| true` above
  # hides a total connect failure and the decode below would render it as
  # empty target output (alp-sdk#1318).
  bench_jlink_assert_connected /tmp/rdc.out "Flow D console read" || exit 7
  awk '/^[0-9A-Fa-f]+ = / { for (i=3;i<=NF;i++){ if ($i !~ /^[0-9A-Fa-f][0-9A-Fa-f]$/) continue; b=strtonum("0x"$i); if(b==0){nul++; if(nul>6)exit; next} nul=0; if(b==10||b==13){printf "\n";continue} if(b>=32&&b<127)printf "%c",b } }' /tmp/rdc.out
}

# flash-jlink.sh runs in a process group of its own, so a Ctrl-C reaches neither it nor
# J-Link: J-Link must not be cut in the middle of a write (alp-sdk#3331). When this
# script is stopped, or at the time limit, only flash-jlink.sh gets a TERM. It waits for
# J-Link, then does its last step and says if the other M55 may be halted. Its output
# goes to a file, so that a closed output of this script does not stop it either.
LIMIT="${FLOWD_BATCH_LIMIT:-300}"
case "$LIMIT" in
"" | *[!0-9]* | 0*)
  echo "!! FLOWD_BATCH_LIMIT=$LIMIT is not a whole number of seconds above 0. Nothing was written." >&2
  exit 1
  ;;
esac
CHILD=""
TIMER=""
FLOG="$(mktemp "${TMPDIR:-/tmp}/flowd-batch-app.XXXXXX")"
KEEP_LOG=0

_stop_timer() {
  [ -n "$TIMER" ] || return 0
  # KILL: bash can lose a TERM that comes right after the start of a subshell, and the
  # `wait` below would then never end. The timer has nothing to clean up.
  kill -KILL -- "-$TIMER" 2>/dev/null || true
  wait "$TIMER" 2>/dev/null || true
  TIMER=""
}

# Sets frc; 124 at the time limit.
_flash_one() {
  rm -f "$FLOG.limit"
  set -m # a process group for each background job
  bash "$HERE/flash-jlink.sh" "${ATOC_UNQUERYABLE[@]}" "$BD" "$SIZE" </dev/null >"$FLOG" 2>&1 &
  CHILD=$!
  (
    over=$((SECONDS + LIMIT)) asked=0
    while kill -0 "$$" 2>/dev/null && kill -0 "$CHILD" 2>/dev/null; do
      if [ "$SECONDS" -lt "$over" ]; then
        sleep "$((over - SECONDS))" || :
        continue
      fi
      # Not if this batch has ended (`kill -9`) or the number now belongs to another program.
      # One look without the right answer must not switch the limit off: on a busy machine
      # the child can still be a copy of this script, so look again every second. `-ww`:
      # with COLUMNS set, `ps` cuts a long path before the name of the script.
      if [ "$(ps -p "$CHILD" -o ppid= 2>/dev/null | tr -d ' ')" = "$$" ] &&
        ps -ww -p "$CHILD" -o args= 2>/dev/null | grep -qF flash-jlink.sh; then
        : >"$FLOG.limit"
        echo "!! $a: $LIMIT s are over. flash-jlink.sh ends when J-Link has ended; J-Link itself is not" >&2
        echo "   stopped, because it may be writing. Do not unplug the probe, do not reset the board." >&2
        kill -TERM "$CHILD"
        exit 0
      fi
      asked=$((asked + 1))
      [ "$asked" -ne 10 ] ||
        echo "!! $a: $LIMIT s are over, but \`ps\` does not show flash-jlink.sh, so it is not stopped." >&2
      sleep 1 || :
    done
  ) </dev/null &
  TIMER=$!
  set +m
  frc=0
  wait "$CHILD" 2>/dev/null || frc=$?
  CHILD=""
  _stop_timer
  # Not after a good end: it can come between the last look and the TERM.
  [ "$frc" -eq 0 ] || [ ! -e "$FLOG.limit" ] || frc=124
  rm -f "$FLOG.limit"
}

# The output of this script may be closed: then every `echo` fails, and that must not end
# it before flash-jlink.sh has ended.
_batch_stopped() {
  trap '' INT TERM HUP PIPE
  set +e
  if [ -n "$CHILD" ]; then
    kill -TERM "$CHILD" 2>/dev/null
    echo "!! BATCH STOPPED while it flashed $a. Waiting for J-Link, which may be writing, and for the" >&2
    echo "   last step of flash-jlink.sh. Do not unplug the probe, do not reset the board." >&2
    wait "$CHILD" 2>/dev/null
    _stop_timer
    tail -20 "$FLOG" >&2
    echo "   What was written is not known. Full output: $FLOG" >&2
  fi
  trap - "$1"
  kill -"$1" "$$"
  exit 1 # not reached; bash 3.2 (macOS) takes the signal only before a next command
}
for s in INT TERM HUP PIPE; do
  # shellcheck disable=SC2064 # the name of this signal, now
  trap "_batch_stopped $s" "$s"
done

SUM="${TMPDIR:-/tmp}/flowd-batch-summary.txt"; : > "$SUM"
for a in "${APPS[@]}"; do
  BD="$BENCH_ROOT/build/$a"
  echo "##################################################"
  echo "########## $a"
  echo "##################################################"
  if [ ! -f "$BD/zephyr/zephyr.bin" ]; then echo "SKIP: no zephyr.bin"; echo "$a : SKIP (no build)" >>"$SUM"; continue; fi
  # Flow D flash. Its exit status goes into `frc`, never into `set -e`: a bare call
  # would abort this whole strictly-serial batch at the first bad flash, before the
  # diagnostic below and the BATCH SUMMARY.
  #
  # 300 s, not 120: holding the other core (alp-sdk#3331) adds four J-Link sessions,
  # and up to four more if its port does not answer clearly.
  _flash_one
  [ "$frc" -eq 0 ] || KEEP_LOG=1
  flog=$(cat "$FLOG")
  echo "$flog" | grep -iE "package:|Connecting to J-Link|Verify|FAILED|Could not connect|Programming flash|PASS 0x|FAIL 0x|RACE DETECTED|DRY RUN" | head -6
  # The grep|head -6 above is a summary, and on a failure it is the WRONG six
  # lines: flash-jlink.sh displays up to 30 transcript lines of its own before
  # it ever reaches the proof gate, so the gate's terminal diagnostic
  # ("!! READ-BACK PROOF FAILED ...") is past the head cut and the operator
  # sees a bare FLASH-UNVERIFIED label with none of the evidence. Dump the
  # tail of the captured log whenever the child failed, before the summary
  # line below.
  if [ "$frc" -ne 0 ]; then
    echo "----- flash-jlink.sh tail (exit $frc) -----"
    printf '%s\n' "$flog" | tail -20
    echo "-------------------------------------------"
  fi
  case "$frc" in
  0) ;; # fall through to the post-flash console read below
  3)
    echo ">> $a : FLASH-UNVERIFIED"; echo "$a : FLASH-UNVERIFIED" >>"$SUM"
    echo "!! ABORTING BATCH: keep the board switched on, do not reset it, and flash $a again."
    break
    ;;
  2)
    # Also when nothing was written: the next app would not connect either.
    echo ">> $a : FLASH-FAILED (probe/target connect)"; echo "$a : FLASH-FAILED" >>"$SUM"
    echo "!! ABORTING BATCH: the tail above says if something was written. Do what it says first."
    break
    ;;
  4) # before the write
    echo ">> $a : FLASH-ABORTED (wrong probe / DPIDR mismatch)"; echo "$a : FLASH-ABORTED (wrong probe)" >>"$SUM"; continue
    ;;
  7) # after a good write
    echo ">> $a : FLASH-OK-READBACK-FAILED (flash+verify succeeded, post-boot console read did not)"
    echo "$a : FLASH-OK-READBACK-FAILED" >>"$SUM"; continue
    ;;
  9) # before the write
    echo ">> $a : FLASH-ABORTED (ATOC package or sector-pad prepare step failed -- alp-sdk#2233; nothing written)"
    echo "$a : FLASH-ABORTED (sector-pad prepare failed)" >>"$SUM"; continue
    ;;
  14)
    # The next app goes to the same board, and its write would meet the same
    # core or a half-written MRAM (alp-sdk#3293). Break, like exit 8 and 10.
    echo ">> $a : FLASH-WATCHDOG-NOT-OFF (halt or watchdog of the old program, or the halt of the other core, not proven, or a reset during the write -- alp-sdk#3293, #3331; see the tail above)"
    echo "$a : FLASH-WATCHDOG-NOT-OFF (see the log)" >>"$SUM"
    echo "!! ABORTING BATCH: no further write to this board. Do what the message above says first."
    break
    ;;
  10)
    # FLOWD_DRY_RUN is a run-level setting (like exit 8's guard refusal
    # below), not a per-app one -- if it's set, every remaining app would
    # print the same "nothing written" result identically. Break, same
    # reasoning as exit 8.
    # alp-sdk#2233 review round 3, finding 4: "no probe opened" was false --
    # each child's own DPIDR preflight already opened one (read-only) before
    # its dry-run exit; only the write session is skipped.
    echo ">> $a : FLASH-DRY-RUN (FLOWD_DRY_RUN is set -- nothing written, no write session run)"
    echo "$a : FLASH-DRY-RUN (nothing written)" >>"$SUM"
    echo "!! ABORTING BATCH: FLOWD_DRY_RUN is set for this run -- unset it to actually flash."
    break
    ;;
  11)
    echo ">> $a : FLASH-RACE-DETECTED (aborted, but the board HAS already been written, maybe not"
    echo "   completely; the tail above says if it was booted -- restore from the paths"
    echo "   flash-jlink.sh printed before trusting it)"
    echo "$a : FLASH-RACE-DETECTED (restore before trusting)" >>"$SUM"
    echo "!! ABORTING BATCH: no further write to this board."
    break
    ;;
  8)
    # bench_flowd_atoc_guard's refusal: no SE_UART and no --atoc-unqueryable
    # (bench-env.sh). Like exit 10 above (alp-sdk#2233 review round 3,
    # finding 10 -- an earlier version of this comment said "unlike every
    # other arm here", which stopped being true the moment exit 10 also
    # started breaking the batch), this is a BATCH-level configuration
    # refusal, not a per-app failure -- it is decided before any probe or
    # target access, so it cannot differ between apps and every remaining
    # entry would abort identically. Breaking out says so once
    # instead of printing the same guard text N times and handing back a
    # summary that is 100% FLASH-REFUSED with no board ever written
    # (alp-sdk#2189). The already-processed entries keep their real verdicts
    # in $SUM, and the BATCH SUMMARY below still prints.
    echo ">> $a : FLASH-REFUSED (no resident-ATOC check available)"
    echo "$a : FLASH-REFUSED (no resident-ATOC check)" >>"$SUM"
    echo "!! ABORTING BATCH: flash-jlink.sh refuses to write without a resident-ATOC check."
    echo "   This is a run-level setting, so every remaining app would refuse identically."
    echo "   Either export SE_UART for a slot that has one wired, or re-run this script"
    echo "   with --atoc-unqueryable to acknowledge this slot has no SE-UART."
    break
    ;;
  124)
    # flash-jlink.sh was ended at the time limit (alp-sdk#3331).
    echo ">> $a : FLASH-TIMEOUT (what was written is not known; see the tail above)"
    echo "$a : FLASH-TIMEOUT (see the log)" >>"$SUM"
    echo "!! ABORTING BATCH: keep the board switched on, do not reset it, and flash $a again."
    break
    ;;
  15)
    echo ">> $a : FLASH-STATE-UNKNOWN (the write session was good, but the read-back did not connect, or the"
    echo "   other M55 is not proven to have started again; see the tail above)"
    echo "$a : FLASH-STATE-UNKNOWN (see the log)" >>"$SUM"
    echo "!! ABORTING BATCH: do what the message above says first."
    break
    ;;
  12[89] | 1[3-9][0-9] | 2[0-9][0-9])
    # flash-jlink.sh was ended by a signal, maybe in the middle of the write.
    echo ">> $a : FLASH-STOPPED (exit $frc; what was written is not known; see the tail above)"
    echo "$a : FLASH-STOPPED (see the log)" >>"$SUM"
    echo "!! ABORTING BATCH: keep the board switched on, do not reset it, and flash $a again."
    break
    ;;
  *)
    # Only codes that are known to come from before the write may go on: 4 and 9.
    echo ">> $a : FLASH-ERROR (exit $frc) -- see log above"; echo "$a : FLASH-ERROR (exit $frc)" >>"$SUM"
    echo "!! ABORTING BATCH: it is not known if $a was written. Keep the board switched on and do not"
    echo "   reset it until you know."
    break
    ;;
  esac
  # let slow apps finish (ethernet DHCP ~17s, NPU inference, PDM capture)
  sleep 16
  echo "----- RAM console ($a) -----"
  # Same mute-abort shape as the flash capture above, for the same reason:
  # read_console ends in `bench_jlink_assert_connected ... || exit 7`, and a
  # bare `con=$(read_console ...)` assignment takes that status, so under
  # errexit (line 18) a probe that never opened would abort the whole
  # strictly-serial batch here -- after the flash already succeeded, and
  # before the BATCH SUMMARY `cat "$SUM"` at the bottom ever ran. Capture the
  # status instead and log the app as CONSOLE-READ-FAILED.
  crc=0
  con=$(read_console "$BD") || crc=$?
  echo "$con"
  if [ "$crc" -ne 0 ]; then
    echo ">> $a : CONSOLE-READ-FAILED (exit $crc)"
    echo "$a : CONSOLE-READ-FAILED (exit $crc)" >>"$SUM"
    echo
    continue
  fi
  res=$(echo "$con" | grep -iE "RESULT" | tail -1)
  [ -z "$res" ] && res="(no RESULT line — see console above)"
  echo "$a : $res" >>"$SUM"
  echo
done
echo "##################################################"
echo "########## BATCH SUMMARY"
echo "##################################################"
cat "$SUM"
[ "$KEEP_LOG" -eq 1 ] || rm -f "$FLOG"
