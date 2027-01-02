@page docs_index Documentation index

# alp-sdk documentation index

Navigation hub for everything under `docs/`.  Start here, then drill
into the topic-specific docs.

## Start here

- [getting-started.md](getting-started.md) — install + first build,
  cross-platform.
- [cross-platform-setup.md](cross-platform-setup.md) — per-OS
  quickstart (Linux + macOS + Windows native + WSL2; macOS
  real-silicon Zephyr builds and `tan build` are Apple Silicon
  only, `native_sim` works on Intel too).  *NEW — Codified in
  [ADR 0012](adr/0012-cross-platform-developer-host.md).*
- [cli.md](cli.md) — the `tan` CLI verb reference
  (init / build / flash / generate / validate / doctor / size /
  image / clean) + when to use `tan` vs `west alp-*`.
- [firmware-quickstart.md](firmware-quickstart.md) — minimal "what
  does a board.yaml + main.c look like" walkthrough.
- [troubleshooting.md](troubleshooting.md) — common failure modes
  + fixes.

## Portability — the SDK's load-bearing customer promise

- [portability.md](portability.md) — **cookbook**.  How to swap
  SoMs within a family with no source change.  Worked examples,
  capability validation, the dual-namespace decision.
- [portability-matrix.md](portability-matrix.md) — the generated
  swap-test matrix for the pinned E1M and E1M-X examples, including
  any cells that fail because an example does not claim a compatible
  board/pinout path.
- [peripheral-support-matrix.md](peripheral-support-matrix.md) —
  auto-generated SoM × peripheral-class presence matrix, projected
  from the single-source SoC metadata (presence only; driver
  maturity lives in the OS support matrix).
- [display-support-matrix.md](display-support-matrix.md) — per SoM
  family and display path: what exists in code, what has a recorded
  bench run, and what is still open (issue #23).
- [ADR 0011 — intra-family portability](adr/0011-intra-family-portability.md)
  — architectural decision: portability is INTRA-family;
  cross-form-factor is intentionally a separate product-line choice.
- [porting-new-som.md](porting-new-som.md) — 30-minute guide to
  adding a new SKU.

## Architecture & design

- [architecture.md](architecture.md) — SDK overview, repository
  layout, per-core slice fan-out, sparse capabilities flow,
  on_module: auto-enable, generators inventory.
- [supported-hardware.md](supported-hardware.md) — per-SKU table: silicon,
  AI throughput, OS targets, M33 status.
- [alp-platform.md](alp-platform.md) — Alp Platform releases (versioning,
  pinning, `alp.lock`, support window).
- [project-status.md](project-status.md) — verification status and backlog.
- [board-config.md](board-config.md) — `board.yaml` v2 reference
  (landing page: quick start, single-source-of-truth model, file
  location, cross-field validation, versioning).
- [board-config-schema.md](board-config-schema.md) — `board.yaml`
  field-by-field schema reference.
- [board-config-emit.md](board-config-emit.md) — how the loader
  compiles `board.yaml` into per-backend build artefacts.
- [board-config-hardware.md](board-config-hardware.md) — hardware
  revision tracking + modular SoM chip populations.
- [board-config-features.md](board-config-features.md) —
  `board.yaml` build-system integration knobs (`boot:`, `ota:`,
  `storage:`, `security.psa:`, ...).
- [e1m-pinout.md](e1m-pinout.md) — E1M form-factor pinout reference.
- [board-id.md](board-id.md) — boot-time board identification: the
  on-module EEPROM manifest is the sole authoritative source of SoM
  hardware revision (no SoM-side ADC cross-check); a carrier board's
  own BOARD_ID resistor-divider ADC, where wired, is a separate,
  independent board-side revision path.
- [aen-accelerator-backends-design.md](aen-accelerator-backends-design.md)
  — integration design for the Alif Ensemble accelerator surfaces
  (GPU2D / VeriSilicon ISP Pico (vsi,isp-pico) / SecAES / aiPM), each
  silicon-gated; GPU2D and SecAES are also HAL-pack gated, ISP Pico's
  pack has already landed and is blocked by other reasons (see that
  doc's *Silicon scope — which E-part has what* section).
- [camera-shields.md](camera-shields.md) — the four board-agnostic
  Raspberry-Pi-style MIPI CSI-2 camera-module sensor drivers (OV5647,
  OV9281, IMX296, IMX335) and their Zephyr shields; build command form +
  supported modes.
- [chip-driver-classification.md](chip-driver-classification.md) — every
  non-complete chip driver with ADR 0017 tier, proposed owner and gap (#500).
- [glossary.md](glossary.md) — terms.
- [adr/README.md](adr/README.md) — Architecture Decision Records
  index (35 ADRs; recount with `ls docs/adr/[0-9]*.md | wc -l`).

## Per-SoM bring-up

- [bring-up-aen.md](bring-up-aen.md) — Alif Ensemble family.
- [aen-bench-bringup.md](aen-bench-bringup.md) — E1M-AEN801 (E8)
  on-silicon bench bring-up: Flow A/C/D flashing, the validated
  peripheral matrix, and the NPU-from-MRAM path.
- [aen-a32-linux.md](aen-a32-linux.md) — E1M-AEN803 A32 Linux boot chain
  (TF-A BL32 + XIP kernel + cramfs, HyperRAM as RAM; needs the OSPI0
  HyperRAM clock-pair correction, a reworked R2 module).
- [aen-power-domains.md](aen-power-domains.md) — AEN SoM power domains:
  quiesce / restore of the Wi-Fi, PHY, flash, sensor and backlight around STOP.
- [aen-provisioning.md](aen-provisioning.md) — provisioning an
  E1M-AEN SoM (SES → MCUboot → slot0 chain, bench-proven at
  `0da1f1b4`, + the SoM-maker policy).
- [aen-se-services.md](aen-se-services.md) — runtime `se_service_*`
  API (device/LCS/power queries + the gated DVFS / STOC-update path).
- [aen-rp2040-debug-probe.md](aen-rp2040-debug-probe.md) — the EVK
  2641-R3 on-board RP2040 CMSIS-DAP probe: USB identity (VID/PID TBD),
  dual-CDC channel roles; not bench-verified.
- [debugging-aen.md](debugging-aen.md) — attaching a debugger to
  E1M-AEN801: `west debug`, the generic-vs-Alif-part J-Link device
  trap, what J-Link is (and isn't) for, and the idle-core DAP-gating
  symptom + recovery.
- [bring-up-v2n.md](bring-up-v2n.md) — Renesas RZ/V2N.
- [bring-up-v2n-m1.md](bring-up-v2n-m1.md) — V2N + DEEPX.
- [bring-up-ros2.md](bring-up-ros2.md) — ROS 2 Jazzy on the V2N/V2M A55
  (upstream meta-ros + Renesas rzv_ros, opt-in `ALP_ENABLE_ROS2`,
  portable-API example node).  BENCH-UNVERIFIED.
- [v2n-mali-gpu.md](v2n-mali-gpu.md) — the RZ/V2N Mali-G31: kernel +
  vendor EGL/GLES stack, the `<alp/gpu2d.h>` GPU backend, image wiring,
  licence placement, build steps. Bench-unverified.
- [boot-log-v2n.md](boot-log-v2n.md) — what each V2N/V2M boot warning means.
- [bring-up-drpai-v2n.md](bring-up-drpai-v2n.md) — the RZ/V2N on-die
  DRP-AI3 NPU: host toolchain, the DT override the driver needs,
  image wiring, model compile and microSD deploy. Kernel driver
  proven on silicon; userspace packaging is written but has never been
  baked, no model compiled and no inference run yet.
- [e1m-x-v2n-sdk-integration.md](e1m-x-v2n-sdk-integration.md) —
  landing the bench-validated V2N-M1 / E1M-X-EVK carrier bring-up
  into alp-sdk as the single source of truth.
- [errata-e1m-x-v2n.md](errata-e1m-x-v2n.md) — hardware findings
  from E1M-X-EVK + V2N-M1 bench bring-up (with software workarounds).
- [v2n-canfd-integration-data.md](v2n-canfd-integration-data.md) —
  RZ/V2N CANFD2/3 base, SEL-slot events, PFC, clock/reset facts and the
  open CM33 gap.
- [rzv2n-m33-swd-debug.md](rzv2n-m33-swd-debug.md) — attaching to
  the V2N CM33 over the DAP (J-Link), status-block reads, gotchas.
- [rzv2n-m33-secure-boot.md](rzv2n-m33-secure-boot.md) — the CM33
  image's place in the V2N secure-boot chain.

## Build & integration

- [heterogeneous-builds.md](heterogeneous-builds.md) —
  multi-core / multi-OS build orchestration.
- [gd32-bridge.md](gd32-bridge.md) +
  [gd32-bridge-protocol.md](gd32-bridge-protocol.md) — V2N's
  on-module IO MCU.
- [gd32-link-sci7-next-rev.md](gd32-link-sci7-next-rev.md) —
  SCI7 is the bridge link's permanent transport (RSPI reroute
  rejected); hardening plan: DMAC data path, sequence echo, GD32
  ADC/rising-path latency.
- [cc3501e-bridge.md](cc3501e-bridge.md) — AEN's on-module Wi-Fi
  coprocessor.
- [cc3501e-production.md](cc3501e-production.md) — building,
  signing, and provisioning a shippable CC3501E coprocessor image.
- [cc3501e-gpio-bench.md](cc3501e-gpio-bench.md) — warm-boot bench
  validation of the CC3501E GPIO proxy (machine-checkable contract).
- [cc3501e-companion-commands.md](cc3501e-companion-commands.md) —
  reference for the `alp companion` console command surface
  (wifi / ble / sock / diag) + the host-driver OTA + GPIO-proxy APIs.
- [console.md](console.md) — the interactive `alp` command tree on the
  Zephyr shell (safety tiers, command list, companion binding, banner).
- [v2n-camera-csi.md](v2n-camera-csi.md) — opt-in Linux MIPI CSI-2
  camera path (IMX219 placeholder), bench-unverified.
- [e1m-x-evk-usb-otg.md](e1m-x-evk-usb-otg.md) — E1M-X EVK USB 2.0 OTG: what works
  (device mode), host/role limits, opt-in NCM+ACM gadget, HIL steps.
- [v2n-bt-hfp-audio.md](v2n-bt-hfp-audio.md) — Bluetooth HFP/SCO audio
  over the on-module PCM/I2S link: routing, open items, HIL steps.
- [build-yocto-v2n.md](build-yocto-v2n.md) — building + deploying
  the V2N Linux kernel + rootfs (Yocto) for E1M-V2N101/102.
- [v2n-multimedia.md](v2n-multimedia.md) — opt-in GStreamer/ffmpeg/OMX package group
- [v2n-custom-carrier.md](v2n-custom-carrier.md) — custom carrier on V2N / V2N-M1: stock MACHINE, carrier dts,
  downstream Yocto layer template, which dtb U-Boot loads.
- [provisioning.md](provisioning.md) — provisioning a SoM from a
  versioned release bundle (the `provision_som.py` orchestrator + runbook).
- [provisioning-v2n.md](provisioning-v2n.md) — the V2N / V2N-M1
  step machine (`provision_som.py plan|run|status`): flow, gates, hazards.
- [os-support-matrix.md](os-support-matrix.md) — which OS runs
  on which core, per SoM.
- [recommended-libraries.md](recommended-libraries.md) — curated
  third-party libraries (integrated / recommended / deferred) for
  what the SDK deliberately leaves out of `<alp/...>`.
- [bench/model-perf-capture.md](bench/model-perf-capture.md) — recipe
  for a tier-2 bench-measured model-perf point
  (`metadata/model_perf/<SKU>/<hash>.yaml`); the contract ships in
  #1520, `metadata/model_perf/` stays empty until a real capture runs.
- [bench/aen-fix-probes.md](bench/aen-fix-probes.md) — board steps for
  the E1M-AEN probes of three earlier fixes (#1618, #1619, #1637).
- [bench/aen-persistent-psa-keys.md](bench/aen-persistent-psa-keys.md)
  — board steps for the persistent PSA key recipe (#3218); passed on an
  E1M-AEN803.
- [bench/aen-i2c-spi-safety.md](bench/aen-i2c-spi-safety.md) — board
  steps for empty I2C transfers and two threads on one SPI bus (#3247).
- [bench/aen-uart-write-timeout.md](bench/aen-uart-write-timeout.md) —
  board steps for `alp_uart_write_timeout()` on a stuck line (#3247).
- [bench/aen-adc-limit.md](bench/aen-adc-limit.md) — board steps for
  the time limit of the Alif ADC driver (#3247).
- [bench/cpu-benchmarks.md](bench/cpu-benchmarks.md) — published CPU
  cycle counts on the E1M-AEN803 M55-HE: Clang vs GCC, `-O2` vs `-Os`,
  picolibc `memset` with the FPU on and off, and what they mean for
  `build.compiler` (#3200, #3205); CMSIS-DSP and the SDK's DSP code on the
  RZ/V2N Cortex-A55 under Linux (#3205).

## Models / edge-AI

- `metadata/model_zoo/<id>.yaml` (schema:
  `metadata/schemas/model-zoo-v1.schema.json`, `schema_version: 1`;
  directory doc: `metadata/model_zoo/README.md`)
  — the model-zoo data asset: per ADR-0028
  ([adr/0028-tan-owns-the-model-engine.md](adr/0028-tan-owns-the-model-engine.md),
  `Status: Proposed` — a working plan, not a decided architecture),
  alp-sdk owns the schema + the manifests (`tan model zoo`'s hardware
  truth), and tan is planned to own the engine that reads them.
  `task` is a closed kebab-case enum (`object-detection`,
  `person-detection`, … plus `smoke`, reserved for fixtures); `license` is
  a closed, permissive SPDX allowlist with no `LicenseRef-*` escape
  (`Apache-2.0`/`MIT`/`BSD-2-Clause`/`BSD-3-Clause`/`CC0-1.0` — extending
  it is a maintainer legal-review decision recorded in
  metadata/model_zoo/README.md, same as metadata/libraries/README.md's own
  process; AGPLv3 and non-commercial/vendor-customer-only terms are
  rejected until explicitly admitted). Every entry declares `kind: model`
  (a real, published entry, `task` never `smoke`) or `kind: fixture` (a
  wiring/smoke entry, `task` always `smoke`, never a hardware claim —
  enforced BOTH by the schema's own `allOf` of two `kind`-gated `if`/`then`
  pairs AND, for a friendlier message, by `_check_model_zoo_semantics`:
  `validated_soms` must be empty and `source` must be `bundled`). Every
  entry's `source` is
  EXCLUSIVELY an upstream `{url, sha256}` (`https://` only, no userinfo,
  sha256 required) or a genuinely clean, tiny `{bundled}` starter under
  `metadata/model_zoo/starters/` (at most 64 KiB; `starters/<file>` only,
  no subdirectory) — no weight redistribution either way. An optional
  `example_app` (`examples/<category>/<name>`, same shape as
  template-catalog-v1's `example`) must resolve to a real directory
  carrying a `board.yaml`, checked whenever this checkout has an
  `examples/` tree. An
  optional `compile` block is structurally identical to
  `board.schema.json`'s `models[].compile` (the shape `tan model add`
  writes into a project's board.yaml; its own `description` is reworded
  for the zoo's context), guarded by a drift test (with descriptions
  stripped before comparing) rather than a cross-file `$ref` (no schema in
  this tree resolves those). `scripts/validate_metadata.py` gates the
  entry's shape, that every `validated_soms[]` SKU names a real, shipped
  SoM preset, that every `starters/` file is referenced by some entry and
  at most the size cap (a `stat()` failure is reported, never silently
  skipped), and that a `bundled` path is a byte-exact (case-sensitive)
  match on disk; it does NOT gate that the SoM was actually bench-run — a
  populated `validated_soms` is a claim the entry's author is responsible
  for, same as `metadata/model_perf/`'s bench-capture points.
- [measuring-inference-energy.md](measuring-inference-energy.md) — the
  measured millijoules per inference on E1M-AEN801 silicon: the
  method (rail scan, conversion-ready sampling, idle-subtracted
  window integration), the whole-board PSU cross-check, a measured
  error budget, and the explicit list of what the figure is NOT
  (not NPU energy, not silicon energy, not vendor-comparable); also the
  probe-based `scripts/alp_power.py` method (not yet validated on hardware).

## Security & release

- [secure-boot.md](secure-boot.md) — MCUboot + OPTIGA flow; the
  MCUboot ECDSA-P256 chain is bench-proven on E1M-AEN801.
- [persistent-psa-keys.md](persistent-psa-keys.md) — keep PSA keys across a
  reset on the E1M-AEN M55-HE with Zephyr's own options. The keys are not
  secret; not run on a board yet.
- [som-release-signing.md](som-release-signing.md) — verifying SoM-release
  bundle provenance (ECDSA-P256; a separate concern from device secure-boot).
- [threat-model.md](threat-model.md) — adversary classes, asset
  classes, per-header threat catalogue.
- [security-advisories.md](security-advisories.md),
  [security-audit-plan.md](security-audit-plan.md) — coordinated
  disclosure + external audit engagement.
- [ota.md](ota.md), [ota-device-contract.md](ota-device-contract.md)
  — Mender-based OTA.
- [release-policy.md](release-policy.md) — versioning + ABI
  policy.
- [branching-and-merge-policy.md](branching-and-merge-policy.md) —
  branch / PR / merge / push / tag rules (pairs with
  release-policy).
- [zephyr-version-policy.md](zephyr-version-policy.md) — Zephyr
  LTS pin.

## Contributing

- [contribution.md](contribution.md) — canonical contributor
  guide: reporting bugs, code style, PR flow.
- [contributing-tier-2.md](contributing-tier-2.md) — contributing
  chip drivers / libraries to the Tier-2 `alp-sdk-community` repo.

## Testing & verification

- [test-plan.md](test-plan.md) — the SDK's primary verification
  ledger; every claimed feature's silicon-evidence status lives
  here, hand-maintained.  Three other hand-maintained views of "is X
  verified" exist -- [os-support-matrix.md](os-support-matrix.md)'s
  GA labels, `metadata/chips/<name>.yaml` `verification:` blocks,
  and `@par Verification status` Doxygen tags on public headers --
  none is generated from this file or gated against it, so any can
  still disagree with it; this ledger wins when they do.
- [testing.md](testing.md) — test harness overview.
- [test-coverage-audit.md](test-coverage-audit.md) — gap audit.
- [verification-status.md](verification-status.md) — per-feature
  verification matrix, GENERATED from test-plan.md
  (`scripts/gen_verification_status.py`); do not hand-edit.
- [local-ci.md](local-ci.md) — running CI checks locally.

## Tutorials

- [tutorials/](tutorials/) — 16 walkthroughs covering first build,
  peripherals, security, OTA, inference.  Tutorial-04 covers
  intra-family portability with the swap-test recipe.

## Reference apps

- See [examples/README.md](../examples/README.md) — 50+ example
  apps, with the canonical portable trio (`i2c-scanner`,
  `gpio-button-led`, `pwm-led-fade`) + 8 vendor-SDK-style tutorial
  examples added 2026-05-18 (`hello-world`, `uart-hello-world`,
  `i2c-master`, `i2c-slave`, `spi-master`, `spi-slave`,
  `dac-waveform`, `timer-periodic-interrupt`).

## V1.0 readiness

- [v1.0-readiness.md](v1.0-readiness.md) — a 2026-05-14 execution-plan
  snapshot toward the v1.0.0 tag.  Not maintained current past the
  session that wrote it (the SDK has since shipped through v0.17.0-rc1) —
  cross-check any status claim against `VERSIONS.md` and
  `CHANGELOG.md`, which are.
- [v0.6-tbd-and-assumptions.md](v0.6-tbd-and-assumptions.md) —
  historical: the TBDs + implementation-assumptions log from the
  v0.6 heterogeneous-OS-orchestration wave (v0.6.0 released
  2026-06-06), kept for context on the calls made at the time, not
  as a current tracker.
- [vendor-partnerships.md](vendor-partnerships.md) — tracker for
  the vendor relationships gating Pillar 9 (ecosystem) of v1.0.

## ABI

- [abi-markers.md](abi-markers.md) — per-header ABI status.
- [abi/](abi/) — point-in-time ABI snapshots.
