#!/usr/bin/env bash
# scripts/bench/aen/flash-update-log-dual.sh [--package-only] [--replace-atoc] <hp-build-dir> <he-build-dir>
#
# Cross-platform scope: Linux-side bench helper (sources bench-env.sh;
# drives the Alif SETOOLS + JLinkExe over the labgrid-held AEN bench).
# Runs under WSL2 on Windows. See docs/aen-bench-bringup.md.
#
# Build the dual-entry ATOC package for examples/connectivity/firmware-update-log
# on an E1M-AEN module (Alif E8):
#   - HP owner:  M55_HP, loadAddress 0x50000000, flags ["load", "boot"]
#   - HE client: M55_HE, loadAddress 0x58000000, flags ["load"]
#
# Every package must carry the DEVICE (FC8 firewall) config: a package without a
# DEVICE entry de-provisions the firewall on SES v1.110. Set
# ALP_AEN_DEVICE_CONFIG_JSON to the config (a path, or a name under the SETOOLS
# build/config dir); the example ships fc8-dual-device-config.json. Every OTHER resident app entry NOT named HP-OWNER/
# HE-CLIENT is a different matter: the `loadbin` below writes the SAME signed
# ATOC structure `app-write-mram -p` would (docs/debugging-aen.md), which
# REPLACES rather than merges, so a foreign app entry (e.g. an A32 Linux boot
# chain) is silently delisted unless --replace-atoc is passed (alp-sdk#2025 --
# see the GUARD before the write, below). The package is written to MRAM only
# when ALP_CONFIRM_DESTRUCTIVE_FLASH=yes is present. Use --package-only to
# validate the SETOOLS package without touching the board.
#
# WATCHDOG (alp-sdk#3293): a read-only session proves that the core that
# $JLINK_DEVICE_FLASH names (the M55-HE by default) halts; then the write session
# halts it and switches its watchdog off before the write. Exit 14 if one of these
# is not proven, or if the core was reset during the write.
#
# THE OTHER M55 (alp-sdk#3331): the script holds the M55-HP for the write, because its
# program could restart the chip, and stops before the write (exit 14) if that is not
# proven. After a good write it runs again if the reset is proven to have come to it;
# else, also if its port gives no answer, the script says so, reads nothing more and
# ends with exit 15. After a failed or unknown write it stays
# halted: run the same command again, without a reset. A port that gives no answer is
# only a warning. See "The other M55 core" in bench-env.sh.
# While a write by another script is not proven good, this script stops after its own good
# write and before its reset (exit 15). So it does not start the new program: do what it
# says, then run it again.
# Tried in one real flash write only, with flash-jlink.sh, not with this script
# (alp-sdk#3331).
#
# NOT covered: the A32 keeps running, and Linux on it can still restart the chip
# during the write. If the halt of the M55-HE works in the first session and fails
# only in the second, J-Link V9.74 writes although the old program runs (V10.16
# stops); the script reports that afterwards with exit 14. When the write
# session ends, the old program runs on (watchdog off) until the boot step.
set -e

HERE="$(cd "$(dirname "${BASH_SOURCE[0]:-$0}")" && pwd)"
# shellcheck source=scripts/bench/aen/bench-env.sh
source "$HERE/bench-env.sh"

PACKAGE_ONLY=0
REPLACE_ATOC=0
while [ $# -gt 0 ]; do
	case "$1" in
	--package-only) PACKAGE_ONLY=1; shift ;;
	--replace-atoc) REPLACE_ATOC=1; shift ;;
	--) shift; break ;;
	-*) echo "unknown flag: $1" >&2; exit 2 ;;
	*) break ;;
	esac
done

if [ "$#" -ne 2 ]; then
	echo "usage: $0 [--package-only] [--replace-atoc] <hp-build-dir> <he-build-dir>" >&2
	exit 2
fi

HP_BD="$(cd "$1" && pwd)"
HE_BD="$(cd "$2" && pwd)"
HP_BIN="$HP_BD/zephyr/zephyr.bin"
HE_BIN="$HE_BD/zephyr/zephyr.bin"

[ -f "$HP_BIN" ] || { echo "missing HP zephyr.bin: $HP_BIN" >&2; exit 2; }
[ -f "$HE_BIN" ] || { echo "missing HE zephyr.bin: $HE_BIN" >&2; exit 2; }

bench_require_setools || exit $?
SET="$SETOOLS_DIR"
# Routed through bench_jlink_run (bench-env.sh, alp-sdk#2064): masks every
# OTHER probe out of a private namespace so -SelectEmuBySN resolves
# unambiguously to the ONE probe LG_PLACE actually owns.
JLINK_ARGS=(bench_jlink_run)

# 0. SAFETY GATE -- confirm we are talking to the AEN E8, not some other probe
# on the bench, BEFORE any MRAM write. This script writes MRAM directly over
# JLinkExe (the `loadbin $PKG $ATOC_ADDR` below) and was the ONLY such writer
# with no DPIDR gate, unlike flash-jlink.sh / flash-jlink-hp.sh /
# flash-jlink-mramxip.sh which have carried one (alp-sdk#1318). JLINK_SN
# narrows probe choice but does not itself prove which board answered, and on
# alplab-gw the AEN E8 and the V2N-M1 GD32 share a cloned OEM serial. Hard
# ABORT, not a warning -- read-only connect first, no writes until confirmed.
#
# AEN_DPIDR/GD32_DPIDR come from bench-env.sh, which is the single source for
# both IDs -- do not re-declare them here.
cat > "${TMPDIR:-/tmp}/firmware-update-log-dual-preflight.jlink" <<EOF
si SWD
speed $JLINK_SPEED
device $JLINK_DEVICE_READ
$(bench_write_core_pin_lines)
connect
exit
EOF
"${JLINK_ARGS[@]}" -nogui 1 -CommanderScript "${TMPDIR:-/tmp}/firmware-update-log-dual-preflight.jlink" \
  > "${TMPDIR:-/tmp}/firmware-update-log-dual-preflight.out" 2>&1 || true
bench_jlink_assert_aen_dpidr "${TMPDIR:-/tmp}/firmware-update-log-dual-preflight.out" "MRAM write preflight" || exit 4
echo ">>> DPIDR gate OK: probe confirmed AEN E8 (0x$AEN_DPIDR)" >&2

check_itcm_vector() {
	local role="$1"
	local bin="$2"
	local rv

	rv=$(xxd -e -l 8 "$bin" | awk '{print $3}')
	echo ">>> $role reset vector: 0x$rv" >&2
	case "$rv" in
		000*) : ;;
		800*) echo "!! $role is MRAM-linked, not ITCM-loadable for the dual ATOC" >&2; exit 3 ;;
		*) echo "!! $role reset vector is unexpected for an ITCM-loaded AEN image" >&2; exit 3 ;;
	esac
}

check_itcm_vector "HP" "$HP_BIN"
check_itcm_vector "HE" "$HE_BIN"

HP_IMG=firmware-update-log-hp.bin
HE_IMG=firmware-update-log-he.bin
cp -f "$HP_BIN" "$SET/build/images/$HP_IMG"
cp -f "$HE_BIN" "$SET/build/images/$HE_IMG"

DEVICE_BIN=$(bench_stage_device_config "$SET") || { echo "could not stage DEVICE config" >&2; exit 1; }
{
	echo "{"
	if [ -n "$DEVICE_BIN" ]; then
		printf '    "DEVICE":   { "disabled": false, "binary": "%s", "version": "0.5.00", "signed": true },\n' \
			"$DEVICE_BIN"
		echo ">>> including DEVICE config in update-log dual ATOC: $DEVICE_BIN" >&2
	else
		echo "!! WARNING: no DEVICE entry. The package REPLACES the ATOC, so on SES v1.110 this" >&2
		echo "   de-provisions the FC8 firewall (the app-immutable guarantee is gone) while HE" >&2
		echo "   may still report HW_ENFORCED. Set ALP_AEN_DEVICE_CONFIG_JSON to the FC8 config." >&2
	fi
	cat <<JSON
    "HP-OWNER": { "disabled": false, "binary": "$HP_IMG", "version": "1.0.0", "signed": true,
                  "cpu_id": "M55_HP", "loadAddress": "0x50000000", "flags": ["load", "boot"] },
    "HE-CLIENT": { "disabled": false, "binary": "$HE_IMG", "version": "1.0.0", "signed": true,
                   "cpu_id": "M55_HE", "loadAddress": "0x58000000", "flags": ["load"] }
}
JSON
} > "$SET/build/config/firmware-update-log-dual.json"

cd "$SET"
echo ">>> AEN firmware-update-log dual-entry ATOC" >&2
./app-gen-toc -f build/config/firmware-update-log-dual.json >"${TMPDIR:-/tmp}/firmware-update-log-dual-gentoc.log" 2>&1 \
	|| { echo "gen-toc FAILED"; tail -20 "${TMPDIR:-/tmp}/firmware-update-log-dual-gentoc.log"; exit 1; }
bench_atoc_extent_guard build/app-package-map.txt || exit 1
bench_other_core_list build/config/firmware-update-log-dual.json

PKG="$SET/build/AppTocPackage.bin"
ATOC_ADDR=$(awk '/APP Package Start Address:/{print $NF}' build/app-package-map.txt | tail -1)
[ -z "$ATOC_ADDR" ] && { echo "could not parse APP Package Start Address" >&2; exit 1; }
echo "    package: $PKG ($(bench_file_size "$PKG") B) -> MRAM $ATOC_ADDR" >&2

if [ "$PACKAGE_ONLY" -eq 1 ]; then
	echo "package-only: not flashing MRAM" >&2
	exit 0
fi

if [ "${ALP_CONFIRM_DESTRUCTIVE_FLASH:-}" != "yes" ]; then
	echo "refusing destructive MRAM flash: set ALP_CONFIRM_DESTRUCTIVE_FLASH=yes for this run" >&2
	exit 4
fi

# GUARD (alp-sdk#2025) -- see bench_atoc_replace_guard in bench-env.sh.
# HP-OWNER and HE-CLIENT are what THIS run itself is about to (re)write, so
# they are the allowed set -- the guard fires only on a genuinely foreign
# resident entry (e.g. an A32 Linux boot chain), never on this script's own
# output. This helper has no other SE_UART dependency (its write goes over
# JLinkExe, not app-write-mram) -- the guard needs SE_UART only for its own
# read-only `maintenance -opt gettoc` query and reports "unverified" (abort
# unless --replace-atoc) if it is unset, same as any other missing input.
bench_atoc_replace_guard "$REPLACE_ATOC" flash-update-log-dual HP-OWNER HE-CLIENT || exit $?

# SECTOR-PAD (alp-sdk#2233): the built-in loader rewrites the WHOLE 16 KiB
# sector(s) $PKG touches and never reads their prior contents first -- see
# bench-env.sh's Flow D section header. Read those sectors' current MRAM
# content and overlay $PKG on them; the padded image is what gets loadbin'ed.
FLOWD_SCRATCH="$(mktemp -d "${TMPDIR:-/tmp}/flowd-update-log-dual-XXXXXX")" || exit 9
bench_flowd_prepare_write flash-update-log-dual "$FLOWD_SCRATCH" "$PKG:$ATOC_ADDR" || exit 9

# `verifybin` is deliberately GONE here (#2233): it only ever compared
# against J-Link's own in-process flash cache, never a fresh chip read -- see
# the bench_flowd_proof gate below, which runs BEFORE the boot script (#1526
# unchanged: a failed proof must still keep the board from booting an
# unverified image).
#
# Computed into a variable BEFORE the heredoc (#2233 review item 13c): a
# `$(...)` inline inside a heredoc discards the command's own exit status.
#
# 1 = `, noreset` (#3293): the reset of a plain `loadbin` would start the old
# program again, and with it the watchdog that was just switched off.
FLOWD_LOADBIN_LINES="$(bench_flowd_loadbin_lines "$FLOWD_MANIFEST" 1)" || {
	echo "!! bench_flowd_loadbin_lines failed for $FLOWD_MANIFEST -- refusing to write nothing." >&2
	exit 9
}
[ -n "$FLOWD_LOADBIN_LINES" ] || {
	echo "!! bench_flowd_loadbin_lines produced no loadbin line for $FLOWD_MANIFEST -- refusing." >&2
	exit 9
}
# RACE CHECK setup (#2233 review major 4) -- see bench-env.sh's "Pre-read ->
# write RACE detection" section.
FLOWD_PREWRITE_LINES="$(bench_flowd_prewrite_lines "$FLOWD_SECTORS_FILE" "$FLOWD_SCRATCH/prewrite")"
# The old program's watchdog off, and proven, before the write (#3293).
WDT_OFF_LINES="$(bench_wdt_off_lines)" || exit 9
WDT_GATE_LINES="$(bench_wdt_gate_lines "$FLOWD_SCRATCH")" || exit 9
WDT_WRITTEN_LINES="$(bench_wdt_written_lines restore)" || exit 9
FLOWD_WRITE_JLINK="${TMPDIR:-/tmp}/firmware-update-log-dual-write.jlink"
FLOWD_WRITE_OUT="${TMPDIR:-/tmp}/firmware-update-log-dual-write.out"
cat > "$FLOWD_WRITE_JLINK" <<EOF
si SWD
speed $JLINK_SPEED
device $JLINK_DEVICE_FLASH
connect
h
$WDT_OFF_LINES
$FLOWD_PREWRITE_LINES
$WDT_GATE_LINES
$FLOWD_LOADBIN_LINES
$WDT_WRITTEN_LINES
exit
EOF

# FLOWD_DRY_RUN (#2233 review blocker 1a): exit right here, having printed
# what the write session WOULD run, WITHOUT ever invoking JLinkExe on it --
# and, since the boot CommandFile is separate (#1526) and gated on this
# session's own outcome, without reaching the boot script either.
if [ -n "$FLOWD_DRY_RUN" ]; then
	# alp-sdk#2233 review round 3, finding 4: "no probe was opened" was false
	# -- the read-only DPIDR preflight above already opened one.
	echo "--- DRY RUN: nothing written, no write session was run (read-only probe access only, FLOWD_DRY_RUN) ---"
	bench_other_core_lines
	bench_wdt_halt_lines
	echo "--- write session, only if the session above proves the halt (#3293) ---"
	cat "$FLOWD_WRITE_JLINK"
	exit 10
fi

# Write the transcript FIRST, fully, then grep|head it for display (#1488
# finding 5) -- a `... | tee out | grep ... | head -N` pipeline lets `head`
# exit after N lines and SIGPIPE grep, which then closes tee's stdout pipe;
# tee can die from that SIGPIPE before JLinkExe's full transcript is written
# to disk, and the connect-failure check below depends on the FULL transcript.
#
# CAPTURE THE WRITE-SESSION STATUS (alp-sdk#2233 review round 3, finding 3) --
# see flash-jlink.sh's identical comment for why `write_rc=0; cmd ||
# write_rc=$?`, not a later `if ...; then ...; fi; rc=$?`.
#
# First a session that cannot write: J-Link V9.74 goes on to `loadbin` after a
# failed `h`, so the halt is proven before the write session starts (#3293).
bench_wdt_halt_check flash-update-log-dual "$FLOWD_SCRATCH" || exit $?
write_rc=0
"${JLINK_ARGS[@]}" -nogui 1 -ExitOnError 1 -CommanderScript "$FLOWD_WRITE_JLINK" \
	> "$FLOWD_WRITE_OUT" 2>&1 || write_rc=$?
if [ "$write_rc" -eq 13 ]; then
	bench_other_core_nothing_written
	echo "!! bench_jlink_run REFUSED the write session -- FLOWD_DRY_RUN backstop (rc=13)." >&2
	echo "   Refusing before any race check, proof, or boot." >&2
	exit 13
fi
grep -iE "could not connect|fail|error|Verify|O\\.K\\.|Reset|Writing|Programming" \
	"$FLOWD_WRITE_OUT" | head -40

if grep -qiE "Could not connect to the target device|Cannot connect to the probe/programmer" \
	"$FLOWD_WRITE_OUT"; then
	echo "!! $JLINK_DEVICE_FLASH profile failed to connect" >&2
	bench_other_core_nothing_written "$FLOWD_WRITE_OUT"
	exit 2
fi
bench_wdt_check flash-update-log-dual "$FLOWD_WRITE_JLINK" "$FLOWD_WRITE_OUT" || exit $?

# RUN THE PROOF BEFORE THE RACE CHECK, PRINT BOTH (alp-sdk#2233 review round
# 3, finding 7): an earlier version ran the race check FIRST and exited 11
# before the proof ever ran, hiding whether the write even landed. Both now
# always run and both verdicts are always printed; a detected race still
# wins the final exit code (11) even when the proof passed. Neither the
# race check nor a failed proof runs the boot script below -- #1526's
# "board was NOT reset or booted" guarantee holds for both, not just proof.
#
# This gate is LOAD-BEARING (#1526).  The CommanderScript above carries only
# `loadbin`; `RSetType 2` / `r` / `g` moved to a SECOND script that runs
# further down, and only if BOTH checks below pass.  So a failed proof OR a
# detected race now stops the board being reset into an image that did not
# verify (or whose neighbours may be suspect) -- and because the HP-OWNER
# entry carries `"flags": ["load", "boot"]`, not booting is what keeps the
# HP owner (and the HE client it releases) from running and appending to
# the update log.
#
# The MRAM write itself has of course already happened -- that is what
# `loadbin` is.  What is prevented is acting on it.
#
# GATE ON THE READ-BACK PROOF (#2233, replacing the old #1488 verifybin gate)
# -- a FRESH read-only J-Link session savebin's every padded range back and
# cmp's it byte-for-byte against the padded image, proving both that $PKG
# landed AND that its sector neighbours survived THIS write -- NOT a
# persistence proof across a power cycle.
proof_failed=0
if ! bench_flowd_proof flash-update-log-dual "$FLOWD_MANIFEST" "$FLOWD_SCRATCH/postread"; then
	bench_flowd_proof_failed "the padded image for $PKG @ $ATOC_ADDR" >&2
	echo "   The board was NOT reset or booted (#1526): the reset/boot CommanderScript" >&2
	echo "   runs only past this gate, so neither the HP owner nor the HE client ran, and" >&2
	echo "   alp_ulog_partition is intact." >&2
	[ "$AEN_PROOF_EXIT" != 3 ] ||
		echo "   MRAM now holds an image that failed proof -- reflash before booting this board." >&2
	proof_failed=1
fi
if [ "$proof_failed" -eq 0 ]; then
	echo "verify: read-back proof OK ($PKG @ $ATOC_ADDR, sector-padded; not a cold-cycle persistence proof)" >&2
fi

# Never boot after a session that ended at a failed `loadbin` (#3293).
bench_wdt_session_whole flash-update-log-dual || proof_failed=1

# RACE CHECK (#2233 review major 4).
race_failed=0
if ! bench_flowd_check_race flash-update-log-dual "$FLOWD_SECTORS_FILE" "$FLOWD_SCRATCH/sectors" "$FLOWD_SCRATCH/prewrite" "$FLOWD_WRITE_OUT"; then
	echo "!! RACE DETECTED -- restore from $FLOWD_SCRATCH/sectors and $FLOWD_SCRATCH/prewrite" >&2
	echo "   before trusting this board. The write HAS already happened (the boot has not --" >&2
	echo "   #1526 still gates that on both checks above)." >&2
	race_failed=1
fi

if [ "$race_failed" -eq 1 ]; then
	exit 11
fi
if [ "$proof_failed" -eq 1 ]; then
	exit "$AEN_PROOF_EXIT" # 15: nothing could be read back
fi
bench_other_core_good || exit $?

# ONLY NOW reset into the image (#1526).  Separate CommanderScript so the boot
# is genuinely downstream of the verify result -- inside one script JLinkExe
# runs everything before the shell can read anything, which is what made the
# old gate advisory.
cat > "${TMPDIR:-/tmp}/firmware-update-log-dual-boot.jlink" <<EOF
si SWD
speed $JLINK_SPEED
device $JLINK_DEVICE_FLASH
connect
RSetType 2
r
g
exit
EOF
"${JLINK_ARGS[@]}" -nogui 1 -CommanderScript "${TMPDIR:-/tmp}/firmware-update-log-dual-boot.jlink" 	> "${TMPDIR:-/tmp}/firmware-update-log-dual-boot.out" 2>&1 || true
if grep -qiE "Could not connect to the target device|Cannot connect to the probe/programmer" 	"${TMPDIR:-/tmp}/firmware-update-log-dual-boot.out"; then
	echo "!! reset/boot script failed to connect -- image is verified in MRAM but the" >&2
	echo "   board was not booted; alp_ulog_partition is untouched." >&2
	exit 2
fi
# Before the generic device reads the beacons.
bench_other_core_good booted "${TMPDIR:-/tmp}/firmware-update-log-dual-boot.out" || exit $?

echo "flash complete; capture labgrid console for HP owner + HE client output" >&2
sleep 3
READBACK_ARGS=()
if grep -q '^CONFIG_ALP_SDK_UPDATE_LOG_AEN_M55_FIREWALL_PROVEN=y' "$HE_BD/zephyr/.config" \
	2>/dev/null; then
	READBACK_ARGS=(--expect-hw)
fi
"$HERE/read-update-log-proof.sh" "${READBACK_ARGS[@]}"
