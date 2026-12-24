# firmware-update-log

Portable, tamper-evident firmware-update audit log using `<alp/update_log.h>`.

## One API across SoMs

The same application code works on every Alp SoM. The backend is selected
automatically at boot. On native_sim and on boards without secure storage, the
software tier builds and verifies a tamper-evident chain, but it does not make
old entries physically immutable to application firmware.

The hardware-enforced tier is available when the selected backend has a real
secure owner. The TF-M route keeps entries as write-once secure-world assets
and keeps the high-watermark counter in protected storage. On Alif E4/E8, the
AEN route uses the second M55 as the trusted owner: the application core sends
requests over MHU, the owner writes the MRAM log, and the platform blocks the
application core from writing that MRAM partition directly. That block is
programmed through the OEM ATOC device config, on HE's **master-side** firewall
(FC8) — not the MRAM slave-side firewall, which the SERAM firmware owns. It is
silicon-proven on E8: HE bus-faults on a direct write to the log window while
running normally otherwise. The AEN route reports `HW_ENFORCED` once that FC8
policy is provisioned and the HP owner answers; otherwise it stays
`SW_TAMPER_EVIDENT`. See "Hardware enforcement status" below.

## Assurance levels

| Level | Value | What you get |
|---|---|---|
| `SW_TAMPER_EVIDENT` | `0` | SHA-256 hash-chain + monotonic counter (NVS-persisted where the board provides an `alp_ulog_partition`; RAM otherwise). Detects mutation, truncation, rollback, and reorder of historical entries. App-cooperative: a process with write access to the store can forge entries. Use for audit trails where cooperative tamper-evidence is sufficient. |
| `HW_ENFORCED` | `1` | Trusted-owner store isolated from the application core. Normal application firmware cannot rewrite old entries when the owner and its storage are isolated by the platform. On TF-M this is a secure partition and protected storage. On AEN this is an M55 owner **plus** an MRAM log partition the application core is physically blocked from writing — provisioned on HE's master-side firewall (FC8) via the OEM device config and silicon-proven on E8 (see below). A non-decrementable rollback anchor further depends on a provisioned secure counter or equivalent device policy. |

Call `alp_update_log_assurance()` to query which level is active at runtime.

## Persistence

With `CONFIG_ALP_SDK_UPDATE_LOG_PERSIST` (default y when `CONFIG_NVS` is on)
and a fixed partition labelled `alp_ulog_partition` in the devicetree, the
software store lives in Zephyr NVS: the log and its monotonic counter survive
reboot and firmware update. Boards opt in by carving that partition out of a
writable flash device (offsets are board-specific — see the Kconfig help).
Without the partition the tier falls back to the pre-persistence **in-RAM**
store and the log does not survive a reboot.

Persistence does **not** change the assurance level: the software tier stays
tamper-*evident* — `verify()` catches out-of-band mutation, truncation,
rollback, and reorder, but code that can write the partition can rebuild the
store and counter consistently. App-immutability requires the `HW_ENFORCED`
tier (secure isolation + protected counter).

On the E1M-AEN801 / Alif E8 board, this example carries AEN-specific overlays
for a dual-M55 image. These overlays and every documented board target are
AEN801-only; E1M-AEN803 is untested. The SE ATOC package loads HP to its ITCM global alias
(`0x50000000`) and loads HE to its ITCM global alias (`0x58000000`). The update
log itself is stored in a dedicated MRAM `alp_ulog_partition` for NVS, kept away
from the top-of-MRAM ATOC package used by the SE boot flow.

The AEN HE config also sets
`CONFIG_ALP_SDK_UPDATE_LOG_REQUIRE_HW_ENFORCED=y`. That is deliberate: MRAM/NVS
is durable, but not automatically application-immutable. The HE build enables
the AEN dual-M55 client backend and fails closed unless both conditions are
true:

1. the HP owner image is running and answers the mailbox request; and
2. the build selects the **app-immutable profile**
   (`CONFIG_ALP_SDK_UPDATE_LOG_AEN_M55_APP_IMMUTABLE_PROFILE`), which asserts that
   provisioning has locked the MRAM log partition against HE writes and the
   direct-write rejection has been proven on silicon.

The profile is the one provisioning assertion. It derives
`CONFIG_ALP_SDK_UPDATE_LOG_AEN_M55_FIREWALL_PROVEN` (no longer settable by hand)
and selects `CONFIG_ALP_SDK_UPDATE_LOG_REQUIRE_HW_ENFORCED`, so a profile image
cannot silently degrade to the software tier when the HP owner is absent. In this
example the profile is chosen with
`-DALP_AEN_UPDATE_LOG_FIREWALL_PROVEN=ON`, which layers `boards/alp_e1m_aen801_m55_he_firewall_proven.conf`. The profile
does not program the firewall; it is the public build-time latch saying the
SE/device firewall policy has already been provisioned and silicon-proven.

### Hardware enforcement status (E8) — proven

Condition 2 is **satisfiable with OEM tooling** and silicon-proven on E8 (Alp Lab
bench, 2026-07-06). The key was targeting the right firewall component:

- The MRAM **slave-side** firewall (FC13, `0x80000000+`) is owned and opened to the
  application masters by the SERAM firmware, and is excluded from the OEM device
  config (Alif AUGD0005, "Open Firewall configuration"). An OEM FC13 region over
  the log window is accepted into the table but does not gate the write — the early
  probes confirmed HE still wrote `alp_ulog_partition`.
- HE's **master-side** firewall (FC8, which filters everything the HE core emits)
  *is* OEM-programmable through the ATOC device config. The proven policy is two
  regions: an allow-all region (`any_master`, `0x0`, 4 GB, `acc=0xfff`) plus a
  higher-priority deny carve-out over the log window (`0x80090000`-`0x8009FFFF`, 64 KB,
  the whole `alp_ulog_partition`, HE master id 17, `acc=0x000`). Region priority is **highest-index-wins**, so the deny must
  sit at a higher `region_index` than the allow.
- Result: HE boots and runs normally, but a direct `flash_write` to the log window
  raises a **BusFault** (probe beacon `RESULT_FAULT` at `STAGE_WRITE`), and the SE
  read (`maintenance -opt getmramdata`) confirms the MRAM is unchanged.

Notes for anyone reproducing this:

- The flash helpers write the package over J-Link Flow D, and the FC8 policy it
  carries persists across cold cycles (re-measured 2026-10-01). Keep an SE-UART
  connection for **recovery**: a firewall config that walls off the HE can't be
  cleared by Flow D, because its MRAM loader runs on the HE core. The SE writes
  MRAM independently (`app-write-mram`), so the SE-UART path always recovers.
- The deny carve-out also blocks the **HE debug AP** read of the window, so the
  probe verdict is taken from the SE read (`getmramdata`, master 0), which
  `read-update-log-proof.sh` uses; do not judge it from an HE-AP SWD read.

The full dual-core path is also proven end-to-end on E8 (2026-07-06): with the FC8
policy active (deny sized to the whole 64 KB `alp_ulog_partition`), the SES boots the
HP owner, HP releases HE, and the HE client runs `open`/`append`/`verify`/`count`/`get`
entirely over the MHU mailbox — HP served all five requests (`ALP_OK`) and wrote the
entry to the MRAM NVS store (confirmed by the SE `getmramdata` read), while HE never
touches the partition directly. So HE reports `HW_ENFORCED`, the log is written only by
the trusted owner, and HE's own direct write bus-faults.

**E4 parity is established by silicon identity, not pending a separate bench run.** E4
is E8 with the A32 application cluster removed; the SE, both M55 cores, MRAM, the
firewall (FC8) and the M55 TrustZone (SAU/TGU) are the *same IP*, and the A32 cluster
takes no part in the log-enforcement path. The E8 results here — the FC8 master-side
block, the dual-M55 owner/client flow, and the single-core SAU block — therefore apply
to E4 unchanged. The one genuinely open item is the anti-rollback NV counter (tracked
under #111).

A **single-core** variant of the same guarantee is proven in
`examples/aen/aen-tz-secure-log-probe` (the app blocked from the log) and
`examples/aen/aen-tz-secure-log-append` (the full owner/client append): on one M55,
TrustZone-M (the SAU) marks the log window Secure, the Non-Secure app appends only via
the Secure owner, and its own direct store faults. That is the path for single-M55 SKUs
with no second core to own the log.

### Deployment recipe: app-immutable profile (AEN dual-M55)

Prerequisite, outside the SDK: the OEM owns the FC8 device-config policy
(allow-all region plus a higher-priority HE-deny carve-out over the whole 64 KB
`alp_ulog_partition`) and its provisioning with the Alif SETOOLS. The SDK does not
generate or write that policy; `fc8-dual-device-config.json` is the proven
reference. The steps below take a board from that prerequisite to a verified
`HW_ENFORCED` deployment, using the helpers in `scripts/bench/aen/`. Export these
for steps 2 and 4:

```
export ALP_AEN_DEVICE_CONFIG_JSON=examples/connectivity/firmware-update-log/fc8-dual-device-config.json
export ALP_ATOC_ALLOW_OVER_STORAGE=1
```

Both packages are written as a whole ATOC, so **every reflash must carry the
DEVICE entry or it de-provisions the firewall** (see above). The ITCM load images
live inside the package, which grows down from the top of App MRAM into the
customer `storage` region, and the extent guard rejects that unless
`ALP_ATOC_ALLOW_OVER_STORAGE=1`. It is safe here because this example never
writes `storage`: its log lives in `alp_ulog_partition` (`0x80090000`), far below
the package.

Caution: on a board whose `A32_APP` image extends over `0x80090000` and above, the
HP owner's NVS writes overlap that image (measured on a bench unit). Do not deploy
this profile on such a board without relocating one of them.

1. **Build the HP owner and the HE probe** (the owner image is the same for
   every profile):

   ```
   west build -p always -b alp_e1m_aen801_m55_hp/ae822fa0e5597ls0/rtss_hp \
       examples/connectivity/firmware-update-log -d build/firmware-update-log-hp
   west build -p always -b alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he \
       examples/connectivity/firmware-update-log \
       -d build/firmware-update-log-he-probe \
       -- -DALP_AEN_UPDATE_LOG_FIREWALL_PROBE=ON
   ```

2. **Run the negative probe**, with the FC8 DEVICE config in the package, using
   `flash-update-log-firewall-probe.sh` (needs `ALP_CONFIRM_DESTRUCTIVE_FLASH=yes`,
   and `--replace-atoc` on a board whose ATOC lists other apps -- without it the
   guard refuses with rc 5 rather than silently delisting them) and read it back
   with `read-update-log-proof.sh --expect-firewall-probe`. Proceed only
   on `firewall verdict: PASS`. A `FAIL` means the partition is writable: fix the
   OEM device config, do not continue. (`--package-only` validates the ATOC
   package without writing MRAM.)
3. **Build the HE client with the profile**
   (`-DALP_AEN_UPDATE_LOG_FIREWALL_PROVEN=ON`, command in "Running the example").
   The generated `zephyr/.config` must contain
   `CONFIG_ALP_SDK_UPDATE_LOG_AEN_M55_FIREWALL_PROVEN=y`; the flash helper greps
   for it to decide whether to demand `HW_ENFORCED` at readback.
4. **Flash the dual-entry package** with `flash-update-log-dual.sh`. It carries
   the same DEVICE entry; without it the firewall is gone (needs
   `ALP_CONFIRM_DESTRUCTIVE_FLASH=yes`; it refuses to replace foreign ATOC
   entries unless `--replace-atoc` is passed).
5. **Read back** with `read-update-log-proof.sh --expect-hw`: the HP owner beacon
   shows served requests, and the HE beacon's last status word is `0`.
6. **Confirm on the console** that the HE application prints
   `[update-log] assurance: HW_ENFORCED (secure tier)`.

The profile does not check the firewall at runtime: provisioning is asserted by
the build, and `aen_ready()` only confirms that the HP owner answers. On a board
that was *not* provisioned, a profile image still reports `HW_ENFORCED` as long
as the owner runs. The profile fails closed only when the trusted owner is
absent (`alp_update_log_open()` returns `NULL` with `ALP_ERR_NOSUPPORT` instead of
falling back to the software tier). The step-2 negative probe is the only check
that the firewall really blocks HE, so never skip it. The SWD-based readback
cannot read the carved-out window on the HE debug port (see the notes above); use
the SE `getmramdata` read for byte-level confirmation.

### Anti-rollback across a full reflash (#111)

Two rollback scopes, and they are covered very differently:

- **Against the application** — solved. The owner holds the log and its monotonic
  sequence counter inside the firewall/SAU-protected region; the app cannot rewind
  either (proven above), and `verify()` detects any content mutation, truncation,
  reorder, or in-place rollback.
- **Against a full reflash** — needs a monotonic anchor stored *outside* the rewindable
  MRAM, and **current E8 SE firmware exposes no runtime-writable one**: there is no SE
  NV-counter/secure-storage mailbox (`se_service.h` has none), no runtime OTP-write
  path (SETOOLS OTP programming is provisioning-time only), and no per-log MCUboot
  security counter. So a reflash-surviving anchor cannot be built on the SDK side today.

The E8-available levers, all needing a step the SDK can't take alone, are: the SES
firmware anti-rollback version as a coarse per-update epoch (readable at runtime via
`se_service_get_toc_version()`, if the SES enforces version monotonicity for downgrades);
a future SE NV-counter mailbox; OTP customer words with a runtime-burn capability the SE
would have to expose; or a remote-attestation anchor. Until one exists, the tier is
honest about scope: **app-immutable, not reflash-immutable** — #111.

**Every ATOC package must carry the DEVICE (FC8) config.** A package is written
as a whole ATOC and replaces the previous one; on SES v1.110 a package without a
`DEVICE` entry silently removes the FC8 firewall policy (the SES banner then
reads `No ATOC DEVICE`) while the HE image can still report `HW_ENFORCED`. The
flash helpers therefore take the config from `ALP_AEN_DEVICE_CONFIG_JSON` (a file
path, or a name already under the SETOOLS `build/config` directory) and warn
loudly when it is missing. This example ships the proven policy as
`fc8-dual-device-config.json` (FC8 region 0 allow-all, region 1 HE-master deny
over `0x80090000`-`0x8009FFFF`); its `device` field names the part it was
generated for, so regenerate it with SETOOLS for a different part. **Any reflash
without the DEVICE entry de-provisions the firewall.**

The proof is a negative test: build the HE firewall-probe profile and let HE try
to write the MRAM log partition directly. A valid hardware-enforced board either
rejects that write, blocks HE from reading the partition back, or raises a CPU
fault during the write. The bench helper captures the first 16 bytes before the
probe runs and compares them over SWD after the probe. If the bytes change, the
firewall is not active and the `HW_ENFORCED` profile must not be used.

The log is append-only and never wraps: when the partition is full,
`alp_update_log_append()` returns `ALP_ERR_NOMEM` and the existing chain
stays intact and verifiable.

## Running the example

This example has no `board.yaml`, so it needs no `generated/alp.conf` step. Build the
board images as described in
[Build without a `board.yaml`](../../aen/README.md#build-without-a-boardyaml):

```sh
# HP owner, then HE client:
tan build --project examples/connectivity/firmware-update-log --board alp_e1m_aen801_m55_hp/ae822fa0e5597ls0/rtss_hp
tan build --project examples/connectivity/firmware-update-log --board alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he
```

For another HE profile, add `-D ALP_AEN_UPDATE_LOG_FIREWALL_PROBE=ON` or
`-D ALP_AEN_UPDATE_LOG_FIREWALL_PROVEN=ON` to the second command. tan writes every HE
profile to the same directory, `build/m55_he-zephyr/build` in the example. The bench
steps below need the profiles side by side, so they use `west build -d`. Their HP image,
`build/firmware-update-log-hp`, comes from step 1 of the
[deployment recipe](#deployment-recipe-app-immutable-profile-aen-dual-m55); build it there first.

Run it on the host with twister:

```
west twister -p native_sim/native/64 \
    -T examples/connectivity/firmware-update-log --inline-logs
```

A passing run prints (among other lines):

```
[update-log] assurance: SW_TAMPER_EVIDENT (software tier)
[update-log] storage: RAM fallback
[update-log] verify: OK
[update-log] 1 entry:
  #0  v=1.4.2  status=0  ts=1718000000
```

With the default AEN fail-closed config, the app-immutable profile is not
selected, so the HE board prints:

```
[update-log] HW_ENFORCED required, but no secure owner/firewall-backed backend is active
```

Here `alp_update_log_open()` returns `NULL` with `alp_last_error() ==
ALP_ERR_NOSUPPORT`: the client's `ready()` turns an owner that never answers (the
RPC itself times out with `ALP_ERR_TIMEOUT`, which is what the HE proof beacon
records) into `NOSUPPORT`, and the dispatcher refuses the software tier.

HE is a CLIENT and never opens a local persistent store: `alp_ulog_partition`
is the HP owner's MRAM region, reached only by proxying over MHU. Even with
`CONFIG_ALP_SDK_UPDATE_LOG_REQUIRE_HW_ENFORCED` disabled, the software tier's
`ready()` probe declines unconditionally on the AEN M55 client role
(`src/backends/update_log/sw_tier.c`), so `alp_update_log_open()` still returns
`NULL` rather than mounting a second, unsynchronized NVS instance over the
same partition the owner writes:

```
[update-log] no backend present
```

The HP owner build prints:

```
[update-log] AEN HP owner: MRAM writer service starting
[update-log] owner storage: MRAM NVS (alp_ulog_partition)
```

Before enabling the proven profile, run the HE direct-write firewall probe. This
is destructive only when the firewall is missing: in that case HE changes the
first 16 bytes of `alp_ulog_partition` and the helper reports failure.

```
west build -p always \
    -b alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he \
    examples/connectivity/firmware-update-log \
    -d build/firmware-update-log-he-probe \
    -- -DALP_AEN_UPDATE_LOG_FIREWALL_PROBE=ON

scripts/bench/aen/flash-update-log-firewall-probe.sh --package-only \
    build/firmware-update-log-he-probe

# Every package carries the DEVICE (FC8) config. Without it the probe is expected
# to FAIL (no firewall), which is the control run.
export ALP_AEN_DEVICE_CONFIG_JSON=examples/connectivity/firmware-update-log/fc8-dual-device-config.json
export ALP_ATOC_ALLOW_OVER_STORAGE=1   # see the deployment recipe

ALP_CONFIRM_DESTRUCTIVE_FLASH=yes \
scripts/bench/aen/flash-update-log-firewall-probe.sh \
    build/firmware-update-log-he-probe
```

The probe stamps an SRAM0 beacon at `0x02001080`. The read helper decodes that
beacon directly: a protected board prints
`firewall verdict: PASS - HE could not modify alp_ulog_partition`; a writable
partition prints `firewall verdict: FAIL - HE changed alp_ulog_partition ...`
and exits non-zero.

| Result word | Meaning |
|---|---|
| `2` | CPU fault occurred while HE was attempting the direct MRAM write. |
| `3` | Direct write returned, but HE could not install its attempted pattern. |
| `4` | HE changed `alp_ulog_partition`; hardware enforcement is not active. |
| `5` | Probe setup/read failed; fix the board/build before claiming enforcement. |
| `6` | HE could not read the partition back; the helper must use SWD and the pre-flash baseline to decide pass/fail. |

For the dual-core AEN package, use a two-entry ATOC: HP is `M55_HP`
`["load", "boot"]` at `0x50000000`, and HE is `M55_HE` `["load"]` at
`0x58000000`. HP then releases HE at runtime with the portable
`alp_mproc_boot_core()` path and serves HE's update-log requests over MHU.
The bench helper below builds that exact package. Keep the normal HE build
fail-closed. Use the app-immutable profile build
(`-DALP_AEN_UPDATE_LOG_FIREWALL_PROVEN=ON`) only after
the board has been provisioned so the MRAM log partition rejects HE writes.
`--package-only` validates the ATOC (with its DEVICE entry) without writing MRAM.

```
west build -p always \
    -b alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he \
    examples/connectivity/firmware-update-log \
    -d build/firmware-update-log-he-proven \
    -- -DALP_AEN_UPDATE_LOG_FIREWALL_PROVEN=ON

export ALP_AEN_DEVICE_CONFIG_JSON=examples/connectivity/firmware-update-log/fc8-dual-device-config.json
export ALP_ATOC_ALLOW_OVER_STORAGE=1   # see the deployment recipe

scripts/bench/aen/flash-update-log-dual.sh --package-only \
    build/firmware-update-log-hp build/firmware-update-log-he-proven

ALP_CONFIRM_DESTRUCTIVE_FLASH=yes \
scripts/bench/aen/flash-update-log-dual.sh \
    build/firmware-update-log-hp build/firmware-update-log-he-proven
```

After a real flash, the helper also reads SRAM0 proof beacons over SWD:

| Address | Words |
|---|---|
| `0x02000060` | HP owner: `magic`, last status, last operation, served request count |
| `0x02001060` | HE client: `magic`, last operation, last sequence, last status |
| `0x02001080` | HE firewall probe: `magic`, result, stage, detail, fault PC/status, partition offset |

For a hardware-enforced run, the HE beacon's last status word must be `0`
(`ALP_OK`) after the owner has served the append/verify/count/get requests.
Use `scripts/bench/aen/read-update-log-proof.sh --expect-hw` to re-read those
beacons without reflashing. Use
`scripts/bench/aen/read-update-log-proof.sh --expect-firewall-probe` to re-read
and decode the direct-write firewall probe without reflashing.

On a board that enables the TF-M owner or the AEN M55 owner with the app-immutable
profile, the HE application's first line reports:

```
[update-log] assurance: HW_ENFORCED (secure tier)
```

## Design reference

Full threat model, wire format, and acceptance criteria for the hardware backend
are in:
`docs/superpowers/specs/2026-06-11-secure-update-audit-log-design.md`
