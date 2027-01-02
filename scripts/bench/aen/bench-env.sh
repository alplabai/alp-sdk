# shellcheck shell=bash
# scripts/bench/aen/bench-env.sh
#
# Cross-platform scope: this env layer + the AEN bench helpers that
# source it are Linux-side bench tooling (J-Link CommanderScript +
# the Alif SETOOLS, both Linux binaries on this bench). Windows users
# run them via WSL2; macOS users have the J-Link tools but the Alif
# SETOOLS are Linux-only. There is no native PowerShell equivalent —
# the bench is physically Linux-attached. See docs/aen-bench-bringup.md.
#
# SHARED, SANITIZED env for the AEN803 (Alif Ensemble E8, M55-HE) bench
# flash/RAM-run helpers. SOURCE this (don't execute it):
#
#     source "$(dirname "$0")/bench-env.sh"
#
# Every host-specific value (workspace root, serial device, SETOOLS
# install, J-Link probe) is resolved here from the environment, with
# sensible repo-relative defaults where one exists. Override any of
# them by exporting the variable before invoking a helper, e.g.:
#
#     SE_UART=<your-serial-device> ./flash-run.sh "$BENCH_ROOT/build/aen-gpio-bench"
#
# NOTHING host-specific is hard-coded into the committed scripts — the
# originals lived outside the repo with absolute /home paths; this
# layer is the single place those values come from.
#
# EXCEPTION: AEN_DPIDR (below, "DP-ID safety gate") is a silicon-fixed,
# bench-verified identity constant for the wrong-board MRAM-write interlock,
# not host-specific config -- it is deliberately NOT environment-overridable,
# unlike everything else in this file. GD32_DPIDR and V2N_CM33_DPIDR sit in
# the same gate but keep the normal override (alp-sdk#1716 scoped the
# closure to AEN_DPIDR only; GD32_DPIDR is also not bench-verified, see the
# gate's own comment).

# --------------------------------------------------------------------
# Workspace + Zephyr
# --------------------------------------------------------------------

# BENCH_ROOT — where build outputs live. Derived from this file's own
# location (scripts/bench/aen/.. -> repo root); override to keep build dirs
# outside the tree.
#
# Deliberately does NOT shell out to `git rev-parse --show-toplevel`, which is
# what this used to do. In a worktree-isolated session the harness does not
# merely make that call FAIL -- it KILLS it, so the `2>/dev/null` and the
# empty-string fallback below never got a chance to run: sourcing this file
# aborted the caller with rc=128 and NO OUTPUT AT ALL.
#
# That is the exact silent-failure mode openocd-ram-run.sh's own SAFETY GATE
# comment exists to prevent, and it cost a bench cold-cycle on 2026-09-11
# before an operator worked it out and exported BENCH_ROOT by hand.
#
# The path derivation was already here as the fallback and is strictly better
# for this purpose: this file lives at a fixed depth inside the repo, so it is
# deterministic, needs no subprocess, and works in a worktree, a plain
# checkout, and an extracted archive alike.
if [ -z "${BENCH_ROOT:-}" ]; then
	_self="${BASH_SOURCE[0]:-$0}"
	BENCH_ROOT="$(cd "$(dirname "$_self")/../../.." && pwd)"
fi
export BENCH_ROOT

# ALP_SDK_DIR — the alp-sdk checkout. Same as BENCH_ROOT when you build
# in-tree; kept separate so a future split (build dir != sdk dir) is a
# one-line override.
export ALP_SDK_DIR="${ALP_SDK_DIR:-$BENCH_ROOT}"

# ZEPHYR_BASE — the pinned Zephyr 4.4.0 checkout. west usually exports
# this; resolve it via `west topdir` if unset. Left empty (caller's
# environment is authoritative) when neither is available.
if [ -z "${ZEPHYR_BASE:-}" ]; then
	_topdir="$(west topdir 2>/dev/null || true)"
	[ -n "$_topdir" ] && [ -d "$_topdir/zephyr" ] && ZEPHYR_BASE="$_topdir/zephyr"
fi
export ZEPHYR_BASE

# ZEPHYR_SDK_INSTALL_DIR — root of the Zephyr SDK (the GNU Arm
# arm-zephyr-eabi toolchain lives under
# $ZEPHYR_SDK_INSTALL_DIR/arm-zephyr-eabi/bin). No default — the SDK
# install path is host-specific; export it before sourcing, or let the
# helper fall back to a PATH-resolved arm-zephyr-eabi-* (see
# bench_tool_prefix below).
export ZEPHYR_SDK_INSTALL_DIR="${ZEPHYR_SDK_INSTALL_DIR:-}"

# HAL_ALIF_DIR — the hal_alif Zephyr module, passed to the build as an
# EXTRA_ZEPHYR_MODULE. Resolve it from the west manifest; this is the
# robust, host-agnostic way (the module path is wherever west placed
# it). TBD fallback: if `west list` can't resolve it, the caller MUST
# export HAL_ALIF_DIR — we do NOT invent a path.
if [ -z "${HAL_ALIF_DIR:-}" ]; then
	HAL_ALIF_DIR="$(west list -f '{abspath}' hal_alif 2>/dev/null | head -1 || true)"
fi
export HAL_ALIF_DIR
# If still empty, helpers that need it print: "HAL_ALIF_DIR unresolved
# (TBD) — run inside the west workspace or export HAL_ALIF_DIR".

# --------------------------------------------------------------------
# Board target (the bench default: AEN803 / E8 / M55-HE, RTSS-HE)
# --------------------------------------------------------------------
# Every module on the Alp Lab AEN bench farm is an E1M-AEN803, so this is
# the default build.sh uses unconditionally. Its own preflight (alp-sdk#2094)
# checks overlay and .conf files SEPARATELY -- exit 2 -- scoped to AEN
# board-qualified alp_e1m_*_rtss_h[ep] names (plus same-board near-misses),
# never every board-qualified file; AEN_BOARD still overrides (see build.sh).
export AEN_BOARD="${AEN_BOARD:-alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he}"

# --------------------------------------------------------------------
# LG_PLACE resolution (alp-sdk#2032)
# --------------------------------------------------------------------
# The maintainer's hard rule: never touch a bench connection by hand --
# every connection goes through labgrid, addressed by PLACE NAME. A
# stale device-path table (SE_UART/console swapped, a J-Link USB path
# that named a DIFFERENT board) caused the 2026-09-07 incident. LG_PLACE
# is therefore the PRIMARY input below: set it and the SE-UART, console
# and SWD probe values are resolved live from labgrid, never guessed.
#
# NO default place -- if LG_PLACE is unset we do not fall back to
# guessing any particular board. The raw SE_UART variable stays
# available as an explicit, WARNED escape hatch for genuinely
# off-labgrid work (erase-storage.sh documents such a case); LG_PLACE
# wins whenever both are set.
#
# LG_COORDINATOR has NO default either, and deliberately so: a labgrid
# coordinator address is bench-specific infrastructure, not a portable
# SDK default -- baking in any one real address here would mean this
# file, shipped in a public repo, always resolves against ONE bench's
# coordinator regardless of who runs it. Export the coordinator you
# actually use before setting LG_PLACE; bench_labgrid_resolve() below
# refuses outright (rather than silently trying labgrid-client's own
# 127.0.0.1:20408 fallback, which would just hang or resolve nothing on
# every other host) when LG_PLACE is set but this is not.
export LG_COORDINATOR="${LG_COORDINATOR:-}"

# bench_labgrid_show <place> — echo `labgrid-client -p <place> show`.
# Strips a trailing CR from every line: a real interactive run (pty)
# emits CRLF line endings (measured 2026-09-07; labgrid-client itself
# prints no ANSI/SGR codes, so this is the actual "real output doesn't
# match a synthesised fixture" hazard here), and an untouched CR breaks
# any `$`-anchored match downstream the same way SETOOLS' CRLF does
# elsewhere in this file.
bench_labgrid_show() {
	LG_COORDINATOR="$LG_COORDINATOR" labgrid-client -p "$1" show 2>/dev/null | tr -d '\r'
}

# bench_labgrid_resource_field <show-output> <resource-name> <key>
# Parse ONE resource block the way board-farm/bin/jlink-run.sh:34-50
# already does: anchor on the block's OWN header line
# (^(Acquired|Matching) resource '<name>'), then scan only the
# indented continuation lines that follow it until the next
# unindented line. A naive whole-output regex is wrong here -- the
# `matches:` list near the top of `show` repeats the same resource
# names, and without block-scoping a search for e.g. the swd path can
# latch onto that list instead of the resource's own params dict.
# <key> may be a top-level params key (host, port) or nested inside
# 'extra' (path) -- both sit on their own pformat line, so a per-line
# regex finds either without needing to track dict nesting depth.
bench_labgrid_resource_field() {
	local show_output="$1" resource="$2" key="$3"
	printf '%s\n' "$show_output" | python3 -c "
import re, sys
name, key = sys.argv[1], sys.argv[2]
lines = sys.stdin.read().splitlines()
inblk = False
for ln in lines:
    if re.match(r\"^(Acquired|Matching) resource '\" + re.escape(name) + r\"'\", ln):
        inblk = True
        continue
    if inblk:
        if ln and not ln[0].isspace():
            break
        m = re.search(r\"'\" + re.escape(key) + r\"':\s*'([^']*)'\", ln)
        if not m:
            m = re.search(r\"'\" + re.escape(key) + r\"':\s*([^,}]+)\", ln)
        if m:
            print(m.group(1).strip())
            break
" "$resource" "$key"
}

# bench_labgrid_resolve <place> — resolve SE_UART, LG_CONSOLE_DEV,
# LG_CONSOLE_HOST, LG_CONSOLE_PORT and LG_SWD_PATH from a live
# `labgrid-client -p <place> show`, after confirming the reservation is
# actually held BY US (show's place-level `acquired:` equals
# "$(hostname)/$(whoami)", the same identity labgrid-client itself uses) --
# a lapsed reservation, or one held by a DIFFERENT operator, fails loudly
# here rather than silently resolving whatever labgrid last remembered or
# driving a board this invocation does not hold (alp-sdk#2064: a non-empty,
# non-"None" `acquired:` alone is NOT enough -- it must name us, not just
# name someone). Returns non-zero on ANY resolution failure that matters to
# EVERY caller -- an unheld/wrong-operator reservation, or a missing `swd`
# resource. `seuart` is resolved when present but is NOT required to
# succeed (see the comment at its own check below): not every AEN place has
# one, and plenty of callers never touch it. Callers must treat a non-zero
# return as fatal, not fall back to a guess; callers that specifically need
# SE_UART must check it themselves once this returns (see flash-run.sh,
# bench_atoc_replace_guard).
bench_labgrid_resolve() {
	local place="$1" out acquired me se_path console_dev console_host console_port swd_path

	if ! command -v labgrid-client >/dev/null 2>&1; then
		echo "bench-env: LG_PLACE=$place set but 'labgrid-client' is not on PATH" >&2
		return 1
	fi
	if [ -z "${LG_COORDINATOR:-}" ]; then
		echo "bench-env: LG_PLACE=$place set but LG_COORDINATOR is unset -- there is no" >&2
		echo "           default coordinator. Export the address of the labgrid" >&2
		echo "           coordinator you actually use, e.g.:" >&2
		echo "               export LG_COORDINATOR=<host>:<port>" >&2
		return 1
	fi

	out="$(bench_labgrid_show "$place")"
	if [ -z "$out" ]; then
		echo "bench-env: 'labgrid-client -p $place show' returned nothing -- is" >&2
		echo "           LG_COORDINATOR ($LG_COORDINATOR) reachable and does the place exist?" >&2
		return 1
	fi

	acquired=$(printf '%s\n' "$out" | awk -F': ' '/^  acquired:/{print $2; exit}')
	if [ -z "$acquired" ] || [ "$acquired" = "None" ]; then
		echo "bench-env: LG_PLACE=$place is NOT acquired (reservation lapsed or never taken)." >&2
		echo "           Acquire it first: labgrid-client -p $place acquire" >&2
		return 1
	fi

	# WHO holds it, not just whether anyone does (alp-sdk#2064). labgrid
	# itself records a reservation as "<hostname>/<username>" (see
	# board-farm/bin/jlink-run.sh's identical `ME="$(hostname)/$(whoami)"`) --
	# match that exactly. A place held by another operator resolving
	# cleanly here would let this invocation drive THEIR board; that is
	# verbatim the failure #2064 exists to prevent.
	me="$(hostname)/$(whoami)"
	if [ "$acquired" != "$me" ]; then
		echo "bench-env: LG_PLACE=$place is held by '$acquired', not you ('$me') --" >&2
		echo "           refusing to drive a board someone else's reservation covers." >&2
		echo "           Acquire it yourself first: labgrid-client -p $place acquire" >&2
		return 1
	fi

	se_path=$(bench_labgrid_resource_field "$out" seuart path)
	console_dev=$(bench_labgrid_resource_field "$out" console path)
	console_host=$(bench_labgrid_resource_field "$out" console host)
	console_port=$(bench_labgrid_resource_field "$out" console port)
	[ "$console_port" = "None" ] && console_port=""
	swd_path=$(bench_labgrid_resource_field "$out" swd path)

	if [ -z "$swd_path" ]; then
		echo "bench-env: LG_PLACE=$place ($acquired) exports no 'swd' resource path" >&2
		return 1
	fi

	# seuart is OPTIONAL here, unlike swd above (alp-sdk#2064 bench
	# verification, on two AEN EVK bench units): not every AEN place has a physical
	# SE-UART -- those two export only 'console' and 'swd', no 'seuart' at
	# all -- and a J-Link-only flow (Flow C/D: ram-run.sh, reread.sh,
	# flash-jlink*.sh, ...) never touches SE_UART, so failing resolution
	# entirely over a resource that flow doesn't need made #2064's fix
	# unreachable on exactly the two boards where wrong-board risk is
	# highest (all three AEN places share DPIDR 0x4C013477 and OEM serial
	# 000603000869). Resolving SE_UART empty when the resource genuinely
	# doesn't exist is not a guess -- it accurately reports "this place has
	# none" -- and every script that DOES need it already refuses loudly on
	# its own when SE_UART comes back empty: flash-run.sh's and
	# flash-run-dualcore.sh's own `[ -z "${SE_UART:-}" ]` gate ahead of
	# `app-write-mram`, and bench_atoc_replace_guard's own "SE_UART is
	# unset -- cannot query the resident ATOC" abort. This mirrors how
	# LG_CONSOLE_DEV/HOST/PORT above have never been hard-required either.
	SE_UART="$se_path"
	LG_CONSOLE_DEV="$console_dev"
	LG_CONSOLE_HOST="$console_host"
	LG_CONSOLE_PORT="$console_port"
	LG_SWD_PATH="$swd_path"
	return 0
}

# --------------------------------------------------------------------
# Serial + SETOOLS (Flow A — production MRAM flash over the SE-UART)
# --------------------------------------------------------------------

# SE_UART — the FT232R SE-UART device SETOOLS' app-write-mram talks to.
#
# LG_PLACE is the primary input (see "LG_PLACE resolution" above):
# set it and SE_UART is resolved live from labgrid's `seuart` resource,
# never guessed from a device-path table. LG_PLACE wins when both are
# set -- a raw SE_UART is then IGNORED, not merged.
#
# A raw SE_UART with NO LG_PLACE remains a supported escape hatch for
# genuinely off-labgrid work (erase-storage.sh documents such a case),
# but it is warned: serial enumeration is host-specific (Linux
# /dev/ttyUSB*, macOS /dev/cu.usbserial-*, Windows COMx), ttyUSBn
# numbering is enumeration-order-assigned and NOT stable across a
# reboot/replug, and this bench carries three AEN boards whose SE-UART
# and app-console paths have been measured swapped in a stale table --
# the exact mistake behind the 2026-09-07 incident.
# BENCH_ENV_NO_PROBE — set by a caller that never touches a probe or the
# SE-UART (build.sh: a pure `west build` wrapper) to skip the eager LG_PLACE
# resolve below entirely. Without this, sourcing bench-env.sh with LG_PLACE
# exported (e.g. an operator's own shell profile, set for OTHER helpers in
# the same session) aborts a compile-only invocation on a labgrid/reservation
# problem that has nothing to do with compiling. Every helper that DOES
# touch SE_UART or a J-Link probe leaves this unset, so the abort below still
# applies to them.
if [ -n "${LG_PLACE:-}" ] && [ -z "${BENCH_ENV_NO_PROBE:-}" ]; then
	if [ -n "${SE_UART:-}" ]; then
		echo "bench-env: LG_PLACE=$LG_PLACE is set; ignoring the raw SE_UART=$SE_UART" >&2
		echo "           you also exported -- LG_PLACE wins, resolving live instead." >&2
	fi
	if ! bench_labgrid_resolve "$LG_PLACE"; then
		echo "bench-env: labgrid resolution FAILED for LG_PLACE=$LG_PLACE -- refusing to" >&2
		echo "           fall back to a raw/guessed device path. Fix the reservation or" >&2
		echo "           coordinator reachability and re-source this file." >&2
		return 1 2>/dev/null || exit 1
	fi
	export SE_UART LG_CONSOLE_DEV LG_CONSOLE_HOST LG_CONSOLE_PORT LG_SWD_PATH
elif [ -n "${SE_UART:-}" ]; then
	echo "bench-env: WARNING -- SE_UART=$SE_UART is set WITHOUT LG_PLACE." >&2
	echo "           This is the off-labgrid ESCAPE HATCH, not the normal path: raw" >&2
	echo "           device paths go stale, /dev/ttyUSBn is enumeration-ordered (not" >&2
	echo "           stable across a reboot/replug), and this bench's three AEN boards" >&2
	echo "           have had their SE-UART/app-console paths measured SWAPPED in a" >&2
	echo "           stale table -- the exact mistake behind the 2026-09-07 incident." >&2
	echo "           Prefer: export LG_PLACE=<labgrid-place-name>" >&2
	export SE_UART
else
	export SE_UART="${SE_UART:-}"
fi

# SETOOLS_DIR — the Alif Security Toolkit "app-release-exec-linux"
# directory (contains app-gen-toc, app-write-mram, build/). NO default
# and ERROR-IF-UNSET when a Flow A/D helper actually needs it: SETOOLS
# is LICENSE-GATED and is NOT redistributed by alp-sdk (see README.md).
# Obtain it from Alif and export SETOOLS_DIR before running Flow A/D.
export SETOOLS_DIR="${SETOOLS_DIR:-}"

# --------------------------------------------------------------------
# J-Link (reads/RAM-run = generic device; Flow D MRAM flash = part dev)
# --------------------------------------------------------------------

# JLINK_DEVICE_FLASH — the Alif PART-NUMBER device profile. ONLY this
# profile unlocks J-Link's built-in Alif MRAM loader (Flow D). On J-Link
# DLLs older than V9.46 it will NOT connect to a live/running secure core
# (use _READ for that); on V9.46+ it also connects to a live core
# (bench-confirmed 2026-06-16, docs/aen-bench-bringup.md:14), but _READ
# stays the documented device for Flows B/C regardless of DLL version.
export JLINK_DEVICE_FLASH="${JLINK_DEVICE_FLASH:-AE822FA0E5597LS0_M55_HE}"

# JLINK_DEVICE_READ — the GENERIC Cortex-M55 device used for every
# read/attach/RAM-run (it attaches to the live core; on a pre-V9.46
# J-Link DLL the part profile cannot re-halt the running SE-booted app).
export JLINK_DEVICE_READ="${JLINK_DEVICE_READ:-Cortex-M55}"

# JLINK_SPEED — SWD clock in kHz.
export JLINK_SPEED="${JLINK_SPEED:-4000}"

# JLINK_SN / JLINK_SERIAL — RETIRED (alp-sdk#2064). No longer exported and
# no longer consumed anywhere in this directory: on THIS bench multiple
# J-Links answer the SAME cloned OEM serial 000603000869 (the exact count
# enumerated has drifted before and is not repeated here), so a bare serial
# selector could never disambiguate them. Every JLinkExe invocation here now
# goes through bench_jlink_run() below, which resolves the probe's USB
# topology from LG_SWD_PATH (set by bench_labgrid_resolve() when LG_PLACE is
# acquired) and masks every OTHER probe out of a private mount namespace
# before selecting by serial -- at that point the shared serial is
# unambiguous because only one probe is visible. bench_jlink_run refuses
# rather than guessing when LG_SWD_PATH is not resolved; there is no
# off-labgrid single-probe fallback. This bench also keeps the DPIDR safety
# gate below for every helper that touches a target -- that gate answers a
# DIFFERENT question (which chip answered: AEN E8 vs GD32 vs V2N CM33), not
# which of the three physically-identical AEN boards a shared-serial probe
# belongs to, which is what the masking in bench_jlink_run alone proves.

# --------------------------------------------------------------------
# DP-ID safety gate (every helper that touches a target)
# --------------------------------------------------------------------
# This bench has multiple J-Links (the exact count has drifted before, see
# bench_jlink_run's own header comment above -- not repeated here). The AEN
# E8 and the GD32 bridge share the same cloned OEM serial 000603000869,
# differing only by USB path; the V2N CM33 DAP answers a different serial:
#
#   AEN E8        000603000869          the AEN board
#   GD32 bridge   000603000869 (clone)  the other board
#   V2N CM33 DAP  600107451             the other board
#
# JLinkExe selects ONLY by serial and has no USB-path selector, so JLINK_SN
# narrows probe choice but cannot prove which board is on the other end --
# for the cloned pair it is ambiguous by construction. The SW-DP IDR read on
# connect is the only working discriminator, which is why every helper that
# writes to or executes on a target checks it and aborts on a mismatch
# (alp-sdk#1312).
#
# AEN_DPIDR is BENCH-VERIFIED per docs/aen-bench-bringup.md. The V2N CM33
# was measured 2026-08-08 on the bench (`Found SW-DP with ID 0x6BA02477`,
# `Found Cortex-M33 r0p4`) -- note that core answers on SWD, NOT JTAG.
# GD32_DPIDR is NOT bench-verified: 0x0BE12477 is the only GD32 candidate
# on record but has NOT been measured on a GD32 with a probe attached
# (see #1369) -- treat it as unattested, not bench-verified, matching
# flash-jlink-mramxip.sh's "0b. SAFETY GATE" comment.
#
# That is a labelling defect, NOT a hole in the guard, and the difference
# matters to whoever reads this next.  bench_jlink_assert_aen_dpidr() below
# is fail-CLOSED on the POSITIVE AEN_DPIDR match: GD32_DPIDR and
# V2N_CM33_DPIDR only pick which board the abort message NAMES.  Land on a
# real GD32 with a wrong GD32_DPIDR and the first branch simply misses,
# then the `! grep -qi "$AEN_DPIDR"` branch aborts anyway -- with a bare
# "expected AEN E8 SW-DP IDR ... not seen" instead of "you are on the GD32
# bridge".  So do NOT weaken the AEN_DPIDR check to compensate.
#
# To close the gap: attach a probe to a GD32 bridge, connect, and read the
# reported SW-DP ID off the transcript -- the same evidence shape that
# settled V2N_CM33_DPIDR.  Note there is currently no J-Link path to the
# GD32 on this bench (2026-08-07), which is why it is still open.
#
# NOT operator-overridable (alp-sdk#1716) -- AEN_DPIDR ONLY. The issue
# scoped this narrowly: "I lean (a), scoped to AEN_DPIDR only ... Note
# GD32_DPIDR should keep its override -- bench-env.sh:148 records that
# 0x0BE12477 is not bench-verified." A pre-exported AEN_DPIDR winning here
# is exactly backwards for a wrong-board interlock: `export
# AEN_DPIDR=<whatever the wrong board answers>` before running any helper
# below would make bench_jlink_assert_aen_dpidr() accept that board
# silently, on 5 of its 6 call sites -- flash-jlink.sh, flash-jlink-hp.sh,
# flash-update-log-dual.sh, flash-update-log-firewall-probe.sh and
# ram-run.sh all resolve it from here alone. AEN_DPIDR is bench-verified
# (see above), so there is no legitimate reason for it to differ from the
# real AEN E8 constant; assign it unconditionally, not via a
# caller-visible default, so the same defense-in-depth applies at every
# call site with one change instead of five.
#
# GD32_DPIDR and V2N_CM33_DPIDR keep the `${VAR:-default}` shape used
# everywhere else in this file -- they are deliberately left
# operator-overridable, NOT closed. GD32_DPIDR in particular is NOT
# bench-verified (see above): nobody has measured a real GD32 with a probe
# attached, so hard-closing it would risk blocking a legitimate future
# recovery against whatever a real GD32 actually answers -- the opposite
# of a safety improvement. V2N_CM33_DPIDR is left open alongside it per
# the same "AEN_DPIDR only" scoping in the issue, even though it is itself
# bench-verified (see above). If a future part genuinely needs a
# different expected DPIDR, that is a new named constant for that part's
# own helper, not a way to override AEN_DPIDR.
AEN_DPIDR="4C013477"
export AEN_DPIDR
export GD32_DPIDR="${GD32_DPIDR:-0BE12477}"
export V2N_CM33_DPIDR="${V2N_CM33_DPIDR:-6BA02477}"

# bench_jlink_assert_aen_dpidr <preflight-output-file> <context>
# Abort unless the connect transcript proves the AEN E8 answered.
#
# Shared by the MRAM writers and by ram-run.sh. Flow C is NOT a read: it
# `loadbin`s an AEN-linked image into ITCM and `go`es. Landing that on the
# GD32 probe would execute foreign code on a DIFFERENT board, held under a
# different reservation that this one does not cover.
#
# Names the wrong board when it can, so the operator gets "you are on the
# CM33 DAP" rather than a bare mismatch.
bench_jlink_assert_aen_dpidr() {
	local out="$1" ctx="${2:-preflight}"
	local wrong=""
	if grep -qi "$GD32_DPIDR" "$out" 2>/dev/null; then
		wrong="the GD32 bridge (0x$GD32_DPIDR)"
	elif grep -qi "$V2N_CM33_DPIDR" "$out" 2>/dev/null; then
		wrong="the CM33 DAP (0x$V2N_CM33_DPIDR)"
	fi
	if [ -n "$wrong" ]; then
		echo "!! ABORT ($ctx): probe answered $wrong, NOT the AEN E8." >&2
		echo "   That is a DIFFERENT board on a different reservation," >&2
		echo "   which this one does not cover. Refusing to touch it." >&2
		echo "   Transcript: $out" >&2
		return 4
	fi
	if ! grep -qi "$AEN_DPIDR" "$out" 2>/dev/null; then
		echo "!! ABORT ($ctx): expected AEN E8 SW-DP IDR 0x$AEN_DPIDR, not seen." >&2
		echo "   Check wiring, or that LG_PLACE names the board you actually hold" >&2
		echo "   (export LG_PLACE=<labgrid place> -- see bench_jlink_run above)." >&2
		echo "   Transcript: $out" >&2
		return 4
	fi
	return 0
}

# --------------------------------------------------------------------
# Tool resolution helpers
# --------------------------------------------------------------------

# bench_tool_prefix — echo the arm-zephyr-eabi toolchain prefix, so a
# caller can run "${PFX}-nm", "${PFX}-readelf", "${PFX}-objdump". Uses
# ZEPHYR_SDK_INSTALL_DIR when set; otherwise falls back to a bare
# "arm-zephyr-eabi" resolved off PATH. Returns non-zero (and prints to
# stderr) if neither resolves.
bench_tool_prefix() {
	local pfx
	if [ -n "${ZEPHYR_SDK_INSTALL_DIR:-}" ] &&
		[ -x "$ZEPHYR_SDK_INSTALL_DIR/arm-zephyr-eabi/bin/arm-zephyr-eabi-nm" ]; then
		pfx="$ZEPHYR_SDK_INSTALL_DIR/arm-zephyr-eabi/bin/arm-zephyr-eabi"
	elif command -v arm-zephyr-eabi-nm >/dev/null 2>&1; then
		pfx="arm-zephyr-eabi"
	else
		echo "bench-env: cannot resolve arm-zephyr-eabi toolchain — export ZEPHYR_SDK_INSTALL_DIR or put arm-zephyr-eabi-* on PATH" >&2
		return 1
	fi
	echo "$pfx"
}

# bench_jlink_exe — echo the JLink Commander binary name/path. Override
# with JLINK_EXE if your install uses a non-PATH location. The binary
# is "JLinkExe" on Linux/macOS (SEGGER J-Link software pack).
bench_jlink_exe() {
	local exe="${JLINK_EXE:-}"

	# WHICH JLinkExe YOU LAUNCH DECIDES WHICH DLL YOU GET, and a bare `JLinkExe`
	# picks the wrong one.  On alplab-gw `/usr/bin/JLinkExe` is a symlink to
	# /opt/SEGGER/JLink_V950/JLinkExe, so a bare name silently ran
	# `DLL version V9.50` for a whole session while a newer install sat unused --
	# every log said V9.50 even with the V9.74 directory on PATH.  Each JLinkExe
	# dlopen()s libjlinkarm from its OWN directory (no RUNPATH, and ldconfig has
	# no jlinkarm entry), so the binary is the choice, not the library path.
	#
	# This is a reproducibility hazard, not just cosmetics: the built-in Alif part
	# profile is documented to need DLL >= V9.50, and probe-capability results are
	# only comparable across runs on the same DLL.
	#
	# Prefer the newest versioned install; fall back to PATH.  Set JLINK_EXE to
	# pin a specific one deliberately (e.g. to reproduce an older result).
	# Search root is overridable and defaults under $HOME -- never a hardcoded
	# maintainer path (scripts/check_public_private.py enforces this).
	#
	# alp-sdk#2237: when BENCH_JLINK_RUNNING_FW holds the probe's running
	# firmware string (bench_jlink_run reads it over OpenOCD first), prefer the
	# NEWEST install whose bundled Firmwares/JLink_V*.bin carries that exact
	# string, so JLinkExe never even has a newer image to offer the probe. The
	# bench J-Links are OEM clones and a SEGGER firmware write to one bricks it
	# for good; the unconditional `exec DisableAutoUpdateFW` prelude in
	# bench_jlink_run stays as the second layer. No match (or no string): the
	# newest install, as before. Same selection as board-farm's jlink-run.sh.
	# Installs are searched under ALP_JLINK_SEARCH_ROOT (JLink_Linux_V*_x86_64)
	# and SEGGER's default /opt/SEGGER (JLink_V*); the version is parsed from
	# the directory name, never a lexical sort of the full path.
	if [ -z "$exe" ]; then
		local d v b img best_v="" newest_v="" newest="" match=""
		for d in "${ALP_JLINK_SEARCH_ROOT:-$HOME/segger-latest}"/JLink_Linux_V*_x86_64 \
			"${ALP_JLINK_OPT_ROOT:-/opt/SEGGER}"/JLink_V*; do
			[ -x "$d/JLinkExe" ] || continue
			v=$(basename "$d" | grep -oE 'V[0-9]+' | head -1 | tr -d 'V')
			[ -n "$v" ] || continue
			if [ -z "$newest_v" ] || [ "$v" -gt "$newest_v" ]; then
				newest_v="$v"
				newest="$d/JLinkExe"
			fi
			[ -n "${BENCH_JLINK_RUNNING_FW:-}" ] || continue
			for img in "$d"/Firmwares/JLink_V*.bin; do
				[ -f "$img" ] || continue
				b=$(grep -aoE 'J-Link V[0-9]+ compiled [A-Za-z]+ +[0-9]+ [0-9]{4} [0-9:]+' "$img" | head -1)
				[ "$b" = "$BENCH_JLINK_RUNNING_FW" ] || continue
				if [ -z "$best_v" ] || [ "$v" -gt "$best_v" ]; then
					best_v="$v"
					match="$d/JLinkExe"
				fi
			done
		done
		if [ -n "$match" ]; then
			exe="$match"
			echo "bench-env: J-Link install $exe (bundle matches probe firmware '$BENCH_JLINK_RUNNING_FW')" >&2
		elif [ -n "$newest" ]; then
			exe="$newest"
			if [ -n "${BENCH_JLINK_RUNNING_FW:-}" ]; then
				echo "bench-env: J-Link install $exe (newest; no bundle matches probe firmware '$BENCH_JLINK_RUNNING_FW' -- relying on DisableAutoUpdateFW)" >&2
			fi
		else
			exe="JLinkExe"
		fi
	fi

	if ! command -v "$exe" >/dev/null 2>&1 && [ ! -x "$exe" ]; then
		echo "bench-env: '$exe' not found — install the SEGGER J-Link software or set JLINK_EXE" >&2
		return 1
	fi
	echo "$exe"
}

# bench_file_size <file> -- its size in bytes. `stat` has other options on macOS, and
# `wc` prints blanks before the number there.
bench_file_size() {
	local size
	size="$(wc -c <"$1")" || return 1
	echo "$((size))"
}

# _bench_limit <seconds> <command...> -- `timeout --foreground -k 5` for a host without
# it (macOS): TERM after that time, KILL 5 s later. Then it returns 124 or 137.
# Unlike with `timeout`, the command runs in the background: it gets no stdin, and
# Ctrl-C does not reach it.
_bench_limit() {
	local over=$((SECONDS + $1)) pid sent="" rc=0
	shift
	"$@" &
	pid=$!
	while kill -0 "$pid" 2>/dev/null; do
		if [ "$SECONDS" -ge "$over" ]; then
			if [ -n "$sent" ]; then
				kill -KILL "$pid" 2>/dev/null || true
				break
			fi
			sent=1 over=$((SECONDS + 5))
			kill -TERM "$pid" 2>/dev/null || true
		fi
		sleep 0.2
	done
	wait "$pid" || rc=$?
	[ -z "$sent" ] || [ "$rc" -eq 137 ] || rc=124
	return "$rc"
}

# bench_jlink_run <JLinkExe args...> — run JLinkExe against ONLY the probe
# belonging to LG_PLACE (alp-sdk#2064). Drop-in replacement for invoking
# `$(bench_jlink_exe)` directly: callers build JLINK_ARGS=(bench_jlink_run)
# instead of JLINK_ARGS=("$JLINK") and call "${JLINK_ARGS[@]}" exactly as
# before.
#
# Multiple J-Link probes on this bench answer the SAME cloned OEM serial
# 000603000869 -- the exact count enumerated has drifted before (measured
# three and five on different days) and is not repeated here; treat "more
# than one" as the standing fact, not a specific number. JLinkExe selects
# ONLY by serial with no USB-path selector, so `-SelectEmuBySN` alone takes
# whichever same-serial probe it happens to enumerate first -- not
# necessarily the one on the board this invocation's labgrid reservation
# actually covers. The four parts below are ALL load-bearing; each was
# found only after a simpler theory failed on the real bench (alp-sdk#2064),
# and dropping any one silently reintroduces the wrong-board hazard:
#
#   1. -SelectEmuBySN is explicit and REQUIRED -- JLinkExe does not
#      auto-select an emulator even when exactly one is visible.
#   2. BOTH the /dev/bus/usb/<bus>/<dev> node AND the sysfs device directory
#      of every OTHER probe are `mount --bind`-masked out of view. Masking
#      only the usbfs node is not enough: the device still ENUMERATES from
#      sysfs, so JLINK_EMU_SelectByUSBSN finds the first match for the
#      (shared) serial there and never falls back to a working one.
#   3. --net and --ipc namespaces. When a probe is already open in one
#      process, a second JLinkExe does not even reach USB -- SEGGER shares
#      an in-use J-Link over loopback, so the second instance attaches to
#      THAT probe regardless of any USB masking. No amount of USB-node
#      masking substitutes for this.
#   4. `ip link set lo up` inside the fresh network namespace, VERIFIED via
#      `ip -o link show lo`'s UP flag rather than trusted blind -- a new
#      netns starts with loopback DOWN, the J-Link DLL segfaults on it, and
#      `ip link set` can itself fail silently (alp-sdk#2174); refuses (exit
#      9, same isolation-did-not-take family as the checks below) rather
#      than proceeding on an unconfirmed loopback.
#
# The mask is PROCESS-LOCAL (an unprivileged `unshare -rm`, no sudo needed):
# it exists only inside this invocation and vanishes with the process, even
# on SIGKILL, so two sessions targeting two different places can run
# concurrently without disturbing each other.
#
# REFUSES rather than guesses -- the stated #2064 expected behaviour --
# when it cannot establish which probe belongs to LG_PLACE: LG_SWD_PATH is
# unresolved (LG_PLACE unset, or bench_labgrid_resolve above failed), the
# sysfs path it named has since vanished, a sibling probe's own busnum/devnum
# can't be read (an incompletely masked bench is not a safe one to proceed
# on), or -- after masking -- more than one vendor-1366 device is still
# visible in sysfs (the mask did not fully take).
#
# PROBE-BRICK GUARD, ported from board-farm/bin/jlink-run.sh: these probes
# are CLONES and a SEGGER firmware-update write to one is unrecoverable.
# JLinkExe offers that update the moment it OPENS the probe, before any
# CommandFile/CommanderScript command runs, so `exec DisableAutoUpdateFW`
# is injected as the FIRST line of the caller's script (Commander opens the
# emulator LAZILY -- a script containing only this exec triggers no
# connection, confirmed by the reference this was ported from). Refuses
# (does not proceed) when the caller passed neither `-CommandFile` nor
# `-CommanderScript` -- there is then nowhere to inject the guard, and
# opening a probe without it is never acceptable.
#
# BENCH_JLINK_SYSFS_ROOT overrides the sysfs root (default
# /sys/bus/usb/devices) -- test-only, so a unit test can point this at a
# fake probe tree instead of the real one.
#
# BENCH_JLINK_RUN_DRY_RUN, if non-empty, computes JLINK_TARGET_NODE,
# JLINK_MASKS, JLINK_SYSMASKS and JLINK_SEL and prints them to stdout
# instead of masking/exec-ing anything -- test-only, so the mask/selection
# computation and both refusal paths can be asserted without a real USB
# topology, `unshare`, or JLinkExe. Never set this on a real bench host; it
# makes every call a safe no-op (nothing is opened or masked), not a
# shortcut past the guard.
#
# Kept SEPARATE from the DPIDR safety gate (bench_jlink_assert_aen_dpidr
# below) -- do not delete that gate as "now redundant". It answers a
# different question (which CHIP answered: AEN E8 vs GD32 vs V2N CM33), not
# which of the three physically-identical AEN boards a shared-serial probe
# belongs to -- only the USB-topology masking here answers that one.
bench_jlink_run() {
	local jlink port target_sn busnum devnum target_node sysfs_root dev_root
	local mask_args="" sysmask_args="" mask_empty p leaf vendor node pbus pdev sysreal
	local cmdfile="" prelude rc
	local -a argv newargs
	local i a

	sysfs_root="${BENCH_JLINK_SYSFS_ROOT:-/sys/bus/usb/devices}"
	# BENCH_JLINK_DEV_ROOT overrides where the usbfs device-node PATHS below
	# are computed from -- test-only, same reason as BENCH_JLINK_SYSFS_ROOT:
	# a unit test can point this at a fake tmp-dir tree of touched files
	# (mimicking /dev/bus/usb/<bus>/<dev>) and exercise real, non-empty mask
	# computation without CAP_MKNOD/root to create real device nodes. Default
	# is the real kernel path; production behaviour is unchanged.
	dev_root="${BENCH_JLINK_DEV_ROOT:-/dev/bus/usb}"

	jlink="$(bench_jlink_exe)" || return $?

	if [ -z "${LG_SWD_PATH:-}" ]; then
		echo "bench-env: bench_jlink_run: LG_SWD_PATH is unresolved -- export LG_PLACE=<labgrid" >&2
		echo "           place> (and LG_COORDINATOR) so the probe can be identified by USB" >&2
		echo "           topology. Refusing to guess which of the identically-serialised" >&2
		echo "           J-Link probes on this bench belongs to your reservation (alp-sdk#2064)." >&2
		return 9
	fi
	port="$LG_SWD_PATH"

	# alp-sdk#2237: read the probe's RUNNING firmware by USB path over OpenOCD
	# (which never offers a firmware update) so bench_jlink_exe can pick the
	# install whose bundle matches it. JLINK_EXE, when set, still wins; a dry
	# run never touches hardware; an unreadable probe (board off, no openocd)
	# leaves the old newest-install choice in place.
	if [ -z "${JLINK_EXE:-}" ] && [ -z "${BENCH_JLINK_RUN_DRY_RUN:-}" ] &&
		[ -z "${BENCH_JLINK_RUNNING_FW:-}" ] && command -v openocd >/dev/null 2>&1; then
		local running_fw
		running_fw=$(openocd -c "adapter driver jlink" -c "adapter usb location $port" \
			-c "transport select swd" -c "adapter speed 1000" \
			-c "reset_config none separate" \
			-c "gdb_port disabled" -c "telnet_port disabled" -c "tcl_port disabled" \
			-c "swd newdap chip cpu -expected-id 0" \
			-c "dap create chip.dap -chain-position chip.cpu" \
			-c "init" -c "shutdown" 2>&1 |
			grep -oE 'J-Link V[0-9]+ compiled [A-Za-z]+ +[0-9]+ [0-9]{4} [0-9:]+' | head -1 || true)
		if [ -n "$running_fw" ]; then
			jlink="$(BENCH_JLINK_RUNNING_FW="$running_fw" bench_jlink_exe)" || return $?
		fi
	fi
	if [ ! -d "$sysfs_root/$port" ]; then
		echo "bench-env: bench_jlink_run: no USB device at sysfs path '$port' (from LG_SWD_PATH) --" >&2
		echo "           the probe may have been unplugged/re-enumerated since LG_PLACE was resolved." >&2
		return 9
	fi
	target_sn=$(cat "$sysfs_root/$port/serial" 2>/dev/null || true)
	if [ -z "$target_sn" ]; then
		echo "bench-env: bench_jlink_run: cannot read a serial for USB device '$port'" >&2
		return 9
	fi
	busnum=$(cat "$sysfs_root/$port/busnum" 2>/dev/null || true)
	devnum=$(cat "$sysfs_root/$port/devnum" 2>/dev/null || true)
	if [ -z "$busnum" ] || [ -z "$devnum" ]; then
		echo "bench-env: bench_jlink_run: cannot read busnum/devnum for '$port'" >&2
		return 9
	fi
	target_node=$(printf '%s/%03d/%03d' "$dev_root" "$busnum" "$devnum")

	# Probe-brick guard (see header): find the -CommandFile/-CommanderScript
	# argument and rewrite it to point at a copy with the DisableAutoUpdateFW
	# prelude prepended. Refuse if neither flag is present.
	#
	# NOT guarded: a SECOND -CommandFile/-CommanderScript in one argv would
	# overwrite $prelude and leak the first mktemp (only the last one gets
	# cleaned up below). No caller in this repo ever passes more than one --
	# JLinkExe itself only honours the last anyway -- so this is left as a
	# known, inert edge case rather than added complexity for a shape
	# nothing here produces.
	argv=("$@")
	newargs=()
	i=0
	while [ $i -lt ${#argv[@]} ]; do
		a="${argv[$i]}"
		case "$a" in
		-CommandFile | -CommanderScript)
			if [ $((i + 1)) -lt ${#argv[@]} ]; then
				cmdfile="${argv[$((i + 1))]}"
				# DEFENSE IN DEPTH (alp-sdk#2233 review blocker 1b): FLOWD_DRY_RUN's
				# whole promise is that NO probe is ever opened for a write. Every
				# Flow D writer's own dry-run exit (right after it prints the
				# CommandFile it WOULD run) is the primary guard; this is the
				# backstop for the case that guard is missing, deleted, or wrong --
				# refuse HERE, before the probe-brick prelude is even built, rather
				# than trust every caller got its own check right. Only `loadbin`
				# and `erase` are load-bearing (the two commands that write/erase
				# MRAM); `savebin`/`connect`/`h`/`r`/`g`/etc. are read-only or
				# boot-only and remain allowed under FLOWD_DRY_RUN (the sector
				# pre-read and proof read-back sessions are real reads even when
				# FLOWD_DRY_RUN is set for a WRITE elsewhere in the same run -- see
				# bench_flowd_read_sectors' own dry-run branch, which never reaches
				# this function at all).
				if [ -n "${FLOWD_DRY_RUN:-}" ] && grep -qiE '^[[:space:]]*(loadbin|erase)\b' "$cmdfile" 2>/dev/null; then
					echo "bench-env: bench_jlink_run: REFUSING -- FLOWD_DRY_RUN is set and" >&2
					echo "           '$cmdfile' contains a loadbin/erase command. FLOWD_DRY_RUN" >&2
					echo "           promises NO probe is ever opened for a write (alp-sdk#2233) --" >&2
					echo "           this is the backstop behind each writer's own dry-run exit." >&2
					return 13
				fi
				prelude=$(mktemp "${TMPDIR:-/tmp}/bench-jlink-run.jlink.XXXXXX") || {
					echo "bench-env: bench_jlink_run: cannot create the DisableAutoUpdateFW prelude file" >&2
					return 10
				}
				# Check `cat`'s own exit status (the compound command's
				# status is its LAST command's) -- an unreadable/missing
				# $cmdfile must not silently hand JLinkExe a guard-only
				# script (just the exec line, no caller commands at all),
				# which would open the probe, do nothing, and report success.
				if ! { printf 'exec DisableAutoUpdateFW\n'; cat "$cmdfile"; } >"$prelude"; then
					echo "bench-env: bench_jlink_run: cannot read '$cmdfile' -- refusing to open" >&2
					echo "           a probe with a guard-only script (none of the caller's own" >&2
					echo "           commands would run)." >&2
					rm -f "$prelude"
					return 10
				fi
				newargs+=("$a" "$prelude")
				i=$((i + 2))
				continue
			fi
			;;
		esac
		newargs+=("$a")
		i=$((i + 1))
	done
	if [ -z "$cmdfile" ]; then
		echo "bench-env: bench_jlink_run: refusing -- no -CommandFile/-CommanderScript in the" >&2
		echo "           arguments, so 'exec DisableAutoUpdateFW' cannot be injected ahead of" >&2
		echo "           it. These probes are CLONES and a SEGGER firmware-update write to one" >&2
		echo "           is unrecoverable -- never open a probe without this suppression." >&2
		return 10
	fi
	set -- "${newargs[@]}"

	echo "bench-env: bench_jlink_run: place=${LG_PLACE:-?} port=$port -> $target_node serial=$target_sn" >&2

	# Mask every OTHER SEGGER (USB vendor 1366) probe: usbfs node + sysfs
	# dir. A sibling probe whose busnum/devnum can't be read, or whose node
	# doesn't exist, means it CANNOT be masked -- abort rather than silently
	# proceed with a bench that still has it enumerable (that asymmetry
	# depended purely on enumeration order in the reference this was ported
	# from, and is exactly the hole the post-mask visible-count check below
	# also guards).
	for p in "$sysfs_root"/*-*; do
		leaf="${p##*/}"
		case "$leaf" in *:*) continue ;; esac
		vendor="$(cat "$p/idVendor" 2>/dev/null || true)"
		[ "$vendor" = "1366" ] || continue
		[ "$leaf" = "$port" ] && continue
		pbus="$(cat "$p/busnum" 2>/dev/null || true)"
		pdev="$(cat "$p/devnum" 2>/dev/null || true)"
		if [ -z "$pbus" ] || [ -z "$pdev" ]; then
			echo "bench-env: bench_jlink_run: cannot read busnum/devnum for sibling probe '$leaf' --" >&2
			echo "           refusing to proceed with a bench that can't be fully masked." >&2
			rm -f "$prelude"
			return 9
		fi
		node=$(printf '%s/%03d/%03d' "$dev_root" "$pbus" "$pdev")
		if [ ! -e "$node" ]; then
			echo "bench-env: bench_jlink_run: sibling probe '$leaf' resolved to '$node', which" >&2
			echo "           does not exist -- refusing to proceed with a bench that can't be" >&2
			echo "           fully masked." >&2
			rm -f "$prelude"
			return 9
		fi
		sysreal=$(readlink -f "$p")
		mask_args="$mask_args $node"
		sysmask_args="$sysmask_args $sysreal"
		echo "bench-env: bench_jlink_run: masking sibling probe $leaf ($node)" >&2
	done
	mask_empty=$(mktemp -d) || {
		rm -f "$prelude"
		return 9
	}

	if [ -n "${BENCH_JLINK_RUN_DRY_RUN:-}" ]; then
		echo "JLINK_TARGET_NODE=$target_node"
		echo "JLINK_MASKS=$mask_args"
		echo "JLINK_SYSMASKS=$sysmask_args"
		echo "JLINK_SEL=-SelectEmuBySN $target_sn"
		# Left behind deliberately (not rm'd) -- a test asserts the injected
		# prelude's CONTENT (the probe-brick guard, alp-sdk#2064 review
		# Blocker 1) without needing a real char device to reach the real
		# unshare/exec path below. $TMPDIR is a test's own sandboxed tmp_path
		# in every caller of this branch; nothing leaks on a real bench host
		# because BENCH_JLINK_RUN_DRY_RUN is never set on one.
		echo "JLINK_PRELUDE=$prelude"
		rmdir "$mask_empty" 2>/dev/null || true
		return 0
	fi

	# $BENCH_JLINK_LIMIT, in seconds: for the last step of a writer, which ignores a
	# second Ctrl-C (alp-sdk#3331), so J-Link must not hang there. J-Link does not get
	# descriptor 9, the terminal of that step.
	local -a limit=()
	if [ -n "${BENCH_JLINK_LIMIT:-}" ]; then
		if command -v timeout >/dev/null 2>&1; then
			limit=(timeout --foreground -k 5 "$BENCH_JLINK_LIMIT")
		else
			limit=(_bench_limit "$BENCH_JLINK_LIMIT")
		fi
	fi
	rc=0
	JLINK_BIN="$jlink" JLINK_TARGET_NODE="$target_node" JLINK_MASKS="$mask_args" \
		JLINK_SYSMASKS="$sysmask_args" JLINK_EMPTY="$mask_empty" JLINK_SEL="-SelectEmuBySN $target_sn" \
		JLINK_SYSFS_ROOT="$sysfs_root" \
		${limit[@]+"${limit[@]}"} unshare -rm --net --ipc --propagation private /bin/bash -c '
			set -e
			ip link set lo up 2>/dev/null || true
			# alp-sdk#2174: the line above was failure-tolerant, so a
			# netns where lo never came up (permission, race, ...) fell
			# through to JLinkExe with a still-down loopback and it
			# segfaulted. Verified via the UP flag word `ip -o link show lo`
			# prints -- NOT /sys/class/net/lo/flags, measured stale here
			# without an explicit remount; `ip` goes over netlink, always correct.
			#
			# `command -v ip` is checked FIRST, explicitly: under `set -e`
			# above, `lostate=$(ip ...)` alone would abort the whole
			# subshell with a bare, unexplained rc=127 the moment `ip` is
			# missing -- the command substitution assignment fails on its
			# own and trips `set -e` before the "did not come up" message
			# right below ever gets a chance to print (measured).
			command -v ip >/dev/null 2>&1 || {
				echo "bench_jlink_run: ip not found in the fresh netns -- cannot verify loopback state" >&2
				exit 9
			}
			lostate=$(ip -o link show lo 2>/dev/null)
			printf "%s\n" "$lostate" | tr ",<>" "\n\n\n" | grep -qx UP || {
				echo "bench_jlink_run: loopback did not come up in the fresh netns ($lostate)" >&2
				exit 9
			}
			for n in $JLINK_MASKS; do mount --bind /dev/null "$n"; done
			for s in $JLINK_SYSMASKS; do mount --bind "$JLINK_EMPTY" "$s"; done
			[ -c "$JLINK_TARGET_NODE" ] || {
				echo "bench_jlink_run: target node $JLINK_TARGET_NODE vanished under the mask" >&2
				exit 9
			}
			# Prove the mask actually took, before launching anything. /dev/null
			# is a char device too, so "is it a chardev" alone proves nothing --
			# the decisive check is the SAME major:minor as /dev/null.
			nulldev=$(stat -c "%t:%T" /dev/null)
			for n in $JLINK_MASKS; do
				[ "$(stat -c "%t:%T" "$n")" = "$nulldev" ] || {
					echo "bench_jlink_run: mask did NOT take on $n" >&2
					exit 9
				}
			done
			# And the decisive one: exactly one J-Link may remain visible in
			# sysfs, because that is what -SelectEmuBySN enumerates.
			vis=0
			for p in "$JLINK_SYSFS_ROOT"/*-*; do
				case "${p##*/}" in *:*) continue ;; esac
				[ "$(cat "$p/idVendor" 2>/dev/null || true)" = "1366" ] && vis=$((vis + 1))
			done
			[ "$vis" = "1" ] || {
				echo "bench_jlink_run: $vis J-Links still enumerate in sysfs, expected 1 -- -SelectEmuBySN would be ambiguous" >&2
				exit 9
			}
			exec "$JLINK_BIN" $JLINK_SEL "$@"
		' -- "$@" 9>&- || rc=$?
	# 128 + the signal; 124 from the limit.
	[ "$rc" -le 128 ] && [ "$rc" -ne 124 ] || AEN_JLINK_STOPPED="$SECONDS"
	rm -f "$prelude"
	rm -rf "$mask_empty"
	return $rc
}

# bench_jlink_assert_connected <jlink-output-file> [context] — fail when
# JLinkExe never reached the probe.
#
# JLinkExe exits 0 even when it could not open the probe at all: every
# command in the CommanderScript prints
#
#     J-Link connection not established yet but required for command.
#     Connecting to J-Link ...FAILED: Cannot connect to the probe/programmer.
#
# and the run still ends "Script processing completed." Callers that pipe
# that output through a decoder therefore render a total infrastructure
# failure as EMPTY app output -- which reads as "the app crashed" when no
# app was ever loaded (alp-sdk#1318). Call this on the captured output
# before decoding anything out of it.
#
# Deliberately NOT the same check as the DPIDR preflight gate in
# flash-jlink*.sh: that gate answers "is this the right board", this one
# answers "did we reach any board at all". An MRAM write needs both; a
# read-only path needs this one.
bench_jlink_assert_connected() {
	local out="$1" ctx="${2:-J-Link}"
		# 'Could not connect to' is deliberately left OPEN-ENDED.  JLinkExe prints
	# "Could not connect to the target device." -- the old pattern demanded
	# "Could not connect to target" (no "the ... device"), so it NEVER matched,
	# and because the log still contained a `J-Link>` prompt the guard passed a
	# session that had connected to nothing.  A read-back from that session
	# decoded to an EMPTY RAM console and was rendered as app output -- exactly
	# the alp-sdk#1318 failure this function exists to catch.  Bench-measured
	# again 2026-09-04.
	local pat='Cannot connect to the probe/programmer|Failed to connect to target|Could not connect to|No J-Link device found'
	if [ ! -s "$out" ]; then
		echo "bench-env: $ctx produced no J-Link output at all ('$out' missing or empty)." >&2
		return 7
	fi
	if grep -qiE "$pat" "$out"; then
		echo "bench-env: $ctx could NOT connect to the J-Link probe -- nothing was read" >&2
		echo "           from the target, so any decoded output would be empty for an" >&2
		echo "           infrastructure reason, not because the app was silent." >&2
		echo >&2
		grep -iE "$pat" "$out" | head -3 >&2
		echo >&2
		echo "           alplab-gw has multiple J-Link probes attached and several share a" >&2
		echo "           cloned OEM serial, so an unselected/unmasked JLinkExe can fail" >&2
		echo "           outright or attach the wrong board. Every helper here already routes" >&2
		echo "           through bench_jlink_run() (bench-env.sh, alp-sdk#2064), which resolves" >&2
		echo "           the probe from LG_PLACE and masks every other one -- confirm LG_PLACE" >&2
		echo "           is exported and its reservation is held by you:" >&2
		echo "               export LG_PLACE=<labgrid place>" >&2
		echo "               labgrid-client -p <place> show      # acquired: must be you" >&2
		echo "           Full J-Link transcript: $out" >&2
		return 7
	fi
	# POSITIVE evidence, not just the absence of a known negative (alp-sdk#1551).
	# The checks above enumerate failure strings, so any failure mode that stops
	# JLinkExe BEFORE it prints one of them passed. Measured case: the alp-sdk#1478
	# stray literal `n` made JLinkExe reject its own command line and exit, giving
	# this COMPLETE 147-byte transcript -- no connect attempted, no DP read:
	#
	#     SEGGER J-Link Commander V9.46 (Compiled May 27 2026 12:24:58)
	#     DLL version V9.46, compiled May 27 2026 12:23:54
	#
	#     Unknown command line option n.
	#
	# It contains none of the strings above, so this function returned 0 on it.
	# Only the sibling DPIDR gate caught that run, and the read-back-only paths
	# (the post-flash console dumps, e.g. flash-jlink.sh step 4 and
	# flash-run.sh's Flow A read) have no DPIDR gate on the READ ITSELF --
	# they rely on an earlier preflight DPIDR check in the same script run, so
	# for the read's own transcript this function is the sole check. (reread.sh
	# used to be in this list too; alp-sdk#813 gave it its own preflight.)
	#
	# The marker is the `J-Link>` command prompt: JLinkExe echoes it for every
	# CommanderScript line it executes, so its presence proves the script ran at
	# all. Deliberately NOT "Connecting to J-Link ...O.K." -- that is the stronger
	# signal but it is absent from trimmed transcripts (the alp-sdk#1318 REAL_GOOD_READ
	# fixture starts at the first `J-Link>` line), and this guard must not reject a
	# genuine read-back just because its capture began mid-run.
	#
	# ponytail: prompt-presence only, which cannot tell "connected" from "ran but
	# reached no target" -- that is bench_jlink_assert_aen_dpidr's job. Tighten to
	# the O.K. line if a failure mode ever slips past this that still prints a prompt.
	if ! grep -q 'J-Link>' "$out"; then
		echo "bench-env: $ctx produced J-Link output containing no 'J-Link>' command" >&2
		echo "           prompt, so the CommanderScript never executed -- JLinkExe" >&2
		echo "           exited before running it. Nothing was read from the target;" >&2
		echo "           any decoded output is empty for an infrastructure reason." >&2
		echo >&2
		head -5 "$out" >&2
		echo >&2
		if grep -q 'bench_jlink_run:' "$out" 2>/dev/null; then
			echo "           bench_jlink_run() itself refused before opening any probe (see its" >&2
			echo "           own message above) -- this is NOT alp-sdk#1478's rejected-command-" >&2
			echo "           line case below; JLinkExe never even ran." >&2
		else
			echo "           A rejected command line does this (see alp-sdk#1478: a stray" >&2
			echo "           argument gave 'Unknown command line option n.' and nothing else)." >&2
		fi
		echo "           Full J-Link transcript: $out" >&2
		return 7
	fi
	return 0
}

# --------------------------------------------------------------------
# mem8 chunking (alp-sdk#2313)
# --------------------------------------------------------------------

# bench_mem8_chunks <addr> <size> -- echo one JLinkExe 'mem8 <addr>, <len>'
# line per chunk, each chunk capped at 0x10000 bytes. JLinkExe itself
# refuses a single 'mem8' whose NumBytes exceeds 0x10000 ("NumBytes should
# be <= 0x10000"), so a bare `mem8 <buf>, <size>` for any RAM console
# bigger than 64 KiB returned NOTHING at all -- silently, which is why
# aen-inference-energy shrank its buffer to exactly 0x10000 rather than
# fix the read (alp-sdk#2313).
#
# <addr> may be anything bash arithmetic accepts (0x-prefixed hex or
# decimal). <size> is always HEX, with or without a `0x`/`0X` prefix (see
# the bare-value normalisation below) -- never decimal. Addresses advance by
# each chunk's own length, so the chunks
# concatenate with no gap/overlap and in strictly increasing address order.
# A caller embeds this function's output where it used to write a single
# 'mem8' line; the existing line-oriented decoders (ram-run.sh, reread.sh)
# already handle N dump blocks unchanged -- they scan every matching
# 'ADDR = HH HH ...' line in FILE order, and file order here IS address
# order, so nothing downstream of the CommandFile needs to change.
bench_mem8_chunks() {
	local addr="$1" size="$2"
	local addr_dec size_dec remain chunk off=0

	if [ -z "$addr" ] || [ -z "$size" ]; then
		echo "bench-env: bench_mem8_chunks: usage: bench_mem8_chunks <addr> <size>" >&2
		return 1
	fi
	addr_dec=$((addr)) || {
		echo "bench-env: bench_mem8_chunks: addr '$addr' is not a valid arithmetic value" >&2
		return 1
	}
	# alp-sdk#2313 fix: JLinkExe's own `mem8` command -- and every
	# ram-run.sh/reread.sh caller's `[bufsize_hex]` -- always treated a
	# bare `size` as HEX (e.g. `1000` meaning 0x1000, 4096 bytes). Handing
	# that same bare string to bash arithmetic instead silently reparses it
	# as DECIMAL: a bare `1000` used to be read as decimal 1000 (0x3E8),
	# not 4096, and outright ERRORS on a bare value with a hex-only digit
	# (`1A00`, "A": not a valid base-10 constant). Normalise a bare value
	# (no `0x`/`0X` prefix) to hex before the arithmetic, so `$((size))`
	# sees the same base JLinkExe always assumed.
	if ! printf '%s\n' "$size" | grep -qE '^(0[xX])?[0-9A-Fa-f]+$'; then
		echo "bench-env: bench_mem8_chunks: size '$size' is not a valid hex value" >&2
		return 1
	fi
	case $size in
	0x*|0X*) ;;
	*) size="0x$size" ;;
	esac
	size_dec=$((size)) || {
		echo "bench-env: bench_mem8_chunks: size '$size' is not a valid arithmetic value" >&2
		return 1
	}
	if [ "$size_dec" -le 0 ]; then
		echo "bench-env: bench_mem8_chunks: size must be > 0, got '$size'" >&2
		return 1
	fi

	remain=$size_dec
	while [ "$remain" -gt 0 ]; do
		chunk=$remain
		[ "$chunk" -gt 65536 ] && chunk=65536
		printf 'mem8 0x%X, 0x%X\n' $((addr_dec + off)) "$chunk"
		off=$((off + chunk))
		remain=$((remain - chunk))
	done
}

# bench_mem8_verify_chunks <label> <transcript> <mem8-lines> -- shared
# read-failure guard for a `bench_mem8_chunks()`-generated read, called AFTER
# the transcript's own connect check already passed (alp-sdk#813/#1318). A
# CONNECTED session can still fail the READ itself with no root cause
# established for why: `mem8` can report "Could not read memory." while
# every prior command in the same session succeeded, or produce no dump
# line at all, or -- the narrowest and easiest to miss -- drop exactly ONE
# chunk's dump line while every OTHER chunk still comes back (alp-sdk#2313:
# a read above 0x10000 chunks into N `mem8` commands, and JLinkExe can drop
# one chunk's dump silently; a whole-transcript "any dump line at all" check
# would not notice this at all). `<mem8-lines>` is `bench_mem8_chunks()`'s
# own output, newline-separated `mem8 <addr>, <len>` commands, one per chunk.
#
# Prints a `!! <label>: ...` message to stderr and returns 9 on any of the
# three failures above; returns 0 (silent) once every chunk's own start
# address has a matching 'ADDR = HH HH ...' dump line in the transcript.
bench_mem8_verify_chunks() {
	local label="$1" transcript="$2" mem8_lines="$3"
	local _chunk_line _chunk_addr

	if grep -qi "Could not read memory" "$transcript"; then
		echo "!! $label: mem8 reported 'Could not read memory' -- refusing to decode this as a console." >&2
		return 9
	fi
	if ! grep -qE '^[0-9A-Fa-f]+ = ' "$transcript"; then
		echo "!! $label: no memory dump line in the read session's transcript -- refusing to decode an empty read as a console." >&2
		return 9
	fi
	while IFS= read -r _chunk_line; do
		[ -n "$_chunk_line" ] || continue
		_chunk_addr="$(printf '%s\n' "$_chunk_line" | sed -E 's/^mem8 0[xX]([0-9A-Fa-f]+),.*/\1/')"
		if ! printf '%s\n' "$_chunk_addr" | grep -qE '^[0-9A-Fa-f]+$'; then
			echo "!! $label: could not parse a chunk address out of '$_chunk_line' -- refusing to decode." >&2
			return 9
		fi
		if ! grep -qEi "^0*${_chunk_addr} = " "$transcript"; then
			echo "!! $label: no dump line for chunk '$_chunk_line' -- refusing to decode a partially-empty read as a console." >&2
			return 9
		fi
	done <<<"$mem8_lines"
	return 0
}

# bench_require_setools — guard for Flow A/D. Errors (exit 2) if
# SETOOLS_DIR is unset or doesn't look like a SETOOLS install. SETOOLS
# is license-gated and NOT shipped with alp-sdk; this is the single
# enforcement point.
bench_require_setools() {
	if [ -z "${SETOOLS_DIR:-}" ]; then
		echo "bench-env: SETOOLS_DIR is unset. The Alif Security Toolkit is" >&2
		echo "           license-gated and is NOT redistributed by alp-sdk." >&2
		echo "           Obtain it from Alif and: export SETOOLS_DIR=<...>/app-release-exec-linux" >&2
		return 2
	fi
	if [ ! -x "$SETOOLS_DIR/app-gen-toc" ]; then
		echo "bench-env: '$SETOOLS_DIR' does not look like a SETOOLS app-release-exec-linux dir (no app-gen-toc)" >&2
		return 2
	fi
	return 0
}

# --------------------------------------------------------------------
# OpenOCD (M55-HE core selection -- see scripts/bench/aen/openocd-ram-run.sh)
# --------------------------------------------------------------------

# AEN_OPENOCD_CFG -- the board-farm's shared SWD config for this bench. It
# declares BOTH E8 M55 cores as separate CoreSight-AP OpenOCD targets
# (alif.m55he @ AP 0x00300000, alif.m55hp @ AP 0x00200000, HP created last so
# it stays OpenOCD's default/current target -- bench-verified 2026-09-09,
# alp-sdk#2037). NO default: like SE_UART/SETOOLS_DIR above, it lives outside
# this repo on the bench host. Export it before running openocd-ram-run.sh,
# e.g. AEN_OPENOCD_CFG=<board-farm>/debug/openocd-alif-e8-swd.cfg.
export AEN_OPENOCD_CFG="${AEN_OPENOCD_CFG:-}"

# AEN_OPENOCD_USB_LOCATION -- the labgrid-pinned USB path for the AEN E8's
# J-Link (see the DP-ID safety gate comment above for why a bare serial can't
# disambiguate the three same-serial probes on this bench -- all three E8s
# answer the same SW-DP 0x4c013477, so the USB path is the ONLY thing that
# selects which physical board you talk to; OpenOCD, unlike JLinkExe, CAN
# select by USB path). Resolve it per-board from
# `labgrid-client -p <place> show`'s swd resource -- NEVER hardcode a path
# here or in the shared config (that file's own header says so: it is loaded
# by labgrid's OpenOCDDriver, which supplies this itself when driving the
# board for real; a by-hand run on the exporter is expected to prepend the
# flag on the command line instead of editing it in). NO default:
# host-specific, like SE_UART/AEN_OPENOCD_CFG above.
export AEN_OPENOCD_USB_LOCATION="${AEN_OPENOCD_USB_LOCATION:-}"

# bench_require_openocd [cfg-override] — guard for openocd-ram-run.sh. Errors
# (exit 2) if the resolved config path (arg, else AEN_OPENOCD_CFG) is unset
# or missing, if AEN_OPENOCD_USB_LOCATION is unset (the labgrid-pinned probe
# path -- with three same-serial J-Links on this bench, an unpinned OpenOCD
# run picks one arbitrarily, see the DP-ID safety gate comment above), or if
# the `openocd` binary itself is not on PATH. Same enforcement shape as
# bench_require_setools above -- fail CLOSED, not a warning.
bench_require_openocd() {
	local cfg="${1:-${AEN_OPENOCD_CFG:-}}"
	if [ -z "$cfg" ]; then
		echo "bench-env: AEN_OPENOCD_CFG is unset. This is the board-farm's" >&2
		echo "           shared SWD config (outside this repo, host-specific)." >&2
		echo "           export AEN_OPENOCD_CFG=<board-farm>/debug/openocd-alif-e8-swd.cfg" >&2
		return 2
	fi
	if [ ! -f "$cfg" ]; then
		echo "bench-env: AEN_OPENOCD_CFG='$cfg' does not exist." >&2
		return 2
	fi
	if [ -z "${AEN_OPENOCD_USB_LOCATION:-}" ]; then
		echo "bench-env: AEN_OPENOCD_USB_LOCATION is unset. This bench has THREE" >&2
		echo "           J-Links and two share a cloned OEM serial -- with no USB" >&2
		echo "           path pinned, OpenOCD picks a probe arbitrarily, and its" >&2
		echo "           first actions are halt + load_image (alp-sdk#2037)." >&2
		echo "           All three E8 boards answer the same SW-DP 0x4c013477," >&2
		echo "           so the USB path is the ONLY thing that selects the" >&2
		echo "           board -- resolve YOUR board's from:" >&2
		echo "               labgrid-client -p <your-bench-place> show" >&2
		echo "           (the swd resource's USB path) and export exactly that" >&2
		echo "           value, e.g.:" >&2
		echo "               export AEN_OPENOCD_USB_LOCATION=<path from the show above>" >&2
		return 2
	fi
	if ! command -v openocd >/dev/null 2>&1; then
		echo "bench-env: 'openocd' not found on PATH -- install OpenOCD." >&2
		return 2
	fi
	return 0
}

# --------------------------------------------------------------------
# The watchdog of the old program (alp-sdk#3293)
# --------------------------------------------------------------------
# It stands still while a debugger holds the core, but counts while J-Link
# programs the MRAM (tan-cli#1754: 464.5 to 471.3 ms for 96 KiB, 6 of 6 on an
# E1M-AEN803). So every script here that loads or writes through a debugger
# switches it off right after the halt, and checks that before the first
# write. The lines are those of `tan flash` (tan-cli python/tan/core/watchdog.py).
#
# Only the watchdog of the core that the session halts. The MRAM writers hold
# the other M55 too, and its watchdog stands still with it ("The other M55 core"
# below). The A32 keeps running, and its watchdogs are not touched.
#
# The J-Link session MUST run with `-ExitOnError 1`: without it J-Link goes on
# after a failed `verifybin`, and the gates stop nothing.
#
# The gates check two registers, not the halt. J-Link V9.74 goes on after a
# failed `h` also with `-ExitOnError 1` (V10.16 stops there; measured in
# tan-cli#1712). So the MRAM writers prove the halt in a read-only session of its
# own first (bench_wdt_halt_check), as `tan flash` does. WHAT IS LEFT, here and
# in tan: if the halt works in that session and fails only in the write session,
# V9.74 writes while the old program runs, and the script reports it afterwards
# (exit 14).
#
# AEN_WDT_BASE is the address as each M55 sees its own watchdog; the source is
# metadata/socs/alif/ensemble/e8.json, `cores[].watchdog`
# (tests/scripts/test_bench_watchdog_off.py compares them). Never use a Secure
# alias here. Not overridable: these lines write to this address.
AEN_WDT_BASE=0x40100000
# LOAD gets a value that no reset and no program puts there, as proof that the
# writes arrived. 0xFFFFFFFF is its value after a restart of the chip.
AEN_WDT_MARKER=0xF15A3C2D
AEN_WDT_LOAD_AT_RESET=0xFFFFFFFF
# Exit code of every script here when the halt or the watchdog is not proven.
AEN_WDT_EXIT=14
# J-Link's `exit` lets a halted core run on. SEGGER documents this command string
# for that ("J-Link Command Strings", SetRestartOnClose: "specifies whether the
# J-Link restarts/resumes target execution on close ... default is to restart").
# Measured in tan-cli#1743 with V9.74 and V10.16: sent behind `h`, the core is
# still halted 60 s later (`halt-check` in tan-cli
# python/tests/fixtures/jlink_transcripts/README.md); the next session without it
# lets the core run.
AEN_KEEP_HALTED="exec SetRestartOnClose = 0"
# Advice after a session that wrote. erase-storage.sh has another one. The first
# sessions of a writer do not forbid J-Link's own reset (bench_write_core_pin_lines).
AEN_WDT_NEXT_WRITTEN="keep the board switched on, do not reset it, and run this command again
   (if the core that writes does not answer then, J-Link itself can reset the board)"
# Advice after a session that wrote nothing. The MRAM can still be incomplete from an
# earlier flash, and then a power cycle would start that.
AEN_WDT_NEXT_NOT_WRITTEN="if an earlier flash of this board failed or was stopped, keep it switched on
   and only run this command again. Otherwise power-cycle the board, then run it again"
# The write session was good, but what the board does or holds now is not known: the
# read-back did not connect, or the other core is not proven to have started again.
AEN_OTHER_EXIT=15
# The exit code of a writer whose read-back failed: 3, or 15 if nothing could be read.
AEN_PROOF_EXIT=3

# _bench_wdt_reg <offset> -- the address of one register.
_bench_wdt_reg() { printf '0x%08X' $((AEN_WDT_BASE + $1)); }

# _bench_wdt_stop_lines <load-value> -- LOCK, CTRL = 0, INTCLR, ICSR.PENDNMICLR
# (an interrupt of the watchdog may be waiting), LOAD.
_bench_wdt_stop_lines() {
	printf 'w4 %s 0x1ACCE551\n' "$(_bench_wdt_reg 0xC00)"
	printf 'w4 %s 0x0\n' "$(_bench_wdt_reg 0x8)"
	printf 'w4 %s 0x1\n' "$(_bench_wdt_reg 0xC)"
	printf 'w4 0xE000ED04 0x40000000\n'
	printf 'w4 %s %s\n' "$(_bench_wdt_reg 0x0)" "$1"
}

# bench_wdt_off_lines -- J-Link lines for directly behind `h`: read DHCSR (the
# proof of the halt), read CTRL, switch the watchdog off. The Sleep lets a
# restart that was already requested come before the write.
bench_wdt_off_lines() {
	printf 'mem32 0xE000EDF0, 0x1\n'
	printf 'mem32 %s, 0x1\n' "$(_bench_wdt_reg 0x8)"
	_bench_wdt_stop_lines "$AEN_WDT_MARKER"
	printf 'Sleep 1000\n'
}

# bench_wdt_gate_lines <dir> -- J-Link lines for directly before the first
# `loadbin`. A `verifybin` that fails is what makes J-Link end the script, so it
# is a gate on two REGISTERS here, not a check of written MRAM (that use was
# removed, #2233). Puts the two files into <dir>.
bench_wdt_gate_lines() {
	local dir="$1"
	printf '\x00\x00\x00\x00' >"$dir/watchdog-ctrl.bin" || return 1
	printf '\x2D\x3C\x5A\xF1' >"$dir/watchdog-load.bin" || return 1
	printf 'verifybin %s %s\n' "$(bench_flowd_jlink_path "$dir/watchdog-ctrl.bin")" "$(_bench_wdt_reg 0x8)"
	printf 'verifybin %s %s\n' "$(bench_flowd_jlink_path "$dir/watchdog-load.bin")" "$(_bench_wdt_reg 0x0)"
	printf 'mem32 0xE000EDF0, 0x1\n'
}

# bench_wdt_written_lines restore | gate <dir> -- J-Link lines for behind the last
# `loadbin ..., noreset`: read LOAD, VALUE and CTRL. bench_wdt_check sees in them
# whether the core was reset during the write.
#   gate: for a session that boots the board next. A `verifybin` of LOAD ends the
#     script if the core was reset, before the reset lines boot the new data. The
#     file has a name of its own, so that it is not taken for the gate before.
#   restore: for a session without a reset. LOAD gets its value after a restart.
bench_wdt_written_lines() {
	printf 'mem32 %s, 0x3\n' "$(_bench_wdt_reg 0x0)"
	case "${1:-}" in
	restore)
		printf 'w4 %s %s\n' "$(_bench_wdt_reg 0x0)" "$AEN_WDT_LOAD_AT_RESET"
		;;
	gate)
		printf '\x2D\x3C\x5A\xF1' >"$2/watchdog-load-written.bin" || return 1
		printf 'verifybin %s %s\n' "$(bench_flowd_jlink_path "$2/watchdog-load-written.bin")" "$(_bench_wdt_reg 0x0)"
		;;
	*) return 1 ;;
	esac
}

# bench_wdt_after_lines <dir> -- J-Link lines for behind a `loadbin` WITHOUT
# `noreset`. It resets the core, so the old program can have run and started its
# watchdog. The same stop, wait and gates again: LOAD keeps the marker during the
# wait, so that a restart shows up (it changes LOAD, but leaves CTRL 0). Then
# LOAD gets its value after a restart. The files have names of their own, so that
# lost output cannot be taken for the gates before the load.
bench_wdt_after_lines() {
	local dir="$1"
	printf '\x00\x00\x00\x00' >"$dir/watchdog-ctrl-after.bin" || return 1
	printf '\x2D\x3C\x5A\xF1' >"$dir/watchdog-load-after.bin" || return 1
	_bench_wdt_stop_lines "$AEN_WDT_MARKER"
	printf 'Sleep 1000\n'
	printf 'verifybin %s %s\n' "$(bench_flowd_jlink_path "$dir/watchdog-ctrl-after.bin")" "$(_bench_wdt_reg 0x8)"
	printf 'verifybin %s %s\n' "$(bench_flowd_jlink_path "$dir/watchdog-load-after.bin")" "$(_bench_wdt_reg 0x0)"
	printf 'w4 %s %s\n' "$(_bench_wdt_reg 0x0)" "$AEN_WDT_LOAD_AT_RESET"
}

# _bench_wdt_halted <word> -- is <word> the DHCSR of a core that the debugger
# holds halted (C_DEBUGEN, C_HALT, S_HALT)? All ones is a debug port that does
# not answer.
_bench_wdt_halted() {
	[[ "$1" =~ ^[0-9A-Fa-f]{8}$ ]] && [ $((0x$1)) -ne $((0xFFFFFFFF)) ] &&
		[ $((0x$1 & 0x00020003)) -eq $((0x00020003)) ]
}

# _bench_wdt_halt_word <transcript> -- the first DHCSR word behind the last `h`.
_bench_wdt_halt_word() {
	awk '
	/J-Link>/ { cmd = $0; sub(/^.*J-Link>[ \t]*/, "", cmd); sub(/[ \t\r]+$/, "", cmd); if (cmd == "h") { h = 1; word = "" } next }
	h && word == "" && /E000EDF0 = / { word = $0; sub(/^.*E000EDF0 = /, "", word); word = substr(word, 1, 8) }
	END { print word }' "$1"
}

# _bench_wdt_held <transcript> -- the session halted the core, and J-Link took
# $AEN_KEEP_HALTED without an error and went on, so the core stays halted.
_bench_wdt_held() {
	_bench_wdt_halted "$(_bench_wdt_halt_word "$1")" && AEN_LINE="$AEN_KEEP_HALTED" awk '
	{ sub(/[ \t\r]+$/, "") }
	/J-Link>/ { if (on) next_cmd = 1; cmd = $0; sub(/^.*J-Link>[ \t]*/, "", cmd); on = cmd == ENVIRON["AEN_LINE"]; next }
	on && tolower($0) ~ /error|fail|unknown|not found|could not|cannot/ { bad = 1 }
	END { exit !(next_cmd && !bad) }' "$1"
}

# _bench_wdt_write_ap -- the access port of the core that $JLINK_DEVICE_FLASH
# names, so of the core that a write session halts. Nothing for another name.
# Addresses: tan-cli python/tan/core/probe_plan.py CORE_AP, openocd-ram-run.sh.
_bench_wdt_write_ap() {
	case "$JLINK_DEVICE_FLASH" in
	*_M55_HE) echo 0x00300000 ;;
	*_M55_HP) echo 0x00200000 ;;
	esac
}

# _bench_wdt_core_name <access port> -- for a message.
_bench_wdt_core_name() {
	case "$1" in
	0x00300000) echo "the M55-HE" ;;
	0x00200000) echo "the M55-HP" ;;
	"") echo "a core that the J-Link output does not identify" ;;
	*) echo "the core at access port $1" ;;
	esac
}

# _bench_wdt_pin_lines <access port> -- J-Link lines for before `connect`: attach
# to this core. With both M55 cores on, the generic device attaches to the M55-HP
# otherwise. These are the lines of `tan flash --ram` (tan-cli
# python/tan/core/ram_run.py ap_pin_lines, recorded with V9.74 and V10.16).
_bench_wdt_pin_lines() {
	[ -n "$1" ] || return 0
	printf 'exec InhibitConnectRetries = 1\nexec CORESIGHT_AddAP = Index=0 Type=AHB-AP Addr=%s\nexec CORESIGHT_SetIndexAHBAPToUse = 0\n' "$1"
}

# _bench_wdt_core_ap <transcript> -- the access port of the one core J-Link found,
# from its scan (`APAddr`), or from the pin lines if J-Link took them without an
# error and says that it used them. Nothing if that is not clear.
_bench_wdt_core_ap() {
	awk '
	{ sub(/[ \t\r]+$/, "") }
	/J-Link>/ {
		on = /J-Link>[ \t]*exec CORESIGHT_/
		if (on && /AddAP = Index=[0-9]+ .*Addr=0x[0-9A-Fa-f]+$/) {
			n = $0; sub(/^.*Index=/, "", n); sub(/ .*$/, "", n)
			a = $0; sub(/^.*Addr=0x/, "", a); pin[n] = a
		}
		next
	}
	on && tolower($0) ~ /error|fail|unknown|not found|could not|cannot/ { bad = 1 }
	/User specified AP map/ { used = 1 }
	/^AP\[[0-9]+\] \(APAddr 0x[0-9A-Fa-f]+\)/ {
		n = $0; sub(/^AP\[/, "", n); sub(/\].*$/, "", n)
		a = $0; sub(/^.*APAddr 0x/, "", a); sub(/\).*$/, "", a); scan[n] = a
	}
	/^AP\[[0-9]+\]: Core found/ {
		n = $0; sub(/^AP\[/, "", n); sub(/\].*$/, "", n)
		if (!(n in found)) { found[n] = 1; count++; core = n }
	}
	END {
		if (count != 1) exit
		if (core in scan) print "0x" toupper(scan[core])
		else if (used && !bad && (core in pin)) print "0x" toupper(pin[core])
	}' "$1"
}

# bench_wdt_halt_lines -- the read-only session for bench_wdt_halt_check, on the
# device of the write session, so on the same core. No reset, and nothing is
# written.
bench_wdt_halt_lines() {
	printf 'si SWD\nspeed %s\ndevice %s\nconnect\nh\nmem32 0xE000EDF0, 0x1\nexit\n' \
		"$JLINK_SPEED" "$JLINK_DEVICE_FLASH"
}

# bench_wdt_halt_check <tag> <dir> -- directly before the write session: hold the
# other M55 (alp-sdk#3331), run the lines above and judge DHCSR, then prove that
# the other M55 is still held. Returns 0 only if all of it is proven; 2 if the
# device profile did not connect; else AEN_WDT_EXIT. The caller must not start the
# write session on any other status than 0, nor open another session before it.
bench_wdt_halt_check() {
	local tag="$1" out="$2/halt-check.out" word
	_bench_other_core_hold "$tag" "$2" || return $?
	bench_wdt_halt_lines >"$2/halt-check.jlink" || return "$AEN_WDT_EXIT"
	bench_jlink_run -nogui 1 -ExitOnError 1 -CommanderScript "$2/halt-check.jlink" >"$out" 2>&1 || true
	if grep -qiE "Could not connect to the target device|Cannot connect to the probe/programmer" "$out"; then
		echo "!! $tag: $JLINK_DEVICE_FLASH profile FAILED to connect. NOTHING was written." >&2
		echo "   Transcript: $out" >&2
		return 2
	fi
	word="$(_bench_wdt_halt_word "$out")"
	if _bench_wdt_halted "$word"; then
		echo ">>> $tag: halt check good (DHCSR 0x$word)" >&2
		_bench_other_core_still_held
		return $?
	fi
	echo "!! $tag: STOPPED BEFORE THE WRITE -- NOTHING was written, no write session was" >&2
	echo "   started. It is not proven that the core halts (DHCSR ${word:-not read})." >&2
	grep -iE "could not be halted|failed to halt|could not find core" "$out" | head -3 >&2 || true
	echo "   NEXT: $AEN_WDT_NEXT_NOT_WRITTEN." >&2
	echo "   Transcript: $out" >&2
	return "$AEN_WDT_EXIT"
}

# bench_wdt_session_whole <tag> -- after bench_wdt_check: did J-Link come to the
# `exit` of the write session? With `-ExitOnError 1` it ends at a failed
# `loadbin`, so later images and a reset were not sent. A good read-back alone
# does not show that.
bench_wdt_session_whole() {
	[ "${AEN_WDT_LAST:-}" = exit ] && return 0
	AEN_PROOF_EXIT=3 # incomplete, whatever the read-back says
	echo "!! $1: the write session ended early, at '${AEN_WDT_LAST:-?}'. The written data may be" >&2
	echo "   incomplete, and later commands (also a reset) were not sent." >&2
	echo "   NEXT: $AEN_WDT_NEXT_WRITTEN." >&2
	return 1
}

# bench_flowd_race_state <write-transcript> -- for the race message of a script
# with the reset in its write session: what happened to the board.
bench_flowd_race_state() {
	if grep -qE 'J-Link>[[:space:]]*RSetType 2' "$1"; then
		echo "   The board HAS already been written and booted (the reset ran in the same" >&2
		echo "   session): this is a warning after the fact, not a block on the write." >&2
	else
		echo "   J-Link ended BEFORE the reset: the image in the MRAM may be incomplete," >&2
		echo "   and it was not started." >&2
	fi
}

# _bench_wdt_folders <command-file> <transcript> -- the folders of this run, one per
# line, as J-Link prints them.
_bench_wdt_folders() {
	local dir
	for dir in "$(dirname "$1")" "$(dirname "$2")" "${TMPDIR:-/tmp}" "${FLOWD_SCRATCH:-}" "$(dirname "$AEN_OTHER_CORE_PY")"; do
		[ -z "$dir" ] || printf '%s\n' "$(bench_flowd_jlink_path "$dir")"
	done
}

# bench_wdt_check <tag> <command-file> <transcript> -- after the session.
# Returns 0 only if the transcript shows, before the first `loadbin`, both gates
# good and after them a halted core, and, if the command file has the lines of
# bench_wdt_written_lines, also no reset during the write. Otherwise prints cause and
# next step and returns AEN_WDT_EXIT. "Nothing was written" is said only if
# J-Link's last command is one from before the first `loadbin` and shows an error.
# Sets AEN_WDT_STATE (good, refused, unproven, reset) and AEN_WDT_LAST, J-Link's
# last command.
bench_wdt_check() {
	local tag="$1" cmdfile="$2" out="$3" line
	local -a v=()
	# Prints: state, DHCSR word after the gates, last command, its error text,
	# does the command file read LOAD VALUE CTRL after the load, their values, did
	# J-Link reset the board on its own.
	# No `mapfile`: the bash 3.2 of macOS does not have it.
	# J-Link can reset the board on its own at `connect`. Then the other core may run
	# again, whatever the last look at it said (alp-sdk#3331).
	local resets
	resets="$(_bench_other_core_py resets)" || resets=""
	# J-Link prints the paths of its files. A folder `failsafe-board` is no error, so
	# the search for words of an error does not see the paths of this run.
	while IFS= read -r line; do v+=("$line"); done < <(AEN_RESETS="$resets" AEN_FOLDERS="$(_bench_wdt_folders "$cmdfile" "$out")" awk -v base="${AEN_WDT_BASE#0x}" '
	# Longest first. A name without a slash is no path: it stays in the line.
	function add_path(p,   i) {
		p = tolower(p); sub(/[\/\\]+$/, "", p)
		if (length(p) < 2 || p !~ /[\/\\]/) return
		for (i = ++paths; i > 1 && length(path[i - 1]) < length(p); i--) path[i] = path[i - 1]
		path[i] = p
	}
	# The line in small letters, without these paths. Only a whole name counts.
	function without_paths(text,   i, at, from, end) {
		text = tolower(text)
		for (i = 1; i <= paths; i++) {
			from = 1
			while (at = index(substr(text, from), path[i])) {
				at += from - 1; end = at + length(path[i]); from = at + 1
				if (at > 1 && substr(text, at - 1, 1) ~ /[a-z0-9_]/ || substr(text, end, 1) ~ /[a-z0-9_-]/) continue
				text = substr(text, 1, at - 1) " " substr(text, end)
			}
		}
		return text
	}
	BEGIN {
		words = split(ENVIRON["AEN_RESETS"], own, "\n")
		n = split(ENVIRON["AEN_FOLDERS"], folder, "\n")
		for (i = 1; i <= n; i++) add_path(folder[i])
		n = 0
	}
	{ sub(/\r$/, ""); sub(/[ \t]+$/, "") }
	FNR == NR {
		if ($0 ~ /^(loadbin|savebin|verifybin) /) {
			file = $0; sub(/^[a-z]+ +/, "", file); sub(/[, ]+0x[0-9A-Fa-f]+.*$/, "", file); add_path(file)
		}
		if ($0 == "mem32 0x" base ", 0x3") reads = 1
		if ($0 == "" || seen) next
		if ($0 ~ /^loadbin /) { seen = 1; next }
		before[$0] = 1
		if ($0 ~ /^verifybin .*watchdog-(ctrl|load)\.bin /) gate[++n] = $0
		next
	}
	/J-Link>/ {
		cmd = $0; sub(/^.*J-Link>[ \t]*/, "", cmd)
		if (cmd ~ /^loadbin/) loaded = 1
		if (cmd ~ /^RSetType/) asked = 1
		last = cmd; why = ""
		next
	}
	/Downloading file|.loadbin.:/ { loaded = 1 }
	# Up to the reset that this script asked for, also during the write.
	!asked && self == "" {
		for (i = 1; i <= words; i++) if (own[i] != "" && index(without_paths($0), own[i])) { self = $0; when = loaded ? "during" : "before" }
	}
	/Script processing completed/ { ended = 1 }
	tolower($0) ~ /error|fail|could not|cannot/ && without_paths($0) ~ /error|fail|could not|cannot/ { why = $0; if (!loaded) bad[last] = 1 }
	loaded && last == "mem32 0x" base ", 0x3" && index($0, base " = ") { regs = $2 == "=" ? $3 " " $4 " " $5 : "?" }
	loaded { next }
	$0 == "Verify successful." { good[last] = 1 }
	/E000EDF0 = / && good[gate[1]] && good[gate[2]] { word = $0; sub(/^.*E000EDF0 = /, "", word); word = substr(word, 1, 8) }
	END {
		if (!words) { why = "the list of J-Link'"'"'s own resets could not be read"; print "unproven" }
		else if (self != "" && loaded) { why = "J-Link reset the board on its own " when " the write: " self; print "unproven" }
		else if (n == 2 && good[gate[1]] && good[gate[2]] && !bad[gate[1]] && !bad[gate[2]]) print "good"
		else if (!loaded && ended && (last in before) && why != "") print "refused"
		else print "unproven"
		print word; print last; print why; print reads + 0; print regs; print (self != "") + 0
	}' "$cmdfile" "$out")
	local state="${v[0]:-unproven}" word="${v[1]:-}" last="${v[2]:-}" why="${v[3]:-}"
	local marker="${AEN_WDT_MARKER#0x}" regs="${v[5]:-}"
	if [ "$state" = good ] && ! _bench_wdt_halted "$word"; then
		state=unproven
		why="DHCSR ${word:-not read}: the core was not shown halted"
	fi
	# After an early end there is no read: bench_wdt_session_whole handles that.
	if [ "$state" = good ] && [ "${v[4]:-0}" = 1 ]; then
		if [ -z "$regs" ] && [ "$last" = exit ]; then
			state=unproven
			why="the registers of the watchdog after the write are not in the output"
		elif [ -n "$regs" ] && [ "$regs" != "$marker $marker 00000000" ]; then
			state=reset
		elif [[ "$last" == *watchdog-load-written.bin* ]]; then
			# J-Link ended at the gate behind the write
			if [ "$regs" = "$marker $marker 00000000" ]; then
				state=unproven
				why="J-Link ended at the check of the watchdog behind the write"
			else
				state=reset
			fi
		fi
	fi
	# shellcheck disable=SC2034 # read by erase-storage.sh
	AEN_WDT_STATE="$state"
	AEN_WDT_LAST="$last"
	AEN_SELF_RESET="${v[6]:-0}"
	# After a reset nobody knows if the other core is still halted: the last step looks.
	# `refused`: nothing was written, so the core is given back below as always.
	if [ "$AEN_OTHER_STATE" = writing ] && [ "$state" != refused ] &&
		{ [ "$state" = reset ] || [ "$AEN_SELF_RESET" = 1 ]; }; then
		AEN_OTHER_STATE=reset
	fi
	case "$state" in
	reset)
		echo "!! $tag: the core was reset or its watchdog ran WHILE J-Link wrote: LOAD VALUE" >&2
		echo "   CTRL of the watchdog are ${regs:-not read} after the write, not" >&2
		echo "   $marker $marker 00000000. The written data may be incomplete, or a mix" >&2
		echo "   of old and new data. Do not trust it." >&2
		if ! grep -q '^RSetType' "$cmdfile" ||
			{ [[ "$last" == *watchdog-load-written.bin* ]] && grep -q 'Script processing completed' "$out"; }; then
			echo "   This script sent no reset, but a restart of the chip may have started it." >&2
		else
			echo "   The session resets the board at its end, so it may have been started." >&2
		fi
		echo "   This script does not write again by itself. NEXT: $AEN_WDT_NEXT_WRITTEN." >&2
		;;
	good)
		echo ">>> $tag: the watchdog of the old program was off before the write" >&2
		if [ "$last" != "exit" ]; then
			echo "?? $tag: J-Link ended early, at '$last': ${why:-no error text}. Later lines, a reset too, were not sent." >&2
		elif grep -q '^RSetType' "$cmdfile"; then
			_bench_other_core_reset_sent
		fi
		return 0
		;;
	refused)
		echo "!! $tag: STOPPED BEFORE THE WRITE -- NOTHING was written. J-Link stopped at" >&2
		echo "   '$last': $why" >&2
		echo "   It must halt the core and switch off the watchdog of the old program first," >&2
		echo "   because that watchdog can restart the chip in the middle of the write." >&2
		echo "   NEXT: $AEN_WDT_NEXT_NOT_WRITTEN." >&2
		bench_other_core_nothing_written "$out"
		;;
	*)
		echo "!! $tag: NOT PROVEN that the core was halted and the watchdog of the old program" >&2
		echo "   was off for the write${why:+ ($why)}." >&2
		[[ "$why" != "J-Link reset the board on its own"* ]] ||
			echo "   J-Link had started to write. The other core may have run during it." >&2
		echo "   Data may have been written, so do not trust the board." >&2
		echo "   NEXT: $AEN_WDT_NEXT_WRITTEN." >&2
		;;
	esac
	echo "   Transcript: $out" >&2
	return "$AEN_WDT_EXIT"
}

# --------------------------------------------------------------------
# The other M55 core (alp-sdk#3331)
# --------------------------------------------------------------------
# "Other" = the M55 that the write session does not halt: the M55-HP, because
# $JLINK_DEVICE_FLASH names the M55-HE by default. Its program can restart the
# whole chip (`sys_reboot()`, a watchdog) in the middle of a write. So the MRAM
# writers hold it, as `tan flash` does (tan-cli#1825). The J-Link lines, the
# judge of the answers and the list of what is NOT MEASURED YET are in
# other_core.py. The order:
#
#   READ, HOLD, the halt check of the core that writes, READ, the write
#
# Only the last READ proves the hold. Nothing may open another session between it
# and the write. A port that gives no answer (3 READs agree) does not stop the
# write, because it is what a board without a program for that core may look like;
# the script warns then. Everything else that is not proven stops it.
#
# HOLD, RELEASE and the reset are measured on an E1M-AEN803, but all this together in
# only one real write with a script, flash-jlink.sh (alp-sdk#3331); the list is at the
# top of other_core.py.
#
# How it ends, by AEN_OTHER_STATE, in the EXIT trap at the latest:
#   held     nothing was written: RELEASE. Not if the core was halted before this
#            run: then it stays as it was
#   writing  the write failed, or nobody knows: it stays halted, and the script
#            says so. Its program could restart the chip, or be half written
#   good     the write is good, but no reset was sent: it stays halted too, since
#            its program may lie in the data that was written
#   reset    the reset pin was pulled, but the write is not proven good: only look
#            and say what the core does, never RELEASE
#   booted   the write is good and the reset pin was pulled. Bit 25 of DHCSR says if
#            the reset came to this core; the first read clears it:
#              halted, reset          RELEASE, then READ
#              halted, else           no RELEASE: the old program would run on changed
#                                     MRAM. Exit 15
#              not halted, reset      good
#              not halted, else       a warning, exit 15: maybe the old program runs
#              no answer              good if three looks agree and the boot list just
#                                     written has no program for this core: it has no
#                                     port then. Else exit 15
#   (empty)  the core gave no answer before the write, so nobody held it. If the new
#            boot list has a program for it, the reset makes this `reset` or `booted`
#
# In all of them: a good write ends with exit 15 while a write by another script is
# open, see the note below.
#
# A stop: the scripts wait for J-Link, then the last step runs with signals ignored,
# on the terminal, and then the script dies by the same signal, so that a loop around
# it stops too (see ram-run.sh). kill -9 leaves only the note file, which the next
# script that sources this file says.
#
# The generic device attaches to the M55-HP if both cores are on, and the end of
# that session lets it run on. So while the core is held, and before that (an
# earlier run may have left it halted), every session names the core that writes.
#
# NOT covered: Linux on the A32 can restart the chip too.
AEN_OTHER_CORE_PY="${AEN_OTHER_CORE_PY:-$(cd "$(dirname "${BASH_SOURCE[0]:-$0}")" && pwd)/other_core.py}"
AEN_OTHER_STATE=""
AEN_OTHER_TAG=""
AEN_OTHER_DIR=""
# How many sessions there were: each one keeps its transcript.
AEN_OTHER_COUNT=0
# 1: the core was halted before this run.
AEN_OTHER_KEPT=0
# When ($SECONDS) J-Link was stopped or crashed, until the wait for the probe. After
# that the probe can leave USB and restart the chip some seconds later (measured by
# tan-cli, docs/setools.md).
AEN_JLINK_STOPPED=""
AEN_STOPPED_BY=""
AEN_EXIT_STEP=""
# yes, no or unknown: was the core reset since its DHCSR was read the last time?
AEN_OTHER_RESET=unknown
# 1: the look after the reset has been made; its answer is in AEN_OTHER_SAYS, _DHCSR
# and _RESET.
AEN_OTHER_LOOKED=0
# 1: J-Link itself reset the board in the write session. Bit 25 then does not say that
# the core started after the write.
AEN_SELF_RESET=0
# 1: the core gave no answer before the write, and the reset of this script is not proven.
# Bit 25 says nothing then either.
AEN_OTHER_BLIND=0
# 1: J-Link came to its end after the reset of this script.
AEN_OTHER_RESET_SENT=0
# yes, no or unknown: has the boot list that this script writes a program for the core?
AEN_OTHER_LISTED=unknown
# The note, see the table below. The write of this run: unknown, good or nothing. Empty:
# this script does not write.
AEN_OTHER_OWN=""
# 1: an earlier write by this same script is open.
AEN_OTHER_OWN_OPEN=0
# The other scripts whose writes are open, with a space between them.
AEN_OTHER_EARLIER=""
# held, silent, runs or reset-sent: what is known of the core.
AEN_OTHER_CORE=silent

# bench_other_core_list <json> -- the file that app-gen-toc has just made the boot list
# from. Without this call AEN_OTHER_LISTED stays unknown.
bench_other_core_list() {
	local core
	core="$(_bench_other_core_id)"
	AEN_OTHER_LISTED=unknown
	[ -z "$core" ] || AEN_OTHER_LISTED="$(_bench_other_core_py listed "$1" --core "$core")" || AEN_OTHER_LISTED=unknown
	AEN_OTHER_LISTED="${AEN_OTHER_LISTED%$'\r'}"
}

# THE NOTE -- a file for each probe, by its USB port; not in $TMPDIR, which can change.
# It says what the next script must know: which writes are open (not proven good), and if
# the core may be halted. Its lines: the process and the name of the script that wrote it,
# the core, the time, the write of that script (`unknown`: open; `good`; `nothing`: it
# wrote nothing), the core state (`held`, `silent`, `runs`, `reset-sent`), and the other
# scripts whose writes are open.
#
#   open writes      core  | the next script says  | erase-storage | ram-run     | a good write
#   -----------------------+-----------------------+---------------+-------------+-------------
#   a flash          held  | may be halted; stay   | refuses, 14   | refuses, 14 | by the last
#                          | on, no reset, run     |               |             | script of the
#                          | THAT flash again      |               |             | list: 0. By
#   a flash          other | the same, but not     | refuses, 14   | refuses, 14 | another one:
#                          | halted                |               |             | 15, names the
#   only the erase   held  | may be halted; cut    | runs          | refuses, 14 | open ones
#                          | power, erase again    |               |             |
#   only the erase   other | the same, but not     | runs          | runs        |
#                          | halted                |               |             |
#   none             held  | may be halted; power  | runs          | refuses, 14 | 0
#                          | cycle                 |               |             |
#   none             reset-sent: only a trace, as in tan. Nobody says it, it stops nothing
#   none             silent, runs: no file
#
# ram-run.sh resets the board, so an open flash stops it too. `openocd-ram-run.sh
# --debug-off` does not: only `held` stops it (14).
#
# Every writer puts itself on the list before it writes, so kill -9 leaves the right note.
# Only a good write of the SAME script takes it off again. A flash and the erase both
# open: the advice is about the flash, because a power cut would start half-written data.
# "By the last script of the list: 0" is only so if the check of the other core is good
# too; else 15, as in the table above. A note that is empty or cut off counts as an open
# flash and a halted core. If it names no bench script for an open write, nobody can close
# that write: the text then says to repeat the last flash and delete the note.
_bench_other_core_note() {
	local key="${LG_SWD_PATH:-${LG_PLACE:-probe}}"
	echo "${XDG_STATE_HOME:-${HOME:-/tmp}/.local/state}/alp-sdk-bench/other-core-${key//[^A-Za-z0-9.-]/_}"
}

# _bench_other_core_note_write [core state] -- from AEN_OTHER_OWN, _EARLIER and _CORE.
_bench_other_core_note_write() {
	local note new=""
	note="$(_bench_other_core_note)"
	AEN_OTHER_CORE="${1:-$AEN_OTHER_CORE}"
	if [ "$AEN_OTHER_OWN" != unknown ] && [ -z "$AEN_OTHER_EARLIER" ]; then
		case "$AEN_OTHER_CORE" in
		silent | runs)
			rm -f "$note" 2>/dev/null || true
			return 0
			;;
		esac
	fi
	# In one step: a full disk must not empty the record of an open flash.
	{ mkdir -p "${note%/*}" && new="$(mktemp "${note%/*}/.new.XXXXXX")" &&
		printf '%s\n' "$$" "${0##*/}" "$(_bench_other_core_name)" "$(date '+%Y-%m-%d %H:%M')" \
			"$AEN_OTHER_OWN" "$AEN_OTHER_CORE" "$AEN_OTHER_EARLIER" >"$new" && mv -f "$new" "$note"; } 2>/dev/null || {
		[ -z "$new" ] || rm -f "$new" 2>/dev/null || true
		echo "?? $AEN_OTHER_TAG: cannot write $note, so the next script does not know what this one left." >&2
	}
}

# _bench_other_core_is_script <name> -- is it the name of a bench script? A cut off name
# is not.
_bench_other_core_is_script() {
	local dir="${AEN_OTHER_CORE_PY%/*}"
	[[ "$1" == *.sh && "$1" != */* ]] && {
		[ -f "$dir/$1" ] || [ -f "$dir/../../../examples/aen/aen-trace-runner/a32/release/$1" ] ||
			[ -f "$dir/../../../examples/aen/aen-trace-runner/probe/npu/$1" ]
	}
}

# _bench_other_core_note_damaged <open flashes> -- 0, with the next step, if one of them is
# no bench script: "run it again" would send the user in a circle.
_bench_other_core_note_damaged() {
	local name known="" damaged=0
	for name in $1; do
		if _bench_other_core_is_script "$name"; then
			known="${known:+$known, }$name"
		else
			damaged=1
		fi
	done
	[ "$damaged" = 1 ] || return 1
	echo "   The note is damaged and does not say which flash. Keep the board switched on," >&2
	echo "   do not reset it, and repeat the last flash." >&2
	[ -z "$known" ] || echo "   The note also names flashes that you must run again first: $known." >&2
	echo "   If that was good, delete this note:" >&2
	echo "   $(_bench_other_core_note)" >&2
}

# _bench_other_core_note_read -- sets AEN_NOTE_*. 0: it says something. _OPEN: all open
# writes, _FLASHES: without the erase. _WHO: the script, for a message.
_bench_other_core_note_read() {
	local note name
	note="$(_bench_other_core_note)"
	AEN_NOTE_PID="" AEN_NOTE_SCRIPT="" AEN_NOTE_NAME="" AEN_NOTE_WHEN="" AEN_NOTE_WRITE="" AEN_NOTE_CORE=""
	AEN_NOTE_OPEN="" AEN_NOTE_FLASHES=""
	[ -e "$note" ] || return 1
	{
		read -r AEN_NOTE_PID
		read -r AEN_NOTE_SCRIPT
		read -r AEN_NOTE_NAME
		read -r AEN_NOTE_WHEN
		read -r AEN_NOTE_WRITE
		read -r AEN_NOTE_CORE
		read -r AEN_NOTE_OPEN
	} <"$note" 2>/dev/null || true
	# The names must still be found with CRLF. The states must not: what is not exactly
	# right counts as an open write and a halted core.
	AEN_NOTE_SCRIPT="${AEN_NOTE_SCRIPT//$'\r'/}"
	AEN_NOTE_SCRIPT="${AEN_NOTE_SCRIPT:-unknown-script}"
	AEN_NOTE_WHO="$AEN_NOTE_SCRIPT"
	_bench_other_core_is_script "$AEN_NOTE_SCRIPT" || AEN_NOTE_WHO="an unknown script"
	AEN_NOTE_OPEN="${AEN_NOTE_OPEN//$'\r'/}"
	case "$AEN_NOTE_CORE" in
	silent | runs | reset-sent) ;;
	*) AEN_NOTE_CORE=held ;;
	esac
	case "$AEN_NOTE_WRITE" in
	good | nothing) ;;
	*) AEN_NOTE_OPEN="$AEN_NOTE_SCRIPT${AEN_NOTE_OPEN:+ $AEN_NOTE_OPEN}" ;;
	esac
	for name in $AEN_NOTE_OPEN; do
		[ "$name" = erase-storage.sh ] || AEN_NOTE_FLASHES="${AEN_NOTE_FLASHES:+$AEN_NOTE_FLASHES }$name"
	done
	[ "$AEN_NOTE_CORE" = held ] || [ -n "$AEN_NOTE_OPEN" ]
}

# _bench_other_core_note_start -- before a write: what the note of earlier runs says.
_bench_other_core_note_start() {
	local name
	AEN_OTHER_OWN=unknown
	AEN_OTHER_OWN_OPEN=0
	AEN_OTHER_EARLIER=""
	AEN_OTHER_CORE=silent
	_bench_other_core_note_read || return 0
	[ "$AEN_NOTE_CORE" != held ] || AEN_OTHER_CORE=held
	for name in $AEN_NOTE_OPEN; do
		if [ "$name" = "${0##*/}" ]; then
			AEN_OTHER_OWN_OPEN=1
		else
			AEN_OTHER_EARLIER="${AEN_OTHER_EARLIER:+$AEN_OTHER_EARLIER }$name"
		fi
	done
}

# _bench_other_core_wrote_nothing -- an earlier write by this script stays open.
_bench_other_core_wrote_nothing() {
	AEN_OTHER_OWN=nothing
	[ "$AEN_OTHER_OWN_OPEN" = 0 ] || AEN_OTHER_OWN=unknown
	_bench_other_core_note_write
}

# bench_other_core_say_note -- at the end of this file, so at the start of every
# bench script. Silent while the script that wrote the note is still running.
bench_other_core_say_note() {
	_bench_other_core_note_read || return 0
	! ps -ww -p "${AEN_NOTE_PID:-0}" -o args= 2>/dev/null | grep -qF -- "$AEN_NOTE_SCRIPT" || return 0
	if [ "$AEN_NOTE_CORE" = held ]; then
		echo "?? bench-env: $AEN_NOTE_WHO halted the ${AEN_NOTE_NAME:-other M55} of the board at this probe ($AEN_NOTE_WHEN)," >&2
		echo "   and no script has seen it start again since. It MAY STILL BE HALTED." >&2
	else
		echo "?? bench-env: a write to the board at this probe is not proven good ($AEN_NOTE_WHEN)." >&2
		if [ "$AEN_NOTE_CORE" = runs ]; then
			echo "   The ${AEN_NOTE_NAME:-other M55} is not halted: it was seen running after that." >&2
		else
			echo "   No script holds the ${AEN_NOTE_NAME:-other M55}: it gave no answer." >&2
		fi
	fi
	_bench_other_core_note_next
}

# _bench_other_core_note_next -- the next step and the file, by the last note_read.
_bench_other_core_note_next() {
	! _bench_other_core_note_damaged "$AEN_NOTE_FLASHES" || return 0
	if [[ "$AEN_NOTE_FLASHES" == *" "* ]]; then
		echo "   Several flashes may be incomplete. NEXT: keep the board switched on, do not reset it," >&2
		echo "   and run each of them again: ${AEN_NOTE_FLASHES// /, }." >&2
	elif [ -n "$AEN_NOTE_FLASHES" ]; then
		echo "   The flash by $AEN_NOTE_FLASHES may be incomplete. NEXT: keep the board switched on," >&2
		echo "   do not reset it, and run that flash again." >&2
	elif [ -n "$AEN_NOTE_OPEN" ]; then
		echo "   NEXT: cut the power of the module, then run that erase again ($AEN_NOTE_OPEN)." >&2
	elif [ "$AEN_NOTE_WRITE" = nothing ]; then
		echo "   That script wrote nothing, so a power cycle ends this." >&2
	else
		echo "   That flash was good, so a power cycle ends this." >&2
	fi
	if [ "$AEN_NOTE_CORE" = held ]; then
		echo "   If the board was off since then, delete this note:" >&2
	else
		echo "   If you have repaired the board in another way, delete this note:" >&2
	fi
	echo "   $(_bench_other_core_note)" >&2
}

# bench_other_core_refuse_note <tag> any|held|flash <what> -- not 0 while the core may be
# halted (`held`), while a flash is open (`flash`), or for both (`any`).
bench_other_core_refuse_note() {
	_bench_other_core_note_read || return 0
	case "$2:$AEN_NOTE_CORE:${AEN_NOTE_FLASHES:+open}" in
	held:held:* | any:held:* | flash:*:open | any:*:open) ;;
	*) return 0 ;;
	esac
	echo "!! $1: STOPPED. $3" >&2
	if [ "$AEN_NOTE_CORE" = held ]; then
		echo "   A note says that $AEN_NOTE_WHO halted the other M55 of this board." >&2
	else
		echo "   A note says that a flash of this board is not proven good." >&2
	fi
	_bench_other_core_note_next
	return "$AEN_WDT_EXIT"
}

# bench_read_connect_lines -- `connect` for a session that only reads with the generic
# device. It attaches to the M55-HP if both cores are on, and its end lets a halted
# core run on. So while the core may be halted it attaches to the core that writes.
bench_read_connect_lines() {
	! { _bench_other_core_note_read && [ "$AEN_NOTE_CORE" = held ]; } || _bench_wdt_pin_lines "$(_bench_wdt_write_ap)"
	echo connect
}

# bench_other_core_on_exit [function] -- the last step of a writer. The EXIT trap
# runs with the redirections of the command that was stopped, so the terminal is
# kept in descriptor 9. With these traps bash waits for J-Link before it ends.
# shellcheck disable=SC2120 # erase-storage.sh gives the function
bench_other_core_on_exit() {
	exec 9>&2
	AEN_EXIT_STEP="${1:-bench_other_core_end}"
	trap _bench_on_exit EXIT
	trap '_bench_stopped HUP 129' HUP
	trap '_bench_stopped INT 130' INT
	trap '_bench_stopped TERM 143' TERM
	trap 'AEN_STOPPED_BY=PIPE; exit 141' PIPE
}

_bench_stopped() {
	AEN_STOPPED_BY="$1"
	AEN_JLINK_STOPPED="$SECONDS"
	exit "$2"
}

_bench_on_exit() {
	trap '' INT TERM HUP PIPE
	{ BENCH_JLINK_LIMIT=75 "$AEN_EXIT_STEP" || true; } >&9 2>&9
	[ -n "$AEN_STOPPED_BY" ] || return 0
	trap - EXIT "$AEN_STOPPED_BY"
	kill -"$AEN_STOPPED_BY" "$$"
	: # bash 3.2 (macOS) dies by the signal only when another command follows
}

# _bench_probe_settle -- before the next session after a stopped J-Link: until the
# probe came back and stayed on USB for 3 s, or did not leave for 10 s after the
# stop; at most 16 s. The rule and the times are those of `tan`.
_bench_probe_settle() {
	local at="$AEN_JLINK_STOPPED" root="${BENCH_JLINK_SYSFS_ROOT:-/sys/bus/usb/devices}" left=0 back="" now
	[ -n "$at" ] || return 0
	AEN_JLINK_STOPPED=""
	echo ">>> $AEN_OTHER_TAG: J-Link was stopped, so the probe may restart: waiting for it, at most 16 s" >&2
	while :; do
		now=$((SECONDS - at))
		[ "$now" -lt 16 ] || return 0
		if [ -z "${LG_SWD_PATH:-}" ] || [ ! -d "$root" ] || [ -d "$root/$LG_SWD_PATH" ]; then
			if [ "$left" = 1 ]; then
				back="${back:-$now}"
				[ $((now - back)) -lt 3 ] || return 0
			else
				[ "$now" -lt 10 ] || return 0
			fi
		else
			left=1
			back=""
		fi
		sleep 0.2
	done
}

# _bench_other_core_id -- for other_core.py. Nothing for a device that is not an
# M55 of the Ensemble E8.
_bench_other_core_id() {
	case "$JLINK_DEVICE_FLASH" in
	AE822*_M55_HE) echo m55_hp ;;
	AE822*_M55_HP) echo m55_he ;;
	esac
}

_bench_other_core_name() {
	case "$(_bench_other_core_id)" in
	m55_hp) echo "M55-HP" ;;
	m55_he) echo "M55-HE" ;;
	*) echo "other M55" ;;
	esac
}

# bench_write_core_pin_lines -- for a session with the generic device BEFORE the
# hold: attach to the core that writes. Without the line that forbids J-Link's own
# reset: a board whose core does not answer needs that reset, as before.
bench_write_core_pin_lines() { _bench_wdt_pin_lines "$(_bench_wdt_write_ap)" | sed 1d; }

_bench_other_core_py() { PYTHONIOENCODING=utf-8 python3 "$AEN_OTHER_CORE_PY" "$@"; }

# bench_other_core_lines -- for a dry run: the sessions around the write.
bench_other_core_lines() {
	local kind core
	core="$(_bench_other_core_id)"
	if [ -z "$core" ]; then
		echo "--- $JLINK_DEVICE_FLASH is not an M55 of the Ensemble E8: the script stops before the write (#3331) ---"
		return 0
	fi
	echo "--- the other core, $(_bench_other_core_name) (#3331): READ, HOLD, the halt check, READ, the write; RELEASE if nothing was written ---"
	for kind in read hold release; do
		echo "--- $kind ---"
		_bench_other_core_py lines "$kind" --core "$core"
	done
	echo "--- halt check of the core that writes ---"
}

# _bench_other_core_session read|hold|release -- sets AEN_OTHER_SESSION for the judge.
_bench_other_core_session() {
	local base rc=0
	_bench_probe_settle
	AEN_OTHER_COUNT=$((AEN_OTHER_COUNT + 1))
	base="$AEN_OTHER_DIR/other-core-$AEN_OTHER_COUNT-$1"
	AEN_OTHER_SESSION="1:$base.out"
	: >"$base.out"
	_bench_other_core_py lines "$1" --core "$(_bench_other_core_id)" >"$base.jlink" || return 0
	bench_jlink_run -nogui 1 -ExitOnError 1 -CommanderScript "$base.jlink" >"$base.out" 2>&1 || rc=$?
	AEN_OTHER_SESSION="$rc:$base.out"
}

# _bench_other_core_judge look|held|hold|release <session...> -- sets
# AEN_OTHER_SAYS, _WHY, _DHCSR, _BEFORE and _RESET.
_bench_other_core_judge() {
	local kind="$1" line
	shift
	AEN_OTHER_SAYS=not-proven
	AEN_OTHER_WHY="other_core.py gave no verdict"
	AEN_OTHER_DHCSR=""
	AEN_OTHER_BEFORE=""
	AEN_OTHER_RESET=unknown
	while IFS= read -r line; do
		line="${line%$'\r'}"
		case "$line" in
		state=*) AEN_OTHER_SAYS="${line#state=}" ;;
		reason=*) AEN_OTHER_WHY="${line#reason=}" ;;
		dhcsr=0x*) AEN_OTHER_DHCSR="${line#dhcsr=0x}" ;;
		before=0x*) AEN_OTHER_BEFORE="${line#before=0x}" ;;
		reset=*) AEN_OTHER_RESET="${line#reset=}" ;;
		esac
	done < <(_bench_other_core_py judge "$kind" --core "$(_bench_other_core_id)" "$@")
}

# _bench_other_core_look -- READ until the answers settle: AEN_OTHER_SAYS is then
# proven, no-answer or not-proven, and AEN_OTHER_SESSION the last READ.
_bench_other_core_look() {
	local -a looks=()
	while :; do
		_bench_other_core_session read
		looks+=("$AEN_OTHER_SESSION")
		_bench_other_core_judge look "${looks[@]}"
		[ "$AEN_OTHER_SAYS" = again ] || return 0
	done
}

_bench_other_core_refuse() {
	echo "!! $AEN_OTHER_TAG: STOPPED BEFORE THE WRITE -- NOTHING was written. It is not proven" >&2
	echo "   that the other core, the $(_bench_other_core_name), is halted: ${AEN_OTHER_WHY:-no reason given}." >&2
	echo "   Its program could restart the chip in the middle of the write." >&2
	echo "   NEXT: $AEN_WDT_NEXT_NOT_WRITTEN." >&2
	echo "   Transcripts: $AEN_OTHER_DIR/other-core-*.out" >&2
	return "$AEN_WDT_EXIT"
}

# _bench_other_core_hold <tag> <dir> -- READ and HOLD. 0: the core has taken the
# halt, or its port gives no answer. Else the caller must stop before the write.
_bench_other_core_hold() {
	AEN_OTHER_TAG="$1"
	AEN_OTHER_DIR="$2"
	AEN_OTHER_KEPT=0
	AEN_OTHER_LOOKED=0
	AEN_SELF_RESET=0
	AEN_OTHER_BLIND=0
	AEN_OTHER_RESET_SENT=0
	_bench_other_core_note_start
	if [ -z "$(_bench_other_core_id)" ]; then
		echo "!! $1: STOPPED BEFORE THE WRITE -- NOTHING was written. $JLINK_DEVICE_FLASH" >&2
		echo "   does not name an M55 of the Ensemble E8, so this script cannot tell which" >&2
		echo "   core it must hold during the write (alp-sdk#3331)." >&2
		return "$AEN_WDT_EXIT"
	fi
	# erase-storage.sh puts its own step in this place later, which calls the same.
	bench_other_core_on_exit
	_bench_other_core_look
	case "$AEN_OTHER_SAYS" in
	proven) ;;
	no-answer)
		echo "?? $1: WARNING: the $(_bench_other_core_name) gives no answer, so it is NOT held for the write." >&2
		echo "   That does not prove that it is off. If a program on it starts or wakes up now," >&2
		echo "   it can restart the chip in the middle of the write." >&2
		return 0
		;;
	*)
		_bench_other_core_refuse
		return $?
		;;
	esac
	! _bench_wdt_halted "$AEN_OTHER_DHCSR" || AEN_OTHER_KEPT=1
	# Before the session: a stop in the middle of it must not forget the core.
	AEN_OTHER_STATE=held
	_bench_other_core_note_write held
	_bench_other_core_session hold
	_bench_other_core_judge hold "$AEN_OTHER_SESSION"
	! _bench_wdt_halted "$AEN_OTHER_BEFORE" || AEN_OTHER_KEPT=1
	[ "$AEN_OTHER_SAYS" = halt-taken ] || {
		_bench_other_core_refuse
		return $?
	}
}

# _bench_other_core_still_held -- the last session before the write.
_bench_other_core_still_held() {
	if [ "$AEN_OTHER_STATE" != held ]; then # no answer from its port, see above
		_bench_other_core_note_write
		return 0
	fi
	_bench_other_core_session read
	_bench_other_core_judge held "$AEN_OTHER_SESSION"
	[ "$AEN_OTHER_SAYS" = held ] || {
		_bench_other_core_refuse
		return $?
	}
	echo ">>> $AEN_OTHER_TAG: the $(_bench_other_core_name) is held for the write (DHCSR 0x$AEN_OTHER_DHCSR)" >&2
	AEN_OTHER_STATE=writing
}

# bench_other_core_nothing_written [transcript] -- the write session sent no
# `loadbin`. Believed only if its transcript shows that; without one it never ran.
bench_other_core_nothing_written() {
	case "$AEN_OTHER_STATE:$AEN_OTHER_OWN" in
	writing:* | :unknown) ;;
	*) return 0 ;;
	esac
	if [ $# -gt 0 ]; then
		! grep -qE 'J-Link>[[:space:]]*loadbin |Downloading file' "$1" || return 0
		grep -q "Script processing completed" "$1" || return 0
	fi
	[ -z "$AEN_OTHER_STATE" ] || AEN_OTHER_STATE=held
	_bench_other_core_wrote_nothing
}

# _bench_other_core_reset_sent -- J-Link came to its end after the reset of this script. A
# core that gave no answer before the write is looked at too if the reset must start it.
_bench_other_core_reset_sent() {
	AEN_OTHER_RESET_SENT=1
	# Whatever an earlier note said: the reset frees a halted core.
	[ -n "$AEN_OTHER_STATE" ] || AEN_OTHER_CORE=silent
	case "$AEN_OTHER_STATE:$AEN_OTHER_LISTED" in
	writing:* | :yes) AEN_OTHER_STATE=reset ;;
	esac
}

# _bench_other_core_may_be_silent -- 0: after the good write and its reset, no answer of
# the core is what is expected: nothing in the new boot list starts it.
_bench_other_core_may_be_silent() {
	[ "$AEN_OTHER_LISTED" = no ] && [ "$AEN_OTHER_RESET_SENT" = 1 ] && [ "$AEN_SELF_RESET" = 0 ]
}

# bench_other_core_good [booted <transcript>] -- the write is proven good. `booted`: the
# script has just reset the board in a session of its own. Not 0: AEN_OTHER_EXIT, for the
# caller to end with. Then it must not open another session with the generic device.
bench_other_core_good() {
	local rc=0
	if [ "${1:-}" = booted ] && grep -qE 'J-Link>[[:space:]]*r[[:space:]]*$' "$2" &&
		grep -q "Script processing completed" "$2"; then
		_bench_other_core_reset_sent
	elif [ "${1:-}" = booted ] && [ "$AEN_OTHER_STATE:$AEN_OTHER_LISTED" = ":yes" ]; then
		# Nobody has read bit 25 before, so it can be from an old reset.
		AEN_OTHER_BLIND=1
		AEN_OTHER_STATE=reset
	fi
	AEN_OTHER_OWN=good
	_bench_other_core_note_write
	if [ "$AEN_OTHER_STATE" = reset ] || { [ -n "$AEN_OTHER_STATE" ] && [ "${1:-}" = booted ]; }; then
		AEN_OTHER_STATE=booted # until the end: a stop in here runs the last step
		_bench_other_core_after_reset release || rc="$AEN_OTHER_EXIT"
		AEN_OTHER_STATE=""
		[ "$rc" -eq 0 ] || {
			echo "   This script reads nothing more from the board (exit $rc): the end of such a session" >&2
			echo "   could let that core run on." >&2
		}
	elif [ -n "$AEN_OTHER_STATE" ]; then
		AEN_OTHER_STATE=good
	fi
	if [ "$rc" -eq 0 ] && [ -n "$AEN_OTHER_EARLIER" ]; then
		rc="$AEN_OTHER_EXIT"
		echo "!! $AEN_OTHER_TAG: ANOTHER WRITE IS STILL OPEN (exit $rc)." >&2
		_bench_other_core_next_good
	fi
	return "$rc"
}

# _bench_other_core_look_after_reset -- once, because the read clears bit 25. Again
# only after a stopped J-Link; a reset that was seen before stays seen.
_bench_other_core_look_after_reset() {
	local seen=no
	if [ "$AEN_OTHER_LOOKED" = 1 ]; then
		[ -n "$AEN_JLINK_STOPPED" ] || return 0
		seen="$AEN_OTHER_RESET"
	fi
	sleep 3 # until the ports answer again, as in bench_flowd_proof
	_bench_other_core_look
	[ "$seen" != yes ] || AEN_OTHER_RESET=yes
	[ "$AEN_SELF_RESET$AEN_OTHER_BLIND" = 00 ] || AEN_OTHER_RESET=unknown
	AEN_OTHER_LOOKED=1
}

# _bench_other_core_halted -- of the last look, which must be `proven`.
_bench_other_core_halted() { [ $((0x$AEN_OTHER_DHCSR & 0x00020002)) -ne 0 ]; }

# _bench_other_core_started -- the look proves that the reset came to the core and
# that it is not halted.
_bench_other_core_started() {
	[ "$AEN_OTHER_SAYS" = proven ] && [ "$AEN_OTHER_RESET" = yes ] && ! _bench_other_core_halted
}

# _bench_other_core_next_good -- the next step after a good write whose core is not proven
# to run.
_bench_other_core_next_good() {
	local name said flashes=""
	if [ -z "$AEN_OTHER_EARLIER" ]; then
		echo "   NEXT: the MRAM is complete, so power-cycle the board." >&2
		return 0
	fi
	for name in $AEN_OTHER_EARLIER; do
		[ "$name" = erase-storage.sh ] || flashes="${flashes:+$flashes, }$name"
	done
	if said="$(_bench_other_core_note_damaged "${flashes//,/}" 2>&1)"; then
		printf '%s\n' "   This write is good, but an earlier one was not proven good." "$said" >&2
		return 0
	fi
	echo "   This write is good, but an earlier one by ${flashes:-erase-storage.sh} was not proven good." >&2
	if [[ "$flashes" == *,* ]]; then
		echo "   NEXT: keep the board switched on, do not reset it, and run each of them again: $flashes." >&2
	elif [ -n "$flashes" ]; then
		echo "   NEXT: keep the board switched on, do not reset it, and run $flashes again." >&2
	else
		echo "   NEXT: cut the power of the module, then run that erase again." >&2
	fi
}

# _bench_other_core_after_reset release|look -- the reset pin should start both
# cores, also one that HOLD halted (measured without a write). `look`: the write is not
# proven good, so a halted core stays halted. 0: the core has started again, or it has
# no program in the new boot list and its port is silent.
_bench_other_core_after_reset() {
	local name bit
	name="$(_bench_other_core_name)"
	_bench_other_core_look_after_reset
	case "$AEN_OTHER_RESET" in
	yes) bit="the reset came to it" ;;
	no) bit="the reset did NOT come to it" ;;
	*) bit="it is not known if the reset came to it" ;;
	esac
	bit="$bit (DHCSR 0x$AEN_OTHER_DHCSR)"
	if [ "$AEN_OTHER_SAYS" = proven ] && _bench_other_core_halted; then
		if [ "$1" = look ]; then
			echo "!! $AEN_OTHER_TAG: THE $name STAYS HALTED after the reset, because the write is not proven" >&2
			echo "   good and its program could restart the chip or be half written." >&2
			echo "   NEXT: $AEN_WDT_NEXT_WRITTEN." >&2
			return 1
		fi
		if [ "$AEN_OTHER_RESET" = yes ]; then
			echo ">>> $AEN_OTHER_TAG: the $name was reset but is still halted, until a line says that it runs again" >&2
			_bench_other_core_release || return 1
			_bench_other_core_session read
			_bench_other_core_judge look "$AEN_OTHER_SESSION"
			[ "$AEN_OTHER_SAYS" = proven ] && ! _bench_other_core_halted && return 0
			_bench_other_core_note_write held
			echo "!! $AEN_OTHER_TAG: NOT PROVEN that the $name runs: ${AEN_OTHER_WHY:-DHCSR is 0x$AEN_OTHER_DHCSR}." >&2
		else
			echo "!! $AEN_OTHER_TAG: THE $name STAYS HALTED. The write is good, but $bit." >&2
			echo "   So it may still hold its old program, and this script does not let that run on" >&2
			echo "   the changed MRAM." >&2
		fi
		_bench_other_core_next_good
	elif _bench_other_core_started; then
		_bench_other_core_note_write runs
		echo ">>> $AEN_OTHER_TAG: the $name is not halted after the reset (DHCSR 0x$AEN_OTHER_DHCSR)" >&2
		return 0
	elif [ "$AEN_OTHER_SAYS" = proven ]; then
		echo "!! $AEN_OTHER_TAG: THE OLD PROGRAM OF THE $name MAY BE RUNNING on the changed MRAM: it is not" >&2
		echo "   halted, but $bit." >&2
		if [ "$1" = look ]; then
			echo "   It can restart the chip. NEXT: $AEN_WDT_NEXT_WRITTEN." >&2
		else
			_bench_other_core_next_good
		fi
	elif [ "$AEN_OTHER_SAYS" = no-answer ] && [ "$1" = release ] && _bench_other_core_may_be_silent; then
		_bench_other_core_note_write reset-sent
		echo ">>> $AEN_OTHER_TAG: the $name has no program in the new boot list and does not run: its debug port gives no answer." >&2
		return 0
	elif [ "$AEN_OTHER_SAYS" = no-answer ]; then
		if [ "$1" = release ] && [ "$AEN_OTHER_LISTED" = yes ]; then
			echo "!! $AEN_OTHER_TAG: THE $name GIVES NO ANSWER after the reset, but the new boot list has a program for it." >&2
			_bench_other_core_next_good
		else
			echo ">>> $AEN_OTHER_TAG: the $name gives no answer after the reset, as a core that no program uses." >&2
			echo "   That does not prove that it is off." >&2
			if [ "$1" = release ]; then
				[ "$AEN_OTHER_LISTED" = no ] ||
					echo "   This script does not know if the new boot list has a program for it." >&2
				_bench_other_core_next_good
			fi
		fi
	else
		echo "?? $AEN_OTHER_TAG: NOT KNOWN what the $name does after the reset: $AEN_OTHER_WHY." >&2
		[ "$1" = look ] || _bench_other_core_next_good
	fi
	return 1
}

# _bench_other_core_release -- RELEASE, for a core that the look before has proven
# to be the right one and halted: DHCSR is written to no other one.
_bench_other_core_release() {
	local name
	name="$(_bench_other_core_name)"
	_bench_other_core_session release
	_bench_other_core_judge release "$AEN_OTHER_SESSION"
	if [ "$AEN_OTHER_SAYS" = free ]; then
		_bench_other_core_note_write runs
		echo ">>> $AEN_OTHER_TAG: the $name runs again" >&2
		return 0
	fi
	_bench_other_core_may_be_halted
}

_bench_other_core_may_be_halted() {
	echo "!! $AEN_OTHER_TAG: the $(_bench_other_core_name) MAY STILL BE HALTED. This script halted it, and it is not proven" >&2
	echo "   that it runs again: ${AEN_OTHER_WHY:-no reason given}." >&2
	echo "   NEXT: $AEN_WDT_NEXT_NOT_WRITTEN." >&2
	echo "   Transcripts: $AEN_OTHER_DIR/other-core-*.out" >&2
	return 1
}

# _bench_other_core_undo -- nothing was written: give the core back.
_bench_other_core_undo() {
	echo ">>> $AEN_OTHER_TAG: the $(_bench_other_core_name) may be halted until a line says that it runs again" >&2
	_bench_other_core_look
	if [ "$AEN_OTHER_SAYS" != proven ]; then
		_bench_other_core_may_be_halted
	elif ! _bench_other_core_halted; then
		_bench_other_core_note_write runs
		echo ">>> $AEN_OTHER_TAG: the $(_bench_other_core_name) runs (DHCSR 0x$AEN_OTHER_DHCSR)" >&2
	else
		_bench_other_core_release
	fi
}

# _bench_other_core_stop_words -- "stays halted" is only true while the probe does
# not restart the chip, and a stopped session may have come to its reset.
_bench_other_core_stop_words() {
	[ -n "$AEN_JLINK_STOPPED" ] || return 0
	echo "   The script or J-Link was stopped. Some seconds after such a stop the probe can" >&2
	echo "   restart the chip, and then both M55 cores may run, also with half-written data." >&2
}

# bench_other_core_end -- the last step of every writer, from its EXIT trap. The
# table is at the top of this section.
bench_other_core_end() {
	local state="$AEN_OTHER_STATE" name stays="STAYS HALTED" still="stays halted"
	AEN_OTHER_STATE=""
	name="$(_bench_other_core_name)"
	if [ -n "$AEN_JLINK_STOPPED" ]; then
		stays="MAY STILL BE HALTED"
		still="may still be halted"
	fi
	case "$state" in
	held)
		_bench_other_core_wrote_nothing
		if [ "$AEN_OTHER_KEPT" = 1 ]; then
			echo "?? $AEN_OTHER_TAG: the $name was halted before this run, so it $still." >&2
			_bench_other_core_stop_words
		else
			_bench_other_core_undo
		fi
		;;
	writing)
		echo "" >&2
		echo "!! $AEN_OTHER_TAG: THE $name $stays. This script halted it for the write, and the" >&2
		echo "   write failed or its result is not known. If its program ran on, it could" >&2
		echo "   restart the chip or run half-written data." >&2
		_bench_other_core_stop_words
		echo "   NEXT: $AEN_WDT_NEXT_WRITTEN." >&2
		;;
	good)
		echo "?? $AEN_OTHER_TAG: the $name $still, because this script sent no reset and its program" >&2
		echo "   may lie in the data that was written." >&2
		# Else good() has said the next step already.
		[ -n "$AEN_OTHER_EARLIER" ] || echo "   A power cycle starts it." >&2
		_bench_other_core_stop_words
		;;
	reset) _bench_other_core_after_reset look || true ;;
	booted) _bench_other_core_after_reset release || true ;;
	esac
}

# bench_flowd_proof_failed <what> [mismatch text] -- after a bad bench_flowd_proof.
bench_flowd_proof_failed() {
	if [ "$AEN_PROOF_EXIT" = 3 ]; then
		echo "!! READ-BACK PROOF FAILED -- ${2:-MRAM does NOT match $1.}"
		echo "   Do not treat this board as flashed."
		return 0
	fi
	echo "!! COULD NOT READ BACK $1. So it is not known what the MRAM holds now."
	# bench_wdt_session_whole says the rest, with the advice for an incomplete write.
	[ "${AEN_WDT_LAST:-}" = exit ] || return 0
	echo "   The write session itself reported no error."
	# For the later messages too. erase-storage.sh has an advice of its own.
	[ "$AEN_OTHER_TAG" = erase-storage ] || AEN_WDT_NEXT_WRITTEN="keep the board switched on, do not reset it, and do not unplug the probe. Find out
   why J-Link does not read the board (transcript above)"
	echo "   NEXT: $AEN_WDT_NEXT_WRITTEN."
}

# bench_openocd_wdt_tcl -- the watchdog lines for openocd-ram-run.sh, as Tcl procs:
#   alp_wdt_off -- behind alp_core_check, which proved the halt.
#   alp_wdt_check -- directly before load_image: CTRL 0, LOAD the marker, core
#     halted, else `alp-wdt: REFUSE <why>` and `shutdown error`, so that no
#     later -c command runs. An unreadable register refuses too.
#   alp_wdt_after -- behind load_image: LOAD as after a restart. CTRL stays 0.
# REFUSE and PASS are built at run time, as in bench_openocd_core_check_tcl.
bench_openocd_wdt_tcl() {
	local load ctrl intclr lock
	load="$(_bench_wdt_reg 0x0)"
	ctrl="$(_bench_wdt_reg 0x8)"
	intclr="$(_bench_wdt_reg 0xC)"
	lock="$(_bench_wdt_reg 0xC00)"
	cat <<-EOF
	proc alp_wdt_stop {why} {
		echo "alp-wdt: [string toupper refuse] \$why"
		shutdown error
		error "alp-wdt: stopped"
	}
	proc alp_wdt_read {addr} {
		if {[catch {mdw \$addr} out] || ![regexp {:[ \t]*(0x)?([0-9a-fA-F]+)} \$out -> pfx hex]} {
			alp_wdt_stop "could not read \$addr"
		}
		scan \$hex %x v
		return \$v
	}
	proc alp_wdt_off {} {
		echo [format "alp-wdt: before ctrl=0x%08X" [alp_wdt_read $ctrl]]
		if {[catch {
			mww $lock 0x1ACCE551
			mww $ctrl 0x00000000
			mww $intclr 0x00000001
			mww 0xE000ED04 0x40000000
			mww $load $AEN_WDT_MARKER
		} err]} { alp_wdt_stop "could not write: \$err" }
		sleep 1000
	}
	proc alp_wdt_check {} {
		set ctrl [alp_wdt_read $ctrl]
		set load [alp_wdt_read $load]
		set dhcsr [alp_wdt_read 0xE000EDF0]
		set got [format "ctrl=0x%08X load=0x%08X dhcsr=0x%08X" \$ctrl \$load \$dhcsr]
		if {\$ctrl != 0 || \$load != $AEN_WDT_MARKER || \$dhcsr == 0xFFFFFFFF || (\$dhcsr & $AEN_CORE_CHECK_DHCSR_S_HALT) == 0} {
			alp_wdt_stop \$got
		}
		echo "alp-wdt: [string toupper pass] \$got"
	}
	proc alp_wdt_after {} { mww $load $AEN_WDT_LOAD_AT_RESET }
	EOF
}

# bench_openocd_wdt_verdict <transcript> <context> -- the bash side. Returns 0
# only with the PASS line and no REFUSE line, else AEN_WDT_EXIT.
bench_openocd_wdt_verdict() {
	local out="$1" ctx="$2"
	if grep -aq '^alp-wdt: REFUSE ' "$out"; then
		echo "!! $ctx: the image was NOT loaded. The watchdog of the old program could not be" >&2
		echo "   switched off, and it can restart the chip during the load." >&2
		grep -a '^alp-wdt: REFUSE ' "$out" >&2
		echo "   NEXT: $AEN_WDT_NEXT_NOT_WRITTEN." >&2
		echo "   Transcript: $out" >&2
	elif ! grep -aqE "^alp-wdt: PASS ctrl=0x00000000 load=$AEN_WDT_MARKER " "$out"; then
		echo "!! $ctx: the image WAS loaded, but the output does not prove that the watchdog of" >&2
		echo "   the old program was off. Do not trust this run." >&2
		echo "   NEXT: $AEN_WDT_NEXT_NOT_WRITTEN." >&2
		echo "   Transcript: $out" >&2
	else
		return 0
	fi
	return "$AEN_WDT_EXIT"
}

# Core-state gate for openocd-ram-run.sh (alp-sdk#3201).
#
# Flow C over OpenOCD does NOT reset the core. An earlier version of the script
# wrote DEMCR VC_CORERESET + AIRCR SYSRESETREQ before load_image
# (alp-sdk#2422) and assumed the core was reset. Measured on an E1M-AEN803
# bench unit, DPIDR 0x4c013477, OpenOCD 0.12.0, 2026-12-20:
# AIRCR.SYSRESETREQ is ignored on BOTH M55 cores (HE AP 0x00300000 and HP AP
# 0x00200000), halted or running. AIRCR reads 0xFA050000 right after the
# write (bit 2 never latches), DHCSR (0x00130003 on the halted HE) and PC
# (0x00000ED2) are unchanged, and OpenOCD logs no reset. #2422 arm G (0/3) is
# unexplained. Because of this, an HE left in HardFault by an earlier run
# (xPSR 0x21000003, SHCSR 0x000f000c) got the next image loaded on top of it,
# and that image ran in Handler mode (false MPU / !arch_is_in_isr() asserts,
# or an empty console).
#
# The script now loads only onto a core it has OBSERVED in a clean state.
# alp_core_check halts the core and reads, up to AEN_CORE_CHECK_ATTEMPTS times:
#   DHCSR (0xE000EDF0)  S_HALT bit 17 = 1, S_LOCKUP bit 19 = 0, S_SDE bit 20 = 1
#   DSCSR (0xE000EE08)  CDS bit 16 = 1                 -- core in Secure state
#                       (a clean parked HE reads 0x00030000: CDS=1, SBRSEL=1)
#   IPSR = reg xPSR & 0x1FF = 0 and ICSR (0xE000ED04) VECTACTIVE [8:0] = 0
#   SHCSR (0xE000ED24) & 0x00000DBF = 0 -- no exception ACTIVE: MEMFAULT(0)
#        BUSFAULT(1) HARDFAULT(2) USGFAULT(3) SECUREFAULT(4) NMI(5) SVCALL(7)
#        MONITOR(8) PENDSV(10) SYSTICK(11). The ENA bits 16-19 are NOT checked:
#        the SES park stub sets them (SHCSR 0x000f0000 on a clean park).
#   NVIC IABR0..15 (0xE000E300..0xE000E33C) all 0 -- no interrupt active
# Sticky failures cannot clear by letting the core run on, so they refuse at
# once: S_LOCKUP, SHCSR HARDFAULTACT (bit 2) or NMIACT (bit 5), IPSR 2 (NMI) or
# 3 (HardFault). Any other failure (a halt that landed in an ordinary ISR or
# PendSV, say) resumes the core, sleeps 30 ms and tries again. All attempts
# failing, or a register that cannot be read, also refuses (fail closed).
# Every read is an SCS register (0xE000xxxx) or a core register; nothing in
# 0x50000000..0x57FFFFFF.
#
# After a pass the script, in the same session and before resume, turns
# SysTick off, clears NVIC enable/pending, PendSV/SysTick pending, the MPU
# enable (Secure bank), VTOR, the stack limits and the exception masks, loads
# the image, and re-reads VECTACTIVE/SHCSR/IABR (alp_core_postload_check). It
# does NOT reset peripherals, DMA, clocks or caches: a display controller still
# raising IRQ 333, for example, storms the new image as soon as it enables
# that IRQ.
AEN_CORE_CHECK_ATTEMPTS=8
AEN_CORE_CHECK_IPSR_MASK=0x000001FF
AEN_CORE_CHECK_VECTACTIVE_MASK=0x000001FF
AEN_CORE_CHECK_SHCSR_ACTIVE_MASK=0x00000DBF
AEN_CORE_CHECK_SHCSR_STICKY_MASK=0x00000024
AEN_CORE_CHECK_DHCSR_S_HALT=0x00020000
AEN_CORE_CHECK_DHCSR_S_LOCKUP=0x00080000
AEN_CORE_CHECK_DHCSR_S_SDE=0x00100000
AEN_CORE_CHECK_DSCSR_CDS=0x00010000
AEN_CORE_CHECK_EXIT=6
AEN_CORE_CHECK_LOADED_EXIT=7
# DHCSR C_DEBUGEN (bit 0) and S_HALT (bit 17), for --debug-off below.
AEN_DHCSR_DEBUG_MASK=0x00020001

# bench_openocd_core_check_tcl — print the Tcl that defines the in-session
# procs openocd-ram-run.sh runs. They have to live inside the OpenOCD session:
# a second session would leave the core free between the check and the load.
#   alp_core_check -- the gate before load_image. Each attempt echoes one
#     `alp-core-check: attempt=N dhcsr=... dscsr=... xpsr=... pc=... icsr=...
#     shcsr=... iabr=...` line (iabr = IABR0..15 OR-ed), then a retry line, or
#     `alp-core-check: PASS attempt=N`, or `alp-core-check: REFUSE <reasons>`.
#   alp_core_postload_check -- after load_image, before resume: re-reads
#     VECTACTIVE/SHCSR/IABR; `alp-core-check: UNSTABLE <reasons>` on a mismatch.
# REFUSE and UNSTABLE both clear DEMCR.VC_CORERESET (`mww 0xE000EDFC
# 0x01000000`) and run `shutdown error`, so no later -c command runs (on
# REFUSE that includes load_image; on UNSTABLE, resume). An unreadable
# register stops the same way (fail closed): mdw/reg return their text as the
# Tcl result only on OpenOCD >= 0.11 (checked once on OpenOCD 0.12.0's Jim).
# The PASS/REFUSE/UNSTABLE tokens are built at run time with `string toupper`,
# so no literal appears in the -c text OpenOCD echoes at debug_level 3.
bench_openocd_core_check_tcl() {
	cat <<-EOF
	set alp_core_check_tok refuse
	proc alp_core_check_stop {why} {
		global alp_core_check_tok
		echo "alp-core-check: [string toupper \$alp_core_check_tok] \$why"
		catch {mww 0xE000EDFC 0x01000000}
		shutdown error
		error "alp-core-check: stopped"
	}
	proc alp_core_check_read {src} {
		if {[catch {eval \$src} out]} { set out "" }
		if {![regexp {:[ \t]*(0x)?([0-9a-fA-F]+)} \$out -> pfx hex]} {
			alp_core_check_stop "could not read: \$src returned '[string trim \$out]'"
		}
		scan \$hex %x v
		return \$v
	}
	proc alp_core_check_iabr {} {
		set all 0
		set nz {}
		for {set n 0} {\$n < 16} {incr n} {
			set v [alp_core_check_read [format "mdw 0x%08X" [expr {0xE000E300 + 4 * \$n}]]]
			set all [expr {\$all | \$v}]
			if {\$v != 0} { lappend nz [format "IABR%d=0x%08X" \$n \$v] }
		}
		return [list \$all \$nz]
	}
	proc alp_core_check {} {
		global alp_core_check_tok
		set alp_core_check_tok refuse
		set fail {}
		for {set attempt 1} {\$attempt <= $AEN_CORE_CHECK_ATTEMPTS} {incr attempt} {
			catch {halt}
			set dhcsr [alp_core_check_read {mdw 0xE000EDF0}]
			set dscsr [alp_core_check_read {mdw 0xE000EE08}]
			set xpsr [alp_core_check_read {reg xPSR force}]
			set pc [alp_core_check_read {reg pc force}]
			set icsr [alp_core_check_read {mdw 0xE000ED04}]
			set shcsr [alp_core_check_read {mdw 0xE000ED24}]
			set ia [alp_core_check_iabr]
			set iabr [lindex \$ia 0]
			echo [format "alp-core-check: attempt=%d dhcsr=0x%08X dscsr=0x%08X xpsr=0x%08X pc=0x%08X icsr=0x%08X shcsr=0x%08X iabr=0x%08X" \$attempt \$dhcsr \$dscsr \$xpsr \$pc \$icsr \$shcsr \$iabr]
			set sticky {}
			set fail {}
			set ipsr [expr {\$xpsr & $AEN_CORE_CHECK_IPSR_MASK}]
			set act [expr {\$shcsr & $AEN_CORE_CHECK_SHCSR_ACTIVE_MASK}]
			set va [expr {\$icsr & $AEN_CORE_CHECK_VECTACTIVE_MASK}]
			if {(\$dhcsr & $AEN_CORE_CHECK_DHCSR_S_LOCKUP) != 0} { lappend sticky "DHCSR.S_LOCKUP set" }
			if {\$ipsr == 2 || \$ipsr == 3} { lappend sticky "IPSR=\$ipsr (NMI/HardFault)" } elseif {\$ipsr != 0} { lappend fail "IPSR=\$ipsr (want 0)" }
			if {(\$act & $AEN_CORE_CHECK_SHCSR_STICKY_MASK) != 0} { lappend sticky [format "SHCSR HARDFAULTACT/NMIACT 0x%08X" [expr {\$act & $AEN_CORE_CHECK_SHCSR_STICKY_MASK}]] }
			if {(\$act & ~$AEN_CORE_CHECK_SHCSR_STICKY_MASK) != 0} { lappend fail [format "SHCSR active bits 0x%08X (want 0)" [expr {\$act & ~$AEN_CORE_CHECK_SHCSR_STICKY_MASK}]] }
			if {(\$dhcsr & $AEN_CORE_CHECK_DHCSR_S_HALT) == 0} { lappend fail "DHCSR.S_HALT clear (core not halted)" }
			if {(\$dhcsr & $AEN_CORE_CHECK_DHCSR_S_SDE) == 0} { lappend fail "DHCSR.S_SDE clear (no Secure debug)" }
			if {(\$dscsr & $AEN_CORE_CHECK_DSCSR_CDS) == 0} { lappend fail "DSCSR.CDS clear (core not in Secure state)" }
			if {\$va != 0} { lappend fail "ICSR.VECTACTIVE=\$va (want 0)" }
			if {\$iabr != 0} { lappend fail "NVIC active: [join [lindex \$ia 1] { }]" }
			if {[llength \$sticky] != 0} {
				alp_core_check_stop "attempt \$attempt: sticky, cannot clear by running on: [join [concat \$sticky \$fail] {; }]"
			}
			if {[llength \$fail] == 0} {
				echo "alp-core-check: [string toupper pass] attempt=\$attempt"
				return
			}
			echo "alp-core-check: retry after attempt \$attempt: [join \$fail {; }]"
			catch {resume}
			sleep 30
		}
		alp_core_check_stop "no clean state in $AEN_CORE_CHECK_ATTEMPTS attempts; last: [join \$fail {; }]"
	}
	proc alp_core_postload_check {} {
		global alp_core_check_tok
		set alp_core_check_tok unstable
		set icsr [alp_core_check_read {mdw 0xE000ED04}]
		set shcsr [alp_core_check_read {mdw 0xE000ED24}]
		set ia [alp_core_check_iabr]
		set iabr [lindex \$ia 0]
		echo [format "alp-core-check: post-load icsr=0x%08X shcsr=0x%08X iabr=0x%08X" \$icsr \$shcsr \$iabr]
		set fail {}
		set va [expr {\$icsr & $AEN_CORE_CHECK_VECTACTIVE_MASK}]
		set act [expr {\$shcsr & $AEN_CORE_CHECK_SHCSR_ACTIVE_MASK}]
		if {\$va != 0} { lappend fail "ICSR.VECTACTIVE=\$va (want 0)" }
		if {\$act != 0} { lappend fail [format "SHCSR active bits 0x%08X (want 0)" \$act] }
		if {\$iabr != 0} { lappend fail "NVIC active: [join [lindex \$ia 1] { }]" }
		if {[llength \$fail] != 0} { alp_core_check_stop "after load_image, not resumed: [join \$fail {; }]" }
		echo "alp-core-check: [string toupper pass] post-load"
	}
	EOF
}

# bench_openocd_debug_off_tcl <hp|he> — print the Tcl that defines
# alp_debug_off, run by openocd-ram-run.sh --debug-off after `resume`
# (alp-sdk#3273). The argument is the core this session loaded.
#
# OpenOCD 0.12.0 sets DHCSR.C_DEBUGEN when it examines a core and never clears
# it, not even at shutdown. For both M55 cores, the loaded one first, the proc
# writes DBGKEY with every control bit 0 to DHCSR and reads it back:
#   alp-debug-off: core=M55-HE dhcsr=0x........
# A read-back with C_DEBUGEN (bit 0) or S_HALT (bit 17) set, a failed write or
# an unreadable register prints `alp-debug-off: FAILED <reasons>` and ends in
# `shutdown error`. Polling goes off first, so that OpenOCD does not touch the
# cores again. An HP session has not examined the HE (-defer-examine), and
# OpenOCD only writes to an examined core, so the HE is examined for it here.
# FAILED is built at run time, for the same reason as REFUSE above.
bench_openocd_debug_off_tcl() {
	local cores="{M55-HP alif.m55hp 0} {M55-HE alif.m55he 1}"
	[ "$1" = "he" ] && cores="{M55-HE alif.m55he 0} {M55-HP alif.m55hp 0}"
	cat <<-EOF
	proc alp_debug_off_core {name target examine} {
		if {\$examine} { \$target arp_examine }
		targets \$target
		mww 0xE000EDF0 0xA05F0000
		set out [mdw 0xE000EDF0]
		if {![regexp {:[ \t]*(0x)?([0-9a-fA-F]+)} \$out -> pfx hex]} { error "no DHCSR value in '\$out'" }
		scan \$hex %x v
		echo [format "alp-debug-off: core=%s dhcsr=0x%08X" \$name \$v]
		if {(\$v & $AEN_DHCSR_DEBUG_MASK) != 0} { error "C_DEBUGEN or S_HALT still set" }
	}
	proc alp_debug_off {} {
		set fail {}
		if {[catch {poll off} err]} { lappend fail "poll off: \$err" }
		foreach core {$cores} {
			if {[catch {alp_debug_off_core [lindex \$core 0] [lindex \$core 1] [lindex \$core 2]} err]} {
				lappend fail "[lindex \$core 0]: \$err"
			}
		}
		if {[llength \$fail] != 0} {
			echo "alp-debug-off: [string toupper failed] [join \$fail {; }]"
			shutdown error
			error "alp-debug-off: stopped"
		}
	}
	EOF
}

# bench_openocd_debug_off_verdict <transcript> [context] — the bash side: both
# cores must have a read-back line with the two bits clear. Returns 0, or
# AEN_CORE_CHECK_LOADED_EXIT (7): the image runs, but a debugger is still on.
bench_openocd_debug_off_verdict() {
	local out="$1" ctx="${2:-openocd-ram-run}" core line val bad=""
	for core in M55-HP M55-HE; do
		line=$(grep -a "^alp-debug-off: core=$core dhcsr=" "$out" | tail -n 1 || true)
		if ! [[ "$line" =~ dhcsr=(0x[0-9A-Fa-f]{8}) ]]; then
			bad="$bad $core: no DHCSR readback;"
			continue
		fi
		val="${BASH_REMATCH[1]}"
		if (( (val & AEN_DHCSR_DEBUG_MASK) != 0 )); then
			bad="$bad $core: DHCSR=$val, C_DEBUGEN or S_HALT set;"
		fi
	done
	if [ -z "$bad" ]; then
		echo ">>> $ctx: debug is off on both M55 cores" >&2
		return 0
	fi
	echo "!! $ctx: the image WAS loaded and resumed, but debug is NOT off:$bad" >&2
	grep -a '^alp-debug-off: FAILED ' "$out" >&2 || true
	echo "!! Do not count this run as one without a debugger. Transcript: $out" >&2
	return "$AEN_CORE_CHECK_LOADED_EXIT"
}

# bench_openocd_core_check_field <name> <line> — print the 0x........ value of
# ` name=` in an alp-core-check readback line.
bench_openocd_core_check_field() {
	printf '%s\n' "$2" | sed -E "s/.* $1=(0x[0-9A-Fa-f]{8}).*/\1/"
}

# bench_openocd_core_check_verdict <transcript> [context] [refused|unstable|loaded]
# — the bash side of the same gate, run on the OpenOCD transcript after the
# session. Re-applies the predicate above to the last `alp-core-check:
# attempt=...` line, and folds in any REFUSE/UNSTABLE line the Tcl printed, so
# a run whose gate went missing or disagreed is still caught. Returns 0 when
# the predicate holds. Otherwise the third argument picks message and code:
#   refused (default) -- the gate stopped OpenOCD before load_image: nothing
#       was loaded; prints the nRESET remedy, returns AEN_CORE_CHECK_EXIT (6).
#   unstable -- the post-load re-check stopped OpenOCD: the image WAS loaded
#       but NOT resumed; prints the remedy, returns AEN_CORE_CHECK_LOADED_EXIT (7).
#   loaded -- OpenOCD exited 0, so the image WAS loaded and resumed; also
#       requires a clean `post-load` line. On failure says the run cannot be
#       trusted, returns AEN_CORE_CHECK_LOADED_EXIT (7).
# A missing readback line fails too (fail closed).
bench_openocd_core_check_verdict() {
	local out="$1" ctx="${2:-openocd-ram-run}" mode="${3:-refused}"
	local line post="" dhcsr dscsr xpsr pc icsr shcsr iabr ipsr act va tok reasons="" summary=""
	line=$(grep -E 'alp-core-check: attempt=[0-9]+ dhcsr=0x[0-9A-Fa-f]{8} dscsr=0x[0-9A-Fa-f]{8} xpsr=0x[0-9A-Fa-f]{8} pc=0x[0-9A-Fa-f]{8} icsr=0x[0-9A-Fa-f]{8} shcsr=0x[0-9A-Fa-f]{8} iabr=0x[0-9A-Fa-f]{8}' "$out" 2>/dev/null | tail -n 1)
	if [ -z "$line" ]; then
		reasons="no 'alp-core-check: attempt=...' readback in the transcript"
	else
		dhcsr=$(bench_openocd_core_check_field dhcsr "$line")
		dscsr=$(bench_openocd_core_check_field dscsr "$line")
		xpsr=$(bench_openocd_core_check_field xpsr "$line")
		pc=$(bench_openocd_core_check_field pc "$line")
		icsr=$(bench_openocd_core_check_field icsr "$line")
		shcsr=$(bench_openocd_core_check_field shcsr "$line")
		iabr=$(bench_openocd_core_check_field iabr "$line")
		ipsr=$((xpsr & AEN_CORE_CHECK_IPSR_MASK))
		act=$((shcsr & AEN_CORE_CHECK_SHCSR_ACTIVE_MASK))
		va=$((icsr & AEN_CORE_CHECK_VECTACTIVE_MASK))
		if [ $((dhcsr & AEN_CORE_CHECK_DHCSR_S_HALT)) -eq 0 ]; then
			reasons="${reasons:+$reasons; }DHCSR.S_HALT clear (core not halted)"
		fi
		if [ $((dhcsr & AEN_CORE_CHECK_DHCSR_S_LOCKUP)) -ne 0 ]; then
			reasons="${reasons:+$reasons; }DHCSR.S_LOCKUP set"
		fi
		if [ $((dhcsr & AEN_CORE_CHECK_DHCSR_S_SDE)) -eq 0 ]; then
			reasons="${reasons:+$reasons; }DHCSR.S_SDE clear (no Secure debug)"
		fi
		if [ $((dscsr & AEN_CORE_CHECK_DSCSR_CDS)) -eq 0 ]; then
			reasons="${reasons:+$reasons; }DSCSR.CDS clear (core not in Secure state)"
		fi
		if [ "$ipsr" -ne 0 ]; then
			reasons="${reasons:+$reasons; }IPSR=$ipsr (want 0)"
		fi
		if [ "$va" -ne 0 ]; then
			reasons="${reasons:+$reasons; }ICSR.VECTACTIVE=$va (want 0)"
		fi
		if [ "$act" -ne 0 ]; then
			reasons="${reasons:+$reasons; }$(printf 'SHCSR active bits 0x%08X (want 0)' "$act")"
		fi
		if [ $((iabr)) -ne 0 ]; then
			reasons="${reasons:+$reasons; }NVIC IABR active ($iabr OR-ed)"
		fi
		summary="DHCSR=$dhcsr DSCSR=$dscsr xPSR=$xpsr (IPSR 0) ICSR=$icsr SHCSR=$shcsr IABR 0, PC=$pc"
	fi
	if [ "$mode" = "loaded" ]; then
		post=$(grep -E 'alp-core-check: post-load icsr=0x[0-9A-Fa-f]{8} shcsr=0x[0-9A-Fa-f]{8} iabr=0x[0-9A-Fa-f]{8}' "$out" 2>/dev/null | tail -n 1)
		if [ -z "$post" ]; then
			reasons="${reasons:+$reasons; }no 'alp-core-check: post-load ...' readback"
		elif [ $(($(bench_openocd_core_check_field icsr "$post") & AEN_CORE_CHECK_VECTACTIVE_MASK)) -ne 0 ] ||
			[ $(($(bench_openocd_core_check_field shcsr "$post") & AEN_CORE_CHECK_SHCSR_ACTIVE_MASK)) -ne 0 ] ||
			[ $(($(bench_openocd_core_check_field iabr "$post"))) -ne 0 ]; then
			reasons="${reasons:+$reasons; }post-load re-check not clean: ${post#*post-load }"
		fi
	fi
	for tok in REFUSE UNSTABLE; do
		if grep -q "alp-core-check: $tok " "$out" 2>/dev/null; then
			reasons="${reasons:+$reasons; }gate: $(grep "alp-core-check: $tok " "$out" | tail -n 1 | sed "s/.*alp-core-check: $tok //")"
		fi
	done
	if [ -z "$reasons" ]; then
		echo ">>> $ctx: core state verified before load: $summary${post:+; post-load re-check clean}" >&2
		return 0
	fi
	case "$mode" in
		loaded)
			cat >&2 <<-EOF
			!! UNTRUSTED RUN ($ctx): the image WAS loaded and resumed, but the
			   core-check readback is missing or inconsistent -- do not trust this
			   run's results (alp-sdk#3201).
			   Readback: ${line:-<none>}
			   Failed: $reasons
			   Transcript: $out
			EOF
			return "$AEN_CORE_CHECK_LOADED_EXIT"
			;;
		unstable)
			cat >&2 <<-EOF
			!! UNSTABLE ($ctx): the image WAS loaded but NOT resumed -- the core
			   state changed between the check and the end of the load (alp-sdk#3201).
			   Readback: ${line:-<none>}
			   Failed: $reasons
			EOF
			;;
		*)
			cat >&2 <<-EOF
			!! REFUSED ($ctx): the core is not in a clean state, so nothing was
			   loaded (alp-sdk#3201). This script does NOT reset the core.
			   Readback: ${line:-<none>}
			   Failed: $reasons
			   Loading now could run the new image in Handler mode: false MPU or
			   !arch_is_in_isr() asserts, or an empty console.
			EOF
			;;
	esac
	cat >&2 <<-EOF
	   Fix: pulse nRESET under your held labgrid reservation, on the J-Link
	   pinned to YOUR board's USB path (see bench_jlink_run, LG_PLACE):
	       r0
	       Sleep 200
	       r1
	   then run this script again. nRESET reboots the whole SoC (SE, HP and
	   HE); afterwards the HE is in whatever state the resident ATOC leaves it
	   (today the SES park stub, which passes this check). 'RSetType 2 / r / g'
	   also drives nRESET but was NOT verified to clear this state.
	   Transcript: $out
	EOF
	if [ "$mode" = "unstable" ]; then
		return "$AEN_CORE_CHECK_LOADED_EXIT"
	fi
	return "$AEN_CORE_CHECK_EXIT"
}

# bench_atoc_replace_guard <replace-atoc 0|1> <tag> [allowed-entry ...]
#
# GUARD (alp-sdk#2025) against the ATOC-replace hazard, shared by every
# helper that burns a freshly-generated `app-gen-toc` package: that package
# always contains exactly the app entries named in the JSON handed to it, and
# writing it -- whether over the SE-UART (`app-write-mram -c $SE_UART -p`,
# Flow A) or directly over SWD (`loadbin $PKG $ATOC_ADDR`, Flow D) -- burns
# the SAME signed ATOC structure at the SAME MRAM location either way (see
# docs/debugging-aen.md and docs/aen-bench-bringup.md: both call it "the
# signed ATOC the SE reads at boot"). `DEVICE` is the one entry SETOOLS is
# documented to preserve when a JSON omits it (docs/aen-provisioning.md
# section 4, "write an app-only ATOC ... don't overwrite the device config");
# every OTHER resident app entry NOT in the JSON you are about to burn is
# gone the instant the write lands -- no error, no SES warning (`[SES] ATOC
# ok` prints either way). This destroyed a live A32 Linux boot chain
# (`BOOTLOAD`/`A32_APP`/`HP_APP`/`HE_APP`) on an AEN EVK bench unit, 2026-09-07.
#
# Originally written into flash-run.sh alone for its own single ALP-HE entry
# (#2025); factored out here so every script that commits a TOC shares one
# guard instead of drifting copies. <allowed-entry ...> is the set of app
# entries THIS run is itself about to (re)write -- e.g. flash-run.sh passes
# ALP-HE, flash-run-dualcore.sh passes ALP-HP ALP-HE (its own legitimate
# two-entry write) -- so the guard fires only on a GENUINELY foreign resident
# entry, never on the script's own output.
#
# Queries resident state with SETOOLS' `maintenance -c $SE_UART -opt gettoc`
# -- a documented non-destructive TOC read (AUGD0005 Alif Security Toolkit
# User Guide v1.110.0, "Command line options (-opt)": gettoc "Returns the TOC
# information"), never a merge engine. Dumps it unconditionally, even under
# replace-atoc=1, so a run always leaves a record of what was resident
# immediately before a destructive write.
#
# Returns 0 to proceed, 5 to abort (could not verify what is resident, or a
# foreign entry would be delisted) unless replace-atoc=1 was passed.
bench_atoc_replace_guard() {
	local replace_atoc="$1" tag="$2"
	shift 2
	local allowed=("$@")

	# ${TMPDIR:-/tmp}, not a bare /tmp literal, so a test (or a host with a
	# non-default TMPDIR) can sandbox this. `tag` is a literal script name
	# (flash-run, flash-run-dualcore, ...), NOT run-unique -- three AEN
	# boards on this farm makes two concurrent runs of the
	# SAME script against DIFFERENT boards a real scenario, and a fixed path
	# let run A's write land between run B's redirect and B's read, so B
	# parsed A's board (reproduced: B printed A's clean table and returned
	# GUARD_RC=0 on a board that actually carried A32_APP + HE_APP -- the
	# exact #2025 loss through a new door). `mktemp` both makes the path
	# run-unique (its own randomised suffix, no two callers can collide) and
	# creates the file atomically (O_CREAT|O_EXCL under the hood), closing
	# the rm-then-open symlink-race window a predictable rm -f/`>` pair
	# leaves open. A directory `mktemp` cannot create in (unwritable TMPDIR)
	# fails here, which is the same "abort, do not guess" outcome the old
	# rm -f/existence-check pair gave for an unremovable stale file.
	#
	# RETENTION IS DELIBERATE, NOT A LEAK: this file is never removed on
	# any exit path (success or abort) -- it is the "always leaves a record
	# of what was resident immediately before a destructive write" audit
	# trail this guard exists to provide (see the function's own header
	# comment), and a run that PASSED is exactly the run whose pre-write
	# state you may later need to prove. Each run leaves one more
	# ${TMPDIR:-/tmp}/<tag>-atoc-before.<random>; periodically clean
	# TMPDIR by hand (see README.md's Quick start / troubleshooting).
	#
	# The X's MUST be trailing, no suffix after them (no ".log" here).
	# BSD/macOS mktemp requires the placeholder to be the literal end of
	# the template and fails EVERY call with a misleading "File exists"
	# on a mid-template placeholder (`...XXXXXX.log`) that GNU mktemp
	# tolerates -- measured on macOS CI: the guard aborted (exit 5) on
	# every single run, silently dead on that platform, fail-closed. GNU
	# mktemp's own --suffix flag is not the fix either: it does not exist
	# on BSD/macOS mktemp, so it would only move the same break.
	local before
	before=$(mktemp "${TMPDIR:-/tmp}/${tag}-atoc-before.XXXXXX") || {
		echo "!! ABORT ($tag): cannot create the pre-write ATOC transcript in ${TMPDIR:-/tmp}" >&2
		return 5
	}

	# rc tracks whether the query itself succeeded -- defaults to failed
	# (1) so the SE_UART-unset and maintenance-missing branches, which never
	# run a real query, fall straight into "unverified" below rather than
	# silently defaulting to a pass. A query that exits non-zero after
	# emitting partial table rows (e.g. a serial timeout mid-read) must also
	# land here, not decode as "ok" from the transcript text alone.
	local rc=1
	if [ -z "${SE_UART:-}" ]; then
		echo "GUARD: SE_UART is unset -- cannot query the resident ATOC via 'maintenance -opt gettoc'" >"$before" || return 5
	elif [ -x "$SETOOLS_DIR/maintenance" ]; then
		# Confirm the serial device that answers is actually the SES, not the
		# app console (e.g. on an AEN EVK bench unit, /dev/ttyUSB0 is SE-UART,
		# /dev/ttyUSB1 is the app console). BENCH-VERIFIED: a real
		# `getbanner` capture off an AEN EVK bench unit (2026-09-07) reads
		# " SES A1 v1.110.0 Mar  4 2026 19:06:23" after ANSI stripping --
		# docs/debugging-aen.md:548 is only a doc placeholder
		# ("SES <rev> v<version> <build date>"), not a transcript, and is
		# NOT the proof. A gettoc read off the wrong device is not a safe
		# verdict, so a missing/garbled banner also forces the query
		# unverified below.
		local banner banner_ok=1 banner_rc
		banner=$( ( cd "$SETOOLS_DIR" && ./maintenance -b "${SE_UART_BAUD:-57600}" -c "$SE_UART" -opt getbanner ) 2>&1 )
		banner_rc=$?
		# Real capture off an AEN EVK bench unit (2026-09-07), ANSI intact:
		#   ^[[94m SES A1 v1.110.0 Mar  4 2026 19:06:23 ^[[0m
		# Strip the ANSI FIRST, then match -- and the stripped line has a
		# LEADING SPACE (SETOOLS' own padding, not a terminal artifact), so
		# a bare `^SES` anchor rejects every real banner and aborts every
		# run on real hardware. Tolerate leading whitespace.
		printf '%s\n' "$banner" | sed -E 's/\x1b\[[0-9;?]*[a-zA-Z]//g' \
			| grep -qE '^[[:space:]]*SES [^[:space:]]+ v[^[:space:]]+' || banner_ok=0
		# getbanner exiting non-zero while still printing a well-formed
		# banner line must not read as ok -- same class as the gettoc rc fix
		# above (measured: getbanner rc=3 with a valid banner -> GUARD_RC=0
		# before this).
		[ "$banner_rc" -eq 0 ] || banner_ok=0
		( cd "$SETOOLS_DIR" && ./maintenance -b "${SE_UART_BAUD:-57600}" -c "$SE_UART" -opt gettoc ) >"$before" 2>&1
		rc=$?
		[ "$banner_ok" -eq 1 ] || rc=1
	else
		echo "GUARD: SETOOLS 'maintenance' tool not found in $SETOOLS_DIR -- cannot query the resident ATOC" >"$before" || return 5
	fi
	[ -f "$before" ] || return 5
	echo ">>> resident ATOC before this write ($before):" >&2
	cat "$before" >&2

	# SETOOLS emits ANSI codes on some terminals/versions -- not just SGR
	# colour (`...m`): a real capture also carries a cursor-show sequence
	# (`^[[?25h`), and an erase-in-line (`^[[K`) landing inside a Name cell
	# would otherwise survive an SGR-only strip and read as a foreign entry
	# (false-alarm direction). Strip any CSI sequence (ESC [ ... final-byte),
	# not just the `m`-terminated ones, before the awk table parse (also
	# matches read-update-log-proof.sh:150's own maintenance-read strip).
	# Also drop a trailing CR: SETOOLS on some hosts emits CRLF, and
	# `grep -qix "no atoc found on target device."` below is anchored with
	# `$`, so an untouched CR would make a genuinely blank board's "No ATOC"
	# line fail to match and read as unverified (GUARD_RC=5) instead.
	local stripped
	stripped=$(sed -E 's/\x1b\[[0-9;?]*[a-zA-Z]//g' "$before" | tr -d '\r')

	# Table rows look like "|   DEVICE |  CM0+  | 0x... | ... |" (docs/aen-provisioning.md
	# shows a real one) -- the Name column is the literal JSON key of whatever wrote it.
	# BENCH-VERIFIED against a real 9-row getbanner+gettoc capture off
	# an AEN EVK bench unit (2026-09-07): SETOOLS' colour wraps the WHOLE LINE
	# (`^[[94m |    DEVICE|...|`), not just the cell text, so the
	# ANSI-stripped row keeps a LEADING SPACE before the pipe. A bare `/^\|/`
	# anchor (no synthetic test fixture ever exercised this -- the test's
	# ANSI table colours only the cell, not the line) never matched a single
	# real row: `resident` silently computed empty on EVERY real coloured
	# transcript, aborting every run as "unverified" rather than ever
	# actually detecting -- or clearing -- a foreign entry.
	# Carries the CPU column (field 3, e.g. "CM0+"/"M55-HE"/"A32_0") alongside
	# the name, tab-separated -- the DEVICE/SERAM0/SERAM1 baseline exemption
	# below cross-checks it (a same-named row on the wrong CPU is never
	# baseline SE state, just a coincidentally-named app entry).
	local resident=()
	while IFS= read -r n; do
		resident+=("$n")
	done < <(printf '%s\n' "$stripped" | awk -F'|' '
		/^[ \t]*\|/ {
			name = $2; cpu = $3
			gsub(/^[ \t]+|[ \t]+$/, "", name)
			gsub(/^[ \t]+|[ \t]+$/, "", cpu)
			if (name != "" && name != "Name" && name !~ /^-+$/) print name "\t" cpu
		}')

	# BLOCKER review (alp-sdk#2262, second round): a `gettoc` read cut short
	# mid-download (a serial timeout after the SE has printed only its
	# first few rows) can still exit rc=0 with a valid banner and >=1 real
	# resident row -- e.g. just the two DEVICE rows plus SERAM0/SERAM1 that
	# precede any app entry in a real 9-row capture -- which the
	# `${#resident[@]} -gt 0` rule alone accepted as "ok", silently burning
	# over whatever app/A32-boot-chain entries the cut-off tail would have
	# shown (the exact 2026-09-07 hardware loss this guard exists to
	# close). Require structural completeness: the `| Name |` header row
	# AND a closing `+---+` separator strictly AFTER the last data row,
	# both, or it reads as unverified rather than ok.
	#
	# MEASURED (alp-sdk#2538, E1M-AEN803 serial 2026W36-0009, SES A1
	# v1.110.0): a stalled SE-UART read makes `maintenance -opt gettoc` exit 0
	# with a truncated table (4/7/8 rows, or header only), because the host
	# prints each row on arrival and the closing `+---+` line ONLY when the
	# 0xa8 end packet arrives. This rule is therefore the PRIMARY defence
	# against a stalled read. A closed port exits 1, and a complete table
	# followed by `[ERROR] ... readSerial reporting disconnected` is caught
	# only by the exit code, so a non-zero exit is still refused.
	#
	# THIRD review round: an earlier version of this check exempted a
	# transcript with NEITHER marker at all ("nothing to check completeness
	# against"), which reopened the exact same fail-open for any capture
	# that swallows BOTH the header and the separator -- noise eating the
	# top of the transcript while a timeout still cuts the tail leaves bare
	# DEVICE/SERAM rows with no markers either, a different SETOOLS
	# box-drawing style this parser has never seen carries none of its
	# expected glyphs, and SES boot-banner text interleaved by a mid-query
	# reset looks boxless too. There is no such exemption any more: a
	# transcript with no recognisable table structure at all is UNVERIFIED,
	# full stop -- it is never read as "ok" just because it also has no
	# markers to be torn. Mirrors scripts/aen_atoc.py's
	# `_is_table_structurally_complete` exactly -- same header/last-row/
	# last-separator line-number bookkeeping, no exemption on either side.
	local complete
	complete=$(printf '%s\n' "$stripped" | awk -F'|' '
		/^[ \t]*\+[-+]*\+[ \t]*$/ { any_sep = 1; last_sep = NR; next }
		/^[ \t]*\|/ {
			name = $2
			gsub(/^[ \t]+|[ \t]+$/, "", name)
			if (name == "" || name ~ /^-+$/) next
			if (name == "Name") { header = NR; next }
			last_row = NR
		}
		END {
			if (header == 0 || last_row == 0) { print "0"; exit }
			if (any_sep == 1 && last_sep > last_row) { print "1"; exit }
			print "0"
		}')

	# Caller-facing only (never affects `$complete`/`$query_status` above):
	# does this transcript carry ANY structural marker at all (a header row
	# or a box-drawing separator line)? Lets the unverified-refusal message
	# below tell a recognisable-but-torn table (had a header, lost its
	# footer -- "confirm by hand, then --replace-atoc" is the right remedy)
	# apart from a transcript with no recognised gettoc format at all
	# (mirrors scripts/aen_atoc.py's `table_has_structural_markers`).
	local has_markers
	has_markers=$(printf '%s\n' "$stripped" | awk -F'|' '
		/^[ \t]*\+[-+]*\+[ \t]*$/ { found = 1 }
		/^[ \t]*\|/ {
			name = $2
			gsub(/^[ \t]+|[ \t]+$/, "", name)
			if (name == "Name") found = 1
		}
		END { print (found ? "1" : "0") }')

	# Only trust the transcript's text when the query itself actually
	# succeeded (rc=0) -- an error line containing "no atoc" (e.g. "no ATOC
	# response from target") must not read as a genuinely empty board, and
	# anchor to SETOOLS' exact message rather than a bare substring match.
	# Tolerate leading/trailing whitespace around the "No ATOC" line the
	# same way the banner match above does -- SETOOLS' colour wrapping
	# demonstrably pads that line too (second #2262 review round's "top
	# open risk"); mirrors scripts/aen_atoc.py's `_NO_ATOC_STRIP_CHARS`.
	local query_status=unverified
	if [ "$rc" -eq 0 ]; then
		if printf '%s\n' "$stripped" | grep -qiE '^[[:space:]]*no atoc found on target device.[[:space:]]*$'; then
			query_status=empty
		elif [ "${#resident[@]}" -gt 0 ] && [ "$complete" = "1" ]; then
			query_status=ok
		fi
	fi

	# DEVICE plus the two SE firmware banks (SERAM0/SERAM1 -- one marked
	# "* SERAM0" as the currently-booted bank, docs/aen-se-services.md:194)
	# are baseline SE state, never touched by app-write-mram -p: only a
	# System Package update rewrites SERAM (docs/aen-se-services.md
	# section 0.1). Both real captures above show SERAM0/SERAM1 resident
	# alongside completely different app entries, confirming they are
	# independent of whatever app ATOC was last written -- without this
	# exemption the guard flags them as "extra" on EVERY real board,
	# unconditionally, which trains the operator to always pass
	# --replace-atoc (discovered validating the parser against the real
	# gettoc-BEFORE-2entry.txt capture, which must pass clean and instead
	# aborted before this fix).
	#
	# Cross-check the CPU column (both real captures show all three
	# baseline rows as "CM0+", and no app entry ever is): the exemption is
	# on (name, CPU), not name alone -- a row that merely happens to share
	# one of these names on a DIFFERENT core (measured: a synthesized
	# "SERAM1 | M55-HE | ..." row) is an app entry with a colliding name,
	# not SE firmware, and must still trip the guard.
	local extra=() entry name cpu a hit nbase
	for entry in "${resident[@]}"; do
		name="${entry%%$'\t'*}"
		cpu="${entry#*$'\t'}"
		nbase="${name#\* }"
		case "$nbase" in
		DEVICE | SERAM0 | SERAM1)
			[ "$cpu" = "CM0+" ] && continue
			;;
		esac
		hit=0
		for a in "${allowed[@]}"; do
			[ "$name" = "$a" ] && { hit=1; break; }
		done
		[ "$hit" -eq 0 ] && extra+=("$name")
	done

	if [ "$replace_atoc" -ne 1 ]; then
		if [ "$query_status" = unverified ]; then
			# LOW/BLOCKER review (#2262, third round): a transcript that
			# read rc=0 with a valid banner and parsed row(s), but matches
			# NEITHER structural marker at all, is not "a check that
			# failed" in the same sense as a missing maintenance binary or
			# a non-zero exit -- it is a shape this parser has never seen
			# and cannot vouch for (see the completeness-check comment
			# above). Say so plainly and ask for the transcript rather than
			# steering at --replace-atoc, which asserts a human already
			# confirmed what's resident -- nobody has, on this shape.
			if [ "$rc" -eq 0 ] && [ "${#resident[@]}" -gt 0 ] && [ "$has_markers" = 0 ]; then
				echo "!! ABORT ($tag): the resident ATOC read exited 0 with a valid banner and" >&2
				echo "   parsed row(s), but the transcript (see $before) matches no recognised" >&2
				echo "   gettoc table format -- no '| Name |' header, no '+---+' separator" >&2
				echo "   anywhere. This could be a genuine truncation that swallowed BOTH" >&2
				echo "   structural markers, a different SETOOLS box-drawing style this guard" >&2
				echo "   doesn't recognise yet, or SES boot-banner text interleaved by a" >&2
				echo "   mid-query reset. Refusing to burn rather than guess -- please file this" >&2
				echo "   transcript (see docs/aen-provisioning.md) so the parser can be taught" >&2
				echo "   the real shape. This is NOT the same situation --replace-atoc is for." >&2
				return 5
			fi
			echo "!! ABORT ($tag): could not read the resident ATOC via 'maintenance -c \$SE_UART -opt gettoc'" >&2
			echo "   (see $before). A fresh ATOC write REPLACES every app entry not in it, so" >&2
			echo "   writing blind risks silently delisting anything already on this board -- that is" >&2
			echo "   exactly how an AEN EVK bench unit lost its A32 Linux boot chain on 2026-09-07." >&2
			# The remedy depends on which flow got here, and naming the wrong
			# one is its own defect (alp-sdk#2187). On Flow A, $SE_UART IS the
			# transport: a failed query means confirm by hand and override.
			# On Flow D the query is opportunistic -- the flow never needs a
			# serial device -- so a set-but-unanswering $SE_UART is almost
			# always a stale value, and --replace-atoc is exactly the wrong
			# advice: it is the "I checked and still want to replace" opt-out,
			# and no check ran here. Steering an operator onto it builds the
			# habit flash-jlink.sh's own header says must never form.
			if [ "${BENCH_ATOC_FLOW:-A}" = D ]; then
				echo "   SE_UART is exported (${SE_UART:-<unset>}), so this took the query path -- but" >&2
				echo "   the query did not complete (the transcript above says which step failed;" >&2
				echo "   a missing SETOOLS 'maintenance' binary reaches this same abort), and Flow D" >&2
				echo "   does not need an SE-UART at all. The usual cause is a stale or wrong value" >&2
				echo "   rather than a board problem: raw /dev/ttyUSBn paths are enumeration-ordered," >&2
				echo "   and this bench has had its AEN SE-UART/app-console paths measured SWAPPED in" >&2
				echo "   a stale table (#2032/#2064)." >&2
				echo "   Two ways forward:" >&2
				echo "     1. point SE_UART at this slot's real SE-UART -- prefer LG_PLACE, which" >&2
				echo "        resolves it per-slot instead of by a raw path -- then re-run." >&2
				echo "     2. 'unset SE_UART' and re-run with --atoc-unqueryable, if this bench" >&2
				echo "        slot genuinely has no SE-UART wired." >&2
				echo "   NOT --replace-atoc: that flag asserts you checked what is resident, and" >&2
				echo "   on this path nothing was ever read." >&2
			else
				# LOW review (#2262, third round): align with alif_flash.py's
				# own unverified-refusal wording -- "then re-run with
				# --replace-atoc." alone reads as a routine next step; on a
				# pre-provisioned Alp Lab module an unverified read is
				# disproportionately likely to mean a factory bootloader is
				# still resident and unconfirmed, so name that risk instead
				# of leaving --replace-atoc looking like the default fix.
				echo "   Confirm by hand what is resident, then re-run with --replace-atoc only once you know it is safe to lose." >&2
				echo "   On a pre-provisioned Alp Lab module this can include a factory bootloader" >&2
				echo "   entry (see docs/aen-provisioning.md \"0.5 If your module came from Alp Lab\")." >&2
			fi
			return 5
		fi
		if [ "${#extra[@]}" -gt 0 ]; then
			echo "!! ABORT ($tag): this write REPLACES every app ATOC entry not in it -- it does NOT merge." >&2
			echo "   This board also carries: ${extra[*]}" >&2
			echo "   Writing now would SILENTLY DELIST ${extra[*]} -- no error, no SES warning" >&2
			echo "   (this destroyed the A32 Linux boot chain on an AEN EVK bench unit, 2026-09-07)." >&2
			# LOW review (#2262, second round): lead with "restore first",
			# not the destroy flag -- mirrors alif_flash.py's identical
			# generic-refusal wording fix.
			echo "   Capture/restore ${extra[*]} first (see docs/aen-provisioning.md) -- only pass" >&2
			echo "   --replace-atoc once you can restore ${extra[*]}, or if losing them is" >&2
			echo "   genuinely intended." >&2
			return 5
		fi
	fi
	return 0
}

# bench_flowd_atoc_guard <replace-atoc 0|1> <atoc-unqueryable 0|1> <tag> [allowed-entry ...]
#
# GUARD (alp-sdk#2027) -- the Flow D follow-up to bench_atoc_replace_guard
# above. flash-jlink.sh / flash-jlink-hp.sh / flash-jlink-mramxip.sh write
# the SAME replacing ATOC over SWD (`loadbin`) that Flow A writes over
# $SE_UART, but Flow D's whole premise is "J-Link only, no serial device
# required" (alp-sdk#2025/#2026) -- PR #2029 made that an EXPLICIT tradeoff
# instead of a silent one by requiring --atoc-unqueryable before writing when
# there is truly no way to check (see changelog.d/2025.md). This closes the
# other half of that tradeoff, without ever making $SE_UART a hard
# requirement of Flow D:
#
#   $SE_UART exported  -> the resident ATOC genuinely IS queryable on this
#                          bench slot (some are wired for one even though
#                          Flow D never NEEDS it) -- call the SAME shared
#                          guard, never a second, weaker copy of its logic.
#                          Its own internal checks (maintenance binary
#                          present, a well-formed banner, gettoc's own exit
#                          status) still apply: an exported-but-broken
#                          $SE_UART lands in bench_atoc_replace_guard's own
#                          "unverified" path exactly as it would for Flow A,
#                          and still refuses to write (exit 5).
#                          --atoc-unqueryable is IGNORED in this branch --
#                          it is an acknowledgement that no check ran, and
#                          one just did.
#                          What that refusal TELLS the operator differs by
#                          flow (alp-sdk#2187): Flow A is sent to
#                          --replace-atoc, because $SE_UART is its transport
#                          and a human confirming by hand is the only way
#                          past. Flow D is sent to fix-or-unset $SE_UART
#                          instead, because Flow D never needed the serial
#                          device and a stale value is the likely cause --
#                          naming --replace-atoc there would teach the
#                          checked-and-override flag as the cure for a check
#                          that never ran. Selected by $BENCH_ATOC_FLOW,
#                          which this function sets to D for the call.
#   $SE_UART unset      -> unchanged from #2029: --atoc-unqueryable is
#                          required (abort, exit 8, if it is missing), and
#                          either way this prints a one-line statement that
#                          the resident-ATOC check did NOT run and why -- a
#                          skipped check must never look like a passed one.
#
# Returns 0 to proceed; whatever bench_atoc_replace_guard returns (5 on its
# own abort) when $SE_UART is exported; 8 when $SE_UART is unset and
# --atoc-unqueryable was not passed.
bench_flowd_atoc_guard() {
	local replace_atoc="$1" unqueryable="$2" tag="$3"
	shift 3
	if [ -n "${SE_UART:-}" ]; then
		echo "GUARD ($tag): SE_UART is exported -- querying the resident ATOC before writing (alp-sdk#2027)." >&2
		# Tell the shared guard which flow it is speaking for, so its
		# "could not read the resident ATOC" abort names remedies that
		# apply here -- fix or unset $SE_UART -- instead of Flow A's
		# --replace-atoc, which asserts a check that did not run
		# (alp-sdk#2187). `local` scopes it to this call and restores
		# whatever an outer frame had, so it cannot leak into a later
		# Flow A guard in the same shell. It changes NO control flow:
		# the refusal, its exit status and every other branch are
		# untouched -- this selects message text only.
		local BENCH_ATOC_FLOW=D
		bench_atoc_replace_guard "$replace_atoc" "$tag" "$@"
		return $?
	fi
	if [ "$unqueryable" = "1" ]; then
		echo "GUARD ($tag): SE_UART is unset -- proceeding WITHOUT the resident-ATOC check (--atoc-unqueryable, alp-sdk#2027)." >&2
		return 0
	fi
	echo "!! REFUSING TO WRITE ($tag): this Flow D write REPLACES the entire ATOC." >&2
	echo "   SE_UART is not exported, so this script cannot enumerate what is" >&2
	echo "   currently resident before it writes -- any resident boot entry not" >&2
	echo "   named in the config below (an A32 boot chain, an HP app, a diagnostic" >&2
	echo "   image) is silently DELISTED, and the SES prints '[SES] ATOC ok'" >&2
	echo "   afterwards with no warning (issue #2025)." >&2
	echo "   Two ways forward:" >&2
	echo "     1. export SE_UART=<device> if this bench slot has one wired -- the" >&2
	echo "        guard above then queries the resident ATOC automatically (#2027)," >&2
	echo "        exactly like Flow A." >&2
	echo "     2. pass --atoc-unqueryable to acknowledge there is no SE-UART on" >&2
	echo "        this bench slot and proceed without the check." >&2
	return 8
}

# --------------------------------------------------------------------
# Flow D sector-padded MRAM write + fresh-session savebin proof (alp-sdk#2233)
# --------------------------------------------------------------------
#
# TWO MEASURED DEFECTS (2026-09-19, see the issue):
#
#   1. SEGGER's built-in AE822FA0E5597LS0_M55_HE loader always erases and
#      reprograms WHOLE 16 KiB (0x4000) sectors, never just the bytes a
#      `loadbin` names, and never reads a sector's own prior contents first --
#      so every byte of a touched sector OUTSIDE the blob becomes 0xFF the
#      instant a write does not start and end on a sector boundary.
#   2. `verifybin` compares against J-Link's own in-process flash-CACHE, not a
#      fresh chip read -- `Verify successful.` proves nothing about MRAM.
#
# The functions below are the shared machinery every Flow D writer uses to
# fix both: read the CURRENT bytes of every sector a write touches, overlay
# the blob(s) on them (scripts/bench/aen/flowd_sector_pad.py, pure host-side,
# no probe access), `loadbin` the padded image instead of the raw blob so the
# loader's own whole-sector rewrite reproduces the neighbours unchanged, and
# prove it by `savebin`-reading the range back in a FRESH JLinkExe session
# (a new process cannot be served from another process's flash cache) and
# comparing byte-for-byte against that same padded image -- which proves both
# that the blob landed and that the neighbours survived.
#
# `verifybin` MUST NOT gate a Flow D script any more (defect 2) -- a
# transcript may still carry one for its log value, but the pass/fail
# decision comes from bench_flowd_proof() below, never from grepping for
# "Verify successful."/"Verify failed." in a `loadbin` session's own output.
#
# CALL SHAPE for the common case (one write, or several writes that share one
# write session): plan -> read the named sectors -> build the padded
# manifest -> embed its loadbin line(s) in the caller's own CommandFile
# (preserving whatever guard/reset ordering that script already has --
# `, noreset` where the caller must not let `loadbin`'s implicit reset race a
# second write, same as any other loadbin) -> once that session has run, call
# bench_flowd_proof() in a fresh session. Deliberately NOT one monolithic
# "do everything" function: flash-jlink-mramxip.sh's `h` / `exec
# SetSkipProgOnCRCMatch` / dual-noreset / halt-before-programming ordering
# (see its own header) is load-bearing and must not be disturbed to fit a
# one-size call -- it calls bench_flowd_plan/_read_sectors/_build/
# _loadbin_lines directly and splices the loadbin lines into its existing
# CommandFile.
#
# FLOWD_DRY_RUN -- set to any non-empty value to exercise the WHOLE pipeline
# (plan, sector "read", padded-image build, the loadbin line(s), the
# CommandFile a write session would run, and the CommandFile a proof session
# would run) with NO WRITE EVER REACHING A PROBE. This is a THREE-layer
# guarantee, not one flag with one effect (alp-sdk#2233 review blocker 1 --
# an earlier version of this comment claimed the guarantee before all three
# layers exchange existed, which was false: bench_flowd_read_sectors() alone
# skipping its own savebin did NOT stop the WRITE session further down from
# running for real):
#
#   1. Every writer script itself checks FLOWD_DRY_RUN right after it builds
#      its write CommandFile and, if set, prints "DRY RUN -- nothing
#      written" plus the CommandFile and EXITS -- it never reaches the line
#      that would invoke bench_jlink_run() for that CommandFile at all.
#   2. bench_jlink_run() itself independently REFUSES (does not open a
#      probe) to run any CommandFile containing a `loadbin`/`erase` line
#      while FLOWD_DRY_RUN is set -- a backstop for #1, not a substitute.
#   3. bench_flowd_proof() never reports success in this mode -- it returns
#      a distinct non-zero ("nothing proven: dry run") rather than 0, so a
#      caller that DOES still reach it (skipping #1, e.g. a direct call from
#      a test) cannot mistake "dry run, nothing was ever written" for "proof
#      passed".
#
# bench_flowd_read_sectors() synthesizes all-0x00 sector images instead of a
# real savebin session in this mode (clearly logged as synthetic) so the
# HOST-ONLY steps downstream -- build, the loadbin lines, the CommandFiles --
# still run their REAL code path against real files an operator or a test
# can inspect, not a second hand-simulated copy of it. Never set this on a
# real bench host; every helper below still requires a resolved LG_PLACE /
# real bench_jlink_run() for its OTHER (unrelated) JLinkExe touches, e.g. the
# DPIDR preflight every script already carries BEFORE its own FLOWD_DRY_RUN
# check -- FLOWD_DRY_RUN governs only the sector-pad read/write/proof
# sessions, never a script's other guards. EXCEPT erase-storage.sh (alp-sdk#2233
# review round 3, finding 2): that script now treats FLOWD_DRY_RUN exactly
# like its own --dry-run flag, so its DPIDR preflight and ATOC-trailer read
# are ALSO skipped under FLOWD_DRY_RUN, not just its own --dry-run -- see
# that script's own header for why (a blank ATOC-trailer read taken under
# FLOWD_DRY_RUN's synthetic sector-read would otherwise get backed up to
# $BENCH_ROOT/flowd-backup/... as if it were a real pre-write sector).
export FLOWD_DRY_RUN="${FLOWD_DRY_RUN:-}"

# FLOWD_SECTOR_SIZE / FLOWD_WINDOW_LO / FLOWD_WINDOW_HI -- forwarded verbatim
# to flowd_sector_pad.py; override only to point at a different part's
# geometry. Defaults match the AEN E8 application MRAM window (alp-sdk#2233).
export FLOWD_SECTOR_SIZE="${FLOWD_SECTOR_SIZE:-0x4000}"
export FLOWD_WINDOW_LO="${FLOWD_WINDOW_LO:-0x80000000}"
export FLOWD_WINDOW_HI="${FLOWD_WINDOW_HI:-0x8057FFFF}"

# FLOWD_SECTOR_PAD_PY -- resolved next to this file so it works from any
# checkout with no extra config; override only for a test double.
export FLOWD_SECTOR_PAD_PY="${FLOWD_SECTOR_PAD_PY:-$(cd "$(dirname "${BASH_SOURCE[0]:-$0}")" && pwd)/flowd_sector_pad.py}"

# ATOC package extent guard (#2234). SETOOLS grows the package down from the
# top of App MRAM, and an ITCM load image lives INSIDE it, so a Flow A
# package (measured 89152 B) reaches past the 32 KiB `atoc` band into the
# preset's customer `storage` region. Call right after app-gen-toc, with the
# SETOOLS dir as cwd. ALP_ATOC_ALLOW_OVER_STORAGE=1 accepts the overlap for
# an image that never writes `storage`.
export AEN_ATOC_PY="${AEN_ATOC_PY:-$(cd "$(dirname "${BASH_SOURCE[0]:-$0}")/../.." && pwd)/aen_atoc.py}"
bench_atoc_extent_guard() { # <app-package-map.txt>
	if [ "${ALP_ATOC_ALLOW_OVER_STORAGE:-0}" = 1 ]; then
		python3 "$AEN_ATOC_PY" --package-map "$1" --allow-over-storage
	else
		python3 "$AEN_ATOC_PY" --package-map "$1"
	fi
}

# bench_stage_device_config <setools-dir> -- print the DEVICE-config binary name
# to put in an ATOC JSON's "DEVICE" entry, or nothing when none was requested.
# ALP_AEN_DEVICE_CONFIG_JSON may be a file path (copied into build/config) or a
# name already under the SETOOLS build/config dir. Setting it implies inclusion;
# ALP_AEN_INCLUDE_DEVICE_CONFIG=yes alone means app-device-config.json.
bench_stage_device_config() {
	local set_dir="$1" json="${ALP_AEN_DEVICE_CONFIG_JSON:-}"
	if [ -z "$json" ]; then
		[ "${ALP_AEN_INCLUDE_DEVICE_CONFIG:-no}" = "yes" ] || return 0
		json=app-device-config.json
	fi
	if [ -f "$json" ]; then
		cp -f "$json" "$set_dir/build/config/" || return 1
		json=$(basename "$json")
	fi
	printf '%s' "$json"
}

# bench_flowd_python <args...> -- run the pure host-side helper. Pinned
# PYTHONIOENCODING=utf-8: this subshell's own locale is not guaranteed
# UTF-8 (the IMPLICIT-ENCODING lint -- a Windows host defaults a Python
# child to cp1252, which breaks any non-ASCII path/manifest content).
bench_flowd_python() {
	PYTHONIOENCODING=utf-8 python3 "$FLOWD_SECTOR_PAD_PY" "$@"
}

# bench_flowd_jlink_path <path> -- the path form the JLinkExe BINARY can
# open, which is not always the one this shell sees. On a Windows bench host
# (Git Bash/MSYS driving a native JLink.exe) a Unix-style "/tmp/..." path is
# meaningless to the callee and the run dies with "Failed to open file." --
# the same trap erase-storage.sh's own ZEROS_FOR_JLINK conversion exists for
# (see its comment); this is that same conversion, shared, so every Flow D
# writer gets it for the padded images it now loadbins, not just the one
# script that had already hit it. On Linux/macOS cygpath is absent and the
# path is already right.
bench_flowd_jlink_path() {
	if command -v cygpath >/dev/null 2>&1; then
		cygpath -w "$1"
	else
		printf '%s' "$1"
	fi
}

# bench_flowd_plan <sectors-out-file> <write...> -- <write> is "<path>:<hex-
# address>", repeatable. Writes one sector base (e.g. "0x802E4000") per line
# to <sectors-out-file>: every sector that must be pre-read before a padded
# image can be built. Host-only (no probe), so this always runs for real,
# FLOWD_DRY_RUN or not. Non-zero (message on stderr, nothing written) on any
# refusal -- a blob outside the MRAM window, or two blobs overlapping with
# different bytes.
bench_flowd_plan() {
	local out="$1"
	shift
	local -a wargs=()
	local w
	for w in "$@"; do
		wargs+=(--write "$w")
	done
	bench_flowd_python plan \
		--sector-size "$FLOWD_SECTOR_SIZE" --window-lo "$FLOWD_WINDOW_LO" --window-hi "$FLOWD_WINDOW_HI" \
		"${wargs[@]+"${wargs[@]}"}" >"$out"
}

# bench_flowd_read_sectors <tag> <sector-dir> <sectors-file> -- ONE read-only
# J-Link session (the GENERIC device, JLINK_DEVICE_READ) that `savebin`s
# every sector base named in <sectors-file> (one per line, from
# bench_flowd_plan) to <sector-dir>/<ADDR-no-0x>.bin. Refuses (non-zero) if
# any expected file is missing or the wrong size afterwards -- a partial or
# failed session must not silently hand bench_flowd_build a short read that
# then gets baked into a padded image as if it were real MRAM content.
#
# FLOWD_DRY_RUN: touches no probe. Prints the CommandFile it would have run,
# then synthesizes each expected sector as FLOWD_SECTOR_SIZE bytes of 0x00 --
# clearly logged as synthetic, never mistaken for a real read -- so
# bench_flowd_build downstream still runs its real code path against real,
# correctly-sized files.
bench_flowd_read_sectors() {
	local tag="$1" sector_dir="$2" sectors_file="$3"
	mkdir -p "$sector_dir"

	if [ ! -s "$sectors_file" ]; then
		echo "bench-env: bench_flowd_read_sectors ($tag): nothing to read (empty plan)" >&2
		return 0
	fi

	local cmdfile
	cmdfile="$(mktemp "${TMPDIR:-/tmp}/flowd-read.jlink.XXXXXX")" || return 1
	{
		echo "device $JLINK_DEVICE_READ"
		echo "si SWD"
		echo "speed $JLINK_SPEED"
		bench_write_core_pin_lines
		echo "connect"
		local base
		while IFS= read -r base; do
			[ -n "$base" ] || continue
			printf 'savebin %s %s %s\n' \
				"$(bench_flowd_jlink_path "$sector_dir/${base#0x}.bin")" "$base" "$FLOWD_SECTOR_SIZE"
		done <"$sectors_file"
		echo "exit"
	} >"$cmdfile"

	if [ -n "$FLOWD_DRY_RUN" ]; then
		echo ">>> FLOWD_DRY_RUN ($tag): sector pre-read CommandFile (not run):" >&2
		cat "$cmdfile" >&2
		local base
		while IFS= read -r base; do
			[ -n "$base" ] || continue
			PYTHONIOENCODING=utf-8 python3 -c "
import sys
with open(sys.argv[1], 'wb') as f:
    f.write(b'\\x00' * int(sys.argv[2], 0))
" "$sector_dir/${base#0x}.bin" "$FLOWD_SECTOR_SIZE"
			echo "    (synthetic, FLOWD_DRY_RUN -- not read from MRAM): $sector_dir/${base#0x}.bin" >&2
		done <"$sectors_file"
		rm -f "$cmdfile"
		return 0
	fi

	local out
	out="$(mktemp "${TMPDIR:-/tmp}/flowd-read.out.XXXXXX")" || {
		rm -f "$cmdfile"
		return 1
	}
	bench_jlink_run -nogui 1 -CommanderScript "$cmdfile" >"$out" 2>&1 || true
	rm -f "$cmdfile"
	# alp-sdk#2233 review round 3, item 12: `$out` used to leak on every call
	# (each pre-read mktemp's a fresh file, forever). Kept on any failure
	# below as evidence; removed just before the final `return 0`.
	bench_jlink_assert_connected "$out" "$tag sector pre-read" || {
		local rc=$?
		echo "bench-env: bench_flowd_read_sectors ($tag): transcript kept for inspection: $out" >&2
		return "$rc"
	}

	# alp-sdk#2233 review item 7: a `savebin` that silently no-ops or fails
	# mid-read must not be trusted just because a file of the right SIZE later
	# exists (a stale file from an earlier run in the same scratch dir would
	# pass that check alone). "Could not read memory" is the one JLinkExe
	# read-failure string already bench-measured and gated on elsewhere in
	# this directory for an M-series memory read (ram-run.sh's own `mem8`
	# gate) -- refuses on any KNOWN failure text, below.
	if grep -qiE 'Could not read memory|Cannot read memory|\*\*\*\* ?Error' "$out"; then
		echo "bench-env: bench_flowd_read_sectors ($tag): the transcript reports a read failure --" >&2
		grep -iE 'Could not read memory|Cannot read memory|\*\*\*\* ?Error' "$out" | head -5 >&2
		echo "           refusing to trust any sector image from this session." >&2
		return 1
	fi

	# alp-sdk#2233 review round 5: the `savebin` SUCCESS line is now
	# bench-measured (E1M-AEN803, serial 2026W36-0001, J-Link V9.50,
	# `savebin <file> 0x80578000 0x8000`):
	#   Reading 32768 bytes from addr 0x80578000 into file...O.K.
	# -- an earlier version of this comment said no such positive string had
	# ever been measured; this is that string. Require ONE per PLANNED
	# savebin (the line count in $sectors_file), on top of (not instead of)
	# the failure-string refusal above and the per-sector existence+size
	# loop below -- a session that reports neither a known failure NOR a
	# success line for every sector is not evidence, whatever files happen
	# to already sit on disk from an earlier run.
	local expected_savebins got_savebins
	expected_savebins=$(grep -c '.' "$sectors_file")
	got_savebins=$(grep -cE 'Reading [0-9]+ bytes from addr 0x[0-9A-Fa-f]+ into file.*O\.K\.' "$out")
	if [ "$got_savebins" -lt "$expected_savebins" ]; then
		echo "bench-env: bench_flowd_read_sectors ($tag): expected $expected_savebins savebin success" >&2
		echo "           line(s), found $got_savebins in the transcript -- refusing to trust any" >&2
		echo "           sector image from this session." >&2
		return 1
	fi

	local base name path got
	while IFS= read -r base; do
		[ -n "$base" ] || continue
		name="${base#0x}"
		path="$sector_dir/$name.bin"
		if [ ! -f "$path" ]; then
			echo "bench-env: bench_flowd_read_sectors ($tag): expected sector read $path is missing" >&2
			return 1
		fi
		got=$(wc -c <"$path" | tr -d ' ')
		if [ "$got" != "$((FLOWD_SECTOR_SIZE))" ]; then
			echo "bench-env: bench_flowd_read_sectors ($tag): $path is $got bytes, expected $((FLOWD_SECTOR_SIZE))" >&2
			return 1
		fi
	done <"$sectors_file"
	rm -f "$out"
	return 0
}

# bench_flowd_build <sector-dir> <out-dir> <write...> -- builds one padded
# image per merged range (blob bytes overlaid on <sector-dir>'s pre-read
# sector content) plus a manifest, via flowd_sector_pad.py build. Sets
# FLOWD_MANIFEST to the manifest path on success. Host-only: runs the same
# code path whether <sector-dir> holds real reads or FLOWD_DRY_RUN's
# synthetic zero-fill -- no dry-run special-casing needed here.
FLOWD_MANIFEST=""
bench_flowd_build() {
	local sector_dir="$1" out_dir="$2"
	shift 2
	local -a wargs=()
	local w
	for w in "$@"; do
		wargs+=(--write "$w")
	done
	mkdir -p "$out_dir"
	# shellcheck disable=SC2034  # consumed by every CALLER of bench_flowd_build
	# (flash-jlink.sh et al.) after sourcing this file -- shellcheck -x follows a
	# `source` forward, not back to the scripts that source THIS file, so it can
	# never see that use from here (same class of cross-file false positive as
	# GD32_DPIDR above, see that comment).
	FLOWD_MANIFEST="$(bench_flowd_python build \
		--sector-size "$FLOWD_SECTOR_SIZE" --window-lo "$FLOWD_WINDOW_LO" --window-hi "$FLOWD_WINDOW_HI" \
		--sector-dir "$sector_dir" --out-dir "$out_dir" "${wargs[@]+"${wargs[@]}"}")" || return $?
	return 0
}

# bench_flowd_prepare_write <tag> <scratch-dir> <write...> -- the common-case
# composition of plan + read + build for a SINGLE write session (one or more
# writes that land in the same CommandFile). Leaves FLOWD_MANIFEST and
# FLOWD_SECTORS_FILE set on success; the caller embeds
# bench_flowd_loadbin_lines' output in its own CommandFile immediately after,
# and (for the race check below) bench_flowd_prewrite_lines' output BEFORE it.
FLOWD_SECTORS_FILE=""
bench_flowd_prepare_write() {
	local tag="$1" scratch="$2"
	shift 2
	mkdir -p "$scratch"
	local sectors_file="$scratch/sectors.txt"
	bench_flowd_plan "$sectors_file" "$@" || return $?
	bench_flowd_read_sectors "$tag" "$scratch/sectors" "$sectors_file" || return $?
	bench_flowd_build "$scratch/sectors" "$scratch/padded" "$@" || return $?
	# shellcheck disable=SC2034  # consumed by every CALLER after sourcing this
	# file, same cross-file false positive as FLOWD_MANIFEST above.
	FLOWD_SECTORS_FILE="$sectors_file"
	return 0
}

# --------------------------------------------------------------------
# Pre-read -> write RACE detection (alp-sdk#2233 review major 4)
# --------------------------------------------------------------------
# The pre-read session (bench_flowd_read_sectors) does not halt the core, the
# other M55 is held only after it (#3331), and the A32 cores are never halted --
# so an app write to a touched sector BETWEEN the pre-read and the write session's
# own `loadbin` would be silently overwritten by the padded image (which was
# built from the now-stale pre-read), and bench_flowd_proof would still PASS
# afterward, because the padded image is exactly what a correctly-working
# write reproduces.
#
# Since JLinkExe cannot branch mid-CommandFile, the write session itself
# `savebin`s the SAME sectors into a SEPARATE "prewrite" directory right
# before its own load lines (bench_flowd_prewrite_lines, embedded by the
# caller) -- as close to the load as this tool can get. bench_flowd_check_race
# then compares prewrite against the original pre-read ON THE HOST, after the
# session: any difference proves something else touched a to-be-padded sector
# after the pre-read completed, and the load may have clobbered it. This
# cannot detect a race in the OTHER direction (a write landing between the
# prewrite savebin and the load itself, inside the same session) -- that
# window is far smaller (one CommandFile, no host round-trip) and is not
# addressed here; say so plainly rather than imply full coverage.

# bench_flowd_prewrite_lines <sectors-file> <prewrite-dir> -- print one
# `savebin <prewrite-dir>/<ADDR>.bin <addr> <sector-size>` line per sector
# base in <sectors-file>, for the caller to splice into its OWN write
# CommandFile right after `connect` (and `h`, where the script halts) and
# BEFORE its bench_flowd_loadbin_lines output.
bench_flowd_prewrite_lines() {
	local sectors_file="$1" prewrite_dir="$2"
	[ -s "$sectors_file" ] || return 0
	# JLinkExe's `savebin` does not create its destination directory -- unlike
	# every OTHER bench_flowd_* function, which mkdir -p's its own output
	# directory itself, this one is a pure text generator with no probe
	# access, so it takes care of it here too rather than leaving every
	# caller to remember a bare `mkdir -p` before embedding this output
	# (alp-sdk#2233 review round 3, item 13c -- this is an ASSUMPTION/stub
	# observation, not a cited bench transcript: no real-hardware JLinkExe
	# log demonstrating a bare `savebin` into a missing directory has been
	# captured on this bench. Documented JLinkExe behaviour and the stub
	# harness this repo's own tests use both agree `savebin` does not
	# mkdir -p its destination; relabelled from an earlier "measured" claim
	# that overstated its evidence. If this ever IS measured against real
	# hardware, cite the transcript here instead of this note).  Without
	# this mkdir, a missing directory would make every sector read back as
	# "missing prewrite capture", and bench_flowd_check_race would report a
	# RACE on every run, real or not.
	mkdir -p "$prewrite_dir"
	local base
	while IFS= read -r base; do
		[ -n "$base" ] || continue
		printf 'savebin %s %s %s\n' \
			"$(bench_flowd_jlink_path "$prewrite_dir/${base#0x}.bin")" "$base" "$FLOWD_SECTOR_SIZE"
	done <"$sectors_file"
}

# bench_flowd_check_race <tag> <sectors-file> <preread-dir> <prewrite-dir>
# [write-session-out-file] -- host-side (no probe) cmp of every planned
# sector's pre-read image against its prewrite capture from the SAME write
# session. Returns non-zero (and prints "RACE DETECTED", naming and KEEPING
# both copies for restore/inspection) on any difference, or if a prewrite
# capture is missing entirely (the write session's own savebin didn't
# produce it -- treated the same as a detected race, since a race cannot be
# ruled out either). Never deletes either directory itself -- the caller's
# scratch dir owns that.
#
# [write-session-out-file] (alp-sdk#2233 review round 3, item 7), if given:
# the write session's own captured transcript is grepped for the SAME
# read-failure strings bench_flowd_read_sectors() checks, scoped to the
# portion BEFORE the first `Downloading file` (the point loadbin actually
# starts) -- i.e. exactly the prewrite savebin's own output, not anything a
# loadbin/reset further down might also print. A failed prewrite READ (not
# just a byte mismatch) means the race check has no trustworthy "just
# before the load" snapshot to compare against at all -- fail closed, same
# as a missing prewrite capture above.
bench_flowd_check_race() {
	local tag="$1" sectors_file="$2" preread_dir="$3" prewrite_dir="$4" write_out="${5:-}"
	[ -s "$sectors_file" ] || return 0
	local base name pre post raced=0 preload
	if [ -n "$write_out" ] && [ -f "$write_out" ]; then
		preload="$(awk '/Downloading file/{exit} {print}' "$write_out")"
		if printf '%s\n' "$preload" | grep -qiE 'Could not read memory|Cannot read memory|\*\*\*\* ?Error'; then
			echo "!! RACE DETECTED ($tag): the write session's own pre-load savebin (the" >&2
			echo "   prewrite capture) reports a read failure -- treating this as a race," >&2
			echo "   fail closed, since there is no trustworthy just-before-the-load snapshot:" >&2
			printf '%s\n' "$preload" | grep -iE 'Could not read memory|Cannot read memory|\*\*\*\* ?Error' | head -5 >&2
			raced=1
		fi
	fi
	while IFS= read -r base; do
		[ -n "$base" ] || continue
		name="${base#0x}"
		pre="$preread_dir/$name.bin"
		post="$prewrite_dir/$name.bin"
		if [ ! -f "$post" ]; then
			echo "!! RACE DETECTED ($tag): no prewrite capture for sector $base ($post" >&2
			echo "   is missing) -- a race for this sector cannot be ruled out." >&2
			raced=1
			continue
		fi
		if ! cmp -s "$pre" "$post"; then
			echo "!! RACE DETECTED ($tag): sector $base changed between the pre-read and the" >&2
			echo "   write session's own pre-load savebin -- something else wrote to this" >&2
			echo "   sector after the pre-read and before the load; the padded image was built" >&2
			echo "   from the now-stale pre-read, so the load may have clobbered fresh data." >&2
			echo "   pre-read (stale):  $pre" >&2
			echo "   prewrite (recent): $post" >&2
			echo "   BOTH ARE KEPT -- restore from $prewrite_dir before trusting this board." >&2
			raced=1
		fi
	done <"$sectors_file"
	[ "$raced" -eq 0 ]
}

# bench_flowd_loadbin_lines <manifest> [noreset 0|1] -- print one `loadbin
# <padded-image> <address>[, noreset]` line per manifest entry (address
# order), for the caller to splice into its own CommandFile in place of the
# raw `loadbin <blob> <address>` line(s) it used to write directly. Image
# paths go through bench_flowd_jlink_path so a Windows JLinkExe can open
# them. <manifest> empty/unset prints nothing (nothing to embed).
bench_flowd_loadbin_lines() {
	local manifest="$1" noreset="${2:-1}"
	[ -n "$manifest" ] || return 0
	local addr image
	while IFS=$'\t' read -r addr image; do
		[ -n "$addr" ] || continue
		if [ "$noreset" = "1" ]; then
			printf 'loadbin %s %s, noreset\n' "$(bench_flowd_jlink_path "$image")" "$addr"
		else
			printf 'loadbin %s %s\n' "$(bench_flowd_jlink_path "$image")" "$addr"
		fi
	done < <(PYTHONIOENCODING=utf-8 python3 -c "
import json, sys
with open(sys.argv[1], 'r', encoding='utf-8') as f:
    manifest = json.load(f)
for e in manifest:
    print(e['address'] + '\t' + e['image'])
" "$manifest")
}

# bench_flowd_proof <tag> <manifest> <read-dir> -- the read-back proof
# (alp-sdk#2233 defect 2): a FRESH read-only J-Link session (a new JLinkExe
# process, so nothing here can be served from another process's flash cache)
# `savebin`s every manifest range to <read-dir>, then flowd_sector_pad.py
# proof `cmp`s each byte-for-byte against its padded image. PASS/FAIL prints
# per range; returns 0 only if every range PASSed.
#
# THIS IS NOT A PERSISTENCE PROOF (alp-sdk#2233 review item 10). A read
# straight back from the part, in a FRESH debug session under the GENERIC
# device profile ($JLINK_DEVICE_READ, alp-sdk#2233 review round 3, item 13a
# -- NOT the same session, and NOT the part-number profile the write itself
# used), proves the bytes landed and their neighbours survived THIS write --
# it does NOT prove the write survives a cold power cycle. flash-jlink-mramxip.sh's
# own header (search "ACCEPTANCE ON THIS PATH IS A COLD-CYCLE READBACK") records
# a measured case where `Verify successful.` was followed by a cold-cycle
# REVERT; nothing here changes that -- a cold-cycle read remains the only
# end-to-end persistence evidence, on top of (not instead of) this proof.
#
# FLOWD_DRY_RUN: touches no probe, and NEVER reports success -- returns 12
# ("nothing proven: dry run") unconditionally. Every real writer script exits
# right after printing its write CommandFile when FLOWD_DRY_RUN is set (see
# each script's own dry-run branch), so in practice this function is never
# reached from one in that mode; this return value exists so a DIRECT caller
# (a test, a future script) can never mistake "dry run, nothing was ever
# written" for "proof passed" -- alp-sdk#2233 review blocker 1c: the previous
# `return 0` here was read by callers as a real PASS.
#
# Optional 4th argument `hold` (#3293, erase-storage.sh): this session halts the
# core and leaves it halted ($AEN_KEEP_HALTED); without it the session's end lets
# the core run. It attaches to the core that wrote. Sets AEN_HELD=1 only if the
# transcript shows that this core is held, and AEN_HELD=other, with a message, if
# J-Link was on another core or on one it does not name; that says nothing about
# the core that wrote. Also says if the core was running when the session came.
#
# While the other M55 may be halted, this session attaches to the core that wrote too:
# the end of a session on the other one would let it run on before anybody knows if
# the write is good. After a reset the script looks at the other core first; only if
# that proves that it started again, J-Link may attach to any core, as before #3331.
#
# If J-Link does not connect or does not read everything, nothing is known about the
# data: AEN_PROOF_EXIT is then 15 instead of 3. See bench_flowd_proof_failed.
bench_flowd_proof() {
	local tag="$1" manifest="$2" read_dir="$3" hold="${4:-}"
	local want_ap="" seen_ap=""
	AEN_PROOF_EXIT=3
	AEN_HELD=0
	[ -n "$manifest" ] || {
		echo "bench-env: bench_flowd_proof ($tag): no manifest -- nothing to prove" >&2
		return 1
	}
	case "$hold:$AEN_OTHER_STATE" in
	hold:* | *:held | *:writing | *:good) want_ap="$(_bench_wdt_write_ap)" ;;
	*:reset)
		_bench_other_core_look_after_reset
		_bench_other_core_started || want_ap="$(_bench_wdt_write_ap)"
		;;
	esac
	mkdir -p "$read_dir"
	# alp-sdk#2233 review item 6: delete any STALE read-back files left from a
	# previous call before this session's savebin runs -- otherwise a savebin
	# that silently no-ops (probe hiccup, wrong address) leaves yesterday's
	# file in place and the cmp below would compare against THAT, not against
	# nothing, which could accidentally PASS a proof that read nothing at all.
	rm -f "$read_dir"/*.bin 2>/dev/null || true

	local cmdfile
	cmdfile="$(mktemp "${TMPDIR:-/tmp}/flowd-proof.jlink.XXXXXX")" || return 1
	{
		echo "device $JLINK_DEVICE_READ"
		echo "si SWD"
		echo "speed $JLINK_SPEED"
		_bench_wdt_pin_lines "$want_ap"
		echo "connect"
		if [ "$hold" = hold ]; then
			printf 'mem32 0xE000EDF0, 0x1\nh\nmem32 0xE000EDF0, 0x1\n%s\n' "$AEN_KEEP_HALTED"
		fi
		PYTHONIOENCODING=utf-8 python3 -c "
import json, sys
with open(sys.argv[1], 'r', encoding='utf-8') as f:
    manifest = json.load(f)
def line(addr, size):
    name = addr[2:]
    print('savebin ' + sys.argv[2] + '/' + name + '.bin ' + addr + ' ' + hex(size))
for e in manifest:
    line(e['address'], e['size'])
    # GUARD SECTORS (alp-sdk#2233 review item 11): the neighbour sectors just
    # outside the padded range also need a fresh read-back, so proof() can
    # catch collateral damage outside the range, not just inside it.
    for g in e.get('guards', []):
        line(g['address'], g['size'])
" "$manifest" "$(bench_flowd_jlink_path "$read_dir")"
		echo "exit"
	} >"$cmdfile"

	if [ -n "$FLOWD_DRY_RUN" ]; then
		echo ">>> FLOWD_DRY_RUN ($tag): post-write proof-read CommandFile (not run):" >&2
		cat "$cmdfile" >&2
		echo ">>> FLOWD_DRY_RUN ($tag): would then run: bench_flowd_python proof --manifest $manifest --read-dir $read_dir" >&2
		echo ">>> FLOWD_DRY_RUN ($tag): NOTHING PROVEN -- dry run, no probe opened, no comparison made." >&2
		rm -f "$cmdfile"
		return 12
	fi

	# SETTLE DELAY + BOUNDED CONNECT RETRY (alp-sdk#2233 review item 8). Every
	# caller that boots the image itself invokes this proof right after
	# `RSetType 2; r; g` -- AP[3] (the M55 debug AP) can be absent
	# until the SES has actually finished re-booting the image, matching the
	# `-- 8/8 halts ... 0/8 halts after a reset` measurement flash-jlink-mramxip.sh's
	# own header records for the identical AP[3]-after-reset window. The OLD
	# post-boot RAM-console reads across these scripts used a flat `sleep 3`
	# for the same reason; this keeps that settle delay and ADDS a bounded
	# retry -- but ONLY on a failed CONNECT (bench_jlink_assert_connected's
	# job is exactly "did we reach the target", nothing about content). A
	# byte MISMATCH from a session that DID connect is never retried -- that
	# is flowd_sector_pad.py proof's PASS/FAIL verdict, called exactly once
	# below, after a connect has already succeeded.
	sleep 3
	local out rc attempt
	attempt=1
	while :; do
		out="$(mktemp "${TMPDIR:-/tmp}/flowd-proof.out.XXXXXX")" || {
			rm -f "$cmdfile"
			return 1
		}
		bench_jlink_run -nogui 1 -CommanderScript "$cmdfile" >"$out" 2>&1 || true
		# alp-sdk#2233 review round 3, BLOCKER: `rc=$?` used to sit AFTER a
		# separate `if cmd; then break; fi` statement. When a compound `if`
		# takes no branch (condition false, no else), ITS OWN exit status is
		# 0 -- NOT the condition command's -- so that `rc=$?` always read 0,
		# and exhausting all 3 retries fell through to `return "$rc"` with
		# rc=0: a proof whose every connect attempt FAILED still returned
		# success. Verified: `if false; then :; fi; echo $?` prints 0.
		# Capture the assertion's OWN status directly, immediately after, so
		# nothing can sit between the command and reading `$?`.
		bench_jlink_assert_connected "$out" "$tag post-write proof read (attempt $attempt/3)"
		rc=$?
		if [ "$rc" -eq 0 ]; then
			# alp-sdk#2233 review round 5: require ONE bench-measured savebin
			# SUCCESS line (see bench_flowd_read_sectors' identical check,
			# same bench measurement) per `savebin` actually IN THIS
			# CommandFile -- not a retried check (a connected session with
			# an incomplete read is a content problem, not a "did we reach
			# the target" one; same reasoning as the byte-mismatch case
			# above, which is also never retried).
			local expected_savebins got_savebins
			expected_savebins=$(grep -cE '^savebin ' "$cmdfile")
			got_savebins=$(grep -cE 'Reading [0-9]+ bytes from addr 0x[0-9A-Fa-f]+ into file.*O\.K\.' "$out")
			if [ "$got_savebins" -lt "$expected_savebins" ]; then
				echo "bench-env: bench_flowd_proof ($tag): expected $expected_savebins savebin success" >&2
				echo "           line(s), found $got_savebins in the transcript -- refusing to trust" >&2
				echo "           this read-back." >&2
				echo "           transcript kept for inspection: $out" >&2
				rm -f "$cmdfile"
				AEN_PROOF_EXIT="$AEN_OTHER_EXIT"
				return 1
			fi
			[ "$hold" != hold ] || seen_ap="$(_bench_wdt_core_ap "$out")"
			if [ "$hold" = hold ] && { [ -z "$want_ap" ] || [ "$seen_ap" != "$want_ap" ]; }; then
				# shellcheck disable=SC2034 # read by erase-storage.sh
				AEN_HELD=other
				echo "?? $tag: the read-back session was on $(_bench_wdt_core_name "$seen_ap")." >&2
				echo "   The write session used $JLINK_DEVICE_FLASH. So the read-back does not show" >&2
				echo "   whether the core that wrote is still halted." >&2
			elif [ "$hold" = hold ]; then
				# shellcheck disable=SC2034 # read by erase-storage.sh
				_bench_wdt_held "$out" && AEN_HELD=1
				if ! _bench_wdt_halted "$(awk '/E000EDF0 = /{ sub(/^.*E000EDF0 = /, ""); print substr($0, 1, 8); exit }' "$out")"; then
					echo "?? $tag: the core was not shown halted when the read-back session came: the old" >&2
					echo "   program may have run between the write and the read-back." >&2
				fi
			fi
			rm -f "$out"
			break
		fi
		if [ "$attempt" -ge 3 ]; then
			rm -f "$cmdfile"
			# alp-sdk#2233 review round 3, item 12: every earlier attempt's
			# $out is removed below (nothing to learn from a retry that was
			# superseded); THIS one -- the terminal failure -- is kept as
			# evidence for whoever reads the abort message.
			echo "bench-env: bench_flowd_proof ($tag): giving up after $attempt/3 connect attempts --" >&2
			echo "           transcript kept for inspection: $out" >&2
			AEN_PROOF_EXIT="$AEN_OTHER_EXIT"
			return "$rc"
		fi
		echo "bench-env: bench_flowd_proof ($tag): connect attempt $attempt/3 failed -- the SES may still be" >&2
		echo "           mid-boot (AP[3] not yet up); retrying after a short settle." >&2
		rm -f "$out"
		attempt=$((attempt + 1))
		sleep 2
	done
	rm -f "$cmdfile"

	bench_flowd_python proof --manifest "$manifest" --read-dir "$read_dir"
}

bench_other_core_say_note || true
