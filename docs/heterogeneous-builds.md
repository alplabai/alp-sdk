# Heterogeneous builds — Zephyr + Yocto on the same SoM

This guide walks through writing your first **dual-app project** for
E1M-V2N101: Yocto Linux on the four Cortex-A55 cores plus Zephyr on
the Cortex-M33 system-manager, the two halves talking over RPMsg.
You'll declare both halves in a single `board.yaml`, let `tan build`
fan out into per-core slices with Tan's relocated in-process planner,
and end up with a flashable bundle that covers Linux + Zephyr + the
on-module GD32 helper MCU.

The same pattern generalises to **E1M-AEN801** (A32 + M55-HP + M55-HE)
and any future heterogeneous SoM.

> If you're targeting a single-OS SoM (e.g. AEN E3/E4 with M55 cores
> only), follow [`docs/firmware-quickstart.md`](firmware-quickstart.md)
> instead.  The orchestrator handles single-slice fan-outs too, but
> you don't need the cross-core machinery this guide focuses on.

Which SoM families are heterogeneous in the first place:

| SoM family | A-class cores | M-class cores | Heterogeneous? |
|---|---|---|---|
| E1M-AEN E3/E4 | — | M55-HP, M55-HE (both Zephyr) | No — RTOS-only silicon |
| E1M-AEN E5..E8 | A32 cluster (Yocto) | M55-HP, M55-HE (Zephyr) | Yes |
| E1M-X V2N / V2N-M1 | A55 cluster (Yocto) | M33-SM (Zephyr) | Yes |

A bare `som: { sku: <MPN> }` produces a working dual-image build for every
heterogeneous SoM — the per-core OS defaults come from the SoM preset's
`topology:` block; override per-core via the project's `cores:` block.

## 1. What this guide covers

By the end you'll have:

- A V2N project that boots Yocto Linux on the A55 cluster.
- A Zephyr image running on the M33-SM that the kernel brings up via
  remoteproc on first boot.
- A two-way RPMsg channel between the two halves, accessed through
  `<alp/rpc.h>`.
- A `system-manifest.yaml` that feeds `tan image`, `tan flash`, and
  OTA.

Out of scope: writing Yocto recipes from scratch (Yocto docs);
writing Zephyr drivers from scratch (Zephyr docs); the wire-level
RPMsg protocol details (OpenAMP docs).

## 2. Prerequisites

1. West workspace bootstrapped — `tan bootstrap --sdk-root "$PWD"` from
   the SDK root (or `bash scripts/bootstrap.sh` / `scripts/bootstrap.ps1`
   on a host without `tan`; both read the same
   `metadata/bootstrap.json`).  See
   [`docs/getting-started.md`](getting-started.md) §1–3.
2. Zephyr SDK 1.0.1 for the Zephyr slice's real-silicon target.  `tan
   bootstrap` installs it; after `scripts/bootstrap.sh`, install it by hand
   and export `ZEPHYR_SDK_INSTALL_DIR`.  Not required for
   `native_sim/native/64` smoke builds — those use host gcc with
   `ZEPHYR_TOOLCHAIN_VARIANT=host`.
3. Yocto build host set up (50+ GB free, Poky host packages).  See
   [`docs/getting-started.md`](getting-started.md) "Yocto host
   requirements" — the orchestrator delegates to bitbake; it does not
   ship a Yocto bootstrap.
4. Plan for ~30 GB of `build/<core>-yocto/tmp/` on the first cold
   build.  Subsequent builds reuse `sstate-cache` and stay small.

## 3. Project layout

A multi-image project keeps each per-core image in its own
sub-directory.  **The canonical layout names each app folder after its
core ID** (`m33_sm/`, `a55_cluster/`) — that keeps the project
self-describing and lets an IDE map cores ↔ folders by convention.
What actually binds a core to its folder is the single source, the
`cores.<id>.app:` path in `board.yaml`; the folder name is convention,
not magic, so you *may* alias one when a name reads better (this
example uses `linux/` for the a55_cluster's Yocto side).

```
examples/multicore/rpmsg-v2n/
├── board.yaml                       (declares a55_cluster + m33_sm)
├── README.md
├── linux/                           (a55_cluster's app — aliased via app: ./linux)
│   ├── CMakeLists.txt
│   └── src/main.c                   (consumer using <alp/rpc.h>)
└── m33_sm/                          (m33_sm's app — folder == core ID, the canonical convention)
    ├── CMakeLists.txt
    ├── prj.conf
    └── src/main.c                   (producer using <alp/rpc.h>)
```

The `cores.<id>.app:` path is the binding; `m33_sm/` matches its core
ID (canonical), while `linux/` is an explicit alias set by
`app: ./linux`.  Omitting `app:` entirely is also valid — the core
then builds the SoM's stock default app (`alp-image-edge` on a Linux
core, `alp-stock-shim` on a Zephyr core).  Both defaults are
buildable: `alp-image-edge` for Linux-class cores, and the minimal
SDK-owned `firmware/alp-stock-shim/` idle image for Zephyr peer
cores.  Override `cores.<id>.app` with a real app when that peer core
should run project firmware instead of the stock idle image.

Single-OS examples don't change shape: they keep their flat `src/`
layout and declare a single core in `board.yaml`.  The sub-directory
split is opt-in per project.

## 4. The `cores:` block, walked through

Here's a complete V2N `board.yaml`:

```yaml
som:
  sku: E1M-V2N101
  hw_rev: r1

preset: e1m-x-evk

libraries:
  - name: mbedtls
    cores: [a55_cluster]
  - name: nlohmann-json
    cores: [a55_cluster]
  - name: cmsis-dsp
    cores: [m33_sm]

cores:
  a55_cluster:
    app: ./linux         # os: omitted -- A-cores default to yocto per SoM topology
    image: alp-image-edge
    peripherals: [ethernet, usb, emmc]
    iot:         { wifi: true, mqtt: true }
  m33_sm:
    app: ./m33_sm        # os: omitted -- M-cores default to zephyr per SoM topology
    peripherals: [adc, pwm, i2c, gpio]
    inference:   { default_arena_kib: 64 }

ipc:
  - kind: rpmsg
    endpoints: [a55_cluster, m33_sm]
    carve_out_kb: 512
    name: alp_default_rpmsg

diagnostics:
  log_level: info
```

**`os`** — runtime for this core.  **Optional** — every core has a
natural runtime baked into the SoM preset's `topology:` block
(Cortex-M → Zephyr, Cortex-A → Yocto Linux).  Write `os:` only to
**override** the topology default:

| Value      | When to write it                                                              |
|------------|-------------------------------------------------------------------------------|
| `off`      | Intentionally skip a core (e.g. AEN's A32 cluster, M55-HE peer).              |
| `baremetal`| Rare — hand-written firmware on a core that would normally run Zephyr.        |
| `zephyr` / `yocto` | Almost never needed — these match the topology defaults.              |

`off` is a first-class state.  If your firmware doesn't need the
M33-SM, write `os: off` and the orchestrator skips it — no implicit
"did we forget a core?" failure mode.

**`app`** — relative path (from the project root) to the source tree
for this slice.  Zephyr needs `prj.conf` + `CMakeLists.txt`.  Yocto
takes a CMake project (built as a recipe) or omits this entirely when
`image:` overrides the stock recipe.  Baremetal takes a CMake project.

**`image`** — Yocto-only.  Names the bitbake image recipe; defaults
to `alp-image-edge` from `meta-alp-sdk`.  Override for a custom rootfs.

**`peripherals`** — per-core peripheral classes.  On Yocto controls
which kernel drivers ship; on Zephyr gates `CONFIG_ALP_SDK_PERIPH_*`
symbols.  Pay code-size only for what you use.

**`libraries`** — per-core libraries to link in.  Names resolve via
`metadata/libraries/`.

**`iot`** — per-core IoT capabilities (Wi-Fi, BLE, MQTT, HTTPS).
Typically only on the A-cluster on V2N — the M33-SM doesn't carry
networking here.

**`inference`** — per-core inference tuning.  Carries only
`default_arena_kib:` (per-model memory budget).  It sizes no buffer:
the arena is the one the app passes to `alp_inference_open()`, or, for
the TFLM CPU backend with none passed, a built-in one of
`CONFIG_ALP_SDK_INFERENCE_TFLM_DEFAULT_ARENA_SIZE` bytes (128 KiB; set
it to `0` in an app that always passes its own).  The dispatcher
set (which NPUs compile in) is silicon-determined by the SoM
preset's `capabilities:` block — the SDK compiles in **every**
NPU the SoM has, plus the TFLM CPU fallback.  Apps pick which one
to run per-handle at runtime via `alp_inference_open(.backend=…)`,
which is what makes concurrent multi-NPU dispatch possible on
V2M101 (DRP-AI3 + DEEPX DX-M1 running independent models at the
same time).  See `docs/tutorials/16-inference-mobilenet.md` for
the full pattern.

### Migrating from v1

- Top-level `os:` is **removed**.  Replace with one `cores:` entry
  per programmable core.
- Top-level `peripherals:` / `libraries:` / `inference:` / `iot:`
  move **per-core** under `cores.<id>`.
- `board.populated:` + `chips:` and `diagnostics:` are
  **unchanged** — they describe physical assembly + project-wide
  diagnostics respectively.

## 5. The `ipc:` block

Each entry declares one cross-core channel.

```yaml
ipc:
  - kind: rpmsg
    endpoints: [a55_cluster, m33_sm]
    carve_out_kb: 512
    name: alp_default_rpmsg
```

- **`kind`** — `rpmsg` (the framed RPC surface `<alp/rpc.h>` speaks,
  point-to-point, exactly two endpoints), `raw_shmem` (the low-level
  `<alp/mproc.h>` shmem+mailbox primitives, no framing), or
  `mailbox_only` (doorbell + signal, no shared memory at all). All
  three are real `board.schema.json` `ipc_entry.kind` values.
- **`endpoints`** — the cores sharing this channel.  Both must have
  `os: != off`.
- **`carve_out_kb`** — shared-memory region size in kibibytes.  The
  orchestrator allocates it from the auto-derived region table
  (from `metadata/socs/.../<part>.json variants[].sram_banks_kb` +
  `mram_mb`) or from the explicit `memory_map:` override block if
  the SoM preset defines one for non-stock partitioning.  The
  allocator's default is non-cacheable on every SoM (`cacheable:`
  unset or `false`) — `cacheable: true` is an explicit per-entry
  opt-in, not a SoM-level default; see the cache-coherency note in
  §10 for what it does and does not buy you today.
- **`address`** — *optional* escape hatch pinning the carve-out to an
  explicit physical base.  Must be 4 KiB page-aligned, must lie wholly
  inside a region every `endpoints:` core can reach, and must not
  overlap another carve-out — the planner refuses the entry with a
  `status: blocked` reason naming the reachable windows otherwise.
  Pins are placed before the automatic allocator runs, so the allocator
  steps around them regardless of alphabetical order.
- **`name`** — stable identifier.  Becomes the resource-table label
  on OpenAMP, the Linux DT `reserved-memory` node label, and the
  `#define` prefix in the generated header.  Stick to
  `[a-z][a-z0-9_]+`.

**Not every `accessible_from:` core reaches a whole region.**  A region
may declare `access_windows:` — a per-core addressable sub-window — and
the allocator confines that core's carve-outs to it.  The RZ/V2N
Cortex-M33 is the live case: per Renesas FSP `bsp_slave_address.h` its
DDR window is CM33-secure `0x80000000` / CM33-non-secure `0x90000000` →
A55 `0x40000000`, **256 MiB**, while `ddr_main` spans 4 GiB from
`0x48000000`.  Without the window a top-down allocation handed the M33
`0x147f80000`, a 33-bit address that truncates to `0x47f80000` — below
the DDR base — the moment it is cast to a pointer on the M33.

**The A55 view of the CM33 OpenAMP window must be reserved no-map.**
The CM33 board trees place `openamp_shm` at CM33-non-secure
`0x9f700000`, size `0x900000` (9 MiB); the A55 sees the same physical
memory at `0x4f700000` (`CM33-NS - 0x50000000`). Without a matching
Linux `reserved-memory` entry that range is ordinary System RAM, so a
CM33 image with IPC enabled writes its resource table and vrings into
pages Linux has already handed out. `e1m-v2n-som.dtsi` reserves it
no-map (#2374, tracked for downstream docs at #2415).

The same file declares the seven `generic-uio` nodes the `alp_rpc` UIO
backend opens, named for their sysfs `name` (`4f700000.rsctbl`,
`4f701000.mhu-shm`, `4f800000.vring-ctl0`, `4f850000.vring-ctl1`,
`4f900000.vring-shm0`, `4fc00000.vring-shm1` and `10480000.mhu-uio`).
Only `mhu-uio` carries an interrupt (`GIC_SPI 404` by default, `385` with
`ALP_V2N_DOORBELL_SPI`, see `docs/rzv2n-m33-secure-boot.md`). `uio.cfg` enables
`CONFIG_UIO` and `CONFIG_UIO_PDRV_GENIRQ`, and patch 0012 makes
`generic-uio` the default `uio_pdrv_genirq` match, so
`uio_pdrv_genirq.of_id=generic-uio` no longer has to be in the bootargs.
Bench-verified on E1M-V2M103 silicon (2026-09-30): all seven devices bind
(`uio0` rsctbl `0x4f700000`/`0x1000` through `uio6` mhu-uio
`0x10480000`/`0x1000`), `/proc/interrupts` shows `GICv3 436 Level mhu-uio`,
and `0x4f700000-0x4fffffff` is listed `reserved` in `/proc/iomem`.

The same window also holds the CM33 RAM console: 16 KiB (`0x4000`) at
CM33-NS `0x9f710000` (A55 view `0x4f710000`), clear of the rsctbl page
(`0x9f700000..0x9f700fff`, liveness beacon at `0x9f700ff0..0x9f700fff`),
the mhu-shm page (`0x9f701000..0x9f701fff`) and the vrings (from
`0x9f800000`). The V2N101 and V2M101 CM33 board trees chose it as
`zephyr,ram-console` with `CONFIG_RAM_CONSOLE=y`, because the CM33 has no
UART console. Its offset and size are the SoC
`openamp_carveout.ram_console` (`metadata/socs/renesas/rzv2n/n44.json`); the
board `.dts` node, `CONFIG_RAM_CONSOLE_BUFFER_SIZE` and the backend's
`ALP_AMP_RAM_CONSOLE_*` are generated from it. Read it back from Linux after a CM33 boot:
map `/dev/mem` and copy the buffer out in 32-bit words (a plain `dd`
`read()` on this `no-map` window fails with `Bad address`):

```sh
python3 -c "import mmap,os;m=mmap.mmap(os.open('/dev/mem',os.O_RDONLY|os.O_SYNC),0x4000,mmap.MAP_SHARED,mmap.PROT_READ,offset=0x4f710000);print(b''.join(m[i:i+4] for i in range(0,0x4000,4)).rstrip(b'\xff\x00').decode(errors='replace'))"
```

The board defconfigs set `CONFIG_LOG_PRINTK=n` so printk reaches the
buffer even when an app enables `CONFIG_LOG`.  Bench-verified on an
E1M-V2M103: the Zephyr and Alp SDK boot banners read back. An app's own
status lines must use `printk` (e.g. `examples/multicore/microros-ros2-v2n`);
`LOG_INF` and friends have no backend on this console and are lost.

For each `ipc:` entry, `tan build`
emits a header both halves `#include`:

For a channel named `alp_default_rpmsg`, the stem is its
upper-cased name, so the generated `#define`s are
`ALP_IPC_<STEM>_NAME` / `_ADDR` / `_SIZE` / `_SRC_EPT` /
`_DST_EPT` / `_MBOX_CH`:

```c
/* build/generated/alp/system_ipc.h — auto-generated, do not edit */
#define ALP_IPC_<STEM>_NAME       "alp_default_rpmsg"
#define ALP_IPC_<STEM>_ADDR       0x00010000u
#define ALP_IPC_<STEM>_SIZE       0x00080000u
#define ALP_IPC_<STEM>_SRC_EPT    0x000004e6u
#define ALP_IPC_<STEM>_DST_EPT    0x000004e7u
#define ALP_IPC_<STEM>_MBOX_CH    0u
```

The macro stem is the channel `name:` upper-cased (so
`alp_default_rpmsg` → `ALP_IPC_ALP_DEFAULT_RPMSG_*`).  Both
`linux/src/main.c` and
`m33_sm/src/main.c` `#include <alp/system_ipc.h>` and use the same
constants.  Endpoint IDs are derived from `name` deterministically via
FNV-1a — re-running the build produces byte-identical headers.  Drift
between the Linux DT and the Zephyr overlay becomes impossible.

**Blocked carve-outs.**  When a SoM preset still carries TBD
`mailbox.controller` or TBD `memory_map.base` / `size` (the common
case while the SoM is being HW-mapped), the planner emits the
manifest entry as `status: blocked` + `reason: ...` instead of
aborting.  The generated `<alp/system_ipc.h>` carries an `#error`
directive for the blocked channel so the slice build trips at compile
time — but `--emit system-manifest` succeeds, which keeps the CI
manifest-shape gate green while the preset metadata is in flight.
Fill in the missing values in `metadata/e1m_modules/<sku>.yaml` to
unblock.

## 6. Building

```bash
tan build --project examples/multicore/rpmsg-v2n
```

`tan build` plans and executes in Python Tan (ADR 0020). alp-sdk keeps the
original planner as the reference/parity producer:

1. Tan's relocated planner loads + validates
   `board.yaml` against the board.yaml schema.
2. The planner resolves the SoM preset → topology defaults →
   effective per-core mapping.
3. For each core with `os: != off`, `tan` materialises the planner's
   per-core config to disk (`build/m33_sm-zephyr/alp.conf`,
   `build/a55_cluster-yocto/conf/local.conf`); zephyr and baremetal slices
   also carry `alp.overlay`, `cmake-args.txt`, `alp_hw_info_build.h` and
   `alp-west-libs.yml` (see "Other rendered plan artefacts" in
   [`board-config-emit.md`](board-config-emit.md)).
4. `tan` writes the planner's shared generated artefacts
   (`generated/alp/system_ipc.h`, `generated/dts-reservations.dtsi`,
   `generated/dts-partitions.dtsi`, plus `generated/storage_mount_table.c`
   when `storage:` declares a mountable partition, and `alp_sysbuild.conf`
   when `boot:` is set; TF-M has no shared file, its lines ride the `/ns`
   core's `alp.conf`).
5. `tan` materialises the helper-MCU artefacts (GD32, CC3501E) the
   plan registers.
6. `tan` dispatches slice builds in parallel (`west` / `bitbake` /
   `cmake` per slice).
7. `tan` writes `build/system-manifest.yaml`, joining everything together.

Output layout:

```
build/
├── a55_cluster-yocto/
│   ├── conf/local.conf
│   └── tmp/deploy/images/e1m-v2n101-a55/{rootfs.wic.gz, Image, *.dtb}
├── m33_sm-zephyr/
│   ├── alp.conf                   (the slice's -DEXTRA_CONF_FILE fragment; -D<image>_EXTRA_CONF_FILE on --sysbuild)
│   └── build/                     (west's own tree — `west build` runs here
│       └── zephyr/zephyr.elf       with cwd=m33_sm-zephyr and no `-d`)
├── helper-gd32/
│   └── gd32_bridge.bin
├── helper-cc3501e/
│   └── cc3501e_otp.blob
├── generated/
│   ├── alp/system_ipc.h           (matches the `<alp/system_ipc.h>` include)
│   ├── dts-reservations.dtsi
│   └── alp_hw_info_build.h
└── system-manifest.yaml
```

The `generated/` directory ends up on each slice's include path, so
`#include <alp/system_ipc.h>` resolves from either the Yocto recipe
or the Zephyr CMakeLists.

**Manifest determinism.**  `system-manifest.yaml` is byte-stable
across rebuilds — re-running `alp_orchestrate --emit system-manifest`
(the SDK reference path mirrored by Python Tan) yields an
identical manifest, which `pr-alp-build.yml` enforces by calling the
orchestrator directly.  Wall-clock fields (per-slice `duration_s`)
live on the runtime Slice dataclass but never land in the manifest;
the cache state in `build/.alp-build-state.json` is internal and not
part of the declarative output either.

**Manifest contract (IDE / tooling).**  `system-manifest.yaml` is the
single derived projection of `board.yaml` — one `slices[]` entry per
per-core image (its `os`, `build_dir`, `output_artefact`,
`board`/`machine`, and `flash_method`/`flash_args`, plus the optional
`flash_method_resolved` a flasher records when it dispatched to a different
backend than the declared `flash_method`, and `enum_size: packed` on each
`arm-zephyr-eabi` Zephyr slice: the enum layout the image is built for,
a plan-time value the post-link check holds each build to, not a
measurement, #3215), plus the `ipc:`
links, `helper_mcus:`, the resolved `storage:` partitions, and the
`memory:` region table those last two refer INTO by name
(`ipc[].carve_out_region` and `storage[].flash_device` each name a
`memory[].name`).  `storage:` and `memory:` are each OMITTED rather
than emitted empty, so an absent pane means "nothing resolved here",
never "this SoM has none".  Tools — the alp-sdk-vscode extension, CI,
the flasher — read **this** to manage a multi-image project instead of
re-deriving folder layout and build wiring from `board.yaml` + the SoM
presets.  Its shape is pinned by
[`metadata/schemas/system-manifest-v1.schema.json`](../metadata/schemas/system-manifest-v1.schema.json);
`scripts/check_system_manifest.py` validates the orchestrator's output
against it so the emitter and the contract move in lockstep.  Validate
a real build's manifest with:

```bash
python3 scripts/check_system_manifest.py --manifest build/system-manifest.yaml
```

**Stability policy.**  `schema_version: 1` is **additive-only** — new
*optional* fields may appear in any tagged release, but nothing existing
is renamed, retyped, made required, or removed.  A breaking change ships
as `schema_version: 2` through a deprecation cycle: the replaced shape is
emitted alongside its replacement for at least one tagged release before
removal.  Consumers should tolerate unknown fields so an additive v1
change is a no-op for them.

This pairs with the build plan below: the **manifest** is the *result*
(what was/your-to-be built, per image) that an IDE reads to drive
build/run/debug/flash; the **build plan** is the *write-free recipe* to
drive the build itself.

**Machine-readable SDK reference plan.** The published plan contract remains a
parity and interoperability seam. Generate the SDK reference form with:

```bash
PYTHONPATH=scripts python3 -m alp_orchestrate --input board.yaml --emit build-plan
```

The JSON carries one entry per non-`off` core (build dir, the resolved
app source dir, the exact tool command, env) plus every generated
artefact **with its contents**, so a consumer materialises files and
runs commands without planner logic of its own. Python Tan normally creates
the equivalent plan in process; `tan build --plan-from <file>` can consume a
saved reference plan, with writes opt-in through `--materialise` or `--execute`.
Every relative
path resolves against the input `board.yaml`'s own directory, never the
CLI's CWD, so the plan is deterministic, write-free, and versioned by
its own `schemaVersion` — see
[ADR 0014](adr/0014-build-plan-emit-cli-contract.md) for the contract.

**Hermetic paths (`planPathMode: tokened`).**  Every checkout- or
project-anchored absolute path the plan would otherwise embed —
`env.ALP_SDK_ROOT`, `envAppendPath` entries, each slice's `appDir`,
and the `-DPython3_EXECUTABLE=` / `-DEXTRA_CONF_FILE=` (or, on a `--sysbuild` slice, the image-scoped
`-D<image>_EXTRA_CONF_FILE=`, where `<image>` is the basename of the app
directory; if that directory is the project root the name depends on the
root's directory name, so a consumer that relocates the root must re-derive
the prefix from the substituted app dir -- and the same `<image>` prefix on
the slice's other image-scoped args, `-D<image>_ZEPHYR_TOOLCHAIN_VARIANT=`
(`build.compiler: llvm`, #3200) and `-D<image>_SHIELD=` (`cameras:`); a
stale `<image>_ZEPHYR_TOOLCHAIN_VARIANT` is ignored by Zephyr, and the
`-DALP_REQUESTED_COMPILER` guard then fails the configure) /
`-DSB_CONF_FILE=` / `west build`-appdir command args — is instead a
literal `${SDK_ROOT}` / `${PROJECT_ROOT}` / `${BUILD_ROOT}` /
`${PYTHON}` token, so the
same plan is reusable across checkouts rather than baking in this
run's absolute paths.  `tan` substitutes these tokens at materialise
time; a consumer implementing its own plan reader must do the same
substitution before using any tokened field.  A slice whose `app:`
resolves outside both roots is left as a genuine absolute path,
paired with an `appdir-unrooted` warning rather than silently
mis-rooted.  Additive under `schemaVersion 1` — see the
`planPathMode` field in
[`metadata/schemas/build-plan-v1.schema.json`](../metadata/schemas/build-plan-v1.schema.json).

**Sources and generated files (`${PROJECT_ROOT}` / `${BUILD_ROOT}`, #3223).**
`${PROJECT_ROOT}` is the directory holding the `board.yaml` and names
sources.  `${BUILD_ROOT}` is the plan's `buildRoot` under the directory the
plan is built in, and names every generated file a command reads
(`alp_sysbuild.conf`, each core's `alp.conf`).  The two differ when you build
outside the project, for example
`tan build --plan-from plan.json --execute --build-root /tmp/out`: the sources
stay in the project and the generated files are read from `/tmp/out/build`.
`boardYaml` is always `${PROJECT_ROOT}/<file name>`, whatever directory the
plan was emitted from.

Keep sources and signing keys out of the build root when you build elsewhere.
A `boot.signing.key_file: build/keys/k.pem` or an `app:` under `build/` stays a
`${PROJECT_ROOT}/build/...` path, because your file does not move with the
build root, and `tan build --build-root` then refuses the plan with
`build.plan-mixed-build-root`.

A plan with `${BUILD_ROOT}` needs tan 0.9.0-rc4 or later.  An older tan stops
before it writes or builds anything: with `build.plan-token-unresolved`, or in
tan 0.8.0 and older with `build.project-root-mismatch` when `--build-root` is
not the project directory.  A plan with only Yocto cores does not use the token
and still builds with those versions, as long as you do not set `--build-root`.
`tan build` without `--plan-from` is not affected: tan plans in process since
0.5.0.

**Deferred placeholders (`deferredPlaceholders`, #2696).**  A board.yaml
value written as `${NAME}` (e.g. `ota.server.tenant: "${MENDER_TENANT_TOKEN}"`)
is copied verbatim into a slice config artefact for the build host or the
device to fill (on Zephyr it only ever lands on a commented hint line).  The
plan does not resolve it and does not promise that anything downstream will.  The plan's top-level `deferredPlaceholders`
lists those names (always present, `[]` when there are none) so a consumer
leaves them alone instead of refusing them as unresolved plan tokens.  The
emitter refuses a plan where such a name collides with a plan token
(`SDK_ROOT`, `PROJECT_ROOT`, `PYTHON`, `BUILD_ROOT`, `TOOLCHAIN_ROOT`), is not upper-case
(`[A-Z][A-Z0-9_]*`), does not appear as `${NAME}` in the project's
board.yaml, sits in a config artefact that is not a `.conf` file (CMake would
expand it), or appears outside `configArtefacts`.  A placeholder on a *live*
Zephyr Kconfig line is refused as well: Zephyr does not expand `${NAME}` in a
fragment, so the firmware would carry the literal text.

Its shape is pinned by
[`metadata/schemas/build-plan-v1.schema.json`](../metadata/schemas/build-plan-v1.schema.json);
`scripts/check_build_plan.py` validates the emitter's output against it,
the same emitter-and-contract lockstep `check_system_manifest.py`
enforces for the manifest above.  Validate a real plan with:

```bash
python3 scripts/check_build_plan.py --plan build-plan.json
```

`--plan` validates only against the schema above (tolerant consumer): a
slice's `command.tool` is documented as a bare executable identity
('west', 'bitbake', …), never a location, but the schema itself accepts
any string there — a `--plan`-supplied file, e.g. one an IDE resolved a
tool path into itself, may legitimately carry one. The bare-identity
convention is instead asserted only over plans the SDK emits itself
(the default no-`--plan` corpus check), never against a `--plan` file
(issue #1286).

### Build receipts (`build-receipt-v1`)

A **build receipt** is deterministic provenance for a release build: given
the same board.yaml, build-plan, and produced images, `scripts/build_receipt.py`
composes the same receipt byte-for-byte — no wall-clock timestamp, and every
path is stored repo-relative so the receipt doesn't change just because it
was built from a different checkout location. It's a pure composer over
inputs that already exist (the build-plan, `board.yaml`, and each core's
output image), not a new build step.

The top-level fields:

- `source` — the SDK's git revision and whether the tree was dirty.
- `config` — the resolved `boardYaml` path + its digest, the `sku`, and the
  build-plan's digest (plus the lockfile digest, if supplied).
- `toolchain` — the toolchain identity recorded by the build-plan.
- `images` — one entry per core: its build path, sha256, and size in bytes.
- `provenance` — placeholders (`sbomRef`, `attestationRef`) for later slices.

Its shape is pinned by
[`metadata/schemas/build-receipt-v1.schema.json`](../metadata/schemas/build-receipt-v1.schema.json);
`scripts/check_build_receipt.py` validates that schema stays closed and
well-formed. Wiring a receipt into `release.yml` and populating the SBOM /
attestation refs are later #610 §7 slices — this slice only pins the shape
and the composer.

### Iterating on one slice

The Yocto cold build takes hours; the Zephyr build takes seconds.
When you're iterating on the M-side firmware, re-run the build — the
Zephyr slice rebuilds incrementally in seconds while the already-built
Yocto slice is reused (west/bitbake short-circuit an up-to-date tree):

```bash
tan build --project examples/multicore/rpmsg-v2n --native
```

(There is no per-slice `--core` flag on `tan build`; it runs every
buildable slice, and unchanged slices are near-instant.)

The orchestrator skips the Yocto fan-out, re-uses the previous
manifest, and rebuilds only `build/m33_sm-zephyr/`.  Slice failures
don't cascade — `system-manifest.yaml` carries per-slice
`status: ok | failed`; re-running re-attempts only the failed slices.

## 7. Flashing

```bash
tan image     # → build/image-bundle/: slices/<core_id>-<os>.tar.gz,
              #   helper-mcus/, bundle-manifest.json
tan flash     # programs attached hardware
```

`tan image` consumes `system-manifest.yaml` and assembles a single
flashable bundle:

- The Yocto `.wic.gz` rootfs.
- The Zephyr `.elf` (installed into the rootfs at
  `/lib/firmware/alp/E1M-V2N101/m33_sm.elf` so remoteproc picks it up
  on first boot).
- Helper-MCU firmware (`gd32_bridge.bin`, `cc3501e_otp.blob`) —
  bundled automatically.
- A Mender `.swu` for OTA.

`tan flash` walks the manifest's `boot_order:` and programs each piece
with the right backend tool (vendor flasher for the SoC,
openocd-via-SWD for the GD32 helper, USB-CDC bootloader for CC3501E).
You don't need to remember which tool covers which piece.

## 8. Debugging

### Per-slice logs

Each slice gets its own log directory under `build/<core>-<os>/`:

- `build/m33_sm-zephyr/build.log` — Zephyr CMake + ninja output.
- `build/a55_cluster-yocto/log/bitbake.log` — bitbake task output.
- `build/helper-gd32/build.log` — GD32 firmware build.

`system-manifest.yaml` carries each slice's `log_path:` so tooling
jumps straight to the right log on a failure.

### Attaching a debugger

- **A55 cluster (Linux):** `alp-image-edge` ships with `gdbserver`.
  SSH in, attach to your process.
- **M33-SM (Zephyr):** SWD via openocd or J-Link.  The orchestrator
  installs `build/m33_sm-zephyr/openocd.cfg`; `west debug --build-dir
  build/m33_sm-zephyr` attaches a GDB session.
- **Cross-core sanity check:** print your endpoint IDs on both sides
  with `printk("ept=%u\n", ALP_IPC_ALP_DEFAULT_RPMSG_SRC_EPT)` — they
  should match the manifest's `ipc[].rpmsg_endpoint_ids` field.

### Verifying without a board

Renode-based simulation (`tan renode`) is retired — see
[ADR 0022](adr/0022-python-executor-renode-retirement.md), **Amendment
2**, which re-instated the retirement Amendment 1 had withdrawn and
widened it. The `pr-renode-*` CI workflows are deleted, `tan-cli` no
longer registers the verb, and the `metadata/renode/` platform models and
the `tests/renode/` fixtures are deleted with them.
alp-sdk ships no simulator of its own, and none is planned.

**Verify on real hardware instead.** `tan build` + `tan flash`, then
read the per-slice logs listed above. There is no simulated substitute
for the cross-core RPMsg handshake itself — it can only be exercised on
silicon. A single core's own logic, if it has no cross-core dependency,
can still be smoke-tested headless with `tan run` under `native_sim`;
that is the only board-free path alp-sdk has left, and it covers one
image at a time, never the multi-core system.

## 9. Cross-core API

`<alp/rpc.h>` is the customer-facing IPC API.  It sits on OpenAMP and
uses the generated endpoint constants — apps don't type addresses,
endpoint IDs, or mailbox channels by hand.

> **This section shows the general, symmetric `<alp/rpc.h>` shape.**
> `examples/multicore/rpmsg-v2n`'s actual `m33_sm/src/main.c` does
> **not** follow it: for this V2N phase (alp-sdk #683) the M33 side
> deliberately speaks raw OpenAMP instead of `<alp/rpc.h>`, and its
> endpoint address is a fixed constant rather than the generated
> `ALP_IPC_..._SRC_EPT`/`_DST_EPT` pair the producer snippet below
> uses.  The real Linux side (`linux/src/main.c`) is written against
> that raw-OpenAMP reality — see its file header and
> `examples/multicore/rpmsg-v2n/README.md`'s status note (alp-sdk
> #1167) rather than this section's snippets for the working code.
> The producer/consumer shape below applies as-is on boards whose
> M-class side uses the standard `<alp/rpc.h>` backend -- see
> `examples/multicore/rpmsg-aen` (AEN M55-HP → A32, method
> `imu_sample`) for a working matched pair.

### Producer (M33-SM)

```c
/* m33_sm/src/main.c */
#include <alp/rpc.h>
#include <alp/system_ipc.h>      /* generated by tan build */
#include <zephyr/kernel.h>

int main(void) {
    alp_rpc_channel_t *ch = alp_rpc_open(&(alp_rpc_config_t){
        .name      = ALP_IPC_ALP_DEFAULT_RPMSG_NAME,
        .src_ept   = ALP_IPC_ALP_DEFAULT_RPMSG_SRC_EPT,
        .dst_ept   = ALP_IPC_ALP_DEFAULT_RPMSG_DST_EPT,
        .mbox_ch   = ALP_IPC_ALP_DEFAULT_RPMSG_MBOX_CH,
    });
    if (ch == NULL) {
        return -1;  /* alp_last_error() reports why */
    }

    while (1) {
        float temperature_c = read_thermistor();
        alp_rpc_call(ch, "temperature",
                     &temperature_c, sizeof(temperature_c));
        k_msleep(1000);
    }
}
```

### Consumer (A55)

```c
/* linux/src/main.c */
#include <alp/rpc.h>
#include <alp/system_ipc.h>      /* generated by tan build */
#include <stdio.h>
#include <unistd.h>

static void on_temperature(const void *buf, size_t len, void *user) {
    if (len == sizeof(float)) {
        printf("[a55] temperature=%.2f C\n", *(const float *)buf);
    }
}

int main(void) {
    alp_rpc_channel_t *ch = alp_rpc_open(&(alp_rpc_config_t){
        .name      = ALP_IPC_ALP_DEFAULT_RPMSG_NAME,
        .src_ept   = ALP_IPC_ALP_DEFAULT_RPMSG_DST_EPT,  /* swap src/dst */
        .dst_ept   = ALP_IPC_ALP_DEFAULT_RPMSG_SRC_EPT,
        .mbox_ch   = ALP_IPC_ALP_DEFAULT_RPMSG_MBOX_CH,
    });

    alp_rpc_subscribe(ch, "temperature", on_temperature, NULL);

    for (;;) pause();
}
```

Both sides `#include` the same generated header, so endpoint IDs match
by construction.  The producer's `src_ept` is the consumer's `dst_ept`
and vice versa — that symmetry is the only piece a developer keeps
straight.  `mbox_ch` is the same on both sides.  For multiple
channels, declare multiple `ipc:` entries with distinct `name:` values.

## 10. Common pitfalls

**Forgetting to declare `ipc:`.**  Call `alp_rpc_open()` for a name
that doesn't appear in any `ipc:` block and you won't compile —
`<alp/system_ipc.h>` doesn't carry the matching constants, so the
`ALP_IPC_<name>_NAME` macro is undeclared at the call site.  Every cross-core
touchpoint is declared at build time, not discovered at runtime.  If
you hardcode the strings instead, the runtime returns
`ALP_ERR_NOSUPPORT` because no carve-out backs the name; check
`alp_last_error()`.

**Cache coherency on AEN — `cacheable: true` is rejected on rpmsg
channels.**  The allocator's default carve-out is non-cacheable on every
SoM, V2N and AEN alike.  `cacheable: true` was once an explicit
per-entry opt-in, meant to say "the orchestrator emits matching
cache-maintenance hooks on both sides, don't write cache ops by hand" —
**that emission was never built.**  `alp_rpc_config_t` had a `cacheable`
field that the backends stored and never read (since removed); there is
no `sys_cache_*` / `arch_dcache_*` call anywhere under `src/` or
`include/`.

Rather than leave a flag that selects an unimplemented safety path,
`load_board_yaml` now **hard-rejects** `cacheable: true` on any
`kind: rpmsg` entry with an `OrchestratorError` naming #1088, and the
orchestrator emits `CONFIG_DCACHE=n` for every Zephyr core named as an
rpmsg endpoint — the same treatment `kind: raw_shmem` has had since
#1080/#1086.  Remove the flag (or set it to `false`); there is nothing
to opt into yet.

This is a mitigation, not the feature.  Real per-carve-out cache
maintenance (`sys_cache_data_flush_range` on the writer,
`sys_cache_data_invd_range` on the reader) plus a `cacheable: true` path
that honours it remains open as **#1088**.

Scope, so nobody assumes more than is true: `CONFIG_DCACHE` is a Zephyr
symbol, and `_slice_alp_conf` only runs for `os: zephyr` slices, so the
Linux-side cores never receive it.  They do not need it — the A55/A32
side of an rpmsg carve-out is already uncached, whether it is UIO-mapped
as Device memory (`src/backends/rpc/yocto_uio_drv.c`) or kernel-managed
through the standard rpmsg/virtio DMA-coherent path
(`src/backends/rpc/yocto_drv.c`).  Practically the emission only changes
behaviour on Cortex-M55 (AEN's `m55_hp`); Cortex-M33 does not select
`CPU_HAS_DCACHE`, so it is a no-op on V2N's `m33_sm`.

`ipc[].kind: raw_shmem` — the low-level `<alp/mproc.h>` shmem+mailbox
primitives `<alp/rpc.h>` sits on — has the identical gap (no
cache-maintenance layer, #1088 covers both), but the orchestrator does
give it a zero-effort-safe default: any core named in a `raw_shmem`
entry's `endpoints:` gets `CONFIG_DCACHE=n` in its generated `alp.conf`
unless the entry sets `cacheable: true` (which is, again, you declaring
you'll do the cache ops yourself). `kind: mailbox_only` carries no
shared memory, so it never triggers this.

**Mailbox-channel collisions.**  The SoM preset declares which
controller channels the SDK reserves vs. leaves free for apps:

```yaml
# metadata/e1m_modules/E1M-V2N101.yaml
mailbox:
  channels:
    - { id: 0, reserved_for: alp_default_rpmsg }
    - { id: 1, reserved_for: app }
    - { id: 2, reserved_for: app }
    - { id: 3, reserved_for: power_mgmt }
```

Don't override `reserved_for: power_mgmt` — that channel carries the PMIC's
runtime power-state machine.

An `ipc:` entry whose `name:` matches no `reserved_for` tag gets the lowest
unclaimed `reserved_for: app` channel; when none is left the entry is marked
`blocked` with a `no mailbox channel` reason naming the entry and the SoM's
reservations. Channel 0 is only ever handed to an entry named for its
reservation (`alp_default_rpmsg`), so two links never share one doorbell
(#2822).

**Forgetting `app:` is relative to the project root.**  `app: ./linux`
resolves to `<project_root>/linux/`, not to wherever `tan build` is
invoked from.  Always pass the workspace-relative path of the project
as the build argument:

```bash
# good
tan build --project examples/multicore/rpmsg-v2n
```

Tan materialises `build/` next to the project's `board.yaml`.

## 11. Next steps

- **Full design rationale:** the spec at
  `docs/superpowers/specs/2026-05-15-heterogeneous-os-orchestration-design.md`
  covers the metadata layer, the loader rules, and the boot-order
  semantics in depth.
- **ADR:** [`docs/adr/0010-heterogeneous-os-orchestration.md`](adr/0010-heterogeneous-os-orchestration.md)
  records the decision and its alternatives.
- **Low-level primitives:** [`include/alp/mproc.h`](../include/alp/mproc.h)
  is what `<alp/rpc.h>` sits on (shmem + mailbox + hwsem).  Reach
  for these only if you're building a custom framing layer.
- **Advanced example:** `examples/multicore/heterogeneous-offload/` shows the
  A-cluster delegating an FFT computation to the M peer over RPMsg —
  useful when you want CPU-vs-NPU-vs-M-class compute routing in one
  project.
- **Adding a new SoM:** [`docs/porting-new-som.md`](porting-new-som.md)
  covers authoring a SoM preset's `topology:` (required),
  `mailbox:` (required), and `memory_map:` (optional — non-stock
  partitioning only) blocks for silicon the SDK hasn't met yet.
