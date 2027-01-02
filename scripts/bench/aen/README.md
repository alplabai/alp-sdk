<!-- cross-platform-lint:ignore -->
# AEN803 (Alif Ensemble E8) bench flash + RAM-run helpers

Runnable companions to [`docs/aen-bench-bringup.md`](../../../docs/aen-bench-bringup.md).
These wrap the J-Link CommanderScript and Alif SETOOLS flows used to flash,
RAM-run, and read back AEN803 (E8, M55-HE) bench apps over SWD. They are
**Linux-side bench tooling**: J-Link Commander (`JLinkExe`) plus the Alif
Security Toolkit (`app-gen-toc` / `app-write-mram`), both Linux binaries on
this bench. Run them under WSL2 on Windows; macOS has J-Link but not the
Alif SETOOLS.

Maintained by **Alp Lab AB**.

## SETOOLS is license-gated — alp-sdk does not redistribute it

The **Alif Security Toolkit (SETOOLS)** — the `app-release-exec-linux`
directory with `app-gen-toc` and `app-write-mram` — is **license-gated** and
is **NOT redistributed by alp-sdk**. Obtain it from Alif under their license,
then point the helpers at it:

```sh
export SETOOLS_DIR=<path-to>/app-release-exec-linux
```

Flow A (`flash-run.sh`) and Flow D (`flash-jlink.sh`) hard-require it and
error out if `SETOOLS_DIR` is unset. Flow C (`ram-run.sh`), `reread.sh`, and
`build.sh` do **not** need SETOOLS.

## Quick start

```sh
# 1. Resolve env (workspace, toolchain, J-Link, board). Source the shared
#    layer; override any host-specific value by exporting it first.
export ZEPHYR_SDK_INSTALL_DIR=<your-zephyr-sdk>     # for the arm-zephyr-eabi tools
export SETOOLS_DIR=<...>/app-release-exec-linux     # Flow A/D only (license-gated)
export LG_COORDINATOR=<host>:<port>                 # your labgrid coordinator; no default
export LG_PLACE=<your-bench-place>                  # the bench board, by PLACE NAME (resolved via labgrid) --
                                                     # resolves SE_UART, the console, and (alp-sdk#2064) which
                                                     # J-Link probe every helper below is allowed to open --
                                                     # also used opportunistically by Flow D's resident-ATOC
                                                     # guard once SE_UART resolves (#2027)

# 2. Build an app for the AEN803 M55-HE target.
scripts/bench/aen/build.sh examples/aen/aen-gpio-bench

# 3. Flash + boot + read back the RAM console (pick a flow).
scripts/bench/aen/flash-jlink.sh "$BENCH_ROOT/build/aen-gpio-bench"   # Flow D
scripts/bench/aen/flash-run.sh   "$BENCH_ROOT/build/aen-gpio-bench"   # Flow A
scripts/bench/aen/ram-run.sh     "$BENCH_ROOT/build/aen-gpio-bench"   # Flow C
```

## `LG_PLACE` — the bench board is addressed by PLACE NAME, not a raw device path (alp-sdk#2032)

**The maintainer's hard rule: never touch a bench connection by hand — every
connection goes through labgrid, addressed by PLACE NAME, never a raw device
path.** `export LG_PLACE=<your-bench-place>` before sourcing `bench-env.sh`
(directly, or via any helper that sources it) and `SE_UART` plus the console
and SWD-probe addresses are all resolved LIVE from `labgrid-client -p
"$LG_PLACE" show` — never from a hand-maintained device-path table. This is
not optional hygiene: the 2026-09-07 incident happened because a stale table
had the SE-UART and app-console device paths for one board **swapped**, and
pointed a J-Link selector at a **different** board's probe entirely (multiple
probes on this bench share one cloned OEM serial -- the exact count has
drifted before and is not repeated here -- so a serial alone cannot tell
them apart).

```sh
export LG_COORDINATOR=<host>:<port>    # your labgrid coordinator; no default
export LG_PLACE=<your-bench-place>     # you must already hold this place's reservation
source scripts/bench/aen/bench-env.sh
echo "$SE_UART $LG_CONSOLE_HOST:$LG_CONSOLE_PORT $LG_SWD_PATH"
```

`bench-env.sh` also verifies the reservation is actually held **by you**
(`show`'s `acquired:` must equal `"$(hostname)/$(whoami)"`, alp-sdk#2064 —
not merely non-empty: a place another operator holds must refuse exactly
like a lapsed one, never resolve values for a board this invocation does not
hold) before resolving anything — a lapsed, never-taken, or
someone-else's-held reservation aborts loudly (non-zero from the `source`),
it never silently resolves whatever labgrid last remembered. There is **no
default place**: leaving `LG_PLACE` unset never falls back to guessing a
board.

### The raw device-path variables are an escape hatch, not the normal path

`SE_UART` can still be exported directly for genuinely off-labgrid work —
`erase-storage.sh`'s BENCH-VERIFIED run documents exactly that case. Doing
so **without** `LG_PLACE` set now prints an explicit warning
naming the hazard (stale paths, wrong board, `/dev/ttyUSBn` numbering is
enumeration-order-assigned and not stable across a reboot/replug) — it is
still honoured, just no longer silent. `LG_PLACE` wins whenever both are set:
a raw `SE_UART` exported alongside it is ignored, with a note saying so.

### J-Link probe selection is routed through labgrid (alp-sdk#2064)

**The hazard, plainly: `-SelectEmuBySN` alone CANNOT tell this bench's J-Link
probes apart — multiple of them answer the same cloned OEM serial
(`000603000869`; the exact count has drifted before and is not repeated
here). Selecting by serial alone can silently attach to a
DIFFERENT board than the one you hold the labgrid reservation for**, with no
error — the SW-DP IDR safety gate (`bench_jlink_assert_aen_dpidr`, below)
catches only a wrong-CHIP attach (an AEN vs a GD32 vs a V2N CM33), never a
wrong-BOARD attach among the three physically-identical AEN places.

Every `JLinkExe` invocation in this directory therefore goes through
`bench_jlink_run()` (`bench-env.sh`), the in-tree port of
`board-farm/bin/jlink-run.sh`'s isolation mechanism: it resolves the target
probe's real USB path from `LG_SWD_PATH` (labgrid-resolved, see
`bench_labgrid_resolve` above), masks every OTHER probe's `/dev/bus/usb` node
AND its sysfs device directory out of view inside a private, unprivileged
mount+net+ipc namespace, brings the namespace's own loopback up, then selects
by the (now-unambiguous) serial. It **refuses** rather than guesses when
`LG_SWD_PATH` is not resolved, when a sibling probe can't be FULLY masked
(an unreadable `busnum`/`devnum`, a vanished usbfs node, or -- after
masking -- more than one vendor-`1366` device still visible in sysfs), or
when the caller passed neither `-CommandFile` nor `-CommanderScript` — see
the next paragraph for why that last one matters. Callers must `export
LG_PLACE=<labgrid place>` (and `LG_COORDINATOR`) before running any helper
here. See `bench_jlink_run`'s own header comment in `bench-env.sh` for why
all four masking parts are load-bearing.

`bench_jlink_run()` ALSO ports `jlink-run.sh`'s probe-brick guard: these
probes are CLONES and a SEGGER firmware-update write to one is
unrecoverable, so `exec DisableAutoUpdateFW` is injected as the first line
of the caller's `-CommandFile`/`-CommanderScript` before any probe opens —
refusing outright if neither flag is present, since there is then nowhere
to inject it.

`bench_labgrid_resolve()` (above) also confirms the labgrid reservation is
held BY THE CALLING OPERATOR, not merely by someone: a place another
operator holds refuses exactly like a lapsed one.

## Scripts

| Script | Flow | What it does |
| ------ | ---- | ------------ |
| `bench-env.sh` | — | Shared, sourced env layer. Resolves `BENCH_ROOT`, the arm-zephyr-eabi toolchain prefix, the JLink binary, board, J-Link device profiles. **Source it, don't execute it.** |
| `build.sh <app> [-D...]` | — | Pristine `west build` for the M55-HE target. Auto-detects the app overlay, passes `EXTRA_ZEPHYR_MODULES` (alp-sdk + hal_alif), prints errors + the memory-region summary + a `BIN OK` line. **Board-qualified overlay/.conf preflight (#2094/#2235), exit 2:** before invoking `west`, refuses when the app's `boards/` ships an AEN board-qualified overlay or `.conf` that would silently not apply to `$AEN_BOARD` — a `.conf` mismatch, both the full and short stem present at once (Zephyr itself then FATAL_ERRORs), a bare/board+SoC near-miss name, or a malformed `AEN_BOARD` (leading/trailing `/`, empty qualifier segment). **Choosing the files yourself (#3244):** `-DDTC_OVERLAY_FILE=<file>` skips the overlay check only, and `"-DCONF_FILE=prj.conf;<file>"` skips the `.conf` check only (it replaces `prj.conf` too, so name it). With `-DAPPLICATION_CONFIG_DIR=<dir>` Zephyr reads `<dir>/boards` instead of the app's `boards/`, so the check runs on that directory; a `<dir>` that does not exist exits 2. The script prints one line for each skipped check. `-DEXTRA_DTC_OVERLAY_FILE` and `-DEXTRA_CONF_FILE` only add files and skip nothing. See the script's own header comment for the full derivation. |
| `flash-jlink.sh [--replace-atoc] [--atoc-unqueryable] <build-dir> [read-bytes]` | **D** | J-Link **direct MRAM flash** (no SE-UART *required*). `app-gen-toc` builds the signed ATOC, the part-number device profile unlocks the built-in Alif MRAM loader, a sector-padded `loadbin` (see #2233 below) writes the package at its per-build start address (parsed from `app-package-map.txt`), `RSetType 2`/`r`/`g` pin-resets so the SE reloads it, then a generic-device RAM-console read-back. **`app-write-mram -p`/`loadbin` REPLACE the whole ATOC (#2025).** As of **#2027**, `bench_flowd_atoc_guard()` decides how that gets checked: if `$SE_UART` is **exported**, it calls the SAME `bench_atoc_replace_guard()` Flow A uses — queries the resident ATOC first and refuses (exit 5) on a foreign entry unless `--replace-atoc` is also passed, exactly like Flow A. If `$SE_UART` is **unset** (Flow D's normal, no-serial-required case), the #2029 interim behaviour is unchanged: refuses (exit 8) unless `--atoc-unqueryable` is passed to acknowledge that any other resident boot entry (an A32 chain, an HP app) will be silently delisted — the abort message names both ways forward. `--atoc-unqueryable` and `--replace-atoc` are never merged or aliased: `--atoc-unqueryable` says "I cannot check (no SE-UART here)", `--replace-atoc` says "I checked and I still want to replace it" — a habitual `--atoc-unqueryable` on a no-SE-UART slot must never also silence the SE_UART-present guard on a board where the resident TOC genuinely can be read (and is in fact ignored there, since a real check ran). **If `$SE_UART` is exported but the query cannot complete** (a stale or wrong device path, or no SETOOLS `maintenance` binary), the refusal is unchanged — exit 5, nothing written — and since #2187 the remedy it prints is flow-aware: on Flow D it tells you to point `SE_UART` at this slot's real SE-UART (prefer `LG_PLACE`) or to `unset SE_UART` and pass `--atoc-unqueryable`, and says explicitly that `--replace-atoc` is NOT the way out of a check that never ran. Flow A's wording is unchanged there, because on Flow A the SE-UART *is* the write transport. **Sector-pads and proves the write (#2233):** before writing, reads the MRAM sector(s) the package touches and overlays the package on them (`flowd_sector_pad.py` via `bench_flowd_prepare_write()`), then `loadbin`s that PADDED image instead of the raw package — the built-in loader rewrites the WHOLE 16 KiB sector and never reads its prior contents, so an unpadded write would turn every neighbouring byte to `0xFF`. **Gates on a fresh-session read-back (`bench_flowd_proof()`), not `verifybin`** (which only ever compared against J-Link's own flash cache, never a real chip read): a NEW J-Link session `savebin`s the written range back and `cmp`s it against the padded image; **exit 3** on any mismatch. Also **exit 9** (the sector-pad plan/read/build step itself refused or failed), **exit 4** (DPIDR preflight says this is not the AEN E8), **exit 2** (the part-number device profile could not connect), **exit 7** (flash verified, but the post-boot console read never opened the probe). **exit 10** (`FLOWD_DRY_RUN` set — nothing written), **exit 11** (RACE DETECTED — the board HAS already been written and booted, restore from the printed paths). Not a persistence proof across a power cycle. |
| `flash-jlink-hp.sh [--replace-atoc] [--atoc-unqueryable] <build-dir> [sram0_beacon_addr]` | **D** | J-Link **direct MRAM flash for the M55-HP core** (no SE-UART *required*) — same shape as `flash-jlink.sh` but authors an `M55_HP` ATOC (`loadAddress 0x50000000`, entry name `HP-APP`) and reads back a liveness beacon from SRAM0 instead of the RAM console. **Same `bench_flowd_atoc_guard()` SE_UART-gated behaviour, same exit 5/8, same `--replace-atoc`/`--atoc-unqueryable` distinction as `flash-jlink.sh` above (#2025/#2027)** — an HP ATOC replaces whatever was resident, including a slot0 image. **Sector-pads and proves the write (#2233)** the same way as `flash-jlink.sh` above — padded `loadbin`, then a fresh-session `bench_flowd_proof()` read-back replaces the old `verifybin` gate. **exit 3** on any read-back mismatch, **exit 9** (sector-pad prepare step failed). Also **exit 4** (DPIDR gate), **exit 2** (part-number profile could not connect), **exit 7** (beacon read-back never opened the probe). **exit 10** (`FLOWD_DRY_RUN` set — nothing written), **exit 11** (RACE DETECTED, board already written/booted — restore from the printed paths). Not a persistence proof across a power cycle. |
| `flash-jlink-mramxip.sh [--replace-atoc] [--atoc-unqueryable] <build-dir> [read-bytes]` | **D** | J-Link **MRAM-XIP / slot0 two-blob** flash for an app linked into MRAM slot0 (a real NPU model that overflows ITCM). Writes the app → `0x80010000` + the signed ATOC → its parsed address; the slot0 link comes from the board `_defconfig` (`CONFIG_USE_DT_CODE_PARTITION=y`), so a plain build already qualifies — a `0x8000xxxx` vector means a Flow C fragment/overlay is still layered. See the script header for the gotcha on returning to ITCM apps afterwards. **Same `bench_flowd_atoc_guard()` SE_UART-gated behaviour, same exit 5/8, same `--replace-atoc`/`--atoc-unqueryable` distinction as `flash-jlink.sh` above (#2025/#2027).** The guard call is placed as early as possible — right after arg parsing, before this script's own first J-Link touch — because of an open question recorded in the script that #2027 did not resolve: whether `maintenance -c $SE_UART -opt gettoc` itself resets the target. If it does, `AP[3]` (APAddr `0x00300000`) could be gone by the time step 3's pre-programming halt runs; the documented, still-safe failure mode there is the existing `!! HALT FAILED before programming` abort (**exit 5**, nothing written) — not silent corruption — but it remains unverified on real silicon whether the SE_UART-present path ever actually reaches that state on this script. **Sector-pads BOTH blobs and proves them (#2233):** `bench_flowd_prepare_write()` reads every sector either blob touches, overlays both on them (merged into one image if they land in the same sector), and both `loadbin`s (still `, noreset` on each, #1902 unchanged) write the PADDED images. The old per-blob `verifybin` count is gone, replaced by a fresh-session `bench_flowd_proof()` read-back of both ranges — **exit 3** on any mismatch, **exit 9** if the sector-pad prepare step itself fails. The `#1902` loadbin-failure and pre-programming-halt gates are unchanged. **exit 10** (`FLOWD_DRY_RUN` set — nothing written), **exit 11** (RACE DETECTED, board already written/booted — restore from the printed paths). Not a persistence proof across a power cycle — the header's own cold-cycle readback requirement still stands. |
| `flash-run.sh [--replace-atoc] <build-dir> [read-bytes]` | **A** | **Production MRAM flash** over the SE-UART. Stages the signed-ATOC JSON, `app-gen-toc` + `app-write-mram` burn over `$SE_UART` (SES auto-enters maintenance, resets + boots), then a J-Link read-back of the RAM console. **GUARD (#2025, exit 5):** before the write, queries the resident ATOC (`maintenance -opt gettoc`) and refuses to proceed if any entry other than `DEVICE`/`ALP-HE` is resident, or if the query itself can't be verified — `app-write-mram -p` replaces the whole ATOC, not a merge. `--replace-atoc` opts out for an intentional replace. **It halts no core** ([#3331](https://github.com/alplabai/alp-sdk/issues/3331), [`docs/debugging-aen.md`](../../../docs/debugging-aen.md)): do not restart the board during the write. |
| `flash-run-dualcore.sh [--replace-atoc] <hp-build-dir> <he-build-dir>` | **A** | **Dual-core deferred-TOC** two-entry ATOC over the SE-UART: `ALP-HP` boots normally (`["load","boot"]`), `ALP-HE` is flagged `["load","boot","deferred"]` so the SES skips its boot-time release and the HP image un-defers + releases it at runtime with `se_service_process_toc_entry()` (service 500) via `CONFIG_ALP_SDK_MPROC_BOOT_ALIF_SE_DEFERRED_TOC`. Fixes the `["load"]`-only pattern, which reports "Loaded, Verified" while the ITCM destination holds no image and locks up the peer on release — see the script header and `docs/aen-bench-bringup.md`. **GUARD (#2025, exit 5):** same resident-ATOC check as `flash-run.sh`, allowing this script's own `ALP-HP`/`ALP-HE` pair and refusing any other resident entry. `--replace-atoc` opts out. **It halts no core** ([#3331](https://github.com/alplabai/alp-sdk/issues/3331), [`docs/debugging-aen.md`](../../../docs/debugging-aen.md)): do not restart the board during the write. |
| `flash-update-log-firewall-probe.sh [--package-only] [--replace-atoc] <he-build-dir>` | **D** | Firmware-update-log HE direct-write MRAM firewall probe. Builds an app-only ATOC by default so any already-provisioned DEVICE/firewall policy is preserved; set `ALP_AEN_INCLUDE_DEVICE_CONFIG=yes` only for deliberate DEVICE replacement, and `ALP_AEN_DEVICE_CONFIG_JSON=<file>` to name a board-specific config already staged under SETOOLS `build/config`. **GUARD (#2025, exit 5):** before the write, queries the resident ATOC and refuses to proceed if any entry other than `DEVICE`/`HE-PROBE` is resident, or if the query can't be verified — the `loadbin` below writes the same replacing (not merging) ATOC structure `app-write-mram -p` does. `--replace-atoc` opts out. **Sector-pads and proves the write (#2233; exit 9 if that prepare step itself fails)** the same way as `flash-jlink.sh` above. **Gates on a fresh-session `bench_flowd_proof()` read-back, not `verifybin`: exit 3** on any mismatch — the MRAM write has already happened (that is what `loadbin` is), but (#1526) `RSetType 2`/`r`/`g` are a SEPARATE CommanderScript that only runs once this gate passes, so a failed proof keeps the `HE-PROBE` ATOC entry (`"flags": ["load", "boot"]`) from ever being pin-reset into and booted — `alp_ulog_partition` stays untouched at exit 3, not overwritten. Re-read the partition from a known-good state before trusting the `BASELINE_WORDS` captured earlier in the same run regardless. **exit 10** (`FLOWD_DRY_RUN` set — nothing written), **exit 11** (RACE DETECTED — the write session's own pre-load savebin differs from the pre-read; restore from the printed paths). Not a persistence proof across a power cycle. |
| `flash-update-log-dual.sh [--package-only] [--replace-atoc] <hp-build-dir> <he-build-dir>` | **D** | Firmware-update-log dual-M55 package: HP owner boots first and releases HE client. Builds an app-only ATOC by default for the same firewall-policy reason as the probe helper. **GUARD (#2025, exit 5):** before the write, queries the resident ATOC and refuses to proceed if any entry other than `DEVICE`/`HP-OWNER`/`HE-CLIENT` is resident, or if the query can't be verified. `--replace-atoc` opts out. **Sector-pads and proves the write (#2233; exit 9 if that prepare step itself fails)** the same way as `flash-jlink.sh` above. **Gates on a fresh-session `bench_flowd_proof()` read-back, not `verifybin`: exit 3** on any mismatch — same split-CommanderScript shape as the firewall probe (#1526): the write has already happened, but `RSetType 2`/`r`/`g` are a separate script gated on this proof passing, so a failed proof keeps the `HP-OWNER` ATOC entry (`"flags": ["load", "boot"]`) from being booted and releasing the HE client — `alp_ulog_partition` stays untouched at exit 3. Re-read the partition from a known-good state before trusting the update log a successful run produced regardless. **exit 10** (`FLOWD_DRY_RUN` set — nothing written), **exit 11** (RACE DETECTED — restore from the printed paths). Not a persistence proof across a power cycle. |
| `read-update-log-proof.sh [--expect-hw\|--expect-firewall-probe]` | (B) | Re-read the firmware-update-log SRAM0 proof beacons without reflashing. Use this after the probe or dual-M55 run to prove what the silicon actually did; the firewall mode decodes PASS/FAIL and exits non-zero if HE changed the MRAM log partition. |
| `openocd-ram-run.sh [--debug-off] <build-dir> [core: hp(default)\|he] [openocd_cfg]` | **C** (OpenOCD) | **`--debug-off`** (default off) switches debug off on both M55 cores after `resume` (DHCSR `0xE000EDF0` = `0xA05F0000`) and exits 7 if C_DEBUGEN (bit 0) or S_HALT (bit 17) still reads as set: OpenOCD 0.12.0 never clears C_DEBUGEN itself. A core that was left halted starts to run. **RAM-run** an ITCM image via OpenOCD against the board-farm's shared SWD config (`AEN_OPENOCD_CFG`, host-specific, no default), able to address the E8's OTHER M55 core (M55-HE, CoreSight AP `0x00300000`) that `ram-run.sh`'s JLinkExe generic attach cannot reach (alp-sdk#2037: an entire campaign unknowingly drove M55-HP, AP `0x00200000`, believing it was the HE). **`core` defaults to `hp` and every plain invocation keeps driving the HP exactly as before** — pass `he` explicitly to opt in; doing so prints an explicit `core=M55-HE (AP 0x00300000)` line (OpenOCD's own per-target-name tag does NOT reliably say which AP answered) and a warning that it overwrites the board's resident HE ITCM stub (RAM-only, power-cycle-recoverable, but not silent). Refuses (exit 1) on a slot0/MRAM-linked image (reset vector `>= 0x80000000`) — same guard as `ram-run.sh`. **Wrong-board safety gate (alp-sdk#2037): requires `AEN_OPENOCD_USB_LOCATION` (exit 2 if unset — see below) and runs a read-only `init;shutdown` preflight checked against `bench_jlink_assert_aen_dpidr` (exit 4 on mismatch) BEFORE any `halt`/`load_image`** — this bench has three same-serial J-Links and a bare OpenOCD invocation picks one arbitrarily. **Core-state gate (alp-sdk#3201): Flow C over OpenOCD does NOT reset the core. The script loads only onto a core it has observed halted, not locked up, Secure, in Thread mode and with no active exception.** Inside the OpenOCD session, before `load_image`, `alp_core_check` halts the core and reads it, up to 8 attempts. It requires DHCSR (`0xE000EDF0`) `S_HALT` set, `S_LOCKUP` clear and `S_SDE` set; DSCSR (`0xE000EE08`) `CDS` set; IPSR (`reg xPSR`) 0 and ICSR (`0xE000ED04`) `VECTACTIVE` 0; SHCSR (`0xE000ED24`) `& 0x00000DBF` 0; and NVIC IABR0..15 (`0xE000E300..0xE000E33C`) all 0. A sticky failure (`S_LOCKUP`, SHCSR HARDFAULTACT or NMIACT, IPSR 2 or 3) refuses at once. Any other failure resumes the core for 30 ms and tries again. After a pass, and before resume, the script turns SysTick off and clears NVIC enable/pending, PendSV/SysTick pending, the Secure MPU enable, VTOR, the stack limits and `primask`/`basepri`/`faultmask` (`_s` and `_ns`). It then loads the image and re-reads VECTACTIVE/SHCSR/IABR. It does NOT reset peripherals, DMA, clocks or caches: a display controller still raising IRQ 333, for example, storms the new image as soon as it enables that IRQ. **Exit 6** means the core was not clean and nothing was loaded. The fix is an nRESET pulse, J-Link `r0` / `Sleep 200` / `r1` under the held reservation with the probe pinned by USB path (`RSetType 2` / `r` / `g` is not verified for this), then run the script again. The pulse reboots the whole SoC (SE, HP and HE); afterwards the HE is in whatever state the resident ATOC leaves it (today the SES park stub, which passes). The script never pulses nRESET itself. **Exit 7** means the image WAS loaded but the run cannot be trusted: either the post-load re-check failed (the core was NOT resumed), or OpenOCD exited 0 but the bash re-check found the readback missing or inconsistent. An earlier version relied on a DEMCR `VC_CORERESET` + AIRCR `SYSRESETREQ` reset-catch (alp-sdk#2422). Measured on an E1M-AEN803 bench unit, DPIDR `0x4c013477`, OpenOCD 0.12.0, 2026-12-20: `SYSRESETREQ` is ignored on both M55 cores, halted or running (AIRCR reads `0xFA050000` right after the write, DHCSR and PC unchanged). #2422 arm G (0/3) is unexplained. **Bench-verified on an AEN EVK bench unit (2026-09-10):** the restored `command_print` output showed `113960 bytes written at address 0x00000000` and all four register echoes. |
| `ram-run.sh <build-dir> [sleep_ms] [size] [preload]` | **C** | **RAM-run** an ITCM image (no MRAM write): the load base is DERIVED from the LOAD segment with the lowest `p_paddr` among segments with nonzero `p_filesz` (`readelf -l`) — NOT just the first LOAD segment (an ITCM-retargeted link's first LOAD segment is often a zero-FileSiz `.bss` in DTCM) and not hard-coded `0x0` — an app that hard-codes a slot0 `CONFIG_FLASH_LOAD_OFFSET` still links at a non-zero ITCM address and is loaded there. Needs `arm-zephyr-eabi-nm`/`-readelf` on `PATH` (or `ZEPHYR_SDK_INSTALL_DIR` set) — on a fresh Zephyr SDK install these live under `<sdk-root>/arm-zephyr-eabi/bin`, not the default `PATH` — **and gawk (GNU awk)**, checked explicitly before use: the LOAD-segment derivation needs `strtonum()`, a gawk extension mawk/BSD awk lack. **TWO SEPARATE JLinkExe sessions (alp-sdk#2076), both routed through `jlink_run()` — by default the in-tree `bench_jlink_run()` (`LG_PLACE`, alp-sdk#2064, see above), or the board-farm's `jlink-run.sh` wrapper instead if `AEN_JLINK_RUN` is exported (`BENCH_PLACE`/`LG_PLACE` names the place either way — see below):** session 1 `loadbin`s to that base, `setpc <entry>` (thumb-bit cleared), `go`s, then `exit`s leaving the target RUNNING (no halt, no reset — **bench-verified** 2026-09-13 on two E1M-AEN803 modules, serial 2026W36-0001 and serial 2026W36-0002, `examples/peripheral-io/blink`, 6 of 6 clean; **NOTE (#2235, #3172):** between #2235 and #3172 blink shipped no E1M-AEN803 M55-HE overlay twin, so `build.sh examples/peripheral-io/blink` on the AEN bench farm's default `AEN_BOARD` (M55-HE) exited 2 at its board-qualified preflight; #3172 added that twin, so the default M55-HE target builds again, and `AEN_BOARD=alp_e1m_aen803_m55_hp/ae822fa0e5597ls0/rtss_hp` still builds M55-HP); the host then sleeps `sleep_ms`; session 2 is a FRESH `connect` + `mem8` (no halt) that reads and ASCII-decodes the RAM console. The app is guaranteed to run for **at least** `sleep_ms`, not exactly it — routing each session through the wrapper (a labgrid reservation check + an OpenOCD probe-firmware read before every JLinkExe call) adds its own overhead on top, measured stretching a 1.5s gap to about 3.1s. The read is therefore no longer a frozen snapshot at `sleep_ms`, and unlike `dev`'s single-session shape (which left the core halted on exit) this leaves the core **running** on exit. An in-session `halt` after `go` measured an incoherent core and a failed `mem8` on real hardware (serial 2026W36-0001/2026W36-0002, 2026-09-13) even though the app was healthy — the two-session, no-halt-before-read shape is the one measured to work. Session 1 is judged complete only once JLinkExe itself reports `Script processing completed.` (printed once, only after `loadbin`/`setpc`/`go`/`exit` have ALL run — verified against 5 real V9.74 transcripts and against every crash/truncation shape reviewed, wherever in the sequence it lands, including right after `go`) — a crashed or truncated session is reported as exactly that, never folded into a `loadbin`/`setpc`/`go` failure (review round 3). `setpc`/`go` are then checked against what a real successful session actually prints: `setpc`'s own window must be EMPTY and `go`'s must hold only the `Memory map '...' is active` banner — anything else (including JLinkExe's real rejections, `Syntax: SetPC <addr>` / `CPU is not halted !`) is a rejection. **Exit codes:** **1** — toolchain (`arm-zephyr-eabi-*`) not found, the system `awk` has no `strtonum()` (requires gawk), the build dir's `zephyr.elf` doesn't exist, `mktemp` failed, or a `preload` file that doesn't exist (`set -e` abort); **2** — `AEN_JLINK_RUN` is exported but not executable, or is exported with no `BENCH_PLACE`/`LG_PLACE` to pass it, or `sleep_ms` is not a plain non-negative decimal integer (all checked before any probe access) — when `AEN_JLINK_RUN` is NOT exported (the default), an unresolved `LG_PLACE` instead surfaces as exit **7** below, from `bench_jlink_run()`'s own refusal inside the first JLinkExe session; **3** — the ELF has no `ram_console_buf` symbol (UART-console build; the ELF itself is confirmed to exist first — exit 1 otherwise); **4** — no LOAD segment with nonzero `FileSiz`, a non-hex parsed base, or the DPIDR preflight says this is not the AEN E8; **5** — derived base `>= 0x80000000` (slot0/MRAM-linked); **6** — derived base isn't `0x0`, the ITCM global alias, or SRAM; **7** — a connect failure in any of the three JLinkExe sessions (preflight/load/read), including a `jlink_run()` refusal before JLinkExe ever ran (`bench_jlink_run()`'s own `LG_SWD_PATH`-unresolved/probe-vanished message by default, or `jlink-run.sh`'s place-not-held/board-unpowered/USB-mask-failure message if `AEN_JLINK_RUN` is exported) — that message is in the transcript, not just `bench_jlink_assert_connected`'s generic one; **8** — session 1 completed but `loadbin` did not report `O.K.` (a stale image already resident in ITCM/DTCM could otherwise boot and be read back as this run's output) — judged on the LAST matching `loadbin $BIN $BASE` window, so a same-path preload's own successful `loadbin` ahead of it can't mask this; **9** — session 2's `mem8` itself failed (`Could not read memory.` or no dump line at all); **10** — session 1's JLinkExe transcript never reported `Script processing completed.` — crashed, killed, or truncated at ANY point (before `loadbin`, right after `go`, mid-teardown, ...); **11** — `setpc` or `go` printed something other than the expected empty/banner-only window — a real rejection. All transcripts and generated CommandFiles live under one `mktemp -d` under `$TMPDIR`, created just before the first transcript write (so an early exit 1/2/3/4/5/6 leaves nothing behind) — removed only once `$RUN_OK` is set, just before the final success output, not keyed off `$?`. `SIGINT`/`SIGTERM` are NOT trapped (an earlier attempt regressed a calling loop's own Ctrl-C-abort behaviour and didn't actually speed up teardown — see the script's own comment) — a killed run dies by the signal like any other untrapped command and still keeps its WORKDIR via the `$RUN_OK`-gated EXIT trap; a signal delivered to ONLY this script's own pid (not its process group) while it's waiting on the inter-session `sleep` or a `jlink_run` call is deferred by bash itself until that finishes (a real Ctrl-C or a process-group kill is immediate). Optional `preload` JLink file runs after halt / before loadbin in session 1 (e.g. clear a SoC integration reg). |
| `erase-storage.sh [--dry-run] [--check-only] [--sku <SKU>]` | **D** | **PROVISIONING (#1430) — erase the customer storage window before a SoM ships**, so the module does not leave manufacturing carrying a previous app's image where the customer's first NVS write lands (#1334 measured ~110 KiB of stale app image there). **It does not check whether a Linux image reaches into the window (#3218); if one does, the erase destroys it.** It prints a warning. Defaults to the `E1M-AEN801` preset; `--sku <SKU>`/`ALP_AEN_SKU` targets another AEN SKU with the same `storage`/`atoc` layout (e.g. `E1M-AEN803`) — previously hard-coded (#2233 review blocker 2). **[BENCH-VERIFIED 2026-08-30]** — run once against a real module (off-labgrid E1M-AEN801, `AE822FA0E5597LS0`), `verify successful`, cold power-cycle confirmed `u VB` on the `ALP-HE` row (ATOC band untouched); **that transcript predates the #2233 fix below**. Still confirm the DPIDR gate and re-read the transcript on each subsequent unit — one bench run is not a standing guarantee against a different module. The window is DERIVED from `metadata/e1m_modules/<SKU>.yaml`'s `memory_map:` (today `0x80560000`, 96 KiB) and refused (**exit 5**) unless it ends exactly where the SE-owned `atoc` band begins — an overshoot lands in the live ATOC and drops the board to `No ATOC`. **The erased value on this MRAM is `0x00`, NOT `0xFF`** (#1430: `write_block_size=16 erase_value=0x00`), so the pattern written is `/dev/zero`; a J-Link `erase` does **not** clear MRAM on this part, hence `loadbin` through the part-number device profile. **ATOC-TRAILER OVERLAP CHECK (#2233 review blocker 2):** before any write, resolves where the RESIDENT ATOC package actually starts (`scripts/bench/aen/atoc_trailer.py`, bench-measured on one real E1M-AEN803 board, serial 2026W36-0001, 2026-09-19 — a package can start well inside the nominal `storage` window this script erases) and **refuses (exit 7)** if the erase window would overlap it, or **refuses (exit 6)** if the trailer is present but internally inconsistent (location cannot be determined safely); a genuinely blank trailer (no resident package) proceeds. Now reads the WHOLE `atoc` region (not just its trailer-bearing top sector, alp-sdk#2233 review round 3, finding 5), since a blank trailer alone does not prove there is no resident package (see `atoc_trailer.py`'s own header). Skipped under `--dry-run` — and, since #2233 review round 3 finding 2, under `FLOWD_DRY_RUN` too (an earlier version let `FLOWD_DRY_RUN` reach this read and the pre-write backup below for real, backing up SYNTHETIC all-zero sectors as if they were a genuine pre-write capture; `FLOWD_DRY_RUN` is now treated exactly like `--dry-run` here — no probe opened at all in either mode, a known, printed limitation, not a silent gap). Every pre-write sector read is copied to `$BENCH_ROOT/flowd-backup/<timestamp>-erase-storage/` before any write, printed at run time — the only restore source on a board with no SE-UART (also skipped under `--dry-run`/`FLOWD_DRY_RUN`, for the same reason — there is nothing real to back up). **Sector-pads and proves the write (#2233)** the same way as `flash-jlink.sh` above — this window happens to already be sector-aligned at both ends (asserted against `atoc` above), so the padding is a no-op and the padded image is just `/dev/zero` again, but the machinery runs for real rather than being special-cased, so a future preset move that breaks alignment still pads correctly. `--dry-run` implies `FLOWD_DRY_RUN` too (all three layers described in `FLOWD_DRY_RUN`'s own row below apply here — harmless here since the zero blob covers every byte of every sector it touches, so no real neighbour content is ever needed). **Gates on a fresh-session `bench_flowd_proof()` read-back, not `verifybin`:** **exit 3** on any mismatch (the window is not uniformly `0x00`, do not ship this SoM). The proof always runs BEFORE the race check now (alp-sdk#2233 review round 3, finding 7 — an earlier version exited on a detected race before the proof ever ran, hiding whether the write even landed); both verdicts are always printed. **RACE CHECK (exit 11):** the write session also `savebin`s its own touched sectors right before the load line, so a host-side compare against the original pre-read can catch (not prevent) a write racing this one, or a read failure in that same prewrite savebin — the board HAS already been written at that point; restore from the printed paths before trusting it. A detected race wins the final exit code even when the proof itself passed. Also **exit 1** (unknown argument, `--sku` with no value, or `--check-only` combined with `--dry-run`/`FLOWD_DRY_RUN` — alp-sdk#2233 review round 3, finding 11 and round 4), **exit 4** (DPIDR says this is not the AEN E8), **exit 2** (part profile could not connect), **exit 5** (window/preset derivation failed, or the sector-pad prepare step itself failed), **exit 13** (the `bench_jlink_run()` `FLOWD_DRY_RUN` backstop refused the write session — should be unreachable now that `FLOWD_DRY_RUN` is aliased to `--dry-run` above; defense in depth). Does **not** reset or boot the board — cold power-cycle by hand afterwards and confirm the SE still finds its ATOC. **`--check-only`** (alp-sdk#2233 review round 4): a READ-ONLY mode for exercising the overlap decision on REAL silicon without any risk of a write — runs the DPIDR preflight and the whole-atoc-region trailer read exactly like a real run (so the guard code path itself is exercised, not just its arithmetic), then exits **before** the pre-write backup, `bench_flowd_prepare_write`, or any write-session CommandFile is ever built. Reuses the exact same trailer-check code the real path runs — **exit 0** means the erase would proceed (the resolved package start, or "blank trailer", is printed), **exit 7** means it would be refused for an overlap, **exit 6** means the trailer was undeterminable; mutually exclusive with `--dry-run`/`FLOWD_DRY_RUN` (**exit 1**), which is the opposite promise (no probe opened at all). `bench_jlink_run()`'s `FLOWD_DRY_RUN` backstop is set internally as defense in depth (this mode's own exit, before any write CommandFile is built, is the primary guarantee) — see `scripts/bench/aen/erase-storage.sh`'s own `--check-only` header. |
| `reread.sh <build-dir> [size]` | (B) | Re-read `ram_console_buf` over SWD with no reflash — attach generic device, halt, `mem8`, ASCII-decode. |
| `flash-all-flowd.sh [--atoc-unqueryable] [app ...]` | **D** | Batch Flow D over a list of apps (argv, else `apps.txt`). Strictly serial (one board / one probe); scrapes each app's `RESULT` line into `${TMPDIR:-/tmp}/flowd-batch-summary.txt`, printed as `BATCH SUMMARY` at the end. The batch continues past an app that failed before its write **only because every child exit is captured explicitly** — `rc=0; ... \|\| rc=$?`, which under this script's `set -e` would else take that status and abort the whole batch before the summary is ever printed. **`--atoc-unqueryable` is forwarded verbatim to every `flash-jlink.sh` call (#2189)** — that is the whole of its effect here, and it is the only way to run this batch on a slot with no SE-UART wired, where Flow D is the only load path. It is **opt-in, never hardcoded**, for the same reason it is opt-in on `flash-jlink.sh`: it acknowledges that the resident-ATOC check did not run, and #2029/#2027 exist so a human says that once, deliberately — hardcoding it at the call site would make the batch replace the ATOC blindly on every run with the acknowledgement recorded nowhere, re-entering the #2025 hazard through the batch runner. Both orderings are honoured (`--atoc-unqueryable` before or after the app names), because the flag scan is the same whole-argv `for` shape `flash-jlink.sh` uses rather than `flash-run.sh`'s `while`/`shift` loop — this script's positionals are a variable-length app list, so a parser that stopped honouring flags at the first non-option token would *silently* ignore a trailing flag, and silently ignoring this one means every entry aborts with exit 8 again. **`--replace-atoc` is deliberately NOT forwarded** and is not accepted here: it is the "I checked and still want to replace it" override, and a batch runner is exactly where a habitual override must not live — see `flash-jlink.sh`'s header on why the two flags must never be merged or aliased. Summary labels: `SKIP (no build)`; `FLASH-UNVERIFIED` (`flash-jlink.sh` exit 3 — verify failed or never ran); `FLASH-FAILED` (exit 2 — probe/target connect); `FLASH-ABORTED (wrong probe)` (exit 4 — DPIDR mismatch); `FLASH-OK-READBACK-FAILED` (exit 7 — flash+verify succeeded, `flash-jlink.sh`'s own post-boot read did not connect); `FLASH-ABORTED (sector-pad prepare failed)` (exit 9 — the alp-sdk#2233 plan/pre-read/build step itself refused or failed; nothing written); **`FLASH-DRY-RUN (nothing written)` (exit 10 — `FLOWD_DRY_RUN` is set; a run-level setting, same as exit 8, see below)**; `FLASH-RACE-DETECTED (restore before trusting)` (exit 11 — RACE DETECTED between the pre-read and the write session's own pre-load savebin; the board HAS already been written and booted); **`FLASH-REFUSED (no resident-ATOC check)` (exit 8 — `bench_flowd_atoc_guard()` refused: no `SE_UART` and no `--atoc-unqueryable`)**; `FLASH-ERROR (exit N)` for any other status (stops the batch); `CONSOLE-READ-FAILED (exit N)` when this script's own post-boot RAM-console read cannot connect. `FLASH-WATCHDOG-NOT-OFF` (exit 14, #3293). **Every failed or unknown write stops the batch (#3331)**, because the next app would be written to the same board: exits 2, 3, 11, 14 and 15 (`FLASH-STATE-UNKNOWN`), `FLASH-TIMEOUT` (after 300 s), `FLASH-STOPPED` (ended by a signal) and every code that is not known to come from before the write. If you stop the batch, it ends `flash-jlink.sh`, waits for its last step and shows it. **Exits 8 and 10 are the two run-level labels that STOP the batch** (alp-sdk#2233 review round 3, finding 10 — an earlier version of this row said exit 8 was the only one) rather than continuing to the next app: both are run-level conditions decided before any per-app probe or target access (a configuration refusal for 8, `FLOWD_DRY_RUN` being set at all for 10), so neither can differ between apps and every remaining entry would report identically — continuing printed the same text once per app and handed back a `BATCH SUMMARY` that was 100% one label with no line naming the cause. The entries already processed keep their own real verdicts, and the `BATCH SUMMARY` still prints. Exits 4, 7 and 9 keep the per-app resilience. On a non-zero flash exit it also dumps the last 20 lines of the captured `flash-jlink.sh` log, because the 6-line display grep cuts off before the verify gate's own diagnostic. **On a bench with `SE_UART` exported** (#2027) the flag is unnecessary: `bench_flowd_atoc_guard()` queries the resident ATOC instead of refusing, and on a clean board the batch proceeds to flash every app in `apps.txt`. |
| `apps.txt` | — | Default app list for the batch runner (one build-dir name per line). |
| `aen-bench-shared.conf` | — | Generic Kconfig fragment (all four flows): RAM-console observability (the app UART is not on USB on this bench) + `CONFIG_DCACHE=n`. No link-offset override. Add via `-DEXTRA_CONF_FILE=...`. |
| `aen-flowc-itcm.conf` | **C** | Flow-C-ONLY Kconfig HALF of the ITCM retarget: `CONFIG_USE_DT_CODE_PARTITION=n` + `CONFIG_FLASH_LOAD_OFFSET=0x0`, forcing the link base back to ITCM `0x0` for a RAM-run. Layer on top of `aen-bench-shared.conf` via `-DEXTRA_CONF_FILE=...`; never use on a Flow A/D (production MRAM) build — it silently relocates a slot0-by-design app to `0x0`. **Needs the overlay half below too** — the conf fragment alone still links into MRAM. |
| `aen-flowc-itcm.overlay` | **C** | Flow-C-ONLY devicetree HALF of the ITCM retarget: `zephyr,flash = &itcm;` (path-ref form, not `<&itcm>`) + `/delete-property/ zephyr,code-partition;`. Apply via `-DEXTRA_DTC_OVERLAY_FILE=...`, layered alongside `aen-flowc-itcm.conf`. Never use on a Flow A/D build. |
| `flowd_sector_pad.py plan\|build\|proof` | — | **Pure, host-side (#2233)** — no probe access from this file. `plan --write <blob>:<hex-addr> [--write ...]` prints the sector base(s) (e.g. `0x802E4000`) that must be pre-read before a write can be padded, refusing (exit 1, `REFUSE: ...` on stderr) a blob outside the `0x80000000`-`0x8057FFFF` MRAM window or two blobs overlapping with different bytes. `build --sector-dir <dir> --out-dir <dir> --write ...` overlays the blob(s) on `<sector-dir>`'s pre-read `<ADDR>.bin` sector images (one per merged, sector-aligned range — two writes sharing a sector merge into ONE padded image) and writes `<out-dir>/manifest.json` (`address`/`size`/`image`/`sha256`/`sectors`/`writes` per range) plus one `<out-dir>/<ADDR>.bin` per range. `proof --manifest <manifest.json> --read-dir <dir>` `cmp`s each range's padded image against a FRESH post-write read from `<read-dir>` and prints `PASS`/`FAIL 0x<addr>: ...` per range (exit 1 if any FAIL). `--sector-size`/`--window-lo`/`--window-hi` override the 16 KiB/`0x80000000`/`0x8057FFFF` defaults, and `--sector-size 0`/a non-power-of-two are refused, not a traceback. `plan`/`build` also compute a GUARD sector immediately before/after each padded range (where still inside the window) — pre-read and proved alongside the range itself, so collateral damage just outside the write is visible too, not just damage inside it. `proof` re-checks each padded image's own sha256/size against the manifest before comparing (a corrupted/hand-edited image between `build` and `proof` must not silently become the new "expected"), and refuses an empty manifest outright. Driven by `bench-env.sh`'s `bench_flowd_*` shell functions (see below), never invoked stand-alone by a Flow D writer. |
| `other_core.py lines\|judge` | — | **Pure, host-side (#3331)** — no probe access. Prints the J-Link lines that look at, halt and release the M55 that a write does not halt, and judges J-Link's answers. Used by `bench-env.sh`; its top lists what is not measured on a board yet. |
| `atoc_trailer.py resolve` | — | **Pure, host-side (#2233 review blocker 2)** — no probe access. Parses the 16-byte trailer SETOOLS leaves at the top of the `atoc` region (bench-measured on ONE real E1M-AEN803 board, serial 2026W36-0001, 2026-09-19 — NOT a documented SETOOLS spec) to resolve where the RESIDENT ATOC package actually starts. `resolve --sector-file <pre-read sector> --sector-base <hex> --window-lo <hex> --window-end <hex>` prints `NO_ATOC` for a blank (all-`0x00`/all-`0xFF`) trailer, or `PACKAGE_START=0x...`/`PACKAGE_SIZE=0x...`/`HEADER_ADDRESS=0x...` on success; refuses (exit 1, `REFUSE: ...`) if the header signature (`OEMTOC01`) is missing, `package_start + package_size != window_end`, or `package_start` is below `window_lo` — an inconsistent trailer is never guessed past. Used by `erase-storage.sh` before any write. |

## Environment variables

All host-specific values are resolved in `bench-env.sh`. Override any of them
by exporting before you invoke a helper.

| Variable | Default | Purpose |
| -------- | ------- | ------- |
| `BENCH_ROOT` | `git rev-parse --show-toplevel` | Where build outputs live (`$BENCH_ROOT/build/<app>`). |
| `ALP_SDK_DIR` | `$BENCH_ROOT` | The alp-sdk checkout (build source + `EXTRA_ZEPHYR_MODULES`). |
| `ZEPHYR_BASE` | `west topdir`/zephyr | Pinned Zephyr 4.4.0 checkout. |
| `ZEPHYR_SDK_INSTALL_DIR` | *(none)* | Zephyr SDK root; the `arm-zephyr-eabi-*` tools are resolved from here, else off `PATH`. |
| `HAL_ALIF_DIR` | `west list hal_alif` | hal_alif module path (passed as an extra Zephyr module). **TBD fallback:** export it if `west list` can't resolve it — we do not invent a path. |
| `AEN_BOARD` | `alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he` | Qualified board target. |
| `LG_PLACE` | *(none)* | **Primary input (alp-sdk#2032).** The bench board, addressed by PLACE NAME (`<your-bench-place>`) — you must already hold its reservation. Resolves `SE_UART`, `LG_CONSOLE_DEV`, `LG_CONSOLE_HOST`, `LG_CONSOLE_PORT` and `LG_SWD_PATH` LIVE from `labgrid-client -p "$LG_PLACE" show`. No default place; wins over a raw `SE_UART` if both are set. See "`LG_PLACE`" above. |
| `LG_COORDINATOR` | *(none, error-if-unset when `LG_PLACE` is set)* | labgrid coordinator address (`<host>:<port>`) used to resolve `LG_PLACE`. No default — a coordinator address is bench-specific, not a portable SDK value. |
| `SE_UART` | *(none)* | SE-UART serial device for Flow A (`<your-serial-device>`; host-specific). **Resolved automatically when `LG_PLACE` is set** (the normal path); exporting it directly with no `LG_PLACE` is the WARNED off-labgrid escape hatch (see above) — `erase-storage.sh`'s BENCH-VERIFIED run is the documented case for it. Also required by `flash-update-log-dual.sh` and `flash-update-log-firewall-probe.sh` (Flow D, otherwise no SE-UART dependency): both now call the shared `bench_atoc_replace_guard()` (#2025), which queries the resident ATOC over `$SE_UART` before their `loadbin` write — unset `SE_UART` aborts them (exit 5) unless `--replace-atoc` is also passed. `flash-jlink.sh`/`flash-jlink-hp.sh`/`flash-jlink-mramxip.sh` never require it (Flow D's whole premise is "no SE-UART needed") but now **use it opportunistically** (#2027) via `bench_flowd_atoc_guard()`: exported and usable (whether resolved via `LG_PLACE` or the direct escape hatch) → the same resident-ATOC guard as Flow A (exit 5 without `--replace-atoc`); unset → the #2029 `--atoc-unqueryable` acknowledgement is required instead (exit 8), with a message naming both ways forward. |
| `LG_CONSOLE_DEV` / `LG_CONSOLE_HOST` / `LG_CONSOLE_PORT` | *(none)* | Read-only, `LG_PLACE`-resolved: the app console's exporter-local device path and ser2net `host`/`port`. Not yet consumed by a helper here — read the labgrid `console` resource directly, or via these, until one is wired up. |
| `LG_SWD_PATH` | *(none)* | Read-only, `LG_PLACE`-resolved: the SWD probe's real USB path (e.g. `3-4.1`) from labgrid's `swd` resource. Consumed by `bench_jlink_run()` (`bench-env.sh`) to mask every other probe before selecting by serial (alp-sdk#2064) — every `JLinkExe` invocation in this directory routes through it. |
| `SETOOLS_DIR` | *(none, error-if-unset)* | Alif SETOOLS `app-release-exec-linux` dir. **License-gated, not shipped.** |
| `JLINK_DEVICE_FLASH` | `AE822FA0E5597LS0_M55_HE` | Part-number device profile — unlocks the built-in Alif MRAM loader (Flow D). |
| `JLINK_DEVICE_READ` | `Cortex-M55` | Generic device for all reads/attach/RAM-run (attaches to the live core). |
| `JLINK_SPEED` | `4000` | SWD clock (kHz). |
| `JLINK_EXE` | *(auto)* | JLink Commander binary. Unset: `bench_jlink_run` reads the probe's running firmware over OpenOCD and picks the newest install whose bundled `Firmwares/JLink_V*.bin` matches it, else the newest install (#2237). Set it to pin one. |
| `ALP_JLINK_SEARCH_ROOT` / `ALP_JLINK_OPT_ROOT` | `$HOME/segger-latest` / `/opt/SEGGER` | Where installs are searched (`JLink_Linux_V*_x86_64` / `JLink_V*`). |
| `AEN_OPENOCD_CFG` | *(none, error-if-unset)* | Board-farm's shared OpenOCD SWD config (declares both M55 cores as CoreSight-AP targets). Host-specific, not shipped. `openocd-ram-run.sh` only. |
| `AEN_OPENOCD_USB_LOCATION` | *(none, error-if-unset)* | Labgrid-pinned USB path for the AEN E8's J-Link — all three E8 boards on this bench answer the same SW-DP (`0x4c013477`), so the USB path is the only thing that selects which physical board you talk to; resolve it per-board from `labgrid-client -p <place> show`'s swd resource, e.g. `labgrid-client -p <your-bench-place> show`, never hardcode a path copied from another board. Passed as `adapter usb location <value>`, prepended on the OpenOCD command line. `openocd-ram-run.sh` only. |
| `TMPDIR` | `/tmp` | Where `bench_atoc_replace_guard()` (#2025) writes its pre-write `gettoc` transcript, `<tag>-atoc-before.<random>`, and where the Flow D sector-pad functions below (#2233) put their per-write scratch directories (padded images, pre-read sectors, post-write proof reads). **Retention is deliberate, not a leak:** every run leaves its file, whether the run passed or aborted — it is the record of what was resident immediately before the write. Never auto-cleaned; sweep `$TMPDIR` by hand periodically. |
| `FLOWD_DRY_RUN` | *(none)* | **Set to exercise the whole Flow D sector-pad pipeline (#2233) with no WRITE ever reaching a probe — a THREE-layer guarantee, not one flag with one effect** (review blocker 1: an earlier version of this fix only had layer 1 below, so the write session still ran for real underneath a "dry run" label). **1.** every writer script itself checks `FLOWD_DRY_RUN` right after building its write CommandFile and, if set, prints `--- DRY RUN: nothing written ---` plus the CommandFile and exits (**exit 10**) — it never calls `bench_jlink_run()` for that CommandFile at all. **2.** `bench_jlink_run()` independently REFUSES (**exit 13**, no probe opened) to run any CommandFile containing a `loadbin`/`erase` line while this is set — a backstop for #1, never the only thing standing between a script and a real write. **3.** `bench_flowd_proof()` never reports success in this mode — it returns **12** ("nothing proven: dry run") rather than 0, so a direct caller can never mistake "dry run" for "proof passed". `bench_flowd_read_sectors()` synthesizes an all-`0x00` sector image instead of a real `savebin` in this mode, so `bench_flowd_build()`/`bench_flowd_loadbin_lines()` downstream still run their REAL code path against real, inspectable files. Never set on a real bench host — every writer's OTHER JLinkExe touches (the DPIDR preflight, ATOC-guard queries) are unaffected by this variable and still need a real probe/`LG_PLACE` — **except `erase-storage.sh`** (alp-sdk#2233 review round 3, finding 2): that script now treats `FLOWD_DRY_RUN` exactly like its own `--dry-run` flag, so its DPIDR preflight and its ATOC-trailer read are ALSO skipped under `FLOWD_DRY_RUN`, not just `--dry-run` — an earlier version let `FLOWD_DRY_RUN` reach both for real and then backed up SYNTHETIC all-zero sectors as if they were a genuine pre-write capture. |
| `FLOWD_SECTOR_SIZE` / `FLOWD_WINDOW_LO` / `FLOWD_WINDOW_HI` | `0x4000` / `0x80000000` / `0x8057FFFF` | Forwarded verbatim to `flowd_sector_pad.py` (#2233). Override only to point the sector-pad machinery at a different part's geometry. |
| `FLOWD_SECTOR_PAD_PY` | `<this dir>/flowd_sector_pad.py` | Path to the sector-pad helper (#2233); override only for a test double. |

## Which flow? (A / B / C / D)

The four bench flows are defined and compared in
[`docs/aen-bench-bringup.md`](../../../docs/aen-bench-bringup.md):

- **Flow A — Production MRAM flash (SETOOLS / ISP)** over the SE-UART →
  `flash-run.sh`. Shipping image, QA, re-keying.
- **Flow B — Seeing the console** (the app UART is not on USB; read
  `ram_console_buf` over SWD) → `reread.sh`.
- **Flow C — J-Link RAM-run** (dev/debug iteration, no MRAM burn) →
  `ram-run.sh`.
- **Flow D — J-Link MRAM flash** (built-in Alif loader, no SE-UART; the
  fast day-to-day default) → `flash-jlink.sh` / `flash-all-flowd.sh`.

**The watchdog of the old program (#3293).** The Flow D writers, `erase-storage.sh`,
`ram-run.sh` and `openocd-ram-run.sh` halt the core, switch its watchdog off and check that
before the first write; **exit 14** means it is not proven, or that the core was reset during
the write, and the message says whether anything was written. The MRAM writers prove the halt
in a session of its own first, and `flash-all-flowd.sh` ends the batch if a write failed. Not
covered: the watchdogs of the A32, and Flow A, which writes over the SE-UART and halts no
core. **After `erase-storage.sh`, cut the power
before anything else:** the old program still has its old storage data in RAM.

**The other M55 core (#3331).** A program on the core that the write does not halt can
restart the whole chip in the middle of it: with `sys_reboot()`, or at a missed watchdog
deadline. So the Flow D writers and `erase-storage.sh` also halt that core (the M55-HP,
unless `JLINK_DEVICE_FLASH` names it) through its own debug port, prove it, and only then
write. The lines and the checks are in `other_core.py`, the steps in `bench-env.sh`.

- **Not proven: nothing is written**, exit 14 (exit 5 in `flash-jlink-mramxip.sh`).
- **No answer from its debug port** (three looks agree) is only a warning. A core that no
  program uses may look like this, but so may one that sleeps and wakes up later.
- **After a good write** the script looks if the reset came to that core (bit 25 of its
  DHCSR). If it did, the core runs again, and the script releases it if it is still
  halted. If that is not proven, the script never releases it, reads nothing more from
  the board, says what to do and ends with **exit 15**.
- **If the new boot list has no program for that core,** its debug port gives no answer
  after the reset. Then the flash is good (exit 0) and the script says so in one line. It
  reads this from the JSON that it gave to `app-gen-toc`, and wants the same silence in
  three looks. It stays exit 15 if the list has a program for that core, if the script does
  not know the list (`flash-probe.sh`, `flash-release.sh`), or while a write by another
  script is open (see below).
- `erase-storage.sh` leaves it halted until you cut the power.
- **If the read-back does not connect,** the script says "could not read back" and also
  ends with exit 15: what the MRAM holds is not known. Do not reset the board and do not
  unplug the probe; find out why J-Link does not connect.
- **After a failed or unknown write it stays halted**, and the script says so. Keep the
  board switched on, do not reset it, and run the same command again. If the core that
  writes does not answer then, J-Link itself can reset the board in the first session.
- **After a write with a reset that is not proven good** (exit 3 or 11) the script only
  looks and says if the core runs. It never releases it. If J-Link itself reset the board
  during the session (exit 14), the note about the core stays too.
- **If you stop a script,** it waits for J-Link, does its last step and says what it knows;
  a second signal changes nothing. **A Ctrl-C in the terminal of a single script also
  reaches J-Link and can cut the write,** and some seconds later the probe can restart the
  chip. `kill <pid of the script>` does not cut J-Link. Nor does `flash-all-flowd.sh`: at a
  Ctrl-C, a `kill` or its limit of 300 s it lets J-Link end first. If J-Link hangs, it
  waits without a limit.
- **A note for the next script:** before it writes, each script puts its name into a file in
  `~/.local/state/alp-sdk-bench/`, so also `kill -9` leaves it there. The file says which
  writes are *open* (not proven good), and if the other core may be halted. The next bench
  script at this probe says it and what to do. The table is in `bench-env.sh`.
  - Only a good write by the **same** script closes its write. While a write by another
    script is open, a good write ends with exit 15 and names it.
    `flash-update-log-dual.sh` and `flash-update-log-firewall-probe.sh` stop before their own
    reset then, so they do not start the new program. Do what the script says, then run it again.
  - If the file is damaged and names no script, the text says so: repeat the last flash, and
    if that was good, delete the file.
  - While a flash is open, `erase-storage.sh` and `ram-run.sh` refuse (exit 14).
  - While the other core may be halted, `ram-run.sh` and `openocd-ram-run.sh --debug-off`
    refuse (exit 14), and sessions that only read attach to the core that writes.
  - After a good flash whose boot list has no program for that core the file stays, marked
    `reset-sent`. Then it stops nothing and no script speaks of it.
  - A repair with another tool (SETOOLS, `tan flash`, `west flash`) does not change the file.
    The script names it, so that you can delete it.
- `flash-probe.sh` and `flash-release.sh` of `examples/aen/aen-trace-runner/` do the same.
- A program on the M55-HP stands still during the write, so its control loops stop too.
- **Not covered:** Linux on the A32 can restart the chip as well. Shut it down first.
- `ram-run.sh` and `openocd-ram-run.sh` do not hold the other core: they write no MRAM.

**Board test partly open:** the hold was tested in only one real write with a script
(alp-sdk#3331), `flash-jlink.sh` on an E1M-AEN803 with J-Link V10.16. The boot list had no
program for the M55-HP. The other scripts use the same steps, but were not run. `tan flash`
sends the same J-Link lines to that core: there it stayed halted in 30 of 30 real writes with
a program for both M55 cores. Not tested: a program that asks for a chip restart during a
write, a failed write, and exit 15.

Measured without a write, on the M55-HP of an E1M-AEN803 with J-Link V10.16:

- A held core stayed held, 20 of 20 with a program that sleeps and 5 of 5 with a running
  watchdog, which stands still meanwhile.
- It ran again after the reset pin, 10 of 10, and after the pin reset of `tan reset`, 5 of 5.
- The first read of its DHCSR after the reset showed the reset, 15 of 15.

J-Link V9.74 is not measured. The top of `other_core.py` has the whole list. Which other
ways to write the MRAM have no such protection is in
[`docs/debugging-aen.md`](../../../docs/debugging-aen.md), section 3.

## `west flash` (the `alif_flash` runner) = Flow A, productised

These helpers are the bench harness. For the *customer* SES → MCUboot → slot0
chain, alp-sdk also wires Flow A into **standard `west flash`** via the
**`alif_flash`** west runner
([`scripts/west_commands/runners/alif_flash.py`](../../west_commands/runners/alif_flash.py)).
The AEN801 and AEN803 M55-HE/HP board files
(`zephyr/boards/alp/e1m_aen801_m55_*/board.cmake` and
`e1m_aen803_m55_*/board.cmake`) wire it as the default
flasher, so `west flash` runs the **same** `app-gen-toc` + `app-write-mram`
recipe as `flash-run.sh`. The runner auto-detects the ATOC shape from the
build's own reset vector: an ITCM-linked app stages the `loadAddress
0x58000000` (M55-HE) config `flash-run.sh` uses; a slot0-XIP app (below)
stages a standalone `mramAddress` config at its OWN core's disjoint
slot0 window instead (#1069: M55-HE `0x80010000`, unchanged; M55-HP
`0x802b0000`, moved off the old shared window -- see
[`scripts/aen_atoc.py`](../../aen_atoc.py)). `jlink` stays the
debug/attach runner.

```sh
west build -b alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he <your-app> --sysbuild
export SETOOLS_DIR=<...>/app-release-exec-linux   # license-gated; not shipped
# alif_flash.py is a separate west-runner (Python), not bench-env.sh -- it
# reads $SE_UART directly and has no LG_PLACE resolution of its own, so
# source bench-env.sh first to populate SE_UART from labgrid in THIS shell:
export LG_COORDINATOR=<host>:<port>
export LG_PLACE=<your-bench-place>
source scripts/bench/aen/bench-env.sh
west flash                                        # -> alif_flash -> SETOOLS, using the resolved $SE_UART
```

The runner reads `SETOOLS_DIR` / `SE_UART` (the same env vars these helpers
use), or takes `--setools-dir` / `--se-uart`. A slot0-linked app that overflows
ITCM (mramAddress `0x80010000` on M55-HE, `0x802b0000` on M55-HP since #1069)
provisions the same way — bench-proven 2026-07-19 on the M55-HE window (both
cores shared it then), a single `app-write-mram -p` run over the SE-UART
burns both the standalone app blob at its slot0 address and the signed ATOC
in one pass. The
two-blob `scripts/bench/aen/flash-jlink-mramxip.sh` (Flow D) helper remains
available as a faster SWD-only alternative that skips the SE-UART reset
race, not a requirement.

**One-off setup.** `alif_flash` is **not** in upstream Zephyr's `runners`
package — alp-sdk ships it and surfaces it through `zephyr/module.yml`'s
`runners:` list (no edit to the pinned Zephyr tree). Also `pip install fdt`
once: `app-gen-toc` needs the `fdt` Python package, which is not a Zephyr
requirement (the runner warns if it is missing).
<!-- cross-platform-lint:resume -->
