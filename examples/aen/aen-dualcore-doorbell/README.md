<!--
Copyright (c) 2026 Alp Lab AB
SPDX-License-Identifier: Apache-2.0
-->

# aen-dualcore-doorbell — HE→HP MHU-1 doorbell with both M55 cores live

The completion of **B1**. Earlier doorbell attempts could not be tested because
only one M55 ran (a dual-boot ATOC boots one core) and a J-Link debug-AP write to
the sender did not propagate. Now `aen-dualcore-master` brings both cores up (the
portable `alp_mproc_boot_core`, SE-boot-service-backed on AEN), so a **real
HE-core sender** can ring HP.

The HP build is the master + receiver (boots HE, then polls the MHU-1 receiver);
the HE build is the sender (rings the MHU-1 sender). MHU-1 is the **non-secure
HE→HP** pair (Alif DFP + fork `e1.dtsi`):

| | base | IRQ | role |
| --- | --- | --- | --- |
| sender (HE writes) | `0x400B0000` | 44 | `CH0_SET` +0x0C; `ACCESS_REQUEST` +0xF88; `ACCESS_READY` +0xF8C |
| receiver (HP reads) | `0x400A0000` | 43 | `CH0_ST` +0x00; `CH0_CLR` +0x08 |

(register offsets transcribed from `zephyr/drivers/ipm/ipm_arm_mhuv2.h`.)

## Result (bench-verified on E8, 2026-06-18) — every ring received ✅

```
HP (master+receiver) : magic B1B10090  hb 0x823 -> 0x94F   received 0x01F4 -> 0x023C
HE (sender)          : magic B1B100E0  hb advancing         sent     0x01F4 -> 0x023C
```

**HE sent count == HP received count, exactly** — every doorbell HE rings is
received by HP. The HE→HP MHU-1 doorbell propagates with both cores live, with
**no SESS / secure-MHU setup needed** (the non-secure MHU-1 pair works directly).
This is the working substrate for HE↔HP IPC / a dual-core RPC.

> The earlier "J-Link-as-sender does not propagate" finding was a debug-AP
> artifact, not a hardware limit — a real CPU write to `CH0_SET` propagates.

Recipe: dual ATOC with HP-APP `["load","boot"]` @0x50000000 + HE-APP `["load"]`
@0x58000000; `app-gen-toc` + `app-write-mram`. Restore the canonical slot0 after.

## Build

No `board.yaml`: build each core as described in [Build without a `board.yaml`](../README.md#build-without-a-boardyaml). Build the HP and HE images for the same SoM; use `aen801` or `aen803`:

```sh
tan build --project examples/aen/aen-dualcore-doorbell --board alp_e1m_aen801_m55_hp/ae822fa0e5597ls0/rtss_hp
tan build --project examples/aen/aen-dualcore-doorbell --board alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he
```

Or with `west build`:

```sh
west build -p always -b alp_e1m_aen801_m55_hp/ae822fa0e5597ls0/rtss_hp examples/aen/aen-dualcore-doorbell -d build/hp -- "-DEXTRA_ZEPHYR_MODULES=<alp-sdk>;<hal_alif>"
west build -p always -b alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he examples/aen/aen-dualcore-doorbell -d build/he -- "-DEXTRA_ZEPHYR_MODULES=<alp-sdk>;<hal_alif>"
```

For E1M-AEN803 use `alp_e1m_aen803_m55_hp/ae822fa0e5597ls0/rtss_hp` and `alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he`.

## One correctness requirement (bench-found)

**`CONFIG_DCACHE=n`.** `DB_BEACON`/`PEER_DB_BEACON` are read/written by both
cores, each with its own D-cache → cross-core reads saw stale lines (the
verdict window saw HP's received-count and HE's sent-count as equal and
advancing over SWD while the app itself never observed the update, i.e.
`RESULT SKIP`). Disabling the D-cache makes the shared SRAM0 region coherent
(the AEN-SRAM precedent). A cache-on variant would `sys_cache_data_flush_range`
on the writer + `invd_range` on the reader, on silicon where the D-cache can be
enabled at all.

## Verdicts, timeouts, and the HE↔HP boot block on this bench

Both HP and HE hold their verdict to a bounded window rather than looping
forever waiting for it, and each always prints exactly one `RESULT` line
before dropping into its trailing idle/ring loop:

- `RESULT PASS: dualcore-doorbell -- ...` — real evidence: HP counted >=1
  doorbell actually received on MHU-1 @`0x400A0000` (or, on HE, HP's
  cross-read received-count was observed to advance after a ring).
- `RESULT SKIP: dualcore-doorbell -- ...` — the peer never showed within a
  bounded window: no doorbell arrived within the window, HE's own MHU-1
  sender link never came ready (`ACCESS_READY`), or HP never saw HE's ring —
  states what was locally proven, not a failure of this app's code.
- `RESULT FAIL: alp_mproc_boot_core rc=%d` — HP only: a real local error,
  `alp_mproc_boot_core` returned an unexpected rc (`ALP_ERR_NOSUPPORT`
  included -- see below).

This build ships `CONFIG_HAS_ALIF_SE_SERVICES=y` and no `native_sim` overlay,
so `alp_mproc_boot_core()` always resolves to the E8 SE backend for
`ALP_CORE_M55_HE` — the `<alp/mproc.h>` contract's `ALP_ERR_NOSUPPORT` case
("no boot authority for `core` in this build: wrong SoM, `native_sim`, or a
core the platform boots by other means") is not reachable in this
configuration. So HP treats *any* nonzero `alp_mproc_boot_core` rc, including
`ALP_ERR_NOSUPPORT`, as `RESULT FAIL`, not a skip: on these boards a `-6`
here would mean the boot path fell out of the build (e.g. the SE backend lost
the link, or the silicon-ref stopped matching) — a regression this app must
surface, not paper over.

Every wait (HP's receive verdict window: 3000 ms; HE's MHU-1 sender-link-ready
wait: 3000 ms; HE's ring-and-cross-check window: 3000 ms, all polled every
20 ms) is bounded, so a genuinely absent peer or a sender link that never
comes ready produces a verdict instead of a hang.

Before the verdict window, HP clears the latched `RCV_CH0_ST` doorbell-status
bit (`sys_write32(0xFFFFFFFFU, RCV_CH0_CLR)`): MHUv2 channel-status bits are
NOT cleared by a core-only warm reset or a J-Link RAM-run, so a leftover set
bit from a PRIOR run's HE ring would otherwise satisfy iteration 0 of this
run's window and produce a false PASS with HE never released this run.
