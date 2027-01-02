# Alp SDK Versions

Living roadmap for the Alp SDK.  Each version below lists what ships,
what's stubbed, and the acceptance bar.  When a version is tagged the
"Status" cell flips to `released`; CHANGELOG.md captures the bump.

This roadmap consolidates the original quarterly plan (which carried
each phase as its own minor — *No-OS Peripherals*, *Multi-Processor
BSP Framework*, *Test Examples*, *Zephyr Integration*, *EdgeAI App*,
*IoT App*, *Multi-Processor Completion*, *Unified Repo and Docs*,
repeated per SoM) into compressed v0.x milestones.  Mapping from
the old plan to this one:

| Original phase                       | Now lives in            |
|--------------------------------------|-------------------------|
| AEN: No-OS Peripherals               | v0.2 (bare-metal real)  |
| AEN: Multi-Processor BSP Framework   | v0.1 (foundation), v0.3 (completion) |
| AEN: Test Examples                   | v0.1 (ztest), v0.3+ (examples/) |
| AEN: Zephyr Integration              | **v0.1** ✓              |
| AEN: EdgeAI Application Example      | v0.2                    |
| AEN: IoT Application Example         | v0.3                    |
| AEN: Multi-Processor Support Completion | v0.3                 |
| AEN: Unified Software Repo and Docs  | v1.0                    |
| V2N: same eight phases               | folded into v0.2 (intro) → v0.4 (Yocto first-class) |
| V2N+M1: same eight phases            | folded into v0.3 (DX-M1 intro) → v0.4 (full V2N+M1 Yocto) |

| Version | Status      | Target           |
|---------|-------------|------------------|
| v0.1.0  | in-progress | AEN bring-up (Zephyr peripherals + multi-proc BSP foundation) |
| v0.2.0  | **surface complete; impl in progress** | 12 wrapped peripheral classes + capability validation + E1M portability bound + per-peripheral examples + v0.2/v0.3 stub headers + ADRs all shipped early.  Bare-metal AEN real, V2N intro, EdgeAI app real are the remaining v0.2 deliverables. |
| v0.3.0  | **surface complete; impl in progress** | Real impl behind v0.2-declared surfaces (`<alp/audio.h>`, `<alp/ble.h>`, `<alp/security.h>`, `<alp/mproc.h>`).  IoT reference app, multi-proc completion, display polish, V2N+M1 intro.  **Plus: `board.yaml` project config + loader (`scripts/alp_project.py`), DEEPX DX-M1 + Ethos-U65/i.MX 93 inference-backend dispatchers, bench + fuzz scaffolding, Coverity workflow stub, Renesas V2N AI SDK platform 7.1 / BSP v6.30 wire-up in meta-alp.** |
| v0.4.0  | **in-progress (prep code merged, untested)** | Yocto first-class (V2N + V2N+M1 full); secure boot + secure OTA on AEN-Zephyr.  **Prep merged on main:** Yocto core-4 peripheral wrappers (I²C / SPI / UART / GPIO + IRQ dispatcher), MQTT via libmosquitto, per-class override gates, `lwrb` + `nanopb` pinned behind `extras-lwrb-nanopb` group (interim/deferred as of v0.9 -- no committed release flips it on).  Failure-path ctest green; **HW roundtrip still pending** — every row in [`docs/test-plan.md`](docs/test-plan.md)'s v0.4 section gates the tag. |
| v0.5.0  | **wave-2 surface complete; HAL bodies pending** | Wave-2 GD32-bridge DSP + advanced-timer + power-saving + AEN-audit top-five gap surfaces.  **Shipped on main:** PROTOCOL_VERSION_MINOR 4 -> 5 + seven new reserved opcodes (`0x23..0x28` + `0x36`).  `<alp/dsp.h>` standalone DSP-chain API (FIR / IIR / WINDOW / FFT) with CMSIS-DSP + portable-C fallback.  `alp_adc_filter_t` + `alp_adc_spectrum_t` in `<alp/adc.h>` composing stream + chain.  Advanced timer extras in `<alp/pwm.h>` (`alp_pwm_capture_t` + `alp_pwm_single_pulse`).  `<alp/power.h>` system-power-mode surface.  `<alp/gpu2d.h>` 2D-accelerator surface (AEN audit headline gap).  `<alp/camera.h>::alp_camera_configure_isp` for Mali-C55 ISP toggles.  `<alp/storage.h>::alp_storage_configure_inline_aes` for AEN SecAES on OSPI / HexSPI.  `alp_delay_us` + `alp_delay_ms` portable primitives.  CC3501E §2A.2-plan items §5.1..§5.5 + §5.7 (protocol docs hygiene, named GPIO enums, IRQ event structs, diag info, reset-timing fix, power policy).  v2n_supervisor `alp_z_v2n_supervisor_invalidate()` post-wake re-init hook.  Six `gd32g553_*` host helpers mirroring the new opcodes.  Tests for every new surface.  **HAL bodies pending** in the GD32 firmware tree (`gd32-bridge-firmware:hal/`) -- every wave-2 reserved opcode returns STATUS_NOSUPPORT until the firmware ships them.  CAU (DES / TDES / AES) deferred to v0.6 with PSA driver registration. |
| v0.6.0  | **released 2026-06-06; pre-HiL** | Heterogeneous-OS orchestration.  `board.yaml` v2 introduces the per-core `cores:` block + cross-core `ipc:` carve-outs (v1 top-level `os:` / `peripherals:` / `libraries:` / `iot:` / `inference:` removed).  `scripts/alp_orchestrate.py` fans out one build slice per non-`off` core; `<alp/rpc.h>` + the generated `<alp/system_ipc.h>` give apps a framed RPC surface over OpenAMP RPMsg.  Reference: rpmsg-aen / rpmsg-v2n / rpmsg-imx93 / heterogeneous-offload examples.  Silicon-determined fields (`inference.backend`) removed from customer scope -- per-handle runtime selection via `alp_inference_open(.backend=...)`.  `alp_core_id_t` generalized to cover every SoM topology core_id.  HiL spec scaffolding for all 11 boards lands.  **2026-05-18 additions:** intra-family portability proven (matrix at [`docs/portability-matrix.md`](docs/portability-matrix.md), cookbook at [`docs/portability.md`](docs/portability.md), ADR 0011); 5 Phase B gap fixes landed (V2M102 namespace + V2M IO27..35 + per-variant Ethos-U U55/U65/U85 + per-CPU-class TFLM NEON/HELIUM/REF + cores key diagnostic); cross-platform Win/Mac/Linux developer host first-class (ADR 0012, [`docs/cross-platform-setup.md`](docs/cross-platform-setup.md), `check_cross_platform.py` lint, CI matrix scaffolding); 8 vendor-SDK-style peripheral tutorial examples (hello-world, uart-hello-world, i2c-master, i2c-slave, spi-master, spi-slave, dac-waveform, timer-periodic-interrupt).  **Late-v0.6 additions (see CHANGELOG [v0.6.0]):** the GD32 supervisor-bridge silicon campaign (firmware v0.2.3 → v0.2.9, wire protocol v0.7 with the negotiated STATUS_SEQ stale-reply kill, A/B OTA Path-A, the hal/gd32 per-peripheral TU split, real-SHA build ids), EEPROM-authoritative SoM hardware revision (`ALP_ERR_NOT_PROVISIONED`; SoM-side ADC cross-check retired), Linux rz-dmac evicted from the CM33-owned DMAC0, `.alpmodel` unified AI-model pipeline Stage-1 + real-dxcom Stage-2 compile.  **Validation status at tag time:** V2N silicon-validated end-to-end on the bench (GD32 link functional suite 26/26, 20-row HIL soak 253/253, Tier-B loopback 5/6, OTA A/B e2e, protocol v0.7 negotiation) -- see [`docs/verification-status.md`](docs/verification-status.md); AEN / i.MX 93 surfaces remain pre-HiL. |
| v0.7.0  | **released 2026-06-12** | meta-alp-sdk productization: `alp-image-prod` + the ALP distro identity and hardening recipes (SSH, watchdog policy, network defaults), U-Boot production boot + reproducible firmware banners, CA55 1.8 GHz OPP opt-in, kernel FIT-signing scaffolding (default off), V2N reboot-hang + Mali clock fixes.  Orchestrator: per-core OS topology + `build/system-manifest.yaml` pinned as the IDE/tool contract (`system-manifest-v1` schema, additive-only).  See CHANGELOG [v0.7.0]. |
| v0.8.0  | **released 2026-06-24** | First **AEN silicon-validation** release: full E1M-AEN801 (Alif Ensemble E8) bench campaign — Flow D J-Link MRAM flashing, 15/17 peripheral apps PASS on real silicon, real `person_detect` NPU inference from MRAM slot0, ADC/DAC VREF corrections, camera CPI bind — plus the cc3501e Wi-Fi/BLE bridge (hardware SS0, real scans, GPIO proxy, production warm-program flow).  Yocto classes migrated to the registry/dispatcher pattern with real `/dev` backends (issue #33); `<alp/dac.h>` split out of `adc.h`; clang-format pinned to v22.  See CHANGELOG [v0.8.0]. |
| v0.8.1  | **released 2026-06-24** | Documentation-accuracy patch on v0.8.0: whole-repo current-state sweep ("Partially silicon-verified"; two families carry silicon evidence), `[BENCH-VERIFIED]` scoping on `cc3501e.h`/`gd32g553.h`, version-sync tooling tracks the reworded intro badge.  See CHANGELOG [v0.8.1]. |
| v0.9.0  | **released 2026-07-06** | Portable-surface consistency batch (2026-07, PRs #319..#335): `<alp/version.h>` version + ABI feature-test macros; SE-backed SoC-identity / power-profile / peer-core-boot surfaces (`<alp/hw_info.h>` / `<alp/power.h>` / `<alp/mproc.h>`); I²C/SPI **target (slave) mode** + `alp_init`/`alp_deinit` in `<alp/peripheral.h>`; `<alp/i2c_regfile.h>` register-file I²C target helper over the experimental `alp_i2c_target_*` surface; `<alp/console.h>` `alp_console_companion_set` companion-console binder for the `alp companion` CLI verb; `alp_dac_capabilities`.  **Pre-1.0 breaking renames:** `alp_wdt_open(const alp_wdt_config_t *)` single-arg, ADC read entry points carry unit suffixes (`_mv`), pin/instance macros `E1M_*`→`ALP_E1M_*`.  Tooling (this-era shape, since retired -- see v0.12.0): the `alp` CLI single front door (`build`/`run`/`flash`/`emit`/`doctor`/`monitor`/`new-som`, `bootstrap.ps1`, one validator); som-preset-v1 schema tightened + `metadata/pinmux/v2n.yaml`; the portable-API **conformance suite** (13 classes × 8 cases) + capability-layer example adoption.  See CHANGELOG [v0.9.0]. |
| v0.10.0 | **released 2026-07-14** | Display/LVGL examples migrated onto `<alp/display.h>` / `<alp/gui.h>` (issue #23/#520, dropping direct Zephyr `display_*` calls); `west alp-migrate` board.yaml schema-migration engine (#610 WS6-b); quality-task registry (`metadata/quality-tasks-v1.json`) + `west alp-quality` profile runner (#610 §5); `build-receipt-v1` + deterministic SBOM/tarball (#610 §7 slice 2); GD32 bridge OTA Path-A hardening plus ADC oversample/PWM center-aligned/DSP dispatch; `tinygsm` + `libhelix` dropped from the curated library set (legal review, copyleft). See CHANGELOG [v0.10.0]. |
| v0.10.1 | **released 2026-07-14** | Bootstrap fix: `scripts/bootstrap.sh` now inits the workspace from alp-sdk's own `west.yml` so its extension commands register (#769, the then-live `west alp-build`/`alp-flash`/`alp-image`/`alp-clean`/`alp-renode` — since retired, see v0.12.0); SDK version single-sourced to `metadata/sdk_version.yaml`, README/docs de-versioned (#445). See CHANGELOG [v0.10.1]. |
| v0.11.0 | **released 2026-07-16** | ABI-freeze-gate test-isolation fix so the gate's own tests survive a version bump (#826); chip config setters (`bmi323`/`icm42670`/`lsm6dso`/`lis2dw12`) reject undeclared enum values instead of writing a reserved register encoding (#790); Yocto `packagegroup-alp-display` RDEPENDS fix. See CHANGELOG [v0.11.0]. |
| v0.11.1 | **released 2026-07-17** | E1M-AEN801 customer-path repair (#834): phantom `alp_e1m_evk_*` board name retired repo-wide (~50 files), board-overlay auto-apply fixed onto the fully-qualified board id (~35 examples), AEN `board.cmake` flash-capability claims corrected, VS Code onboarding doc fixed, anti-rot CI gates added (`pr-getting-started-aen801.yml` onboarding fixture, doc-drift board-alive check tied to `zephyr/boards/alp/<name>/board.yml`).  Also: Windows-vs-Linux digest/path-separator gate parity fixes (#829); ABI-snapshot version-literal + stale `\|\| true` gate residue fixed (#826/#795). See CHANGELOG [v0.11.1]. |
| v0.12.0 | **released 2026-07-22** | **ADR [0020](docs/adr/0020-sdk-owns-build-execution.md) end-state:** build execution moves entirely out of alp-sdk to the standalone, public **`tan` CLI** ([`alplabai/tan-cli`](https://github.com/alplabai/tan-cli)) — the `alp` console-script is retired (`alp_cli` survives only as `tan`'s Python backend, invoked as `python -m alp_cli <sub>`), and the `west alp-{build,image,flash,clean,size,renode}` extensions are retired; alp-sdk is plans-only from here on, emitting `--emit build-plan` / `--emit system-manifest` for `tan` to consume and execute.  Build-plan contract growth backing the cutover (all additive under `schemaVersion 1`, ADR 0014): `executionPolicy` (published skip-vs-fail rules), per-slice `envAppendPath`, envelope provenance (`sdkVersion`/`sdkCommit`), and hermetic path tokenization (`planPathMode: tokened` — `${SDK_ROOT}` / `${PROJECT_ROOT}` / `${PYTHON}` tokens a consumer substitutes at materialise time, issue #865).  `--emit scaffold` (issue #864): a SKU-parameterized new-project template contract (`metadata/templates/catalog-v1.json`) deriving per-SKU cores + portable pins across SoM families.  See CHANGELOG [v0.12.0]. |
| v0.13.0 | **released 2026-07-24** | New portable JPEG-**encoder** surface `<alp/jpeg.h>` (`[ABI-EXPERIMENTAL]`, encode-only, no decode API): a software TooJpeg baseline (`src/backends/jpeg/sw_baseline.c`) ships on every SoM, plus a HW-accelerated `alif_hantro` backend driving the Alif Ensemble E8 Hantro VC9000E encoder on **E1M-AEN801**, **silicon-proven** on real hardware (`JPEG_SWREG0` reads back `JPEG_HW_ID` `0x90001000`; a real HW encode round-tripped through libjpeg to a correct image).  `alp_pixfmt_t` (`[ABI-STABLE]`, additive) gains `ALP_PIXFMT_YUV420_PLANAR`/`ALP_PIXFMT_NV12`; the request/caps structs gain `format`/`pixfmt_mask` so a backend declares its accepted buffer layout(s); the HW backend enforces a DMA-reachable-buffer contract (rejects ITCM/DTCM-resident buffers, sourced from the DT `itcm`/`dtcm` nodes).  Also: runtime BLE GATT server/client read/write on the Zephyr backend + dynamic CC3501E GATT registration; `--emit kconfig` board-scoped Kconfig symbol menu for the LSP.  See CHANGELOG [v0.13.0]. |
| v0.14.0 | **released 2026-07-29** | Portable `<alp/i3c.h>` MIPI I3C Basic controller surface (`[ABI-EXPERIMENTAL]`, `alp_i3c_open/write/read/write_read/close/capabilities`) — Zephyr backend over upstream `i3c_dw.c` on the Alif Ensemble E8 (lpi3c0); controller init **bench-proven** on E1M-AEN801 (Flow C RAM-run, 2026-07-25), live transfer still unproven.  `metadata/bootstrap.json` + `metadata/toolchains.json` single-source the cross-platform bootstrap facts + Zephyr-SDK toolchain pin as data (#949); the `hw_rev`/SDK-version compatibility gate reinstated (#1019).  Zephyr v4.4.0 → v4.4.1 patch bump; Alif E8 SoC peripheral coverage extended (I3C, OSPI/HexSPI, managed-MDIO, build-only); a clean refusal when a GD32 bridge image is absent, and provenance recorded for unverified peripheral counts.  See CHANGELOG [v0.14.0]. |
| v0.15.0 | **released 2026-08-07** | `alp_mproc_boot_core()`'s image-residency precondition + a direction-specific M55-HP TCM-invalidation erratum documented from E8 bench evidence (#1070); `CONFIG_DCACHE=n` fixed across eight AEN dual-core / SRAM0-beacon examples that were silently exposed to cross-core cache incoherence; five AEN examples stopped mis-reporting `ALP_ERR_NOSUPPORT` as an unreachable-in-practice SKIP (#1071).  The `hw_rev`-exists-but-not-buildable status gate (#1025, the status half) IS in this release: it landed on `dev` as `1a91a232` on 2026-08-02, after the 2026-08-01 `v0.15.0-rc1` tag (`git merge-base --is-ancestor 1a91a232 v0.15.0-rc1` exits non-zero) but before the final `v0.15.0` tag (`git merge-base --is-ancestor 1a91a232 v0.15.0` exits zero), so it missed the rc but shipped in the GA.  See CHANGELOG [v0.15.0]. |
| v0.16.0 | **released 2026-08-23** | Ongoing dev-review hardening sweep: five memory-safety defects fixed across the AEN Zephyr drivers (#1119-#1124); a release-blocker where E1M-AEN801 M55-HP and M55-HE both linked to slot0 `0x80010000`, so flashing both cores silently overwrote one image (#1069); two path-traversal bugs in `tan model build` + untrusted template catalogs (#1125/#1126); per-instance RZ/V2N peripheral register data (#1154); several V2N/V2M metadata-declaration and build/boot fixes (#1155, #1158, #1161, #1166-#1170, #1175, #1176); the AEN E8 SW-DP IDR published so a host writer can refuse an unidentified board before it writes MRAM, emitted paired with the live-core attach profile (#1355).  Also a real ONNX Runtime CPU inference backend for the Cortex-A55/Yocto peer, closing the `ALP_INFERENCE_BACKEND_CPU` stub that had reached a no-op on every A55 SKU since v0.4 — default off, build-verified on `E1M-V2N101`, **not yet run on silicon** (#1255).  See CHANGELOG [v0.16.0]. |
| v0.17.0 | **released 2026-10-13** | Pre-1.0 minor, public ABI changes (323 symbols added, 53 changed, 27 recorded removals in `docs/abi/removed-symbols.json`; snapshot `docs/abi/v0.17-snapshot.json`).  **GD32 bridge:** wire protocol v0.15 host side (negotiation, `BATCH`, `STREAM2`, `ATTN`, connect-under-reset, #2692) and v0.17 host mirrors (I2C3 master proxy opcodes, `CAM_EN_LDO` bits, #2748), `gd32g553_set_power_mode` low-power modes, persistent `BOOT_CONFIG` (#2697).  **V2N/V2M:** Linux remoteproc attaches to the TF-A-started CM33 (opt-in, #2671), portable `<alp/gpu2d.h>` on the Mali-G31 via the vendor EGL/GLES stack with CPU fallback (#2678), ROS 2 Humble as an opt-in layer-gated feature (#2672), a persistent allowlisted U-Boot environment on eMMC boot partition 2 (#2675), Linux GD32 bridge v0.17 (#2750).  **Display:** Riverdi RVT121 LVDS panel (SN65DSI83) and a display-agnostic SDK layer (backlight, mount rotation; `alp_display_caps_t.rotation` is `[ABI-EXPERIMENTAL]`) with the `aen-trace-runner` exhibition game on it (#2254, #2257).  **AEN:** documented recovery of an Alif E8 whose Secure Enclave is stuck in Recovery (`debugging-aen.md` §7.4, ROM → MRAM Recovery over SEUART, `0x4C013477` SW-DP ID check, #1699), D/AVE 2D `<alp/gpu2d.h>` backend on silicon (#2515).  **Tooling:** per-PR `tan` build gate for AEN + V2N, pinned tan v0.6.0 (#2751); the bridge firmwares live in their own repos.  **CC3501E:** the host speaks wire 4.0 (legacy 3.x accepted); use bridge firmware v0.9.2 (GPE `0.254.38.0`) from `prebuilt/` on `alplabai/cc3501e-bridge-firmware`.  **rc2 adds** (public ABI unchanged from rc1): the Alif SE STOP/STANDBY power backend for the E8 M55-HE with the SoM power-domain runtime, `rv3028c7` wake service and gen2 aiPM masks (#2784); a Linux V4L2 camera backend with metadata-generated V2N/V2M camera DT and board.yaml `cameras:` selection (#2616, #2633); MIPI CSI-2 camera on the M55-HP core and E1M-AEN401 (#2803); trace-runner arm-controlled play, sound and performance pass; build-plan-v1 carries the rendered `alp.overlay`, `cmake-args.txt`, `storage_mount_table.c`, `alp_hw_info_build.h` and `alp-west-libs.yml` (tan-cli#1216); the trace-runner A32 cold-mailbox renderer fault is fixed (#2257); E1M-NX9101 / i.MX 93 support removed (#2781).  **Final adds** (since rc2): Alif SE STOP on the M55-HP with LPGPIO wake and cross-core SRAM kept through STOP (#2784), AEN pad input buffer for portable GPIO/qenc inputs (#2808), SN65DSI83 self-recovery without blink (#2815, #2860), TAS2563 verified tuning load (#2580), Yocto SONAME/PV/package-arch and a signed opkg dev-kit feed (#2827, #2841), an `abidiff` gate (#2840).  Known issue: body-control is not yet bench-tested on the Riverdi build.  See CHANGELOG [v0.17.0]. |
| v0.18.0 | **released 2026-11-05** | Pre-1.0 minor, two public macros added (`ALP_POWER_WAKE_EXT_EVENT`, `RV3028C7_WAKE_EVF`), nothing removed (snapshot `docs/abi/v0.18-snapshot.json`).  Part of Alp Platform 26.11.  **AEN:** Alif SE STOP backend on the E1M-AEN401 M55-HP and STOP wake from the RV-3028 EVI pin (#2876, #2811), microSD + FatFs on the E1M-EVK (#2856, #2859), CMSDK watchdog node on the E4/E8 boards (#2877).  **Platform:** `alp.lock` records the pinned Alp Platform release (#3053), Yocto sibling recipes track the SDK release (#2850).  Known issue: body-control is not yet bench-tested on the Riverdi build.  See CHANGELOG [v0.18.0]. |
| v0.19.0 | **release candidate v0.19.0-rc3 (2026-12-26)** | Pre-1.0 minor; no public function removed, two CC3501E GATT calls gain a `cancel` parameter (#3103), five functions added (snapshot `docs/abi/v0.19-snapshot.json`).  **Performance:** Zephyr apps build at `-O2` by default (#3205), Clang through `build.compiler: llvm` (#3200), CMSIS-DSP in the DSP and audio paths (#3203).  **Platform:** Zephyr v4.5.0 (#2995), ROS 2 Jazzy on the Yocto images (#372), Mender A/B boot and signed-FIT boot chain (#2960-#2964), new SoM-release signing key (#3143).  **AEN:** Linux on the E1M-AEN803 Cortex-A32 with HyperRAM (#1972, #1970); `sys_reboot()` restarts the chip and `alp_wdt_open()` refuses what the hardware cannot do (#3273); the bench scripts switch the old program's watchdog off before a write (#3293); I2C no longer runs about three times too fast (#3274).  **V2N/V2M:** DEEPX DX-M1 stack on DX-RT 3.5.1 / dx-driver 2.7.1 with stock DEEPX firmware 2.8.1 (#3141); E1M-V2N104..106 and E1M-V2M104..106 N48 SoMs (#3119); `<alp/rpc.h>` on the Cortex-M33 (#3067); s2idle resumes, Wi-Fi included (#3078, #3094).  Breaking: E1M-AEN watchdog users need `CONFIG_RUNTIME_NMI=y`, and `sys_reboot()` now restarts the whole chip (#3273); N44 Yocto images rebuild from scratch (`cortexa55-nocrypto`, #3120); Humble ROS nodes and applications linked against libdxrt 3.2 must be rebuilt; `ota:` needs `offset_kib:` on every `storage:` partition (#2988).  Known issue: body-control is not yet bench-tested on the Riverdi build.  See CHANGELOG [Unreleased]. |
| **Backlog** | (cherry-pick into future tags) | See "Backlog -- cherry-pick into future tags" section below.  No per-version commitments for future items; releases tag whatever's ready at the time. |

> **Note on v0.1.0-v0.5.0's status cells.**  `git tag --list` carries
> no `v0.1.0`-`v0.5.0` tag (the first tag in the repo is `v0.6.0`,
> 2026-06-06) -- these five versions were never cut as individual
> releases, so their Status cells can never legitimately flip to
> `released` the way the versions below them did.  Their listed
> statuses (`in-progress`, `surface complete; impl in progress`,
> `wave-2 surface complete; HAL bodies pending`) describe development
> state at the time this file was last edited for that row, not a
> promise of an eventual tag; the work itself shipped folded into
> `v0.6.0` and later, untagged individually.

> **Note on v0.2 sequencing.**  The original v0.2 plan in this file
> assumed only ~5 chip drivers + a couple of new libraries.  In
> practice the v0.2 milestone landed a much larger architectural
> shift early — full peripheral coverage (12 classes), the
> diagnostic / capability-validation infrastructure, the
> standalone-usage hardening with VS Code support and per-peripheral
> reference apps, and the four new ADRs at `docs/adr/`.  Each of
> those is documented in `CHANGELOG.md` under [Unreleased] and in
> the per-section deliverables below.

---

## v0.1.0 — "AEN bring-up"

**Goal:** support alp-studio's v0 demo end-to-end on Zephyr-on-AEN with
the three starter blocks (button+LED, OLED, IMU).  Stub everything
else with API-stable headers so blocks can compile against future
versions cleanly.

### Libraries shipped

| Library     | Status    | Surface                                                                  |
|-------------|-----------|--------------------------------------------------------------------------|
| Peripherals | full      | `alp_i2c_*`, `alp_spi_*`, `alp_gpio_*`, `alp_uart_*` (Zephyr backend, AEN) |
| Chips       | full      | `lsm6dso_*`, `ssd1306_*`, `button_led_*` (no `alp_` prefix on chip drivers) |
| Display     | minimal   | `alp_display_init/clear/print` routes through Zephyr `display_*`         |
| Math / DSP  | purpose-built | ALP does not provide a general `arm_math.h` re-export; for ad-hoc math app code uses CMSIS-DSP directly. But ALP DOES ship purpose-built *portable* DSP surfaces that wrap it where cross-silicon portability (Alif M55 / Renesas A55+DRP-AI) matters: the `<alp/dsp.h>` chain (FIR/IIR/WINDOW/FFT, float or int16 I/O, one-sided or two-sided FFT), `alp_dsp_stats_f32` (mean/RMS/variance/min/max/abs-peak), and `alp_dsp_biquad_design` (RBJ cookbook LP/HP/BP/notch). All select CMSIS-DSP (`ALP_HAS_CMSIS_DSP`) on Cortex-M and a portable-C fallback elsewhere; a Linux build can opt in to CMSIS-DSP too (`ALP_CMSIS_DSP_DIR`). |
| Control     | portable  | `<alp/pid.h>` caller-owned PID (`alp_pid_init`/`alp_pid_step`/`alp_pid_reset`) with output clamp + anti-windup + derivative-on-measurement; pure C on all OS targets, opt-in via `libraries: [pid]`. |
| Sensor fusion | portable | `<alp/ahrs.h>` caller-owned Madgwick IMU filter (`alp_ahrs_init`/`alp_ahrs_update_imu`/`alp_ahrs_euler`/`alp_ahrs_reset`) fusing gyro+accel into a drift-corrected quaternion; pure C on all OS targets, opt-in via `libraries: [madgwick_ahrs]`. |
| Camera      | header    | `<alp/camera.h>` API frozen; impl returns `ALP_ERR_NOSUPPORT`            |
| GUI/LVGL    | header    | `<alp/gui.h>` includes upstream LVGL with Alp defaults; no widgets       |
| IoT         | header    | `<alp/iot.h>` API frozen; impl stubbed                                   |
| Audio       | —         | not in v0.1                                                              |
| BLE         | —         | not in v0.1                                                              |

### Pulled forward from v0.2 / v0.3 (shipped during the v0.1 cycle)

The architectural shifts below were originally scheduled later but
landed during the v0.1 cycle so apps can compile against the full
v1.0-shape surface from day one:

| Item                                                  | Originally planned for | Notes |
|-------------------------------------------------------|------------------------|-------|
| Peripheral coverage at 12 wrapped classes             | gradual through v0.4   | PWM, ADC, Counter+QEnc, I²S, CAN-FD, RTC, Watchdog all wrapped on Zephyr-AEN.  See [ADR 0003](docs/adr/0003-peripheral-coverage.md). |
| `alp_last_error()` thread-local diagnostic            | v0.3 retrofit          | Stamped by every `*_open` failure; lets standalone firmware diagnose `NULL` returns precisely.  See [ADR 0002](docs/adr/0002-error-mechanism.md). |
| `<alp/soc_caps.h>` capability tables                  | v0.3                   | Generated from `metadata/socs/**.json`; rejects 16-bit-ADC-on-12-bit-SoC at `*_open` time. |
| `E1M_<CLASS>_COUNT` portability bounds            | undocumented           | Made the cross-SoM-portable instance count per class explicit.  See [ADR 0004](docs/adr/0004-e1m-portability-bound.md). |
| `<alp/audio.h>` / `<alp/ble.h>` / `<alp/security.h>` / `<alp/mproc.h>` surface declarations | v0.2 / v0.3       | Compile-clean stubs that return `ALP_ERR_NOSUPPORT`; apps can `#include` them today, real impl in their target version. |
| Per-peripheral hand-written reference apps            | v0.4                   | 11 examples under `examples/<peripheral>-<demo>/` covering every wrapped peripheral.  Hand-written firmware authors can crib these as starting templates. |
| ABI snapshot tooling                                  | v1.0                   | `scripts/abi_snapshot.py` + `docs/abi/v0.1-snapshot.json` shipped.  CI gate via `pr-generated-files.yml` post-1.0. |
| Architecture Decision Records                         | undocumented           | Four ADRs under `docs/adr/` covering the wrapper-vs-Zephyr boundary, error mechanism, peripheral coverage, and E1M portability bound. |
| VS Code first-class support                           | undocumented           | `.vscode/` config (extensions, settings, tasks, c_cpp_properties) aligned with the Zephyr-module + plain-CMake layout.  Vendor-neutral extension list. |

### E1M EVK support

v0.1 ships first-class support for the **E1M Development Board**
(UG-E1M-001) populated with an E1M-AEN family SoM:

- `docs/boards/e1m-evk.md` — SDK-side cheat sheet for the EVK:
  power tree, I²C bus map, sensor addresses, IO-expander
  assignment, JTAG/SWD header, BOOT/reset/module-enable.
- `tests/zephyr/peripheral/boards/alp_e1m_aen801_m55_he.overlay` — DT
  overlay that wires the SDK's `alp_i2c0` / `alp_spi0` / `alp_uart0`
  aliases and the `alp,pin-array` (rotary encoder + RGB LED + IO
  expander) to the EVK connectors.
- `testcase.yaml` carries a parked `alp_sdk.peripheral.evk_aen`
  build-only scenario (commented out, targeting
  `alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he`) pending
  HW-in-loop CI wiring.

The Zephyr **board file** for `alp_e1m_aen801_m55_he` /
`alp_e1m_aen801_m55_hp` ships in-tree, under
[`zephyr/boards/alp/`](zephyr/boards/alp/) — there is no separate
board-file repo.  The overlay above re-aliases what that board file
exposes.

EVK support for V2N-family SoMs (`alp_e1m_v2n101_m33_sm`) lands in
v0.2; V2N+M1 (`alp_e1m_v2m101_m33_sm`) in v0.3.

### Multi-Processor BSP foundation (AEN)

E1M-AEN ships with at minimum two heterogeneous Cortex-M55 cores
(HP @ 400 MHz + HE @ 160 MHz), and on E5/E6/E7/E8 also one or two
Cortex-A32 cores at 800 MHz.  v0.1 lays the foundation:

- Zephyr boots on the M55-HP core ("application core" in v0.1).
- M55-HE remains in reset (released by v0.3 multi-proc completion).
- A32 cores remain in reset on E5+ variants (Linux/Yocto handoff in
  v0.4).
- Inter-core IPC primitives (`MHU`, `HWSEM`) declared in headers
  but not exposed as public API yet — the wrapping lands in v0.3
  when the M55-HE side becomes a first-class peer.

### Chip metadata shipped

Real datasheet extraction:
- `alif:ensemble:e3` — `Alif_E3_Datasheet_v2.8.pdf`
- `alif:ensemble:e7` — `Alif_E7_Datasheet_v2.9.pdf`
- `alif:ensemble:e8` — `Alif E8 Datasheet 0.51.pdf` (preliminary)

Preliminary stubs (`pending_alif_datasheet: true`):
- `alif:ensemble:e4`, `e5`, `e6` — derived from Alp Lab E1M-AEN
  module datasheet draft + Ensemble family pattern.  Each stub
  carries the canonical Alif part number that backs the
  corresponding E1M-AEN module SKU.

### Build matrix

| Target              | Status                                |
|---------------------|---------------------------------------|
| AEN + Zephyr        | real (HW-in-loop CI on E3 dev kit)    |
| AEN + Bare-metal    | stubs (compile-only)                  |
| V2N + Yocto         | not in v0.1                           |

### CI

- ztest on `native_sim` (QEMU host) for every PR.
- HW-in-loop on a real E3 dev kit nightly.
- ABI snapshot diffed against previous release.

### Acceptance

- alp-studio's three v0 blocks compile + flash + run against the
  built SDK.
- All public headers Doxygen-documented.
- `alif:ensemble:{e3,e4,e5,e6,e7,e8}.json` validate against
  `metadata/schemas/soc-spec-v1.schema.json`.

### Deliverables

- Tagged `v0.1.0` on `main`.
- `CHANGELOG.md` entry.
- This file flips v0.1 to `released`, v0.2 to `in-progress`.

---

## v0.2.0 — "richer blocks + V2N intro" (~6 weeks after v0.1)

**Goal:** unblock the studio's next wave of blocks (camera, audio,
more sensors) and add a second SoM family.

> **Status note (2026-05-10).**  The bulk of v0.2's *surface* (the
> 12 wrapped peripheral classes, the diagnostic / capability
> infrastructure, the v0.2/v0.3 stub headers, the per-peripheral
> example apps, the four ADRs at `docs/adr/`) shipped early during
> the v0.1 cycle.  v0.2's remaining deliverables are the
> *implementations* behind that surface: real Wi-Fi station + MQTT
> on AEN-Zephyr, the EdgeAI reference app's full pipeline, the
> bare-metal AEN backend going from stub to real, and the V2N
> intro.  The surface that landed early is documented above
> under "Pulled forward from v0.2 / v0.3".

### New libraries / surface

- **Peripherals — coverage doubled to 12 classes** (was 4 in v0.1):
  PWM (`<alp/pwm.h>`), ADC (`<alp/adc.h>`), Counter + quadrature
  decoder (`<alp/counter.h>`), I²S/SAI (`<alp/i2s.h>`), CAN/CAN-FD
  (`<alp/can.h>`), RTC (`<alp/rtc.h>`), Watchdog (`<alp/wdt.h>`).
  Each follows the v0.1 wrapper pattern: thin Zephyr forward,
  per-class Kconfig opt-in, static handle pool.  See
  [ADR 0003](docs/adr/0003-peripheral-coverage.md).
- **Capability validation** — `alp_last_error()` thread-local +
  `<alp/soc_caps.h>` generated from `metadata/socs/**.json` reject
  configs that exceed the active SoC's documented hardware caps.
  Canonical case: 16-bit ADC on a 12-bit SoC fails at
  `alp_adc_open` with `ALP_ERR_OUT_OF_RANGE`.  See
  [ADR 0002](docs/adr/0002-error-mechanism.md).
- **E1M portability bound** — `E1M_<CLASS>_COUNT` macros in
  `<alp/e1m_pinout.h>` document the cross-SoM-portable instance
  count per peripheral class.  See
  [ADR 0004](docs/adr/0004-e1m-portability-bound.md).
- **Peripherals (v0.1 retrofit):** `alp_spi_*` lands on bare-metal
  too; v0.1 wrappers (I2C/SPI/UART/GPIO) gain `alp_last_error()`
  diagnostics.
- **Chips:** `ov5640` (MIPI CSI camera) + `bme280` (env) +
  `lis2dw12` (3-axis accel) + `ssd1331` (small colour OLED) +
  `pdm_mic` (PDM microphone) helper landed v0.1-tail.  Real impl
  for `ov5640` resolution presets + `pdm_mic` underlying I²S
  finishes in v0.2.  Plus `camera_parallel` (CPI fallback).
- **Audio:** `alp_audio_*` PDM input + I²S output, Alp-default DSP chain.
- **Signal:** real FIR/IIR helpers using CMSIS-DSP, FFT wrappers.
- **Math:** BLAS-style helpers for tensor pre/post processing.
- **Camera:** real impl over Zephyr's `video_*` API (was stub in v0.1).
- **IoT:** `alp_iot_wifi_station` + `alp_iot_mqtt_publish` on Zephyr.
  BLE arrives in v0.3.

### Chip metadata added

- `renesas:rzv2n:n44` (`metadata/socs/renesas/rzv2n/n44.json`) —
  shipped early in v0.1 alongside the V2N silicon datasheet
  ingest; covers all 8 RZ/V2N + RZ/V2NP orderable SKUs in one
  file.  Alp Lab's `R9A09G056N44GBG#AC0` default is recorded.
- `deepx:dx:m1` (`metadata/socs/deepx/dx/m1.json`) — the DEEPX
  DX-M1 companion accelerator behind PCIe on V2N-M1 SoMs.
  25 TOPS @ 1.0 GHz, FC-BGA 625-ball.
- `alif:ensemble:e4/e5/e6` upgraded from preliminary to released
  (if Alif publishes datasheets in time).

### Build matrix

| Target              | Status                                |
|---------------------|---------------------------------------|
| AEN + Zephyr        | real                                  |
| AEN + Bare-metal    | real (was stub in v0.1)               |
| V2N + Yocto         | real (HW-in-loop CI on V2N dev kit)   |
| V2N + Zephyr        | stubs                                 |

### EdgeAI reference application

`examples/aen/edgeai-vision-aen/` — end-to-end reference:
camera capture → ISP / format-convert → Ethos-U inference (a
Vela-compiled MobileNetV2 or similar) → results overlay on the
on-board OLED.  This is the original roadmap's "EdgeAI Application
Example" deliverable for AEN, materialised as a shipped example.

### Acceptance

- alp-studio's v0.5 demo (smart counter + camera classifier)
  compiles on AEN + V2N from the same project document, swapping
  SoMs only.
- The EdgeAI reference app runs on a real E1M-AEN701 dev kit with
  ≥10 fps inference.
- ABI changes vs v0.1 limited to additive (no header removals).

---

## v0.3.0 — "IoT + display polish" (~6 weeks after v0.2)

**Goal:** make the SDK suitable for connected products and richer UIs.

- **IoT:** BLE peripheral + central (`alp_ble_*`), Wi-Fi provisioning
  helpers, `alp_iot_http` (HTTP/HTTPS over MbedTLS), provisioning UI
  templates.
- **Display:** e-paper drivers (`ssd1683`, `uc8175`), small TFTs
  (`st7789`, `ili9341`), LVGL widget pack with Alp visual defaults.
- **Security:** `alp_security_*` re-export of MbedTLS + Alif/Renesas
  hardware crypto.
- **GUI:** Alp widget set on top of LVGL (cards, status bars, tile
  layouts).

### Multi-Processor Support Completion (AEN)

The original roadmap's "Multi-Processor Support Completion" lands
here.  v0.3 brings up the M55-HE core as a first-class peer of the
M55-HP application core, with:

- `<alp/mproc.h>` — public API for inter-core IPC: shared memory
  regions, mailbox channels (Zephyr `MHU` wrapping), hardware
  semaphores (Zephyr `HWSEM`).
- An OpenAMP-based RPC primitive on top so blocks can offload
  compute to the M55-HE core without hand-rolling IPC.
- A second-firmware build target (`prj-rtss-he.conf`) that produces
  the M55-HE image; `west build` orchestrates both core images.
- Pre-built reference firmware for M55-HE that hosts CMSIS-DSP
  filters reachable from M55-HP via RPC (the studio's `signal`
  library uses this).

A32 cores remain in reset on E5/E6/E7/E8 in v0.3 — Linux/Yocto
handles that handoff in v0.4.

### IoT reference application

`examples/connectivity/iot-connected-camera/` — connected-camera reference: V2N
captures → on-device classifier → MQTT/TLS publish to a broker,
local LVGL UI showing the live classification.  This is the original
roadmap's "IoT Application Example" deliverable.

### Build matrix delta

- + V2N + Zephyr: real
- + AEN + Yocto: stubs

### Acceptance

- A "connected camera" reference app builds on V2N (Yocto), pushes
  inferences over MQTT/TLS, with a local LVGL UI.

---

## v0.4.0 — "Yocto first-class" (~6 weeks after v0.3)

**Goal:** Linux variants (V2N family) become
first-class with full Yocto support and Linux-native versions of
every library.

### v0.4 prep merged on `main` (through 2026-05-11) — **mostly untested**

The structural pieces below landed ahead of the v0.4 tag during the
v0.3 cycle.  Each is gated so a workspace that doesn't need the
v0.4 deliverable falls back cleanly to the v0.3 stubs.  Each also
has a corresponding row in [`docs/test-plan.md`](docs/test-plan.md);
most rows are 🟡 partial -- failure paths covered by CI ctest, real
target verification still gated on an explicit Yocto bench run
(there is no automated HIL runner -- see `docs/ci/HW-IN-LOOP.md`).

**Peripherals + IoT (Yocto):**

- **Yocto core-4 peripherals — real on Linux.**
  `alp_i2c_*` via i2c-dev, `alp_spi_*` via spidev, `alp_uart_*` via
  termios, `alp_gpio_*` via the GPIO chardev v2 ABI -- direct
  ioctls against the kernel UAPI, no libgpiod dependency.
- **GPIO IRQ dispatcher.**  Shared pthread `poll()` loop with an
  eventfd wake; supports rising / falling / both edges.
- **MQTT via libmosquitto.**  Caller-driven `alp_mqtt_loop`;
  subscription dispatch through libmosquitto's wildcard matcher.
  Gated on `pkg_check_modules(libmosquitto)`.
- **MQTT TLS (`mqtts://`).**  `apply_tls` hook routes through
  `mosquitto_tls_set` (OpenSSL underneath).  Optional
  `alp_mqtt_tls_config_t` for CA / cert / key paths + insecure
  flag; default port 8883.  Default CA path `/etc/ssl/certs`.

**Audio (Yocto):**

- **ALSA-backed `<alp/audio.h>`.**  `src/yocto/audio_yocto.c`
  binds `alp_audio_in_*` + `alp_audio_out_*` against ALSA's
  `snd_pcm_*`.  Device naming: `peripheral_id == 0` -> ALSA
  `"default"`; `peripheral_id == N` -> `"hw:N-1,0"`.  Software
  linear volume scale on S16_LE output.  Gated on
  `pkg_check_modules(alsa)`.

**Security (Yocto):**

- **OpenSSL-backed `<alp/security.h>`.**  `src/yocto/security_yocto.c`
  implements `alp_hash_*` (SHA-256 / 384 / 512), `alp_aead_*`
  (AES-128-GCM / AES-256-GCM / ChaCha20-Poly1305), and
  `alp_random_bytes`.  Tag-mismatch on decrypt mapped to
  `ALP_ERR_IO` per the header contract.  Key material wiped on
  close via `OPENSSL_cleanse`.  Gated on
  `pkg_check_modules(libssl libcrypto)`.

**Peripherals + IPC (Zephyr):**

- **LwRB UART RX ring buffer.**  `alp_uart_rx_ringbuf_*` API:
  interrupt-driven RX path stages bytes into a caller-supplied
  ring; consumer drains via `_pop()` without polling.  Gated on
  `CONFIG_ALP_SDK_UART_RX_RINGBUF`.  First in-tree LwRB consumer;
  backed by an in-tree stub impl until upstream
  `MaJerle/lwrb` flips on via the `extras-lwrb-nanopb` group
  (interim/deferred as of v0.9, no committed release date).
- **nanopb mproc IPC framing.**  Placeholder 12-byte envelope
  (magic / sequence / length) wrapping `alp_mbox_send` payloads
  under `CONFIG_ALP_SDK_MPROC_NANOPB_FRAMING`.  Replaced by the
  nanopb-generated codec against `metadata/protos/alp_mproc.proto`
  when the `extras-lwrb-nanopb` group lands upstream nanopb
  (interim/deferred as of v0.9, no committed release date).

**Build-system + override scaffolding:**

- **Per-class `ALP_VENDOR_OVERRIDES_<CLASS>` macros** in
  `src/common/stub_backend.c` (I2C / SPI / GPIO / UART / MQTT /
  AUDIO_IN / AUDIO_OUT / SECURITY / UART_RX_RINGBUF), so each
  backend rolls out one class at a time.  Default stubs stamp
  `z_last_error = ALP_ERR_NOSUPPORT` for `alp_last_error()`
  diagnostics.
- **west.yml pins for SDK-internal libs** (`MaJerle/lwrb@v3.2.0`
  + `nanopb/nanopb@nanopb-0.4.9`) behind a default-disabled
  `extras-lwrb-nanopb` group, recorded for audit ahead of the real
  upstream swap (interim/deferred as of v0.9, no committed release
  date).

**Secure boot + OTA scaffolding:**

- **MCUboot sysbuild profile for AEN-Zephyr.**
  `zephyr/sysbuild/aen/sysbuild.conf` configures MCUboot + ECDSA-P256 +
  `swap-using-scratch`.  Dev-key generator at
  `keys/generate_dev_key.sh` (idempotent; `chmod 600`).  Full
  chain-of-trust + key lifecycle in `docs/secure-boot.md`.
  Compile-verification gates on the in-tree `alp_e1m_aen801_m55_he`
  board file (`zephyr/boards/alp/e1m_aen801_m55_he/`); full HIL
  secure-boot verification is still bench-pending (see
  `docs/test-plan.md`).
- **Mender OTA opt-in on meta-alp.**
  `meta-alp-sdk/conf/distro/include/mender.inc` configures
  Mender's `mender-full` class with A/B rootfs + storage layout +
  server/tenant placeholders.  V2N / V2N-M1 machine
  configs gain `require` opt-in hook blocks.  Mender server
  ownership: see project memory + `docs/ota.md` -- the server
  itself is a separate-repo product owned outside alp-sdk.
- **Cross-cutting `docs/ota.md`** covering trust model + Yocto
  Mender flow + the AEN-Zephyr Mender vs Hawkbit client
  decision (pending v0.4-final).

### Still ahead for v0.4

- **Yocto:** `meta-alp` recipes actually building (currently
  parse-clean shells); image templates for vision/audio/IoT
  product classes; full V2N / V2N-M1 BSP fleshout.
- **IoT:** Wi-Fi station on Yocto (NetworkManager / wpa_supplicant
  glue); HTTP/HTTPS client; time-series buffering helpers.
- **Camera:** `alp_camera_v4l2` wrapper, GStreamer pipeline helpers.
- **Signal:** ARM Compute Library as an ONNX Runtime **execution provider**,
  not standalone bindings.  Rescoped once the A55 CPU floor became ORT: an EP
  slots under the existing `alp_inference_*` dispatch with no new public API,
  where standalone bindings would mean a second inference entry point to
  build, document and keep portable alongside the one we already ship.
  Sequence it with the KleidiAI EP (#1258) so both Arm CPU paths are measured
  in one bench pass rather than landing two unmeasured perf claims.  See
  #1261.
- **Secure boot:** HIL verification of the secure-boot chain on the
  in-tree `alp_e1m_aen801_m55_he` board file (signed boot, tamper
  rollback, mid-swap power loss) + production OPTIGA Trust M
  provisioning flow.
- **Secure OTA on AEN-Zephyr:** Mender Zephyr client vs Hawkbit
  decision; image-write hook onto MCUboot secondary slot.
- **Device identity:** OPTIGA Trust M pre-provisioned ECC key pair
  surfaced via `<alp/security.h>` for TLS client certs.
- **DEEPX DX-M1 on-silicon link:** the `src/yocto/inference_deepx.cpp`
  body is now real (`dxrt::InferenceEngine`, replacing the earlier
  `dxnn_*` plan); the remaining work is the cross-link against `dx_rt`
  on the RZ/V Yocto sysroot + an on-silicon run on the DX-M1 PCIe card.

See [`docs/secure-boot.md`](docs/secure-boot.md) and
[`docs/ota.md`](docs/ota.md) for the full secure boot / OTA
chain-of-trust design.

### Build matrix

All three OS targets × both SoM families: real.

### Acceptance

- "Vision-on-the-edge" reference app: video capture → on-device
  classifier → MQTT to cloud, runs the same logic on AEN-Zephyr
  and V2N-Yocto with only OS-target switching.

---

## Backlog — cherry-pick into future tags

Future items live as a pool, not pinned to specific versions.  When we
cut the next release we tag whatever's ready at the time; the same
item can land in v0.7 or v0.9 depending on when it's done.  This is
deliberate — earlier per-version commitments turned into churn (Ubuntu
was on v0.8 for an afternoon before being deferred past v1.0), and
the team works better with a backlog + cadence than with hard slots.

The backlog is grouped into three tiers by how it relates to the v1.0
cut criteria:

- **Tier 1 — v1.0 must-have:** verification, mproc/power/ABI, OTA,
  customer onboarding.  Everything here gates the v1.0.0 tag.
- **Tier 2 — post-v1.0 expansion:** comprehensive items that boost
  each vertical (connectivity, security, ML ecosystem, industrial
  protocols, drone helpers, HMI, storage, cloud, DX, language
  bindings).  Cherry-picked into v1.x point releases as ready.
- **Tier 3 — deferred indefinitely:** items with no current customer
  pull or with non-trivial lifts; revisit when conditions change.

### Tier 1 — v1.0 must-have

**Verification (the longest pole — most other items gate on this):**

- AEN family silicon-verified via self-hosted lab HiL (AEN701 + AEN301/401 EVKs wired; 12 portable peripheral smokes + per-AEN specs flip ⏳→✅).
- V2N101 silicon-verified (12 portable + `v2n-gd32-bridge-ping` + `v2n-temp-sensor` smokes).
- V2M101 silicon-verified including DEEPX bring-up (DA9292 0.75 V rail + PCIe mux + M1_RESET release sequence).
- Concurrent multi-NPU dispatch (DRP-AI3 + DEEPX simultaneously) proven on V2M101 — the V2M's headline differentiator.
- Inference dispatcher correctness on every NPU (Ethos-U55 / DRP-AI3 / DEEPX DX-M1) — reference TFLite model output bit-equality + latency within vendor budget.
- `test-plan.md` verification ledger ≥40 rows ✅, ≤20 ⏳ remaining.

**API maturation (closes the v0.6 audit gaps):**

- `<alp/mproc.h>` shmem + hwsem implementations on the Zephyr backend (intra-core fallback shipped 2026-05-17; cross-core HWSEM block wiring tracked under HiL bring-up).
- `<alp/power.h>` surface fleshed out for industrial / always-on use cases (PM API on both Zephyr CONFIG_PM and Yocto systemd-suspend).
- Sensor library deepening — IMU calibration helpers, environment-sensor sampling helpers, GNSS NMEA parsing.
- `<alp/dsp.h>` chain verified end-to-end — FFT/FAC/biquad on AEN's M55 + GD32 bridge offload on V2N.
- **ABI snapshot frozen for v1.0 commitment** at `docs/abi/v1.0-snapshot.json` — any breaking change between snapshot and v1.0 tag must justify itself in an ADR.

**OTA end-to-end (production-pilot blocker):**

- Device-side Mender client wired on V2N101 build; `.mender` artefact produced from Yocto image.
- A/B partition layout + swap-using-scratch + post-boot health check + rollback path verified.
- Signed artefact path (ECDSA-P256 via `mender-artifact write --key-pair`).
- Fleet OTA dry run on N≥3 V2N101 boards.
- `<alp/ota_delta.h>` — delta-update encoder + applier (BSDiff / courgette) — slashes bandwidth on fleet updates (medium).
- `<alp/factory_reset.h>` — factory-reset state machine + workflow (small; cooperates with `<alp/persistence.h>`).
- Fleet rollout policies — canary + staged + regional (medium; server-side coordination with Hakan's Mender repo).

**Customer onboarding (pilot-ready means customer-touchable):**

- 4 vertical reference apps polished + verified end-to-end on real silicon: `ai-camera-viewer` (vision), `iot-fleet-ota` (connected IoT), `audio-wake-word` (industrial), `drone-autopilot` (autonomous).
- VS Code extension validated on Win/Mac/Linux against the live SDK.
- Pilot-evaluation kit under `tools/pilot-kit/` with one-command setup.
- Customer onboarding ≤30-day dry-run passes (internal engineer plays customer end-to-end).

**v1.0.0 cut criteria** (next phase after Tier 1 clears):

- After first customer pilot deployment completes + testimonial.
- v1.0 detailed section continues below.

### Tier 2 — post-v1.0 expansion

Cherry-picked into v1.x point releases as items land.  Grouped by what
they unlock; items are sized roughly small (≤2 engineer-weeks) /
medium (2-8 weeks) / large (8+ weeks).  Sizing assumes one SoM
target — porting across all three SoM families is additive.

**Connectivity & protocols** (boosts IoT + industrial verticals):

- BLE 5.3 stack hardening + `<alp/ble.h>` GATT server/client deepening (medium).
- BLE mesh (Bluetooth SIG mesh model) — popular in smart-lighting + industrial deployments (medium).
- WiFi 6/6E provisioning UX (captive-portal helper + WPS + first-boot setup) (medium).
- Matter protocol support (Smart-home staple in 2026 — Matter 1.3+ via OpenThread or WiFi commissioner) (large).
- Thread / OpenThread 802.15.4 stack on AEN (large; pairs with Matter).
- LoRaWAN backend (Semtech SX126x driver + LoRaMAC-node integration) (medium).
- Cellular IoT — NB-IoT / LTE-M via Quectel BG95/BG96 or u-blox SARA modem AT-interface helper (medium).
- MQTT-SN + CoAP secondary protocols (small each; share `<alp/iot.h>` surface).
- `<alp/web.h>` — embedded HTTP server for local device dashboards + REST APIs (small; mongoose / civetweb on Yocto, custom on Zephyr).
- `<alp/websocket.h>` — WebSocket client + server (small; pairs with web server for live telemetry).
- `<alp/grpc.h>` — gRPC client on Yocto backend (medium; libgrpc-c) — used for high-volume device→cloud streaming.
- `<alp/http_client.h>` — explicit HTTP/1.1 + HTTP/2 client surface (small; current `<alp/iot.h>` is MQTT-focused).
- WireGuard VPN client on Yocto image (small).
- IPv6 dual-stack + SLAAC + DHCPv6 hardening (small).
- Time-sync helpers — PTP (IEEE 1588), NTP, SNTP (small each).
- Cloud-agent pre-bakes — AWS IoT Device SDK, Azure IoT Hub SDK, GCP IoT Core agent (medium each).

**Security depth** (table-stakes for industrial + medical customers):

- TF-M (Trusted Firmware-M) integration for AEN M55 — secure partition for keys + attestation (large).
- PSA Crypto API full coverage across `<alp/security.h>` (medium).
- Secure element driver matrix — Microchip ATECC608A, NXP SE050, Infineon OPTIGA Trust M (small per chip; share `<alp/security.h>` surface).
- Secure provisioning workflow — factory key injection helper + per-device identity + first-boot key rotation (medium).
- TLS 1.3 + DTLS 1.3 mandatory in `<alp/iot.h>` (small — wire mbedtls 3.6+).
- Certificate enrollment — ACME (Let's Encrypt) client + EST (RFC 7030) (medium).
- Encrypted filesystem option (`fscrypt` on Yocto, custom on Zephyr LittleFS) (medium).
- Hardware-attested remote attestation (PSA initial attestation + cloud verifier reference) (medium).
- MPU enforcement + stack canaries + control-flow integrity (small; tune `CONFIG_*` defaults).
- Coverity static analysis 100% clean (currently partial; medium ongoing).
- Anti-rollback counter enforcement in the OTA path (small; extends signed-artefact).
- Encrypted OTA payload option (small; extends signed-artefact).
- `<alp/dtls.h>` — DTLS 1.3 explicit surface for CoAP-over-DTLS + secure UDP (small; wraps mbedtls).

**ML / AI ecosystem** (the SDK's headline differentiator):

- TensorFlow Lite Micro full integration + per-NPU optimizer hooks (Vela for Ethos-U, DRP-AI converter, DEEPX DX-COM compiler) (medium).
- ONNX runtime backend — cross-NPU portability so customer models trained in PyTorch run anywhere (large).  **CPU floor landed 2026-08** as the A55/Yocto `ALP_INFERENCE_BACKEND_CPU` backend (`src/yocto/inference_ort.cpp`, own `meta-alp-sdk` recipe against upstream `onnxruntime` v1.32.0) — see CHANGELOG [Unreleased]; default off in CMake (`ALP_SDK_USE_ORT_CPU`) but on by default in the V2M101/V2M102/V2M103/V2N101/V2N102/V2N103 images via `ALP_ENABLE_ORT_CPU` (#1259; V2M with the DEEPX runtime builds against dx-rt's libonnxruntime instead of the layer's); run on an E1M-V2M103, not yet from a baked image with 1.32.0.  An `.alpmodel` with an `onnx` target opens on it when the build has zcbor (#1254; not run on silicon).  Cross-NPU execution-provider dispatch remains future work.
- LiteRT (TFLite rebrand) tracking — keep current as Google ships (small ongoing).
- Model zoo — pre-quantized vision (YOLO-NAS / DETR / EfficientNet) + audio (KWS / VAD / Wake-Word) + anomaly (autoencoder family) per NPU (medium per family).
- One-command quantize-and-deploy CLI — `tan model deploy model.onnx --target aen701` does the full chain (medium).
- Per-layer inference profiling — host-side viewer for latency + memory per op (medium).
- Encrypted model weights on flash — IP-protection-grade key wrap (small; extends `<alp/storage.h>::alp_storage_configure_inline_aes`).
- Continuous model OTA (separate channel from firmware OTA — push model updates without rebuilding firmware) (medium).
- Federated learning client — on-device fine-tuning + secure aggregation (large; post-v1.0).
- Vision reference apps: YOLO-NAS object detection, DETR open-set, SAM-2 segmentation (small each on top of existing dispatcher).
- Audio reference apps: keyword spotting, voice activity detection, wake-word, on-device ASR (small each).
- Anomaly detection helpers — autoencoder + one-class SVM + isolation-forest patterns (medium).

**Industrial vertical depth** (factory floor + utilities):

- Modbus RTU + Modbus TCP — most common industrial fieldbus (medium).
- CAN FD + CANopen profile + J1939 (truck/heavy-equipment) (medium).
- EtherCAT slave stack — high-cycle-rate motor control (large; requires IP licensing decision).
- PROFINET / PROFIsafe (large; same).
- IO-Link master + device profiles (medium; common in factory automation sensors).
- OPC UA client + server (medium; standard for SCADA integration).
- BACnet client + server (medium; building automation).
- TSN (Time-Sensitive Networking) deterministic Ethernet (medium; needs NIC support).
- Functional safety prep — IEC 61508 SIL2 hooks + ASIL-B trace doc (large; certification work).

**Drone / autonomous vertical depth** (the autonomous reference):

- MAVLink integration helpers — message-pack/unpack + heartbeat + parameter protocol (small).
- PX4 / ArduPilot bridge code — co-host the FC stack on V2N M33 + payload AI on V2N A55 (medium).
- Geo-fencing + return-to-launch helpers (small).
- Optical flow + obstacle avoidance reference app — uses V2N DRP-AI for vision pipeline (medium).
- RTK GNSS module bring-up (u-blox ZED-F9P + NTRIP client) (small).
- mmWave radar processing (TI IWR / Infineon BGT) (medium).
- LiDAR / time-of-flight integration (Ouster / Velodyne UDP parsing) (medium).

**HMI / display** (table-stakes for any device with a screen):

- LVGL 9.x deeper integration — theming + complex widgets + memory tuning (medium).
- TouchGFX — popular in ST ecosystem; many customers migrating (medium).
- EmWin (Segger) — legacy installed base (small if customer asks).
- Framebuffer driver standardization across AEN + V2N + V2M DSI / MIPI (medium).
- HDMI output on V2N (V2N has HDMI; SDK should expose easily) (small).
- Touch input — capacitive + resistive controllers (small per chip).
- E-ink display support (EPD common in low-power signage) (small).
- Haptics — DRV2605 + similar (small).

**Storage & data** (everything that's not the model):

- LittleFS hardening — wear-leveling tuning + powerloss recovery testing (small; mostly verification).
- FAT/exFAT for USB mass storage + SD card removable media (small).
- Time-series sensor data store — local ring buffer with TTL + InfluxDB line-protocol sync (medium).
- S3-compatible object storage sync — for image / video / blob upload from edge to cloud (medium).

**Cloud / edge orchestration** (the Yocto-side opportunity):

- WASM workload deployment runtime — push WebAssembly workloads to A-cluster (large).
- Kubernetes edge agent (k3s) for Yocto images — popular pattern for IoT fleets at scale (medium).
- AWS Greengrass v2 runtime integration on Yocto (medium).
- Azure IoT Edge runtime integration on Yocto (medium).
- Container runtime on Yocto — Podman or containerd, for ship-app-as-container deployments (medium).
- Edge inference fleet management API — list / load / unload / version models across N devices (medium).
- OpenTelemetry traces + metrics exporter — DevOps culture is moving edge-side (medium).
- Prometheus exporter on Yocto for monitoring (small).
- Crash dump collection + field log aggregation (Loki / Elastic compatible) (medium).
- Feature-flag service for staged rollouts (small).

**Developer experience & tooling** (every minute saved here compounds):

- Doxygen 100% coverage on public headers (medium ongoing).
- Tutorial per library — covers every `<alp/*.h>` (medium).
- Video walkthroughs — 1 per vertical, screen-recorded bring-up to working demo (medium).
- Web-based device dashboard — local-only first, cloud-optional later (medium).
- VS Code IntelliSense full integration — header parsing + completion + go-to-def across all `<alp/*.h>` (small).
- Eclipse + CLion plugins (medium each; depends on customer ask).
- Docker dev container + GitHub Codespaces template (small).
- One-command device provisioning UI — `alp provision` wizard for first-time setup (medium).
- Trace viewer (perfetto / chrome://tracing format) for runtime profiling (medium).
- Memory analyzer — heap + stack high-water marks across runs (small).
- Power profiler — per-API energy budget + sleep state introspection (medium; pairs with `<alp/power.h>`).
- Sample-apps repo (separate from alp-sdk) — community-contributed projects with CI matrix (medium ongoing).

**Language bindings** (lowers adoption friction):

- C++ RAII-friendly handle wrappers — same surface, scoped destruction (small).
- Rust bindings — growing demand in embedded; `alp-rs` crate with `embedded-hal` shims (medium).
- Python bindings on Linux backend — for Yocto-side scripting + telemetry tools (small).
- Lua scripting integration — lightweight on-device scripting common in IoT (medium).

**Core utility libraries** (small high-value helpers — common across verticals; most are 1-2 engineer-weeks each):

- `<alp/log.h>` — structured logging library with tags + levels + deferred sinks (RAM ring → flash → OTA upload buffer).  Customers re-implement this constantly; ship it once.
- `<alp/cli.h>` — runtime shell over UART / RTT / USB CDC ACM (nRF-shell / Zephyr-shell style) — register commands from any module; useful for field debug.
- `<alp/state_machine.h>` — hierarchical state machine framework with history states + entry/exit hooks (UML-style).  Common pattern customers re-implement badly.
- `<alp/scheduler.h>` — cooperative task scheduler for bare-metal alongside RTOS-backed paths.
- `<alp/event.h>` — in-process publish / subscribe event bus.
- `<alp/queue.h>` + `<alp/pool.h>` — lock-free SPSC/MPSC queues + fixed-size object pool allocator (heap-free).
- `<alp/atomic.h>` + `<alp/bitops.h>` — portable atomic ops + bit-manipulation helpers (popcount, ffs, byte-swap).
- `<alp/checksum.h>` / `<alp/crc.h>` — CRC8/16/32 polynomials + Fletcher + xxhash + MD5/SHA-1/SHA-256 wrappers.
- `<alp/compression.h>` — heatshrink / miniz / LZ4 / zstd wrappers (sensor-log + OTA payload compression).
- `<alp/json.h>` + `<alp/cbor.h>` + `<alp/yaml.h>` — encoding / decoding helpers (cJSON, tinycbor, libyaml or custom).
- `<alp/base64.h>` + `<alp/hex.h>` + `<alp/uri.h>` + `<alp/uuid.h>` — common encoders / parsers / UUID v4 + v7.
- `<alp/time.h>` — epoch / monotonic / RFC 3339 helpers beyond `alp_delay_*`; pairs with NTP / SNTP / PTP from the connectivity bucket.
- `<alp/perf.h>` — performance counters API (cycles, cache misses, branch mispredict) — wraps PMU on Cortex-A55 and DWT on Cortex-M55/M33.
- `<alp/random.h>` — secure RNG abstraction (TRNG-backed where silicon has one + DRBG fallback).
- `<alp/identity.h>` — unified device identity API (MAC, serial, certificate handles); cross-references `alp_hw_info_*`.
- `<alp/firmware_meta.h>` — embedded firmware metadata (build ID, git SHA, version, build timestamp) accessible at runtime.
- `<alp/persistence.h>` — key-value persistent store on top of `<alp/storage.h>` raw access (NVS-style).
- `<alp/calibration.h>` — sensor calibration data storage + workflow.
- `<alp/regex.h>` — lightweight regex (re2 / pcre subset) for runtime config matching.
- `<alp/cmdq.h>` — command queue for AT-style modems / sensor configuration sequences.
- `<alp/recovery.h>` — fault-recovery / watchdog reset handler + bootloader handoff helpers.
- `<alp/error.h>` / `<alp/diag.h>` — diagnostic dump / crash-context capture framework.
- `<alp/metrics.h>` — counters + gauges + histograms exposed via `<alp/iot.h>` (Prometheus / OpenTelemetry alignment).
- `<alp/tracing.h>` — distributed-tracing helpers with W3C trace-context propagation.
- `<alp/healthcheck.h>` — health-check endpoint helpers for cloud-managed devices.

**Media / vision / video** (boosts vision + audio verticals beyond what `<alp/dsp.h>` covers):

- `<alp/cv.h>` — non-NN computer-vision helpers: image scaling, colour conversion (YUV / RGB / Mono), thresholding, blob detection, edge detection — OpenCV-style ops at the edge.
- `<alp/audio_dsp.h>` — acoustic-echo cancellation + noise suppression + beamforming + AGC + voice activity detection (beyond generic FFT / FIR / IIR in `<alp/dsp.h>`).
- `<alp/codec.h>` — H.264 / H.265 / VP9 / AV1 encode + decode wrappers for V2M's video codec accelerator + V2N's video pipeline + AEN's codec block.
- `<alp/video.h>` — video pipeline abstraction (capture → ISP → encode → stream) — composes camera + codec + iot streaming.
- `<alp/camera_isp.h>` — explicit ISP tuning helpers (3A controls: auto-exposure / auto-white-balance / auto-focus) beyond `<alp/camera.h>::alp_camera_configure_isp`.
- `<alp/mic_array.h>` — multi-microphone array helpers (delay-sum beamforming, MVDR, source localisation).
- `<alp/image.h>` — image file I/O (PNG / JPEG / WebP encoders + decoders) — pairs with video for snapshot upload.

**USB device & host classes** (popular ask — currently `<alp/usb.h>` covers the controller, not classes):

- `<alp/usb_device_hid.h>` — HID class (keyboard / mouse / generic) for human-interface peripherals.
- `<alp/usb_device_cdc.h>` — CDC ACM virtual serial port (extends what Zephyr ships with).
- `<alp/usb_device_msc.h>` — Mass-storage class (USB MSC) for on-device file access.
- `<alp/usb_device_dfu.h>` — Device Firmware Update class — secondary path to OTA (USB-attached recovery).
- `<alp/usb_device_audio.h>` — USB audio class (UAC1 / UAC2) — pairs with mic-array.
- `<alp/usb_device_video.h>` — UVC class — pairs with camera pipeline.
- `<alp/usb_host_hid.h>` — host-side enumerate + handle HID keyboards / mice / barcode-readers / scanners.
- `<alp/usb_host_msc.h>` — host-side mount of USB mass-storage media (USB drives, SD cards via reader).
- `<alp/usb_host_cdc.h>` — host-side CDC serial (PL2303 / FTDI / CH340 adapters).

**Robotics / autonomous-vehicle middleware** (expands the existing Drone bucket; common ask in robotics-adjacent verticals):

- `<alp/can_isotp.h>` — ISO-TP (ISO 15765-2) transport over CAN for OBD-II / UDS / J1939 multi-frame messages.
- `<alp/uds.h>` — UDS (ISO 14229) diagnostic service stack for automotive + truck + heavy equipment.
- `<alp/obd2.h>` — OBD-II PID parser for emissions + diagnostics.
- `<alp/dlt.h>` — AUTOSAR Diagnostic Log and Trace protocol.
- `<alp/lcm.h>` — LCM (Lightweight Communications and Marshalling) — popular in robotics (CMU + MIT roots).
- `<alp/dds.h>` — DDS / ROS 2 data distribution — robotics standard.
- `<alp/zenoh.h>` — Zenoh pub/sub middleware — newer alternative to MQTT / DDS for robotics + edge.

### Tier 3 — deferred indefinitely past v1.0

(No version commitment — revisit when customer pull + ecosystem state make it worthwhile.)

- Ubuntu backend (`cores.<id>.os: ubuntu`) — non-trivial lift (RZ/V2N mainline-kernel coverage is the long pole, plus apt packaging + image flow + per-distro PPA infra).
- FreeRTOS / Azure RTOS / NuttX backends — H2-2026 has zero OS expansion; later cycles only if customer asks.
- Apple HomeKit Accessory Protocol (HAP) — Matter supersedes for most consumer use cases; deferred unless a customer specifically asks.
- Zigbee 3.0 stack — Matter/Thread coverage probably enough; revisit if industrial customer asks.
- Sub-GHz proprietary radios (sigfox, mioty) — niche; only if customer asks.

---

## v1.0.0 — "production-ready"

**Goal:** ABI freeze, full doc, real customer-grade.

- ABI snapshot frozen; major bumps required for breaking changes.
- Doxygen 100 % coverage on public headers.
- Tutorials per library.
- Performance baselines per chip in metadata.
- Long-term support (LTS) cadence: 1.0 supported for 24 months.
- Vendor partnerships: agreements with Alif + Renesas for upstream
  driver merges where applicable.
- Fuzz testing on every parser surface (manifest readers, MQTT, BLE).
- Coverity / static-analysis clean.
- Ten reference applications shipped under `examples/`.

---

## Build / dependency matrix per version

| Version | Zephyr | Alif HAL | Renesas RZ | LVGL | MbedTLS | CMSIS-DSP |
|---------|--------|----------|------------|------|---------|-----------|
| v0.1    | 3.7.0  | latest   | —          | 9.x  | —       | 1.16+     |
| v0.2    | 3.7.0  | latest   | latest     | 9.x  | —       | 1.16+     |
| v0.3    | 3.8.0  | latest   | latest     | 9.x  | 3.6.x   | 1.16+     |
| v0.4    | 3.8.0  | latest   | latest     | 9.x  | 3.6.x   | 1.16+     |
| v1.0    | LTS    | LTS      | LTS        | LTS  | LTS     | LTS       |

(Note: at scaffold time the workspace was set up against Zephyr `main`
to unblock test-bed bring-up; the v0.1 release will pin to **3.7.0**
per this matrix before tagging.)

---

## Quality bar (every version)

- Public headers C99-compatible with Doxygen comments.
- Every public function: at least one Unity / ztest test.
  `scripts/check_test_coverage.py --fail-on-gaps` enforces this with a
  two-tier policy (issue #453): **portable-core** functions (every
  public header except `include/alp/chips/**`) must have zero gaps --
  a hard ratchet, checked on every PR. **Chip-helper** functions
  (`include/alp/chips/**` — the small per-IC accessors that come with
  each new chip driver) are a bounded, explicitly-tracked backlog
  (`CHIP_HELPER_GAP_BUDGET` in the script) that fails CI only if it
  grows, not merely because it's non-zero.
- CI matrix builds + tests every supported (OS × SoM) combination.
- ABI snapshot diffed vs previous release; breaking change requires
  major bump after v1.0.
- No GPL deps.  Apache-2.0 / MIT / BSD only.
- Static analysis (clang-tidy, cppcheck) clean before tag.
- Doxygen build passes with zero warnings.

## Release cadence

- v0.x.0: roughly every 6 weeks during pre-1.0 development.
- v0.x.y patches: as needed for shipping bug fixes.
- v1.0: when v0.4 has been stable for 8+ weeks with real users.
- v1.x.y patches after 1.0: monthly cadence.
- v1.x.0 minor: quarterly cadence with API additions only.

## Deprecation policy (post-1.0)

- Mark a function `__attribute__((deprecated("message")))` for at
  least 2 minor versions before removal.
- A removal requires a major version bump.
- CHANGELOG.md entry per deprecation.

## Working agreement

- Each version starts with a VERSIONS.md update that fills in the
  acceptance criteria specifically (no hand-waving).
- Open one PR per library per version (e.g. *feat(peripherals): v0.1
  Zephyr-AEN backend*).  PR description references the matrix row it
  implements.
- Tag releases `v0.1.0`, `v0.2.0`, …; never tag a `0.x.y` patch from
  `main` without first cherry-picking to a release branch.
- HW-in-loop CI must be green for the SoM the version targets before
  tagging.
- Studio integration: when a version ships, post a one-line update on
  the alp-studio side noting which "specs from SDK pending"
  placeholders now resolve.
