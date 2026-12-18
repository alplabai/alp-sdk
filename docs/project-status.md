# Project status

**Verification status.** Code merged ≠ verified: every claim is tracked in
[`docs/test-plan.md`](test-plan.md), and a release doesn't tag until
its gating rows flip to ✅. Treat register addresses, timing values, and
per-SoM accelerator wiring as paper-correct only until their test-plan row
flips. Silicon-verified today: the V2N GD32-bridge campaign (since v0.6)
AEN801 (15/17 peripheral apps) + CC3501E (Wi-Fi/BLE, GPIO proxy) since
v0.8, and E1M-V2M103 (DEEPX DX-M1 inference, GD32 bridge, provisioning flow); breadth beyond these families remains pre-HIL. Per-driver status also
lives in `metadata/chips/<name>.yaml`'s `verification:` block and as
`@par Verification status: [UNTESTED]` Doxygen tags.

Backlog (cherry-picked as items land, no per-version commitments — full list
in [`VERSIONS.md`](../VERSIONS.md)): AEN family + V2N101 + V2M101
silicon-verified via self-hosted HiL · `<alp/mproc.h>` shmem/hwsem on
Zephyr · `<alp/power.h>` fleshed out · concurrent multi-NPU dispatch on
V2M101 · Mender OTA E2E on a V2N101 fleet · ABI snapshot frozen for v1.0 ·
≤30-day customer onboarding dry-run · v1.0.0 after first customer pilot.
Deferred indefinitely past v1.0: the Ubuntu backend and
FreeRTOS/ThreadX/NuttX backends.

- Doc navigation hub: [`docs/README.md`](README.md)
- Per-(library × OS × SoM) status: [`docs/os-support-matrix.md`](os-support-matrix.md)
- What changed when: [`CHANGELOG.md`](https://github.com/alplabai/alp-sdk/blob/HEAD/CHANGELOG.md)
- Architecture + design: [`docs/architecture.md`](architecture.md);
  decision records: [`docs/adr/`](adr/)
- Full local verification (`bash scripts/test-all.sh`) and what a green run
  proves: [`docs/testing.md`](testing.md)
- Contributing: [`docs/contribution.md`](contribution.md)
