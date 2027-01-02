# Alp SDK Architecture

The Alp SDK is the **unification software layer** for Alp Lab edge AI
modules built on the **E1M open-standard form factor**. It provides
application developers a single C/C++ API that works across every
E1M-* SoM variant — present and future — by wrapping each vendor's
SDK on top of ARM CMSIS.

## The stack

```
┌─────────────────────────────────────────────────────────────┐
│  Application / Edge-AI App / IoT App                        │  ← user code
├─────────────────────────────────────────────────────────────┤
│  Zephyr RTOS  /  Yocto Linux  /  Bare Metal                 │  ← OS, picked per variant
├─────────────────────────────────────────────────────────────┤
│  Alp SDK                                                    │  ← THIS REPO
│    Libraries:  GUI/LVGL · Display · Camera · DSP ·          │
│                IoT · Peripherals                            │
│    Vendor wrappers:  Alif HAL · Renesas RZ · ...            │
│    Chip drivers:  lsm6dso · ssd1306 · ov5640 · bme280 · ... │
│    Chip metadata: metadata/socs/<vendor>/<family>/<part>    │
├─────────────────────────────────────────────────────────────┤
│  ARM CMSIS                                                  │
├─────────────────────────────────────────────────────────────┤
│  Vendor HAL                                                 │
├─────────────────────────────────────────────────────────────┤
│  SoM Hardware (E1M-AEN, E1M-X-V2N, ...)                     │
└─────────────────────────────────────────────────────────────┘
```

The SDK pivots on **OS** above (which backend to compile), and on
**vendor SoC** below (which HAL/CMSIS pack to call into).  Applications
talk only to `<alp/...>` headers; everything below is replaceable.

## Capability map (full diagram)

What the SDK gives you, from model to silicon. Each layer is a real
boundary: you can swap the SoM under it, or the OS slice inside it,
without rewriting the layer above.

```text
  ┌─────────────────────────────────────────────────────────────────────────────────────────────┐
  │ E1M™ — Scalable AI Smarter Edge                                                   ⚡ Alp Lab │
  └─────────────────────────────────────────────────────────────────────────────────────────────┘

  ┌───────────────┐    ┌────────────────────────────────────────────────────────────────────────┐
  │ AI Models &   │ ─► │  Train (off-device):  TensorFlow · PyTorch  →  .tflite / .onnx         │
  │ Pipeline      │    │                                                                        │
  │               │    │  Compile (host):  tan model build  →  one fat .alpmodel package        │
  │               │    │     per-backend blobs:  Vela (Ethos-U) · DRP-AI · dxcom · CPU/TFLM     │
  │               │    │                                                                        │
  │               │    │  Model families:  classification · detection (YOLO v5/v8) ·            │
  │               │    │                   segmentation · keyword-spotting · pose               │
  │               │    │                                                                        │
  │               │    │  →  the .alpmodel runs at RUNTIME via the SDK's Inference block ↓      │
  └───────────────┘    └────────────────────────────────────────────────────────────────────────┘
          │
  ┌───────────────┐    ┌────────────────────────────────────────────────────────────────────────┐
  │ Dev Tooling   │ ─► │  board.yaml → Python tan (in-process planner + executor)               │
  │               │    │  SDK reference emits: alp_project.py · alp_orchestrate                 │
  │               │    │  tan build / flash / image / size / clean                              │
  │               │    │  validate_board_yaml.py · program_eeprom.py · VS Code extension        │
  │               │    │  tan model build  →  .alpmodel   (the model-compile front-end)         │
  └───────────────┘    └────────────────────────────────────────────────────────────────────────┘
          │
  ┌───────────────┐    ┌────────────────────────────────────────────────────────────────────────┐
  │ Alp SDK       │ ─► │  Peripherals             Audio                  Camera                 │
  │ <alp/*.h>     │    │  ─ GPIO / I²C / SPI      ─ PDM in (mics)        ─ OV5640               │
  │               │    │  ─ UART / PWM / ADC      ─ I²S out + amp        ─ CAM_MUX              │
  │               │    │  ─ CAN / RTC / WDT / USB ─ TAS2563                                     │
  │               │    │                                                                        │
  │               │    │  Inference  ──  the .alpmodel runtime (where on-device AI runs)        │
  │               │    │  ─ alp_inference_open_alpmodel()  loads the fat .alpmodel              │
  │               │    │  ─ selects the blob: silicon-ref + SRAM-fit + SoM auto_order          │
  │               │    │  ─ dispatches →  Ethos-U · DRP-AI3 · DEEPX DX-M1 · CPU / TFLM          │
  │               │    │                                                                        │
  │               │    │  IoT / BLE               Security               Storage                │
  │               │    │  ─ Wi-Fi 6 · MQTT        ─ MbedTLS PSA Crypto   ─ LittleFS             │
  │               │    │  ─ BLE 5.4               ─ OPTIGA Trust M       ─ <alp/storage.h>      │
  │               │    │                                                                        │
  │               │    │  Display / GUI           HW Info                DSP / Power            │
  │               │    │  ─ SSD1306 / 1331        ─ EEPROM manifest      ─ alp_dsp_* FFT/FAC/IIR│
  │               │    │  ─ LVGL · GPU2D/Dave2D   ─ EEPROM hw_info      ─ <alp/tmu.h> · power  │
  │               │    │                                                                        │
  │               │    │  Heterogeneous IPC:  <alp/rpc.h> · <alp/system_ipc.h> · <alp/mproc.h>  │
  │               │    │     framed RPMsg/OpenAMP · auto endpoint IDs · mailbox/shmem/hwsem     │
  │               │    │  Vendor escape hatches:  <alp/ext/{alif, renesas, deepx}>              │
  │               │    │                                                                        │
  │               │    │  ── 80+ Tier-1 chip drivers + Tier-2 community repo:                   │
  │               │    │        lsm6dso, bmi323, bmp581, icm42670, ina236, tmp112,              │
  │               │    │        tcal9538, rv3028c7, 24c128, cc3501e, ssd1306,                   │
  │               │    │  ── User libraries (board.yaml libraries:):                            │
  │               │    │        ETL · fmt · nlohmann_json · doctest · LVGL · MbedTLS ·          │
  │               │    │        CMSIS-DSP · LittleFS                                            │
  └───────────────┘    └────────────────────────────────────────────────────────────────────────┘
          │
  ┌───────────────┐    ┌────────────────────────────────────────────────────────────────────────┐
  │ OS            │ ─► │  Zephyr (M-class cores) · Yocto (A-class cores) · Bare-metal           │
  │ (per-core     │    │  heterogeneous = peers on the same SoM (per-core in cores:)            │
  │  slice)       │    │                                                                        │
  └───────────────┘    └────────────────────────────────────────────────────────────────────────┘
          │
  ┌───────────────┐    ┌────────────────────────────────────────────────────────────────────────┐
  │ Vendor SDK    │ ─► │  Alif Ensemble (AEN) · Renesas RZ/V2N · DEEPX DX-M1                    │
  │               │    │  NPU runtimes dispatched into: Ethos-U/Vela · DRP-AI · DEEPX dx_rt     │
  └───────────────┘    └────────────────────────────────────────────────────────────────────────┘
          │
  ┌───────────────┐    ┌────────────────────────────────────────────────────────────────────────┐
  │ HW + HAL      │ ─► │  E1M (35×35 mm) + E1M-X (45×65 mm) SoMs  ·  NPU silicon                │
  │               │    │  E1M-EVK / E1M-X-EVK reference boards  +  vendor HALs                  │
  └───────────────┘    └────────────────────────────────────────────────────────────────────────┘
```

## Two consumer paths

Both are first-class — pick whichever fits:

- **Standalone / hand-written firmware.** Write Zephyr, Yocto, or bare-metal
  C directly against `<alp/...>` headers, using instance IDs from
  `<alp/e1m_pinout.h>` (E1M) or `<alp/e1m_x_pinout.h>` (E1M-X). The
  standalone path is not a fallback — it's what the studio path also
  compiles down to.
- **alp-studio codegen.** `alplabai/alp-studio` (not a public GitHub repo)
  reads this repo's per-SoM presets (`metadata/e1m_modules/<SKU>.yaml`), runs
  its pin allocator, and emits the same `<alp/...>` calls you'd write by
  hand.

See [ADR 0001](adr/0001-wrapper-on-top-of-zephyr.md) and
[ADR 0005](adr/0005-alp-sdk-vs-alp-studio-boundary.md).

## OS targets

The SDK explicitly supports three operating-system targets — and only
these three.

| OS         | When used                                                                  | Backend dir          |
|------------|----------------------------------------------------------------------------|----------------------|
| Bare metal | Tightest-budget M-class workloads (E1M-AEN without networking).            | `src/baremetal/`     |
| Zephyr     | Default RTOS for RTOS-class workloads.  Mainline Zephyr + Alif HAL.        | `src/zephyr/`        |
| Yocto Linux| Linux-class variants (E1M-X-V2N family).                                   | `src/yocto/`         |

Choosing the OS for a given SoM is a board/integrator decision; the
SDK build picks the matching backend from `src/` based on whether
`ZEPHYR_BASE` is defined in the consuming build, on `CONFIG_ALP_OS`
(plain-CMake), or on detection of a Yocto SDK toolchain.

## Repository layout

```
alp-sdk/
├── README.md
├── LICENSE                          # Apache-2.0
├── docs/                            # Architecture, ADRs, board-config, bring-up guides
│   ├── architecture.md              # this file
│   ├── board-config.md              # board.yaml config landing page
│   ├── heterogeneous-builds.md      # per-core fan-out walkthrough
│   ├── os-support-matrix.md         # OS × variant × library status
│   ├── porting-new-som.md           # adding HAL/HW for a new E1M variant
│   └── adr/                         # numbered architectural decisions
├── include/alp/                     # PUBLIC HEADERS — the consumer surface
│   ├── peripheral.h                 # alp_i2c_t, alp_spi_t, alp_gpio_t, alp_uart_t
│   ├── display.h
│   ├── camera.h
│   ├── gui.h                        # LVGL re-export with Alp defaults
│   ├── dsp.h                        # composable DSP pipeline (FFT / FAC / filters)
│   ├── rpc.h                        # framed RPMsg surface; opens with <alp/system_ipc.h>
│   ├── inference.h                  # TFLM / Ethos-U / DRP-AI / DEEPX dispatcher
│   ├── iot.h
│   ├── soc_caps.h                   # GENERATED: per-SoC ALP_SOC_*_COUNT macros
│   ├── e1m_pinout.h                 # E1M-family portable pad constants
│   ├── e1m_x_pinout.h               # E1M-X-family portable pad constants
│   ├── chips/                       # one <alp/chips/<part>.h> per chip driver
│   ├── blocks/                      # <alp/blocks/<name>.h> for SDK-level block helpers
│   ├── ext/<vendor>/                # vendor escape-hatch headers (alif/renesas/deepx)
│   │                                 # for capabilities the portable <alp/*> API can't express
│   └── boards/                      # GENERATED: per-board route headers
├── src/
│   ├── <class>_dispatch.c           # per-peripheral-class dispatcher (i2c_dispatch.c, …)
│   ├── backend.c                    # backend selector (alp_backend_select, registry walk)
│   ├── backends/<class>/<impl>.c    # registered backends (zephyr_drv.c, sw_fallback.c, vendor HAL)
│   ├── common/                      # OS-agnostic helpers (bit ops, ring buffers, status->str)
│   ├── zephyr/                      # Zephyr-backed implementation
│   ├── baremetal/                   # bare-metal implementation
│   └── yocto/                       # Linux/userspace implementation
├── chips/                           # CHIP DRIVER IMPLEMENTATIONS — one dir per IC
│   ├── lsm6dso/                     # symbols are lsm6dso_* (no alp_ prefix on chip drivers)
│   ├── ssd1306/
│   ├── gd32g553/                    # GD32 supervisor / bridge driver (V2N)
│   ├── cc3501e/                     # TI CC3501E Wi-Fi bridge (Alif Ensemble SoMs)
│   └── ...                          # ~80 driver dirs; see chips/README.md for the index
├── blocks/                          # SDK-LEVEL BLOCK HELPERS — multi-peripheral abstractions
│   ├── button_led/                  # symbols are alp_button_led_* (SDK abstraction, not an IC binding)
│   ├── pdm_mic/
│   └── README.md                    # block-vs-chip rationale (`alp_` prefix vs chip-natural name)
├── vendors/
│   ├── alif/                        # Alif HAL bindings (Ensemble)
│   ├── renesas-rzv2n/               # Renesas FSP bindings (RZ/V2N)
│   └── deepx-dxm1/                  # DEEPX DX-M1 NPU runtime bindings
├── metadata/                        # ALL HW + LIBRARY METADATA — single source of truth
│   ├── schemas/                     # JSON Schemas (board, board-preset, soc-spec-v1, …)
│   ├── socs/<vendor>/<family>/<part>.json   # silicon datasheets (peripheral counts, caps)
│   ├── e1m_modules/<SKU>.yaml       # SoM presets (`on_module:`, `topology:`, `pad_routes:`)
│   ├── boards/<name>.yaml          # shared board definitions (`populated:`, `e1m_routes:`)
│   ├── library-profiles/<name>/     # per-library HW-accelerator binding tables
│   ├── templates/board.yaml         # customer-facing board.yaml template
│   └── protos/                      # protobuf schemas (mproc framing, …)
├── firmware/                        # IN-TREE FIRMWARE IMAGES
│   └── alp-stock-shim/              # minimal Zephyr M-core image (no peripheral/IRQ/IPC claims)
├── cmake/                           # find_package + Zephyr module helpers
│   └── alp-sdk-config.cmake.in
├── scripts/                         # REFERENCE CODEGEN + ORCHESTRATION
│   ├── alp_orchestrate/             # reference board.yaml → per-core planner
│   ├── alp_project.py               # reference per-slice config/overlay emit
│   ├── gen_soc_caps.py              # SoC JSONs → include/alp/soc_caps.h
│   ├── gen_board_header.py        # board YAML → include/alp/boards/<board>_routes.h
│   ├── validate_board_yaml.py       # board.yaml schema check
│   ├── validate_metadata.py         # SoC / SoM / board preset schema check
│   └── west_commands/               # `west alp-migrate`, `west alp-lock`, `west alp-quality`, `west alp-emit`
├── west.yml                         # Zephyr-side manifest
├── zephyr/
│   ├── module.yml                   # makes the repo importable as a Zephyr module
│   └── Kconfig                      # ALP_SDK_* options exposed to Zephyr apps
├── examples/<peripheral>-<demo>/    # hand-written firmware reference apps (~50% comment density)
├── tests/                           # Unity / ztest smoke tests, QEMU + real silicon
├── meta-alp-sdk/                    # Yocto BSP layer (V2N / V2N-M1 SKUs)
└── .github/workflows/               # GitHub Actions workflows
```

The public surface is **only** `include/alp/`.  Anything under `src/`,
`vendors/`, or `cmake/` is implementation; consumers must not include
those headers directly.

### chips/ vs blocks/

The `chips/` and `blocks/` trees look adjacent but mean different
things — both lower-level enough to be confusing on first contact:

| Aspect             | `chips/<part>/`                            | `blocks/<name>/`                                |
|--------------------|--------------------------------------------|--------------------------------------------------|
| Bound to           | One datasheet (LSM6DSO, SSD1306, …)        | A *pattern* over peripherals (button+LED, PDM)   |
| Symbol prefix      | The chip's natural name (`lsm6dso_init()`) | `alp_<block>_*` -- it's an SDK abstraction       |
| Public header path | `<alp/chips/<part>.h>`                     | `<alp/blocks/<name>.h>`                          |
| Kconfig symbol     | `CONFIG_ALP_SDK_CHIP_<NAME>`               | `CONFIG_ALP_SDK_BLOCK_<NAME>`                    |
| Swap-friendly      | No — replacing the IC means a new driver   | Yes — any compliant peripheral plugs in          |

The `alp_` prefix is **reserved** for the SDK's portable abstractions
(`<alp/peripheral.h>`, `<alp/dsp.h>`, `<alp/blocks/...>`); chip
drivers stay on their datasheet-native symbol names so a developer
who reads the chip's reference manual recognises the API.  Full
rationale: `blocks/README.md` at the repo root and the memory
note `[[chip-driver-naming]]`.

## Build orchestration

The build flow runs entirely from a single `board.yaml` file in
the consumer's application directory; everything below the
`<alp/...>` line is derived from there + the metadata tree.  Three
distinct mechanisms cooperate.

Top-level blocks the schema accepts (full reference:
[`docs/board-config-schema.md`](board-config-schema.md)):

| Block | Scope |
|---|---|
| `name` / `description` / `hw_rev` | Board identity (inline mode) |
| `preset` | SDK-internal shortcut to a shared definition under `metadata/boards/<preset>.yaml` (used by the EVK demos) |
| `som` | SoM SKU + module hw_rev |
| `cores.<id>` | Per-core runtime + app + peripherals + libraries + inference + iot + memory + power |
| `populated` | Chips populated on the board (chip-driver / block-helper slugs) |
| `e1m_routes` | E1M-pad → board macro routing, 8 sections (gpio / buses / pwm / adc / dac / i2s / can / qenc) |
| `pins` | E1M pads the project actively uses; rich `{e1m, macro, doc}` form validated against `e1m_routes` |
| `chips` | Project-level chip drivers beyond what the board ships |
| `ipc` | Cross-core IPC carve-outs (rpmsg / raw_shmem / mailbox_only) |
| `diagnostics` | log level + per-module overrides + `last_error` |
| `boot` | MCUboot config → sysbuild.conf overlay |
| `ota` | Mender / MCUmgr config → Yocto local.conf / sysbuild integration |
| `storage` | Flash partitions (DTS overlay emit lands in v0.6) |
| `security.psa` | PSA Crypto + TF-M (sysbuild child image lands in v0.6) |
| `features` | Typed emitted feature blocks such as `hw_info.eeprom`; unsupported keys are rejected |

### Per-core slice fan-out

`board.yaml` carries a top-level `cores:` block keyed by the
canonical core IDs of the active SoM's SoC (`a55_cluster`,
`m33_sm`, `m55_hp`, `m55_he`, …).  Each entry declares the runtime,
app source, peripherals, libraries, inference, iot, plus the new
`memory:` and `power:` sub-blocks for stack/heap sizing and
sleep-mode wake sources. Python Tan's relocated planner is the normal user
path. The SDK's `scripts/alp_orchestrate/` reference implementation loads the
same file, resolves each entry against the SoM preset's `topology:` defaults,
and emits
one **slice** per non-`off` core:

```
board.yaml (`cores:`)
        │
        ▼
   load_board_yaml()              # validate, resolve presets, infer OS per core
        │
        ▼
   {core_id: Slice}               # one Slice per non-off core
        │
        ▼
   Tan planner / SDK reference    # plan JSON: per-slice command + generated files
        │
        ▼
   tan build                      # writes alp.conf / local.conf per slice under
                                   # build/<core>-<os>/, then runs each slice's build
```

The SDK's own reference emitter no longer materialises a `cmake-args.txt` for a
baremetal slice: nothing consumed it (#1278). The shipping `tan` executor still
writes one — `python/tan/planner/buildplan.py` returns it per baremetal slice, so
`tan build --materialise` produces `build/<core>-baremetal/cmake-args.txt` — and
dropping it there is tracked as tan-cli#492. Until that lands, a baremetal build
directory carries the file even though no build step reads it.

A **baremetal slice is a two-step build**, and the plan now says so. Its
`command` (`cmake -S <app> -B . …`) only CONFIGURES; the `cmake --build .` that
turns that configure into object files and an executable is a separate entry in
the slice's `postCommands`, which an executor MUST run in order once `command`
exits 0. Running `command` alone reports a green build over a tree holding
`CMakeCache.txt` and no binary at all (alplabai/tan-cli#550). The slice's
`-DALP_*` settings ride that configure directly: the `-DNAME=VALUE` entries
(`-DALP_SOM_SKU`, `-DALP_SOM_FAMILY`, `-DALP_SOC`, `-DALP_CORE_ID`, `-DALP_TOOLCHAIN`, the
NPU dispatch enables) as cmake cache arguments, and the bare `#if defined(…)`
guards
(`ALP_BOARD_<SLUG>`, `ALP_SOM_<SKU>`) as real compiler definitions through a
generated `build/<core>-baremetal/alp-baremetal.cmake` the configure pulls in
with `-DCMAKE_PROJECT_INCLUDE=` (alplabai/tan-cli#551). Unlike the retired
`cmake-args.txt`, that file IS read by the build command — a slice that stops
writing it stops compiling with its guards, loudly.

The slice's `artifacts` block reports one path: `outputDir`, the directory
`-DCMAKE_RUNTIME_OUTPUT_DIRECTORY=$<1:…>` pins the app's `add_executable()`
targets to. The `$<1:…>` wrap is load-bearing — CMake appends a per-config
subdirectory to a plain value on every multi-config generator (Visual Studio,
Xcode, Ninja Multi-Config), and suppresses that append when a generator
expression is used, so without it the plan would say `<buildDir>/output` while
the binary sat in `output/Debug/`. The executable's *name* is the app's own
`CMakeLists.txt` to pick and is never guessed here.

`outputDir` is a deterministic place to look, **not a build-succeeded oracle**.
`CMAKE_RUNTIME_OUTPUT_DIRECTORY` governs `add_executable` targets only, so a
firmware app written as `add_library(fwcore STATIC …)` plus a custom
link/objcopy target builds cleanly and never creates the directory at all — an
empty or absent `output/` does not mean the slice produced nothing, and a
consumer must not read it as a failure. `artifacts.compileCommands` stays
**null** on baremetal even though the configure passes
`-DCMAKE_EXPORT_COMPILE_COMMANDS=ON`: CMake implements that variable "only by
Makefile Generators and Ninja Generators. It is ignored on other generators",
and this planner does not choose the generator — under Visual Studio, the
default on Windows, the file is never written. A slice whose `command` was
blocked reports an all-null `artifacts` block and no `configArtefacts`: nothing
will ever configure its build dir.

OS inference defaults are silicon-class driven: Cortex-M cores
default to Zephyr, Cortex-A cores default to Yocto Linux.  The
customer writes an explicit `os:` only when overriding the default
(`os: off` to skip a peer core, `os: baremetal` on a Cortex-M that
normally takes Zephyr).  Yocto-on-A55 + Zephyr-on-M33 on a single
V2N SoM is one planner invocation, not two. Full
walkthrough: [`docs/heterogeneous-builds.md`](heterogeneous-builds.md).

### Sparse capabilities flow

Silicon-determined capabilities (`ethos_u55_count`, `drp_ai`,
`neon`, `cau`, …) live as the **defaults** in
`metadata/socs/<vendor>/<family>/<part>.json` under a top-level
`capabilities:` block.  Per-SoM YAMLs declare only the **deltas** —
e.g. an E1M-V2N101 sets `tmu_cordic: true` / `tmu_fft: true` /
`tmu_fac: true` to advertise the GD32G553 bridge's hardware math
units, even though the RZ/V2N silicon itself has no on-die CORDIC/FFT
block.

The loader merges them via `resolve_capabilities()` in
`scripts/alp_project.py`: SoC JSON `capabilities:` is the base layer,
SoM YAML `capabilities:` overlays on top, and SoM-side keys win on
collision (so an add-on chip / bridge can override a silicon
default).  No SoM YAML repeats facts already in the SoC JSON — per
the memory note `[[silicon-determined-fields-not-customer-facing]]`,
every silicon-fixed value has exactly one home.

The reverse direction — a SKU that populates **less** than its
silicon offers — is a *restriction*, declared as
`silicon_capabilities.unpopulated: [...]` in the SoM preset.  A SKU
can only remove capabilities its SoC JSON declares truthy (enforced
by `scripts/validate_metadata.py`), never add through this field;
`resolve_capabilities()` forces each listed key to `false`/`0` after
the merge, and `scripts/gen_soc_caps.py` drops the matching
`ALP_CAP_*` flags in `<alp/soc_caps.h>` behind an `ALP_SOM_<SKU>`
gate.  SKUs without the field (all current SKUs) inherit the full
silicon capability set, so family-level behaviour is unchanged.

### on_module: auto-enable

A SoM's preset YAML carries an `on_module:` block that names the
chips physically present on the module (PMIC, RTC, secure element,
Wi-Fi/BLE radio, supervisor MCU, Ethernet PHY, …).  The customer's
`board.yaml` does **not** repeat these — swapping `som.sku:` from
`E1M-V2N101` to `E1M-AEN801` automatically swaps the on-module chip
set with zero edits.

`scripts/alp_orchestrate/` `_slugs_from_on_module` walks the
`on_module:` block (scalar fields, plus the `i2c_devices:` and
`ospi_memories:` sub-blocks) and the `helper_firmware:` list, then
emits `CONFIG_ALP_SDK_CHIP_<NAME>=y` per chip slug (or
`CONFIG_ALP_SDK_BLOCK_<NAME>=y` for slugs that map to a `blocks/`
helper rather than a `chips/` driver — the `button_led` and
`pdm_mic` exceptions).  The orchestrator also pulls in each chip
driver's required Zephyr subsystems (`CONFIG_I2C=y`, `CONFIG_SPI=y`,
…) via the `_CHIP_SUBSYSTEMS` table in
`scripts/alp_project_emit/__init__.py` (`scripts/alp_project.py`
re-exports the name, but the table itself lives in the emit package).
A chip whose Kconfig `depends on` line is an OR (e.g. `gd32g553`'s
`depends on (SPI || I2C)`) turns **both** sides of the `||` on rather
than picking one — always sufficient for the OR, and it can't silently
drop whichever transport a future board relies on
(`scripts/check_chip_subsystems_parity.py` pins this table against
`zephyr/kconfigs/chips.kconfig`, issue #1487).

Devices marked `assembled: optional` in `i2c_devices:` (DNI on some
builds) are **not** auto-enabled; the customer opts them in via
`board.populated:` instead.

### Generators inventory

The metadata-as-source-of-truth principle (memory note
`[[simplification-unification-principle]]`) means most C headers,
Kconfig fragments, and DTS overlays are generated, not hand-edited.
The active generators are:

| Script                                  | Reads                                                | Writes                                                                         |
|-----------------------------------------|------------------------------------------------------|--------------------------------------------------------------------------------|
| `scripts/alp_orchestrate/`            | `board.yaml` + SoM preset + SoC JSON + board preset| Reference/parity producer for `system-manifest`, IPC/reservation/sysbuild artefacts, per-slice configuration, and `--emit build-plan`. Normal `tan build` uses Tan's relocated in-process equivalent; `--plan-from` can still exercise the published plan seam (ADRs 0014 and 0020). |
| `scripts/alp_project.py`                | same inputs as orchestrator                          | Per-slice emits: `--emit zephyr-conf`, `--emit yocto-conf`, `--emit cmake-args`, `--emit dts-overlay`, `--emit hw-info-h`, `--emit west-libraries`; also `--emit composed-route-table` (JSON SoM × board route-table demonstrator), `--emit carrier-netlist` (Studio-facing carrier nets + BOM handoff, not PCB layout), and `--emit zephyr-board` (per-core Zephyr board tree -- see below) |
| `scripts/gen_soc_caps.py`               | `metadata/socs/**/*.json`                            | `include/alp/soc_caps.h` (per-SoC `ALP_SOC_*_COUNT` + `ALP_SOC_*_MAX_*` macros) |
| `scripts/gen_soc_peripheral_instances.py` | vendored Zephyr SoC devicetree (`dts/arm/renesas/rz/rzv/r9a09g056.dtsi` today) | `metadata/socs/renesas/rzv2n/n44.json`'s `peripheral_instances` block (per-instance `reg`/`interrupts`, issue #1154) |
| `scripts/gen_board_header.py`         | `metadata/boards/<name>.yaml`                       | `include/alp/boards/alp_<board>_routes.h` (board macro mapping)            |
| `scripts/validate_board_yaml.py`        | `board.yaml`                                         | (validator only -- non-zero exit on schema/xref/consistency error)             |
| `scripts/validate_metadata.py`          | `metadata/**/*.{json,yaml}`                          | (validator only)                                                               |

All generated artefacts are byte-stable across rebuilds (deterministic
key ordering, no timestamps, no run IDs) so CI can diff them against
the checked-in copies under `include/alp/` and reject any drift.

Zephyr board files for Alp modules are generated by `scripts/alp_project.py
--input <board.yaml> --core <core_id> --emit zephyr-board --output <dir>`
(`scripts/gen_zephyr_board.py`, issue #523).  The Alif Ensemble (`aen`)
family is fully generated -- `board.yml`, `Kconfig.alp_<board>`, the
twister board `.yaml`, `_defconfig`, pinctrl `.dtsi`, `Kconfig.defconfig`,
and the board `.dts` all derive from the SoM preset + SoC JSON
(`tests/scripts/test_gen_zephyr_board.py` pins them byte-identical to the
committed tree).  The Renesas RZ/V2N family (`v2n` / `v2n-m1`) generates
the family-agnostic files (`board.yml`, `Kconfig.alp_<board>`, the
twister `.yaml`) PLUS the pinctrl `.dtsi`, `_defconfig`, and the board
`.dts` (issue #655), sourced from
`metadata/e1m_modules/v2n/supervisor-links.yaml` -- a hand-authored,
family-scoped source for the on-module GD32G553 supervisor's Renesas-side
pin assignments (SCI7 SPI, RIIC8/BRD_I2C, the disabled SCI0 console),
deliberately kept out of `metadata/pinmux/*.yaml` (itself generated
DO-NOT-EDIT output, so it cannot also be a hand-authored generation
source) -- plus, gated on the SoM preset's `topology.m33_sm.openamp_ipc`
flag, the OpenAMP/MHU-B reserved-memory block and CAN-FD-unavailable
analysis that only E1M-V2N101's committed board tree carries today.
This family has no `Kconfig.defconfig` at all.  `board.cmake`
(flasher/debugger runner args) stays hand-authored for every family --
its prose is a documentation choice (which sibling board's file carries
the full bring-up runbook), not a hardware fact derivable from metadata.

**Not in the inventory above -- a standalone dev tool, not a build-time
generator.** `scripts/gen_rzv2n_cm33_svd.py` (issue #1029 step 2) projects a
CMSIS-SVD 1.3 register-view file for the RZ/V2N CM33 out of the vendored
`hal_renesas` west module's FSP headers (`iodefines/` register structs
cross-checked field-for-field against `iobitmasks/` `_Pos`/`_Msk` constants
-- Renesas ships no SVD for this part at all -- except for 15 fields, of
~9200 against the real corpus, where the two vendor headers disagree with
each other (plus 7 further `iobitmasks/`-side macros with no `iodefine`
counterpart at all); those are named individually in the script and still
emit, either at a position corroborated by other evidence or carrying an
explicit "not cross-validated" note, never silently). It differs from every
generator above in three ways, all deliberate: **its output is never
committed** (there is no `docs/svd/*.svd` in this tree and there will not
be); **it is not wired into any CI gate** (`pr-generated-files` or
otherwise); and it **requires a west workspace with `hal_renesas` checked
out** to run at all (`--fsp-include-dir` to point at one explicitly, or
automatic discovery via the west topdir). The reasoning: every developer who
wants this SVD is mid-CM33-debug and therefore already has exactly such a
workspace -- the one that built the firmware they are debugging. Committing
the generated file would serve nobody and would force a second, CI-visible
`hal_renesas` pin that drifts from the real one (which already resolves
transitively through Zephyr's own `west.yml`) -- a contract-drift trap the
"generators inventory" pattern above exists to avoid, not invite. Run it
locally: `python3 scripts/gen_rzv2n_cm33_svd.py --output <path>`.

## Library design

### Peripheral primitives

All peripheral surfaces below are landed as of v0.6.  Per-row HW
verification status (silicon-validated vs paper-correct) is tracked
in [`docs/test-plan.md`](test-plan.md), not duplicated here.

| Class            | Header              | Backed by Zephyr                              |
|------------------|---------------------|-----------------------------------------------|
| I2C              | `alp/peripheral.h`  | `i2c_*`                                       |
| SPI              | `alp/peripheral.h`  | `spi_*`                                       |
| GPIO             | `alp/peripheral.h`  | `gpio_*`                                      |
| UART             | `alp/peripheral.h`  | `uart_*`                                      |
| PWM              | `alp/pwm.h`         | `pwm_*`                                       |
| ADC              | `alp/adc.h`         | `adc_*` + `adc_dt_spec`                       |
| DAC              | `alp/dac.h`         | `dac_*` (GD32 IO-MCU bridge on V2N)           |
| I3C              | `alp/i3c.h`         | `i3c_*` (`i3c_dw.c` on Alif Ensemble E8)      |
| Counter / Timer  | `alp/counter.h`     | `counter_*`                                   |
| Quadrature decoder | `alp/counter.h`   | `sensor_*` (SENSOR_CHAN_ROTATION)             |
| I2S / SAI        | `alp/i2s.h`         | `i2s_*` + memory slab                         |
| CAN / CAN-FD     | `alp/can.h`         | `can_*` (FD via `CAN_MODE_FD`)                |
| RTC              | `alp/rtc.h`         | `rtc_*`                                       |
| Watchdog         | `alp/wdt.h`         | `wdt_*` + `wdt_install_timeout`               |
| USB              | `alp/usb.h`         | `usbd_*` device stack, `usbh_*` host stack    |
| Power            | `alp/power.h`       | `pm_*` (Zephyr power management subsystem)    |

See [ADR 0003](adr/0003-peripheral-coverage.md) for why this list and
not others.

### Higher libraries

| Library          | Header(s)            | Backed by                                                      | Status |
|------------------|----------------------|----------------------------------------------------------------|--------|
| Display          | `alp/display.h`      | Zephyr `display_*` driver class, including Zephyr MIPI DBI Type C SPI panels (`zephyr,mipi-dbi-spi` + ST7789V / ILI9341-class panel drivers). | Zephyr wrapper code-complete and native_sim-tested; DBI Type C path has build-only coverage, silicon bring-up pending |
| Camera           | `alp/camera.h`       | Zephyr `video_*` API.  V2N MIPI CSI-2 wrapper in v0.2.          | v0.2 video stack (CPI / CSI-2 / D-PHY / ARX3A0) ported to Zephyr v4.4 + binds on E8; ISP-Pico ext + portable ISP config vendor-gated. Four board-agnostic Raspberry-Pi-style CSI-2 camera-module sensor drivers (OV5647, OV9281, IMX296, IMX335) + matching Zephyr shields ship alongside — OV5647 and OV9281 bench-verified on an E1M-AEN803 on the E1M-EVK (OV9281 2026-09-21, OV5647 2026-09-22, issue #2248), both due for a re-bench after issue #2287 Stage B's shared CPI driver change; IMX296 Stage A + Stage B bench-verified (issue #2287); IMX335 raw-capture bench-verified (issue #2327, runs 316-330) — see [camera-shields.md](camera-shields.md) |
| GUI/LVGL         | `alp/gui.h`          | Upstream LVGL with an Alp `lv_conf.h`.                         | Header re-export only — no custom widgets |
| DSP              | `alp/dsp.h`          | Composable chain primitives — FIR/IIR/FFT/WINDOW via `alp_dsp_chain_t`; CMSIS-DSP SW fallback when `ALP_HAS_CMSIS_DSP` is set; GD32 FAC/CORDIC HW path on V2N via the bridge.  CMSIS-DSP low-level math (`arm_math.h`) consumed directly from app code — the SDK does not re-export it. | v0.5 surface (Wave-2 DSP); see ADR 0007. |
| IoT              | `alp/iot.h`          | Wi-Fi station via the AEN CC3501E backend or Zephyr `net_*` on native-radio targets; MQTT via Zephyr `mqtt_client` or Linux net + libmosquitto. | v0.1 surface; AEN Wi-Fi station dispatches through the CC3501E bridge; Yocto MQTT cleartext + TLS (`mqtts://` via `mosquitto_tls_set`) code complete via libmosquitto (v0.4 prep, `pkg_check_modules`-gated), **broker roundtrip untested** -- see [test-plan.md](test-plan.md) |
| Audio            | `alp/audio.h`        | Zephyr `audio_dmic` + `i2s_*` chains; ALSA `snd_pcm_*` on Yocto.| v0.1 surface; Zephyr backend v0.2; Yocto ALSA backend code complete v0.4-prep (`pkg_check_modules(alsa)`-gated), real capture/playback gates on a Yocto bench run (`docs/ci/HW-IN-LOOP.md`) |
| BLE              | `alp/ble.h`          | AEN CC3501E backend or Zephyr `bt` host stack (peripheral + central + GATT). | v0.1 surface; impl v0.3 |
| Security         | `alp/security.h`     | MbedTLS PSA Crypto API (Zephyr) + OpenSSL `EVP_*` (Yocto).      | v0.1 surface; Yocto OpenSSL backend (SHA-256/384/512, AES-128/256-GCM, ChaCha20-Poly1305, `alp_random_bytes`) code complete v0.4-prep with KATs green at `tests/yocto/security_openssl.c`; Zephyr MbedTLS impl v0.3 |
| Multi-proc IPC   | `alp/mproc.h`        | Zephyr `mbox_*` (MHU on Alif), `hwsem_*`, shared-memory regions, plus framed RPC over RPMsg / OpenAMP (`rpc.h`, opened with the generated `system_ipc.h`); placeholder framing helper at `src/common/proto/alp_mproc_frame.{h,c}` (replaced by nanopb-generated codec once `extras-lwrb-nanopb` lands -- interim/deferred as of v0.9, no committed version). | v0.1 surface; framing scaffolding shipping (interim); full impl v0.3+ |
| Inference        | `alp/inference.h` / `backend.h` | Registry-backed dispatcher + the backend-registration seam, fronted by the **`.alpmodel`** runtime loader: `alp_inference_open_alpmodel()` → a pure selection engine (silicon-ref availability + SRAM-fit `requires` check + SoM `auto_order` tiebreak, `ALP_ERR_NO_FIT`/`NO_BACKEND` otherwise) → the existing `alp_inference_open`.  Host side: `scripts/alp_model/` (`tan model build`) compiles the fat multi-backend package (CBOR manifest + per-backend blobs).  Registered backends (M-class registry): `tflm` (CPU), `ethos_u_aen` (Arm Ethos-U), `sw_fallback`; DRP-AI3, DEEPX DX-M1, and the ONNX Runtime CPU floor are A55/Linux-side only (`src/yocto/inference_{drpai,deepx,ort}.cpp`, #58/#59).  ORT is default-off in CMake (`ALP_SDK_USE_ORT_CPU`) but on by default in the V2M101/V2M102/V2M103/V2N101/V2N102/V2N103 images via `ALP_ENABLE_ORT_CPU` (#1259; V2M with the DEEPX runtime builds against dx-rt's libonnxruntime instead of the layer's), is chosen by `resolve_auto()` only for an ONNX model (the choice follows `cfg->format`, so an NPU model never falls back to it), and — unlike the other two — is reachable only via a hand-built `alp_inference_config_t` today: no `.alpmodel` → ORT route exists on Yocto.  Selector picks the highest-priority match for the SoM's silicon ref. | v0.5 registry + `.alpmodel` loader/selection (Stages 1a–1c); real per-NPU compiles + runtime = Stage 2, gate on licensed tools + HiL |
| Storage          | `alp/storage.h`      | Block + filesystem (LittleFS) on Zephyr; standard FS on Yocto.  | v0.5 surface |
| 2D graphics      | `alp/gpu2d.h`        | Portable blit/fill shim (Alif Dave2D / GPU2D); SW fallback.     | v0.5 surface; see [ADR 0008](adr/0008-gpu2d-portable-shim.md) |

### AI / inference pipeline (off-device → on-device)

Training stays off-device, in TensorFlow / PyTorch, producing a
`.tflite` / `.onnx` source model.  `tan model build` (host-side,
`scripts/alp_model/`) compiles that source model for **every** NPU
backend the target SoM declares and packs the results into one fat,
multi-backend **`.alpmodel`** package (CBOR manifest + per-backend
blobs).  The per-backend compiler differs by silicon: Arm **Vela**
for Ethos-U (AEN), the **DRP-AI translator** for Renesas
RZ/V2N, **dxcom** for DEEPX DX-M1, plus a portable CPU/TFLM blob as
the universal fallback.  At runtime, `alp_inference_open_alpmodel()`
loads the package and its selection engine picks the matching blob
(silicon-ref + SRAM-fit + SoM `inference.auto_order` tiebreak); see the
*Inference* row above for the dispatcher detail.

### Peripherals: how a block resolves to a backend

Each block in `alplabai/alp-studio` declares the SDK API it needs in
its manifest (`interfaces.provides`).  The studio's deterministic pin
allocator reads the per-SoM pad routes from this repo (the
`pad_routes:` block under `metadata/e1m_modules/<SKU>.yaml`), picks
peripheral instances per block, and emits codegen that calls into
`<alp/peripheral.h>`.  Block-side driver C files include Alp SDK
headers and consume `alp_i2c_t`, `alp_gpio_t`, etc.

The SDK's job is to take the resolved instance identifier (the
`bus_id`/`pin_id` field) and bind to the right backend.  Binding is
**runtime-resolved through a registry**, not a build-time directory
swap.  Each peripheral class has a dispatcher in `src/<class>_dispatch.c`
(e.g. `src/i2c_dispatch.c`).  Backends live under
`src/backends/<class>/` — named by role (`zephyr_drv.c`,
`sw_fallback.c`) or vendor, not `vendors/<som>/<class>.c`.  Each
backend self-registers via `ALP_BACKEND_REGISTER(...)` (in
`<alp/backend.h>`), which drops a descriptor (vendor, class,
`silicon_ref`, priority, ops vtable) into a per-class linker section.

```
alp_i2c_open(cfg)
        │
        ▼
   src/i2c_dispatch.c                 # class dispatcher
        │  alp_backend_select("i2c", silicon_ref)   (src/backend.c)
        ▼
   src/backends/i2c/<impl>.c          # best-match registered backend
        │  (zephyr_drv.c / sw_fallback.c / vendor HAL)
        ▼
   vendor HAL / Zephyr driver  →  silicon
```

`alp_backend_select()` (in `src/backend.c`) walks the class's
registry section and picks the best match for the active
`silicon_ref` by priority, then exact-vs-wildcard, then vendor
strcmp (link-order-independent; see the tiebreaker comment in
`src/backend.c`).  `src/common/` holds the OS-agnostic glue
(status-code translation, parameter validation, opaque-handle
allocation), so each backend stays small.

## Versioning

- **Semver.** v0.1.0 ships the public-header surface above and the
  Zephyr-on-AEN peripheral implementation needed for the three v0
  alp-studio blocks (button+LED, SSD1306 OLED, LSM6DSO IMU).
- Minor bumps add libraries; major bumps reserve breaking ABI changes.
- The Zephyr-module path and the plain-CMake `add_subdirectory()` path
  both honour the same SoVersion.

## Quality bar

- Public headers are C99-compatible with Doxygen comments.
- Every public function has at least one Unity / ztest test under `tests/`.
- CI builds three matrices: AEN-Zephyr (code complete; HIL pending),
  AEN-baremetal (stub OK at v0.1), V2N-Yocto (peripheral stubs
  through v0.3; v0.4 prep on `main` covers core-4 peripherals +
  MQTT cleartext+TLS + ALSA audio + OpenSSL security + Mender
  opt-in -- failure-path ctest green, real-hardware verification
  tracked in [test-plan.md](test-plan.md)).
- Full local verification: [`scripts/test-all.sh`](../scripts/test-all.sh)
  (wraps ctest + twister + clang-format + metadata-validate + Doxygen).
  Coverage map: [`docs/testing.md`](testing.md).
- No GPL dependencies.  Apache-2.0 / MIT / BSD only.

## Why this wrapper exists (despite Zephyr already abstracting vendors)

A common question on first contact with the SDK: "Zephyr already
hides Alif HAL vs. Renesas FSP below its driver
classes — why add another wrapper on top?"

The answer is that **vendor-driver diversity within Zephyr is not the
problem the SDK solves**.  The SDK's layer earns its keep on five
fronts that Zephyr does *not* cover:

1. **OS portability, not just vendor portability.**  The SDK pivots
   across **three OS targets** (Zephyr / Yocto / baremetal).  An app
   that targets `<alp/peripheral.h>` (`alp_i2c_open` et al.)
   recompiles unchanged on AEN-Zephyr and V2N-Yocto.  An app written
   against `i2c_*` does not — Yocto doesn't have `i2c_*`, it has
   `/dev/i2c-N`.  This is the central justification for the wrapper.
2. **Studio codegen target.**  alp-studio's pin allocator emits C
   that calls a fixed API regardless of which OS the SoM uses.
   Without the Alp wrapper, studio codegen would fork per-OS.
3. **Opaque studio-resolved IDs.**  Zephyr's API takes a
   `const struct device *` (a DT label literal).  The studio
   resolves `bus_id` / `pin_id` / `channel_id` from the e1m-spec
   chain and hands the SDK an integer.  That integer makes apps
   portable across SoMs at the **C-source level** — without the
   wrapper apps would need DT-label substitution at build time.
4. **ABI stability for v1.0.**  Zephyr's APIs can change across LTS
   lines.  The ABI snapshot at `docs/abi/v0.1-snapshot.json` is the
   boundary that lets us absorb Zephyr churn without breaking apps.
   v1.0 commits to that surface for 24 months.
5. **Co-location of chip drivers + higher libraries.**  LSM6DSO,
   SSD1306, BME280, plus `<alp/audio.h>` / `<alp/camera.h>` /
   `<alp/ble.h>` etc. — these don't belong in Zephyr proper.  They
   belong above it.  The SDK is that layer.

**Design constraint that follows.**  The wrapper *should stay thin*
over Zephyr's API.  Reimplementing what Zephyr already does (DMA
schedulers, custom driver classes) adds bug surface without
portability gain.  The Alp value is *studio-friendly + OS-portable +
ABI-stable*, not *vendor-diversity over Zephyr*.

## E1M / E1M-X as the portability bound

Per the `alplabai/e1m-spec` standard, every SoM in a form factor **SHALL
route a fixed minimum set of peripheral instances** with their primary
functions pinned to specific pads.  The E1M and E1M-X form factors use
separate C namespaces so apps do not accidentally claim cross-form-factor
portability:

- 2 × I²C, 2 × SPI, 2 × UART, 2 × I²S, 2 × PDM, 1 × I³C
- 1 × CAN-FD, 1 × Ethernet, 1 × MIPI CSI, 1 × MIPI DSI
- 8 × PWM (`PWM0..PWM7`), 4 × quadrature decoder (`ENC0..ENC3`)
- 8 × single-ended ADC (`ADC0..ADC7`), 2 × DAC

These minimums are the **portability contract**: an app that uses
`ALP_E1M_<CLASS><N>` with `N < ALP_E1M_<CLASS>_COUNT` is portable
within the 35 x 35 mm E1M family; an app that uses
`ALP_E1M_X_<CLASS><N>` with `N < ALP_E1M_X_<CLASS>_COUNT` is portable
within the 45 x 65 mm E1M-X family.  Higher indices are vendor-specific
extensions — the wrapper accepts them up to the SoC's documented count,
but apps that use them lose the "swap the SoM, no software changes"
property.

The constants live in [`<alp/e1m_pinout.h>`](../include/alp/e1m_pinout.h)
and [`<alp/e1m_x_pinout.h>`](../include/alp/e1m_x_pinout.h).  alp-studio's
pin allocator enforces the selected form-factor bound for portable blocks;
the SDK's runtime layer enforces only the SoC-specific bound (so vendor-
extension blocks work too).  Three
tiers of validation:

```
              tightest                                          loosest
              ────────                                          ───────
  E1M reservation  <  Studio block declaration  <  SoC count  <  driver array
       (8 PWMs)       (block uses PWM0..PWM3)    (12 timers)    (8 entries)
```

Studio codegen catches block-vs-E1M-vs-SoC mismatches up front; the
SDK's `*_open` catches everything that slipped through (config out of
range against the SoC, DT alias unset, etc.) via the
`alp_last_error()` machinery.

## Capability validation

Every E1M or E1M-X SoM ships with a different peripheral inventory
— Alif Ensemble E3 has a 24-bit ADC plus three 12-bit ADCs, an Alif
E7 has the same, and other SoCs differ.  Apps that
declare a 16-bit ADC config must fail predictably when run on a SoC
that can't satisfy it.

The SDK's three-layer error mechanism:

1. **Studio codegen (best place).**  alp-studio reads the active
   SoM's metadata from this repo
   (`metadata/e1m_modules/<SKU>.yaml` for the SoM preset, which
   pins the active SoC via `silicon:` + `silicon_variant:`, plus
   `metadata/socs/<vendor>/<family>/<part>.json` for the chip
   datasheet) and rejects block configurations that exceed the
   SoC's documented caps **at codegen time** — the cheapest layer
   to enforce.
2. **SDK runtime open() (defensive).**  Each `alp_*_open` validates
   its config against the active SoC's compile-time capability
   table (`include/alp/soc_caps.h`, generated from the metadata
   files by `scripts/gen_soc_caps.py`).  A 16-bit ADC request on a
   12-bit SoC returns NULL with `alp_last_error()` =
   `ALP_ERR_OUT_OF_RANGE`, before any I/O.
3. **SDK runtime call() (last-line).**  Zephyr's `-ENOTSUP` is
   mapped to `ALP_ERR_NOSUPPORT` via the wrapper's errno table, so
   capabilities only knowable at use time still surface cleanly.

The compile-time capability table is selected by Kconfig — the
studio-generated build sets `CONFIG_ALP_SOC_ALIF_ENSEMBLE_E7=y` (or
the analogue for the active SoM) and the matching `ALP_SOC_*_COUNT`
/ `ALP_SOC_*_MAX_*` macros activate.  When no SoC is selected the
macros default to `UINT16_MAX` so capability checks pass through —
i.e. validation is opt-in via Kconfig, never a build-breaking
addition.

Apps that bypass the studio (hand-written firmware) can read
`alp_last_error()` after a failed `alp_*_open` to learn whether the
failure was a config-out-of-range, a pool-exhaustion, a NULL device,
or an underlying driver error.  The diagnostic is thread-local so
concurrent open() calls don't clobber each other.

## Consumers of this SDK

The SDK is the bottom of a small dependency stack.  Three repositories
link against it directly; everything else reaches it transitively
through them.

```
+-----------------------------------------------------------+
|  End-user application                                     |
|  Hand-written firmware OR an alp-studio export            |
+-----------------------------------------------------------+
                |                       |
                v                       v
+-----------------------------+  +-------------------------+
|  alplabai/alp-studio        |  |  Hand-written user code |
|  (block library + visual    |  |  (Zephyr application,   |
|  programmer + codegen)      |  |  Yocto application)     |
+-----------------------------+  +-------------------------+
                |                       |
                |   #include <alp/...>  |
                v                       v
+-----------------------------------------------------------+
|  alplabai/alp-sdk    THIS REPO                            |
+-----------------------------------------------------------+
                |
                v
+-----------------------------------------------------------+
|  Vendor HALs / Zephyr / Yocto                             |
+-----------------------------------------------------------+
```

### alp-studio integration contract

**alp-studio is one of two first-class consumers of this SDK; the
other is hand-written firmware (see
[`docs/firmware-quickstart.md`](firmware-quickstart.md)).**  Both
call the same `<alp/...>` headers.

`alplabai/alp-studio` is the AI-driven visual programmer that sits
on top of alp-sdk.  It reads block manifests + this repo's metadata
and generates Zephyr-app source code that calls into the SDK.  The
integration contract is:

- The studio's pin allocator produces opaque `bus_id` / `pin_id`
  integers per the chain in [`e1m-pinout.md`](e1m-pinout.md).
- The codegen emits calls into `<alp/peripheral.h>`,
  `<alp/chips/...>.h`, and (for camera / IoT / GUI blocks) the
  per-library `<alp/...>` headers.
- The studio reads `metadata/e1m_modules/<SKU>.yaml` (SoM preset,
  including the `pad_routes:` block added in slice 2) and
  `metadata/socs/<vendor>/<family>/<part>.json` (chip datasheet) to
  resolve a project's active SoM + SoC and tailor codegen to the
  inventory the silicon exposes.  alp-sdk's metadata is alp-studio's
  input, not its output.
- The studio does **not** read `src/`, `chips/<part>/`, or
  `blocks/<name>/`.  Those are implementation; the studio only sees
  the public headers and the metadata directory.

When a v0.x release ships, the studio's `library/` directory pins to
the matching SDK tag in `west.yml`.

### Zephyr-application consumption

A hand-written Zephyr application uses the SDK as a Zephyr module:

```yaml
# west.yml
manifest:
  projects:
    - name: alp-sdk
      url: https://github.com/alplabai/alp-sdk
      revision: main           # pin to a release tag (see GitHub Releases)
      path: modules/alp-sdk
```

```kconfig
# prj.conf
CONFIG_ALP_SDK=y
CONFIG_ALP_SDK_CHIP_LSM6DSO=y
```

```c
// src/main.c
#include <alp/peripheral.h>
#include <alp/chips/lsm6dso.h>
```

### Plain CMake consumption (bare-metal, Yocto, host tests)

For a non-west consumer, `add_subdirectory()` the SDK directly:

```cmake
add_subdirectory(third_party/alp-sdk)
target_link_libraries(my_app PRIVATE alp::sdk)
```

`ALP_OS` picks the backend (`zephyr`, `baremetal`, or `yocto`): the top-level
`CMakeLists.txt` defaults it to `zephyr` when `ZEPHYR_BASE` is defined in the
including build, else `baremetal`.  Set it explicitly for a Yocto consumer
(`-DALP_OS=yocto`).

### Yocto consumption (v0.4+)

The Yocto path is symmetric: `meta-alp-sdk` ships a recipe that builds
the SDK's `src/yocto/` backend as a shared library, exposes the
public headers under `/usr/include/alp/`, and wires `pkg-config`
data so application recipes can `inherit pkgconfig` and depend on
`alp-sdk`.

## Repository boundary (alp-sdk vs alp-studio)

The visual programmer (`alplabai/alp-studio`) and this SDK are
**separate repositories on purpose**.  The single rule that
decides where any new artefact lands is the *dual-use acid test*:

> Would a hand-written-firmware author ever directly use this?
> If no → alp-studio.  If yes (or "both audiences want it") →
> alp-sdk.

With the 2026-05-18 standalone reaffirmation (alp-sdk works
without alp-studio; alp-studio is a consumer on top), more
artefacts now meet the "yes" criterion than earlier drafts
assumed — per-SoM pad maps especially.  Anything the studio's
pin allocator + codegen ingests is data a hand-written-firmware
author can also read, so its home is here.

| Belongs in alp-sdk                       | Belongs in alp-studio                   |
|------------------------------------------|-----------------------------------------|
| `<alp/...>` public headers               | Block manifests (`library/blocks/*`)    |
| Chip metadata (`metadata/socs/*.json`)   | Pin allocator                           |
| SoM presets + pad routes                 | Codegen templates                       |
| (`metadata/e1m_modules/*.yaml`)          | Studio-only Kconfig helpers             |
| Generated capability tables              | Block-level examples (studio-exported)  |
| ABI snapshot tooling                     | ADRs about studio architecture          |
| Per-peripheral examples (hand-written)   | `scripts/gen_block_manifest.py`,        |
| ADRs about API design                    | `scripts/studio_codegen_*` (studio-only)|
| `scripts/abi_snapshot.py`,               |                                         |
| `scripts/gen_soc_caps.py` (dual-use)     |                                         |

The shared infrastructure (chip metadata, ABI tooling) lives in
alp-sdk because that is where it is *generated from*; alp-studio
*consumes* it.  See [ADR 0005](adr/0005-alp-sdk-vs-alp-studio-boundary.md)
for the full rationale and edge-case guidance.

## Sources of truth (do not duplicate)

- HW pinout — [`alplabai/e1m-spec`](https://github.com/alplabai/e1m-spec)
  (v1.0).  See [`docs/e1m-pinout.md`](e1m-pinout.md) for how the
  spec, the per-SoM pad-routing YAMLs, and the SDK's opaque `bus_id` /
  `pin_id` integers all relate.
- **Per-SoM E1M pad → silicon-pin routing** —
  [`metadata/e1m_modules/<SKU>.yaml`](../metadata/e1m_modules/) in
  this repo (the `pad_routes:` block, introduced in slice 2 of the
  metadata unification work).  Earlier drafts of this doc placed the routes
  in `alp-studio/library/_soms/<id>/manifest.json`; that direction
  was reversed on 2026-05-18 to keep all generator inputs in one
  repo.  alp-studio's pin allocator now reads these YAMLs directly.
- AI accelerator runtimes (Ethos-U `vela`, Renesas DRP-AI translator) —
  separate vendor repos.
- Zephyr board files for Alp E1M modules — in-tree, under
  [`zephyr/boards/alp/`](../zephyr/boards/alp/); `zephyr/module.yml`'s
  `board_root: zephyr` exposes them to Zephyr's board scanner.  An
  earlier draft of this doc planned a separate `alp-zephyr-modules`
  repo; that plan was dropped so board files stay next to the
  metadata that generates them.

## Non-goals

- **Not a HAL.** Vendor HALs are wrapped, not replaced.
- **Not a board-file collection... except the Alp E1M ones.** Zephyr
  board files for Alp E1M modules live in-tree at `zephyr/boards/alp/`
  (see above) — they're generated from this repo's own
  `metadata/e1m_modules/*.yaml` + SoC JSON, so there is no separate
  board-file repo.
- **Not the studio.** Chat, allocator, the model-training pipeline, and
  fab routing stay in alp-studio.  (The SDK *does* own the on-device
  `.alpmodel` compile/package/load pipeline — `tan model build` +
  `alp_inference_open_alpmodel()` — which the studio builds on.)
- **Not LVGL itself.** Upstream LVGL is included; we ship a config and
  integration only.
