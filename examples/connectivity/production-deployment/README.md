# production-deployment

The reference application for a field-deployable IoT
product.  Demonstrates the full manufactured -> deployed ->
updated -> attested lifecycle on a single app, so customers see
how the SDK's secure-boot, OTA, EEPROM-provisioning, and
remote-attestation pieces fit together.

This is also the SDK's **declarative-stack flagship**: every
declarative block (`boot:`, `ota:`, `security.psa:`, `storage:`,
`cores.<id>.memory:`, `cores.<id>.power:`,
`diagnostics.modules:`) appears in this `board.yaml` at the
production stance the SDK recommends for shipping product.

> **Randomness on AEN comes from the Secure Enclave TRNG (#2192).**
> mbedTLS' PSA crypto core needs a cryptographically secure RNG;
> every AEN board chooses the SE TRNG entropy driver (`alif,se-trng`,
> bench-proven on both M55 cores) as `zephyr,entropy` by default, so
> the TLS key material in this production stance is seeded from real
> hardware entropy. The native_sim build has no such source and
> acknowledges that explicitly in its own `native_sim.conf`.

## The block walkthrough

### `boot:` -- signed bootloader

```yaml
boot:
  method: mcuboot
```

Drives sysbuild's MCUboot child image. `signing:` is intentionally
omitted, so the SDK-anchored default dev key
`keys/mcuboot_shared_dev_ecdsa_p256.pem` (ECDSA-P256) is passed to
sysbuild; set `signing.key_file:` to use your own key. This matches the
signing-key flow in `iot-fleet-ota` (on a SKU with the
OPTIGA Trust M fitted, that key can live in the secure element; it is
DNP on E1M-AEN801). `swap_algorithm:`
is intentionally omitted: E1M-AEN801's disjoint-slot0 `memory_map:`
(#1069, #1413) has no slot1/scratch partition, so the SDK's per-target
default resolves to single-app boot
(`SB_CONFIG_MCUBOOT_MODE_SINGLE_APP=y`); setting `swap_algorithm:
scratch` (or `move`/`overwrite`) explicitly here is a build-time error
on this SKU. Slot/scratch partition *sizes* aren't a `boot:` field
either way -- MCUboot takes its geometry from the board DT
`partitions {}` node, not from `storage:` (see the `storage:` section
below). Downgrade prevention is the `ota.rollback.min_version`
software floor below; a hardware anti-rollback counter tier
(OPTIGA/OTP fuse) isn't built yet, so this skeleton doesn't claim one.

### `ota:` -- Mender HTTPS poll + A/B rollback

```yaml
ota:
  provider:        mender
  artifact_name:   production-deployment
  server:
    url:    "https://hosted.mender.io"
    tenant: "${MENDER_TENANT_TOKEN}"
  rollback:
    enabled:     true
    min_version: 1
  poll_interval_s: 1800
  storage:
    device:        /dev/mmcblk0
    boot_part_mb:  32
    total_size_mb: 4096
```

`rollback.min_version: 1` is the anti-downgrade floor -- once v1.0
ships, the device refuses any OTA claiming version < 1, even if
it's signed correctly. `${MENDER_TENANT_TOKEN}` never lives in
the repo; Yocto builds set it in `conf/local.conf`, Zephyr injects it at provisioning.

### `security.psa:` -- PSA key storage, TF-M off on this SKU

```yaml
security:
  psa:
    persistent_slots: 32
    its_storage:      mram_main
    ps_storage:       mram_main
    tfm:              false
    attestation_root: none
```

TF-M is off because no E1M-AEN board target can build it yet
(#3217). Zephyr v4.5.0 builds TF-M only from inside the app image of a
non-secure (`/ns`) board target with a TF-M port (`TFM_BOARD`), and no
`alp_e1m_aen*` target has a `/ns` variant. The loader therefore refuses
`tfm: true` here instead of building firmware that has no secure image,
and PSA Crypto runs non-secure (mbedTLS-only). The example keeps the
block to show its shape. Once an AEN `/ns` target exists, set
`tfm: true` and `attestation_root: tfm_internal`, and TF-M shares
`m55_hp` through TrustZone-M (ADR 0013).

Internal Trusted Storage (PSA persistent keys) and Protected Storage
(encrypted-at-rest app credentials) are both meant to back to on-die
MRAM. E1M-AEN801 has no OSPI flash fitted (`ospi0`/`ospi1` are both
`assembled: false` in its SoM preset), so `ps_storage` cannot point at
`ospi0` on this SKU. The storage fields are validated but not yet
wired to Kconfig. `optiga_trust_m` is not an option for the attestation
root either: E1M-AEN801 lists the OPTIGA Trust M under `on_module:`, but
the part is not fitted (`assembled: false`), and the loader refuses
`attestation_root: optiga_trust_m` on a SKU that does not carry it
(#2316). Every E1M-AEN SKU shares one SoM PCB on which the OPTIGA is
DNP (#2958).

### `storage:` -- explicit partition table

```yaml
storage:
  - { name: mcuboot_primary,   fs: raw,      size_kib: 1024, flash_device: mram_main }
  - { name: mcuboot_secondary, fs: raw,      size_kib: 1024, flash_device: mram_main }
  - { name: mcuboot_scratch,   fs: raw,      size_kib:   64, flash_device: mram_main }
  - { name: settings,          fs: littlefs, size_kib:   64, flash_device: mram_main, mount: /lfs/settings }
  - { name: app_data,          fs: littlefs, size_kib:  256, flash_device: mram_main, mount: /lfs/app }
```

`mcuboot_primary` / `mcuboot_secondary` / `mcuboot_scratch` are named
to illustrate a two-slot MCUboot layout, but they are `storage:`
partitions, NOT the board DT's `slot0_partition` / `slot1_partition`
/ `scratch_partition` labels MCUboot's flash-map actually reads --
MCUboot itself boots single-app on this SKU (see the `boot:` section
above). Sizes sum to ~2.4 MiB (1024 + 1024 + 64 + 64 + 256 KiB), but
on E1M-AEN801 there is no remainder to place them in: the SoM's own
`memory_map:` regions already occupy the full 5632 KiB App MRAM
window (`metadata/e1m_modules/E1M-AEN801.yaml`), so EVERY entry above
emits `status: blocked` in the generated `dts-partitions.dtsi`
(verify with `--emit dts-partitions`) for that reason alone.
`mram_main` would ALSO not be a working `flash_device:` target even
with free room: no AEN preset declares a `dt_label:` override for it,
so it resolves to a Devicetree label of `mram_main`, but the
generated board tree never defines that node -- only `mram_storage`
(alp-sdk#1484; see `docs/board-config-features.md`'s "Storage
partitions (`storage:`)" section). This section demonstrates
the `storage:` declarative shape only, not a working layout, on this
SKU.

### `cores.m55_hp.memory:` -- per-core memory tuning

```yaml
memory:
  stack_kib:     8     # CONFIG_MAIN_STACK_SIZE
  heap_kib:      64    # CONFIG_HEAP_MEM_POOL_SIZE
  isr_stack_kib: 4     # CONFIG_ISR_STACK_SIZE
```

Production stance: enough heap for mbedTLS handshake buffers +
mender-mcu-client state; enough stack for the TF-M NS-callable
trampoline.

### `cores.m55_hp.power:` -- standby with wake-on-network

```yaml
power:
  sleep_mode: standby
  wakeup_sources: [uart, gpio, rtc]
```

Application cores run `standby` rather than `deep` so the
mender-mcu-client poll thread resumes without losing TLS state.
The low-power case (deep sleep + sensor-driven wake) is in
`examples/power-timing/power-managed-sensor`.

### `diagnostics.modules:` -- per-module log levels

```yaml
diagnostics:
  log_level: warn
  modules:
    alp_security: info
    alp_iot:      info
```

Field console captures TLS handshake + Mender state transitions;
the rest stays quiet to save flash and console bandwidth.

## Build

From this directory, or from your own copy of it:

```bash
tan build
tan flash
```

Real silicon (AEN-Zephyr) requires a staged Mender server.  `board.yaml`
runs the app on `m55_hp`; `a32_cluster` and `m55_he` are off (this is a
security skeleton with no HE firmware).

On HiL the qualified path runs: boot from a factory-signed
image, read the EEPROM manifest, inspect MCUboot slots, connect
to the board-staged Mender server, poll for an update.  When a
deployment lands the SDK downloads and verifies it -- but on
this SKU (E1M-AEN801) OTA *apply* is DEFERRED (#1069, see
[STATUS] in `board.yaml`): there is no secondary/scratch slot to
write, and self-overwriting the running slot0 is not a supported
flow, so the SDK stops after verification and does not write or
reboot.  Attestation heartbeats publish every 60 s regardless.

### Inside an SDK checkout (twister / CI)

These commands only work from an alp-sdk checkout, because `gen_example_alp_conf.py` writes `generated/alp.conf` there.

```
# native_sim (framing test, no real ops):
# writes examples/connectivity/production-deployment/generated/alp.conf, which west reads below (#866)
python3 scripts/gen_example_alp_conf.py examples/connectivity/production-deployment
west build -b native_sim/native/64 examples/connectivity/production-deployment -- -DEXTRA_CONF_FILE=generated/alp.conf
west build -t run
```

## Production variants

Customer-side variants typically:

- Fork this skeleton for V2N boards (`som.sku:` +
  `cores:` edits; the declarative blocks above stay portable).
- Replace the Mender connection with a different OTA fabric
  (`ota.provider:` -- `mcumgr` support tracked in ADR 0009).
- Add domain-specific business logic between the OTA poll +
  the attestation heartbeat.

## Reference

- [`<alp/hw_info.h>`](../../../include/alp/hw_info.h) -- factory
  EEPROM manifest read-back.
- [`<alp/storage.h>`](../../../include/alp/storage.h) -- MCUboot
  slot inspection; OTA chunk write is DEFERRED on this SKU
  (#1069, see [STATUS] in `board.yaml`).
- [`<alp/iot.h>`](../../../include/alp/iot.h) -- Wi-Fi + MQTT +
  TLS for the Mender connection.
- [`<alp/security.h>`](../../../include/alp/security.h) -- AEAD
  + TRNG primitives for attestation.
- [`docs/secure-boot.md`](../../../docs/secure-boot.md) -- the
  ECDSA-P256 signing-service contract.
- [`docs/threat-model.md`](../../../docs/threat-model.md) §asset 8
  -- the tamper-evidence requirement.
- [`docs/tutorials/12-mender-ota.md`](../../../docs/tutorials/12-mender-ota.md)
  -- step-by-step walkthrough of the Mender path.
- [`docs/v1.0-readiness.md`](../../../docs/v1.0-readiness.md) §4
  -- this example is the production-deployment flagship.
