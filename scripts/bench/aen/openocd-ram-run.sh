#!/usr/bin/env bash
# scripts/bench/aen/openocd-ram-run.sh [--debug-off] <build-dir> [core] [openocd_cfg]
#
# --debug-off (default: off, alp-sdk#3273): after `resume`, switch debug off on
# BOTH M55 cores (DHCSR 0xE000EDF0 = 0xA05F0000) and check it. OpenOCD 0.12.0
# sets C_DEBUGEN when it examines a core and never clears it, so without this
# option the image always runs with debug enabled. Two side effects: a core that
# an earlier session left halted starts to run, and with core=hp the HE is
# examined too, which fails if the HE has no power. Exit 7 if either core still
# reads C_DEBUGEN (bit 0) or S_HALT (bit 17) set, or cannot be read.
#
# Cross-platform scope: Linux-side bench helper (drives OpenOCD against the
# board-farm's shared SWD config). Runs under WSL2 on Windows. See
# docs/aen-bench-bringup.md and scripts/bench/aen/README.md.
#
# OpenOCD counterpart to ram-run.sh's Flow C (ITCM RAM-run, no MRAM write) --
# but able to address EITHER of the E8's two M55 cores, which ram-run.sh's
# JLinkExe generic-Cortex-M55 attach cannot: it always lands on whichever
# core the shared SW-DP happens to expose as "the live core", which an
# entire bench campaign spent unknowingly targeting the WRONG one (alp-sdk#2037).
#
# BENCH-VERIFIED 2026-09-09 (alp-sdk#2037): on an AEN EVK bench unit the two M55
# cores are separate CoreSight access ports on the ONE shared SW-DP --
#   M55-HP  AP 0x00200000
#   M55-HE  AP 0x00300000
# The board-farm's shared config (NOT part of this repo, already corrected +
# hardware-verified -- see AEN_OPENOCD_CFG below) declares both:
#   target create alif.m55he cortex_m -dap alif.dap -ap-num 0x00300000 -defer-examine
#   target create alif.m55hp cortex_m -dap alif.dap -ap-num 0x00200000
# HP is created LAST on purpose (OpenOCD makes the last-created target
# current), so a plain `init` addresses HP exactly as every flow on this
# bench has always (if unknowingly) done. HE carries -defer-examine so a
# plain `init` does not attach to it or write C_DEBUGEN -- reaching it needs
# the two extra commands below, which is why 'core' here defaults to "hp":
# THE DEFAULT DOES NOT CHANGE. Pass "he" explicitly to opt in.
#
# Addresses themselves do NOT change per core: both cores see instruction
# memory at 0x00000000 and data memory at 0x20000000 (only the EXTERNAL
# aliases differ -- 0x58000000 HE / 0x50000000 HP -- and those matter only
# for one core reading the other, not for this script).
#
# HE HAZARD -- NOT SILENT: on an AEN EVK bench place, the HE ITCM carries a resident ~4.6 KB
# stub the Secure Enclave parks there at boot (MSP=0x20040000, reset vector
# 0x00000B58, every fault vector collapsed onto one handler; fully captured
# at <board-farm>/artifacts/evk01-he-itcm-resident-FULL-2026-09-09.bin, md5
# d176f1864a94481c7af3c762d70462a2). `core=he` OVERWRITES it via load_image.
# Instruction memory is RAM, so a power cycle restores it -- this is not a
# persistent MRAM write like Flow A/D -- but it is not undone by this script,
# so the warning below is printed every time, not just the first.
#
# SAFETY GATE (alp-sdk#2037) -- this script landed today invoking OpenOCD
# directly with no USB path, no labgrid, and no DPIDR check: exactly the
# `ram-run.sh` hazard #1312/#1318 already fixed for JLinkExe, reintroduced
# here because OpenOCD is a different tool with no shared preflight. Three
# probes on alplab-gw answer the SAME cloned serial `603000869` -- and this
# farm holds MULTIPLE AEN E8 boards, each its own
# probe at its own USB path, plus the GD32 bridge probe sharing the clone.
# All three answer the SAME SWD DPIDR too (0x4c013477), so a mis-pinned path
# still "looks healthy" all the way through -- the USB path is the ONLY
# thing that selects the board. Resolve YOUR board's path fresh from
# labgrid (`labgrid-client -p <place> show`'s swd resource) every time --
# never hardcode one board's path here as if it were "the" AEN E8 example;
# a copy-pasted path naming a different board than the one you are holding
# is a silently wrong flash waiting to happen. With nothing pinning the path,
# OpenOCD picks one arbitrarily, and this script's first hardware actions
# are `halt` then `load_image ... 0x0` -- on the wrong board, that halts and
# overwrites a target this reservation does not cover. Caught before any
# hardware ran. Two independent layers now gate that, same as every MRAM
# writer in this directory:
#   1. AEN_OPENOCD_USB_LOCATION (bench-env.sh, bench_require_openocd) pins
#      the probe by labgrid-resolved USB path -- `adapter usb location`,
#      prepended on the command line per the shared config's own header
#      (that file must NOT hardcode it; labgrid's OpenOCDDriver supplies it
#      for a real run, a by-hand exporter run prepends it here instead).
#   2. A read-only preflight `init; shutdown` (before ANY halt/load_image)
#      captures OpenOCD's own DPIDR line and checks it with the SAME
#      bench_jlink_assert_aen_dpidr() the JLink flows use (bench-env.sh) --
#      the AEN E8 answers 0x4C013477, the GD32 bridge 0x0BE12477. Either
#      gate failing aborts before the probe is touched again.
#
# BENCH-VERIFIED 2026-09-10 on an AEN EVK bench unit, with the USB path resolved
# fresh from `labgrid-client -p <your-bench-place> show` (never copied from a
# doc -- all three EVK boards answer the same DPIDR, so the USB path is the
# only board selector). The run printed the transcript below, including
# "113960 bytes written at address 0x00000000" and all four register echoes
# -- which is the point: those lines are command_print output, and they were
# SUPPRESSED until this script stopped joining its whole chain into a single
# -c argument. Without them a transcript cannot tell a failed load from a
# successful one. A real bench run prints, in order:
#   >>> openocd-ram-run preflight (M55-HE / M55-HP)  usb=<AEN_OPENOCD_USB_LOCATION>
# then OpenOCD's own DPIDR line containing 0x4c013477 (lower/upper-case
# either way -- the gate matches case-insensitively), THEN:
#   >>> openocd-ram-run <name>  core=M55-HE (AP 0x00300000)  msp=0x... pc=0x...
# (or M55-HP / AP 0x00200000 for the default), and OpenOCD's own transcript
# should show "target halted" after `resume` is issued -- the app then runs
# from ITCM exactly as a Flow C JLinkExe run would, just on the SELECTED core.
# A wrong-board probe should instead print the ABORT from
# bench_jlink_assert_aen_dpidr and exit 4, with no halt/load_image line ever
# appearing in the transcript.
#
# CORE-STATE GATE (alp-sdk#3201): this script does NOT reset the core. It
# loads only onto a core it has observed halted, not locked up, Secure
# (DSCSR.CDS), in Thread mode, with no active exception (IPSR, ICSR.VECTACTIVE,
# SHCSR active bits, NVIC IABR0..15). The check, alp_core_check (bench-env.sh,
# which documents every bit), runs inside the OpenOCD session before
# load_image, with up to 8 halt-and-read attempts; a sticky failure (lockup,
# HardFault or NMI active) refuses at once. A refusal stops OpenOCD before
# load_image; the script prints the readback and the remedy -- pulse nRESET
# with J-Link `r0` / `Sleep 200` / `r1` under the held reservation (it reboots
# the whole SoC: SE, HP and HE), then run again -- and exits 6. It never pulses
# nRESET itself.
#
# An earlier version reset the core with DEMCR VC_CORERESET + AIRCR
# SYSRESETREQ (alp-sdk#2422). Measured on an E1M-AEN803 bench unit,
# DPIDR 0x4c013477, OpenOCD 0.12.0, 2026-12-20: SYSRESETREQ is ignored on both
# M55 cores, halted or running (AIRCR reads 0xFA050000 right after the write,
# DHCSR and PC unchanged, no OpenOCD reset message). An M55-HE left in
# HardFault (xPSR 0x21000003, PC 0xeffffffe, SHCSR 0x000f000c) therefore got
# the next image loaded on top of it, and that image ran in Handler mode.
# #2422 arm G (0/3) is unexplained.
#
# After a pass, before resume, the script turns SysTick off, clears NVIC
# enable/pending, PendSV/SysTick pending, the MPU enable (Secure bank), VTOR,
# the stack limits and the exception masks, loads the image, and re-reads
# VECTACTIVE/SHCSR/IABR (alp_core_postload_check). It does NOT reset
# peripherals, DMA, clocks or caches: a display controller still raising IRQ
# 333, for example, storms the new image as soon as it enables that IRQ.
# A passing run prints
#   alp-core-check: attempt=1 dhcsr=0x... dscsr=0x... xpsr=0x... pc=0x... icsr=0x... shcsr=0x... iabr=0x...
#   alp-core-check: PASS attempt=1
#   alp-core-check: post-load icsr=0x... shcsr=0x... iabr=0x...
#   alp-core-check: PASS post-load
# and then ">>> openocd-ram-run (<core>): core state verified before load: ...".
#
# WATCHDOG (alp-sdk#3293): the watchdog of the selected core is switched off
# after the core check and proven off before load_image; it stays off until the
# new image starts it. NOT covered: the other M55 and the A32 keep running, and
# so do their watchdogs.
#
# Exit codes: 0 loaded and resumed; 1 usage / bad image / temp file; 2
# OpenOCD config or USB path unset (bench_require_openocd); 4 DPIDR preflight
# failed; 6 core state not clean, image NOT loaded; 7 image WAS loaded but the
# run cannot be trusted -- the post-load re-check failed (NOT resumed), or
# OpenOCD exited 0 but the readback is missing or inconsistent (resumed), or
# --debug-off did not switch debug off (resumed);
# 14 the watchdog of the old program was not proven off before load_image
# (alp-sdk#3293; the message says whether the image was loaded), or --debug-off while
# a note says that a flash script halted the other M55 (#3331, nothing loaded);
# any other non-zero is OpenOCD's own exit code (transcript path printed).
set -e

# shellcheck source=scripts/bench/aen/bench-env.sh
source "$(cd "$(dirname "${BASH_SOURCE[0]:-$0}")" && pwd)/bench-env.sh"

usage() {
	echo "usage: openocd-ram-run.sh [--debug-off] <build-dir> [core: hp(default)|he] [openocd_cfg]" >&2
	echo "  --debug-off  after resume, switch debug (DHCSR.C_DEBUGEN) off on both M55 cores" >&2
}

DEBUG_OFF=0
ARGS=()
for _arg in "$@"; do
	case "$_arg" in
		--debug-off) DEBUG_OFF=1 ;;
		-*)
			echo "openocd-ram-run: unknown option '$_arg'" >&2
			usage
			exit 1
			;;
		*) ARGS+=("$_arg") ;;
	esac
done
unset _arg

BD="${ARGS[0]:-}"
CORE="${ARGS[1]:-hp}"
CFG="${ARGS[2]:-$AEN_OPENOCD_CFG}"

if [ -z "$BD" ]; then
	usage
	exit 1
fi
case "$CORE" in
	hp|he) : ;;
	*)
		echo "openocd-ram-run: core must be 'hp' (default) or 'he', got '$CORE'" >&2
		exit 1
		;;
esac

bench_require_openocd "$CFG" || exit $?
# --debug-off lets both M55 cores run, also one that a flash script left halted because
# the MRAM may be incomplete (alp-sdk#3331).
if [ "$DEBUG_OFF" -eq 1 ]; then
	bench_other_core_refuse_note "openocd-ram-run --debug-off" held "Nothing was loaded." || exit $?
fi
BIN="$BD/zephyr/zephyr.bin"
if [ ! -f "$BIN" ]; then
	echo "openocd-ram-run: no '$BIN' -- build the app first (scripts/bench/aen/build.sh)." >&2
	exit 1
fi

# Vector table word[0] = initial MSP, word[1] = initial PC (thumb bit set) --
# same convention ram-run.sh (setpc) and flash-jlink-mramxip.sh (reset-vector
# sanity check) already use for this bench, just read here instead of via
# readelf's entry point (load_image, unlike a JLink `go`, does not set PC).
read -r WORD0 WORD1 <<<"$(xxd -e -l 8 "$BIN" | awk '{print $2, $3}')"
if [ -z "$WORD0" ] || [ -z "$WORD1" ]; then
	echo "openocd-ram-run: could not read the first two words of '$BIN' -- refusing to guess MSP/PC." >&2
	exit 1
fi
MSP="0x$WORD0"
PC=$(printf '0x%X' $(( 0x$WORD1 & ~1 )))   # clear the thumb bit

# Same guard ram-run.sh applies before it will `go`: a slot0/MRAM-linked
# image's reset vector is 0x8xxxxxxx. Loading THAT at ITCM 0x0 here would not
# re-enter a resident MRAM image the way ram-run.sh's mis-load would -- it
# would just run garbage -- but it is exactly the same avoidable mistake, so
# refuse for the same reason: rebuild with the Flow C ITCM retarget first.
if (( 0x$WORD1 >= 0x80000000 )); then
	cat >&2 <<-EOF
	openocd-ram-run: '$BIN' looks slot0/MRAM-linked (word[1]=0x$WORD1) --
	                 this is a Flow C style ITCM RAM-run (load address 0x0).
	                 Rebuild with the Flow C ITCM retarget (see ram-run.sh /
	                 docs/aen-bench-bringup.md, Flow C) before using this script.
	EOF
	exit 1
fi

# NVIC_CLEAR_CMDS -- clear every NVIC ICER (Interrupt Clear-Enable) and ICPR
# (Interrupt Clear-Pending) register before resuming the freshly loaded image
# (alp-sdk#2313). A RAM-run lands on a core that may still carry a RESIDENT
# app's interrupt state: if that app left an IRQ enabled (or merely pending)
# at the NVIC, the freshly loaded image runs straight into that app's ISR the
# instant IRQs are unmasked -- seen on E1M-AEN803 2026W36-0009: IRQn 333
# (CDC_SCANLINE0) with the core stuck at IPSR 0x15D. The MSPLIM/PSPLIM
# clearing in the CMDS array below already puts the STACK state back to a
# cold-reset shape; this puts the INTERRUPT state back the same way. 16 words
# each covers IRQ 0-511 (16*32), comfortably past the E8's highest defined
# IRQ (480) -- ICER/ICPR are both write-1-to-clear, so writing 0xFFFFFFFF to
# all 16 is unconditionally safe (an already-disabled/non-pending bit is
# unaffected).
# Shared by both cores (CORE=hp/he use the same $CMDS array below): a
# resident app's ISR storm is not HE-specific, and clearing these on a core
# that had nothing pending is a no-op, so there is no reason to special-case
# HP out of it.
NVIC_CLEAR_CMDS=()
for _n in $(seq 0 15); do
	_icer_addr=$(printf '0x%X' $((0xE000E180 + 4 * _n)))
	NVIC_CLEAR_CMDS+=(-c "mww $_icer_addr 0xFFFFFFFF")
done
for _n in $(seq 0 15); do
	_icpr_addr=$(printf '0x%X' $((0xE000E280 + 4 * _n)))
	NVIC_CLEAR_CMDS+=(-c "mww $_icpr_addr 0xFFFFFFFF")
done
unset _n _icer_addr _icpr_addr

NAME=$(basename "$BD")
if [ "$CORE" = "he" ]; then
	AP="0x00300000"
	NAMEFMT="M55-HE"
	SELECT_CMDS=(-c "targets alif.m55he" -c "alif.m55he arp_examine")
	cat >&2 <<-EOF
	!! core=he: this OVERWRITES the board's resident HE ITCM stub (the ~4.6 KB
	!! Secure-Enclave park stub, MSP=0x20040000, reset vector 0x00000B58) via
	!! load_image. It is RAM, so a power cycle restores it -- but this script
	!! does not restore it for you, and does not ask before doing this.
	!! Captured backup: <board-farm>/artifacts/evk01-he-itcm-resident-FULL-2026-09-09.bin
	!! (md5 d176f1864a94481c7af3c762d70462a2).
	EOF
else
	AP="0x00200000"
	NAMEFMT="M55-HP"
	SELECT_CMDS=()
fi

# Print which core, explicitly and unambiguously, BEFORE touching the probe.
# This is the fix for the exact defect that caused alp-sdk#2037: OpenOCD's
# own per-line output is tagged with the TARGET NAME ("[alif.m55he]"), not
# the core it actually maps to, so a whole campaign's transcripts all said
# "m55he" while every one of them drove the HP. This line names the AP, the
# one thing that is unambiguous.
echo ">>> openocd-ram-run $NAME  core=$NAMEFMT (AP $AP)  msp=$MSP pc=$PC" >&2

# `adapter usb location` pins the probe to the labgrid-resolved USB path --
# it must run before `init` opens the adapter, and it is prepended here per
# the shared config's own header (never hardcoded into that file). See the
# SAFETY GATE comment at the top of this file.
USB_LOC_CMD="adapter usb location $AEN_OPENOCD_USB_LOCATION; "

# SAFETY GATE step 2/2 -- read-only preflight (init + shutdown, no halt, no
# load_image) BEFORE touching the probe for real. DPIDR is a per-SW-DP
# register, so examining the default target (HP, since only HE carries
# -defer-examine) is enough to surface it regardless of which core CORE
# ultimately selects.
# A fixed shared path here let two concurrent runs (routine on this farm --
# multiple boards, multiple operators) clobber each other's transcript, so an
# operator reading it after an abort could be reading a DIFFERENT board's
# preflight. mktemp gives each run its own file; the path is echoed below
# and also named by bench_jlink_assert_aen_dpidr's own abort message on
# failure, since that is exactly when someone needs to go read it.
PREFLIGHT_OUT=$(mktemp "${TMPDIR:-/tmp}/openocd-ram-run-preflight.XXXXXX") || {
	echo "openocd-ram-run: could not create a preflight transcript file in ${TMPDIR:-/tmp}" >&2
	exit 1
}
echo ">>> openocd-ram-run preflight ($NAMEFMT)  usb=$AEN_OPENOCD_USB_LOCATION  transcript=$PREFLIGHT_OUT" >&2
openocd -f "$CFG" -c "${USB_LOC_CMD}init; shutdown" >"$PREFLIGHT_OUT" 2>&1 || true
bench_jlink_assert_aen_dpidr "$PREFLIGHT_OUT" "openocd-ram-run preflight ($NAMEFMT)" || exit 4
# Preflight passed -- the transcript has done its job, and everything past
# this point re-touches the probe for real, so clean up on this (success)
# path only. A failing preflight exits 4 above BEFORE this line runs, which
# is exactly when the operator needs the file left behind to read.
rm -f "$PREFLIGHT_OUT"

# --debug-off: runs between `resume` and `shutdown`. A failure ends OpenOCD
# with an error; the image is running by then.
DEBUG_OFF_CMDS=()
if [ "$DEBUG_OFF" -eq 1 ]; then
	DEBUG_OFF_CMDS=(-c "$(bench_openocd_debug_off_tcl "$CORE")" -c "alp_debug_off")
fi

# One command per -c, NOT one semicolon-joined string on a single -c: OpenOCD
# suppresses its own command_print output (the "NNN bytes written at address
# ..." line from load_image, and the register echoes from `reg`) when a whole
# chain rides one -c. That leaves a transcript that cannot distinguish a
# successful load from a silent one -- bench-reproduced by running this exact
# sequence with each command on its own -c and getting the full evidence back
# (msplim_s/msplim_ns/msp/pc echoes, "210684 bytes written at address
# 0x00000000"). Order matches the original semicolon chain exactly -- in
# particular SELECT_CMDS (he only: `targets alif.m55he` THEN `arp_examine`)
# still lands between `init` and `halt`, which is load-bearing.
CMDS=(
	-c "adapter usb location $AEN_OPENOCD_USB_LOCATION"
	-c "init"
	"${SELECT_CMDS[@]}"
	-c "halt"
	# Clear a stale DEMCR.VC_CORERESET (TRCENA stays set). Earlier versions set
	# it for a SYSRESETREQ reset-catch (alp-sdk#2422); SYSRESETREQ is ignored on
	# both M55 cores (alp-sdk#3201, see the header), so that reset-catch is gone.
	-c "mww 0xE000EDFC 0x01000000"
	# Core-state gate (alp-sdk#3201). A plain halt can land while the resident
	# app is inside an interrupt or PendSV handler; that exception stays ACTIVE
	# through load_image and `reg xPSR`, so the new image would run its whole
	# life in Handler mode (measured on E1M-AEN803 2026W36-0009: 6/6 faults with
	# the resident caught in its IRQ 333 handler, 3/3 inside PendSV).
	# alp_core_check (bench-env.sh) halts and reads the core up to 8 times,
	# resuming between attempts, and on a sticky or final failure does
	# `shutdown error`, so no command below this line runs.
	-c "$(bench_openocd_core_check_tcl)"
	-c "alp_core_check"
	# The old program's watchdog off (alp-sdk#3293), before anything else changes.
	# It also clears a pending NMI, which the 0x0A000000 below does not.
	-c "$(bench_openocd_wdt_tcl)"
	-c "alp_wdt_off"
	# Passed: the core is halted in Thread mode with nothing active. Clear the
	# resident app's leftover core-level state before loading. SysTick off
	# (SYST_CSR), every NVIC enable and pending, PendSV/SysTick pending
	# (ICSR PENDSVCLR|PENDSTCLR), the MPU enable (Secure MPU_CTRL) and VTOR.
	-c "mww 0xE000E010 0x00000000"
	# Clear all NVIC enables/pendings (alp-sdk#2313) -- see NVIC_CLEAR_CMDS'
	# own header comment above for why this must happen before resume.
	"${NVIC_CLEAR_CMDS[@]}"
	-c "mww 0xE000ED04 0x0A000000"
	-c "mww 0xE000ED94 0x00000000"
	-c "mww 0xE000ED08 0x00000000"
	-c "alp_wdt_check"
	-c "load_image $BIN 0x0 bin"
	-c "alp_wdt_after"
	-c "reg msplim_s 0x00000000"
	-c "reg msplim_ns 0x00000000"
	# The PROCESS stack limits must be cleared too, and for a long time they
	# were not. A RAM-run over an already-running app inherits that app's
	# psplim_s, and Zephyr switches to the main thread on psp -- so if the new
	# image's thread stack sits below the stale limit, the core takes a
	# HardFault before it reaches main(), at a depth that varies with how the
	# two images' stacks happen to line up. Measured on E1M-AEN803 2026W36-0009
	# 2026-09-20: two byte-identical warm loads faulted at DIFFERENT depths
	# (one before PRE_KERNEL_1 console init, one deep in POST_KERNEL), with
	# psplim_s = 0x20005300 left over and psp = 0x2000527c -- below its own
	# limit. The RAM console stayed all-zero, so it reads as a dead board
	# rather than as the stale-register problem it is.
	-c "reg psplim_s 0x00000000"
	-c "reg psplim_ns 0x00000000"
	# Exception masks, both security banks (OpenOCD 0.12.0 names, listed on the
	# bench 2026-12-20): a resident app that died with interrupts masked would
	# otherwise hand the new image PRIMASK/BASEPRI/FAULTMASK set.
	-c "reg primask_s 0x00000000"
	-c "reg basepri_s 0x00000000"
	-c "reg faultmask_s 0x00000000"
	-c "reg primask_ns 0x00000000"
	-c "reg basepri_ns 0x00000000"
	-c "reg faultmask_ns 0x00000000"
	# ...and the EXCEPTION state. A RAM-run lands on a
	# core that is usually still running the previous app -- and if that app
	# died in a fault, the core is sitting in Handler mode with the HardFault
	# still ACTIVE. load_image + `reg pc` + `resume` do not clear that: the
	# fresh image resumes with IPSR = 3 and goes straight back into the fatal
	# spin, printing nothing, so the RAM console reads as an all-zero buffer
	# and the board looks dead. Measured on E1M-AEN803 2026W36-0009 2026-09-20: the
	# PRE-load halt already showed "current mode: Handler HardFault" with
	# SHCSR (0xE000ED24) = 0x00070004 (bit 2 HARDFAULTACT), while CFSR, HFSR,
	# DFSR, MMFAR and BFAR all read 0x00000000 -- i.e. no new fault, purely
	# inherited state.
	#
	# Put the core back where a cold reset would leave it: Thread mode with
	# the Thumb bit set and IPSR = 0, and MSP selected.
	#
	# These cover the ordinary case only. They do NOT rescue a core whose
	# previous app died in a fault: an ACTIVE exception is architecturally
	# sticky, and the only exits are an exception return or a real reset.
	# Measured on E1M-AEN803 2026W36-0009 2026-09-20, on a halted core with the
	# fault active: `mww 0xE000ED24 0x00000000` cleared SHCSR bits 16-18
	# (MEM/BUS/USGFAULTENA) but bit 2 HARDFAULTACT read back SET, and after
	# `resume` the core reported IPSR = 3 again. `reg xPSR` only updates
	# OpenOCD's register cache in that state. So a debugger write cannot clear
	# it, and this script cannot reset the core either (SYSRESETREQ is ignored,
	# alp-sdk#3201) -- which is why alp_core_check refuses such a core before
	# load_image and the operator pulses nRESET instead.
	-c "reg xPSR 0x01000000"
	-c "reg control 0x00000000"
	-c "reg msp $MSP"
	-c "reg pc $PC"
	# Re-read VECTACTIVE/SHCSR/IABR after the load (alp-sdk#3201). A mismatch
	# stops OpenOCD here with the image loaded but NOT resumed (exit 7).
	-c "alp_core_postload_check"
	-c "resume"
	"${DEBUG_OFF_CMDS[@]}"
	-c "shutdown"
)

# Keep a transcript (mktemp, same reason as the preflight's) so the core
# check's readback can be judged after the session.
RUN_OUT=$(mktemp "${TMPDIR:-/tmp}/openocd-ram-run-session.XXXXXX") || {
	echo "openocd-ram-run: could not create a session transcript file in ${TMPDIR:-/tmp}" >&2
	exit 1
}
set +e
openocd -f "$CFG" "${CMDS[@]}" 2>&1 | tee "$RUN_OUT"
OCD_RC=${PIPESTATUS[0]}
set -e

# The procs build their REFUSE/UNSTABLE tokens at run time, so these greps
# cannot match the -c text OpenOCD echoes at debug_level 3.
# alp_core_check refused in-session: nothing was loaded. Print the readback and
# the nRESET remedy, and exit 6 whatever OpenOCD's own exit code was.
if grep -q 'alp-core-check: REFUSE ' "$RUN_OUT"; then
	echo "!! openocd-ram-run ($NAMEFMT): load refused before load_image -- the image was NOT loaded." >&2
	bench_openocd_core_check_verdict "$RUN_OUT" "openocd-ram-run ($NAMEFMT)" refused || true
	exit "$AEN_CORE_CHECK_EXIT"
fi
# A watchdog proc refused in-session: nothing was loaded. Exit 14.
if grep -aq '^alp-wdt: REFUSE ' "$RUN_OUT"; then
	bench_openocd_wdt_verdict "$RUN_OUT" "openocd-ram-run ($NAMEFMT)" || exit $?
fi
# alp_core_postload_check stopped it: loaded, NOT resumed. Exit 7.
if grep -q 'alp-core-check: UNSTABLE ' "$RUN_OUT"; then
	bench_openocd_core_check_verdict "$RUN_OUT" "openocd-ram-run ($NAMEFMT)" unstable || true
	exit "$AEN_CORE_CHECK_LOADED_EXIT"
fi
# alp_debug_off stopped it: loaded and resumed, debug still on. Exit 7.
if [ "$DEBUG_OFF" -eq 1 ] && grep -q 'alp-debug-off: FAILED ' "$RUN_OUT"; then
	bench_openocd_debug_off_verdict "$RUN_OUT" "openocd-ram-run ($NAMEFMT)" || true
	exit "$AEN_CORE_CHECK_LOADED_EXIT"
fi
if [ "$OCD_RC" -ne 0 ]; then
	echo "openocd-ram-run: OpenOCD exited $OCD_RC -- transcript: $RUN_OUT" >&2
	exit "$OCD_RC"
fi
# OpenOCD succeeded, so both in-session checks passed and the image WAS loaded
# and resumed. Re-judge the readback in bash anyway: a missing or contradicting
# readback means the run is not trustworthy -- exit 7, not 6, because the
# image did run.
bench_openocd_core_check_verdict "$RUN_OUT" "openocd-ram-run ($NAMEFMT)" loaded || exit $?
bench_openocd_wdt_verdict "$RUN_OUT" "openocd-ram-run ($NAMEFMT)" || exit $?
if [ "$DEBUG_OFF" -eq 1 ]; then
	bench_openocd_debug_off_verdict "$RUN_OUT" "openocd-ram-run ($NAMEFMT)" || exit $?
fi
rm -f "$RUN_OUT"
