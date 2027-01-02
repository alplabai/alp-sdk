# `board.yaml` build-system integration knobs

Structured `board.yaml` blocks that replace hand-edited
`prj.conf` / `local.conf` / sysbuild.conf options: the hardware-info
EEPROM location, per-slice memory + power tuning, per-slice build
choices (optimisation, LTO, caches, C++, printf float, shell, assert),
per-module log levels and log mode, the MCUboot bootloader block, OTA (Mender / hawkBit /
MCUmgr), fixed storage partitions, and PSA Crypto + TF-M.  All
optional; the SoM family / SDK baseline supplies defaults when
omitted.

See [`docs/board-config.md`](board-config.md) for the landing page.

## Build-system integration knobs

For declarative coverage of build options that customers used to
hand-edit in `prj.conf` / `local.conf` / sysbuild.conf,
`board.yaml` carries a small set of structured blocks.  All
optional; sensible defaults from the SoM family / SDK baseline
apply when omitted.

### Hardware-info EEPROM (`features.hw_info.eeprom:`)

```yaml
features:
  hw_info:
    eeprom:
      bus: e1m_i2c0        # -> CONFIG_ALP_SDK_HW_INFO_EEPROM_I2C_BUS_ID=0
      addr_7bit: 0x50      # CONFIG_ALP_SDK_HW_INFO_EEPROM_ADDR_7BIT
      offset: 0            # CONFIG_ALP_SDK_HW_INFO_EEPROM_OFFSET
```

Project-wide.  This declares where the 128-byte
`alp_hw_info_eeprom_t` manifest lives when an app needs to pin the
EEPROM bus/address/offset explicitly. The planner emits the
values into Zephyr `alp.conf` and projects them into
`system-manifest.yaml` under `hw_info.eeprom`.

`features:` is not a free-form pass-through.  Only typed feature
blocks with emitter support are accepted; unsupported keys are schema
errors so configuration cannot be silently ignored.

### Per-slice memory (`cores.<id>.memory:`)

```yaml
cores:
  m55_hp:
    app: ./src
    memory:
      stack_kib:     8       # CONFIG_MAIN_STACK_SIZE  = 8192
      heap_kib:      4       # CONFIG_HEAP_MEM_POOL_SIZE = 4096
      isr_stack_kib: 2       # CONFIG_ISR_STACK_SIZE  = 2048
      workqueue_stack_kib: 2 # CONFIG_SYSTEM_WORKQUEUE_STACK_SIZE = 2048
```

Zephyr slice only; `stack_kib` / `heap_kib` / `isr_stack_kib` are
ignored on Yocto / baremetal, and `workqueue_stack_kib` is refused there.
Replaces hand-edited `CONFIG_MAIN_STACK_SIZE` etc. in `prj.conf`.

### Per-slice power (`cores.<id>.power:`)

```yaml
cores:
  m55_he:
    app: ./src
    power:
      sleep_mode:     standby      # disabled | idle | standby | deep
      wakeup_sources: [uart, gpio, rtc]
```

`sleep_mode != disabled` emits `CONFIG_PM=y` + `CONFIG_PM_DEVICE=y`
and lands the per-state hierarchy.  `wakeup_sources:` entries --
subsystem names (`uart`, `gpio`, ...) and `E1M_*` pad names alike --
emit a hint comment in the generated `alp.conf`: Zephyr marks wake
capability via the DT `wakeup-source;` property + a runtime
`pm_device_wakeup_enable()` call rather than a Kconfig symbol, so the
customer wires them by hand (per-silicon DT-overlay plumbing
pending).

### Per-slice build choices (`cores.<id>.build:` / `cache:` / `runtime:`)

```yaml
cores:
  m55_hp:
    app: ./src
    build:
      optimization: size    # size | speed | debug | none (omitted: speed)
      lto: true             # CONFIG_LTO=y + CONFIG_ISR_TABLES_LOCAL_DECLARATION=y
    cache:
      icache: true          # CONFIG_ICACHE=y
      dcache: false         # CONFIG_DCACHE=n
    runtime:
      cpp: c++17            # off | c++17 | c++20
      full_libcpp: true     # CONFIG_REQUIRES_FULL_LIBCPP=y (needs cpp)
      printf_float: true    # CONFIG_CBPRINTF_FP_SUPPORT=y
      shell: true           # CONFIG_SHELL=y
      assert: true          # CONFIG_ASSERT=y
```

These replace symbols that apps used to set by hand in `prj.conf`
(#3204). Every key is optional and emits only when set, so a
`board.yaml` without them produces the same `alp.conf` as before and
the defaults stay in force (-O2, no LTO, caches on where the core has
them).

**Optimisation defaults to speed (-O2).** alp-sdk's `zephyr/Kconfig`
makes `CONFIG_SPEED_OPTIMIZATIONS` the default of Zephyr's
`COMPILER_OPTIMIZATIONS` choice for every image that sets
`CONFIG_ALP_SDK=y`, on every SoM and with GCC or Clang (Zephyr itself
defaults to -Os, or -Oz on Clang). It yields to Zephyr's own defaults
for a `CONFIG_DEBUG` (-Og) or `CONFIG_COVERAGE` (-O0) build. Measured
on an E1M-AEN803 M55-HE (#3205): memcpy/memset 5 to 19 times faster,
because -O2 links picolibc's speed build instead of its byte-loop size
build, table CRC 36 % faster, q15 MAC 33 %, `k_sem` round trip 16 %.
The cost on an SDK image is about +25 to +33 KB of text on an AEN
M55-HE app and +84 to +87 KB on an Ethos-U inference app's M55-HP
image. MCUboot and the other sysbuild images do not set
`CONFIG_ALP_SDK` and keep Zephyr's -Os.

An image linked into the 256 KB ITCM (an AEN bench overlay with
`zephyr,flash = &itcm`, or a Flow C RAM-run) has the least room for
that growth; if it no longer fits, opt it out. To build a core at -Os
instead, add one line:

```yaml
    build:
      optimization: size
```

or `CONFIG_SIZE_OPTIMIZATIONS=y` in the app's `prj.conf`. Until
tan-cli#1633 lands, `tan build` ignores the `board.yaml` field (see
below), so the `prj.conf` line is the opt-out that works with every
build tool today. `CONFIG_ALP_SDK_FAST_MEMCPY` depends on
`CONFIG_SIZE_OPTIMIZATIONS`, so an app that uses it must set the size
line too.

**`memset()` on a Cortex-M55 with the FPU on.** With `CONFIG_FPU=y`
(hard-float or softfp ABI), the toolchain's picolibc gives an -O2 image
a slower `memset()` than an image with the FPU off
([table 3](bench/cpu-benchmarks.md), hard-float): one that stores a word
at a time, or a byte at a time with Clang and softfp. For those images
`CONFIG_ALP_SDK_FAST_MEMSET` defaults to `y` and replaces it with a C
loop that stores eight bytes at a time, with GCC and with Clang. It uses
no FP or MVE register, so it is safe in early boot and in interrupt
handlers, and costs a few hundred bytes of text at most. Set
`CONFIG_ALP_SDK_FAST_MEMSET=n` in `prj.conf` to get picolibc's back. On
other cores, at -Os, with the FPU off, or when picolibc is built from
its Zephyr module (`CONFIG_PICOLIBC_USE_MODULE=y`), the option does not
exist and nothing changes.

| Key | Emits |
|---|---|
| `build.optimization` | exactly one of `CONFIG_SIZE_OPTIMIZATIONS` / `SPEED_OPTIMIZATIONS` / `DEBUG_OPTIMIZATIONS` / `NO_OPTIMIZATIONS` `=y`; omitted: nothing, and the Kconfig default `SPEED_OPTIMIZATIONS` applies |
| `build.lto` | `true`: `CONFIG_LTO=y` + `CONFIG_ISR_TABLES_LOCAL_DECLARATION=y`; `false`: `CONFIG_LTO=n` |
| `cache.dcache` / `cache.icache` | `CONFIG_DCACHE` / `CONFIG_ICACHE` `=y` or `=n` |
| `runtime.cpp` | `c++17` / `c++20`: `CONFIG_CPP=y` + `CONFIG_STD_CPP17=y` / `CONFIG_STD_CPP20=y`; `off`: nothing |
| `runtime.full_libcpp` | `true`: `CONFIG_REQUIRES_FULL_LIBCPP=y` (also pulls in a full C library); `false`: nothing |
| `runtime.printf_float` | `CONFIG_CBPRINTF_FP_SUPPORT=y` or `=n` |
| `runtime.shell` | `true`: `CONFIG_SHELL=y`; `false`: `CONFIG_SHELL=n` + `CONFIG_ALP_SDK_CONSOLE=n` |
| `runtime.assert` | `CONFIG_ASSERT=y` or `=n` |

**`tan build` does not apply these fields yet.** tan-cli carries its own
copy of the planner, which does not know them, so a `tan build` ignores
them until tan-cli is updated (tan-cli#1633). Builds that read the SDK's
`alp.conf` (twister, a bare `west build` with `generated/alp.conf`,
`alp_project.py --emit zephyr-conf`) apply them.

Rules the loader enforces:

- **Zephyr slices only.** The three blocks (and
  `memory.workqueue_stack_kib`) are refused on a `yocto` or `baremetal`
  core, instead of being silently ignored. An `off` core is not built, so
  they are ignored there.
- **board.yaml must agree with the app's Kconfig.** `alp.conf` is merged
  after `prj.conf`, so a board.yaml value would otherwise win silently.
  Instead the loader reads the app's `prj.conf`, `prj_*.conf` and
  `boards/*.conf` and refuses the build when a field contradicts an
  explicit assignment there. That covers every field here plus
  `memory.workqueue_stack_kib` and `diagnostics.log_mode`, and another
  member of the same Kconfig choice counts as a contradiction (a
  `prj.conf` `CONFIG_SPEED_OPTIMIZATIONS=y` against `optimization: size`).
  An agreeing value is fine. The same check runs against the generated
  fragment: the generator forces `CONFIG_DCACHE=n` on a core that shares a
  non-cacheable `ipc:` carve-out or drives the Ethos-U NPU, and sets
  `CONFIG_STD_CPP17=y` for TFLM inference, so `dcache: true` or
  `cpp: c++20` there is refused.
- **Values that could not take effect are refused** where the loader can
  see why:
  - `cache.<x>: true` on a core without that cache (the RZ/V2N Cortex-M33
    has none); `false` is always accepted.
  - `lto: true` with `CONFIG_USERSPACE`, `CONFIG_CODE_DATA_RELOCATION` or
    `CONFIG_NATIVE_LIBRARY` in the app's conf, on a native_sim / POSIX
    slice board, or on an Alif Ensemble slice with `CONFIG_NETWORKING`
    (the Ethernet glue's `ETH_DWMAC_ALIF_NET_BUF_IN_DMA_REGION`, default
    y, selects `CODE_DATA_RELOCATION`; set it to `n` in `prj.conf` to use
    LTO there). `lto: true` also emits
    `CONFIG_ISR_TABLES_LOCAL_DECLARATION=y`, which LTO needs next to the
    generated ISR tables on every Cortex-M slice.
  - `printf_float: true` with `CONFIG_CBPRINTF_NANO=y`.
  - `shell: false` with `CONFIG_ALP_SDK_CONSOLE=y` in the app's conf
    (that console selects `SHELL`) or with `ota.provider: hawkbit`
    (`CONFIG_HAWKBIT_SHELL` depends on `SHELL`).
  - `full_libcpp: true` without `cpp: c++17` / `c++20` (schema error).

  Not checked, because the build decides them later: toolchain support
  for local ISR tables, a `--board native_sim` given at build time, and a
  `select SHELL` from outside the SDK. Zephyr then keeps the value off and
  prints a Kconfig warning.

E1M-AEN caution: the Alif Ensemble E8 D-cache maintenance loop hangs on
this silicon (`scripts/bench/aen/aen-bench-shared.conf`), which is why the
AEN bench fragments and many AEN examples turn the D-cache off. Leave
`cache.dcache` unset or `false` on E1M-AEN until that is understood. A
`diagnostics.link: itcm` RAM-run layers its own `CONFIG_DCACHE=n` after
this fragment.

### Per-module log levels (`diagnostics.modules:`)

```yaml
diagnostics:
  log_level: info               # default for everything else
  modules:
    alp_iot:       debug
    alp_inference: warn
    alp_security:  "off"        # quote 'off' -- bare off parses as YAML false
```

Emits `CONFIG_<MODULE>_LOG_LEVEL_<LEVEL>=y` per entry into the slice's
`alp.conf` — the *choice* symbol, which is the only settable one: Zephyr's
`CONFIG_<MODULE>_LOG_LEVEL` int is promptless and derived from that choice.
Saves customers from finding the right `CONFIG_LOG_*` symbol per module.

A live line is emitted only where the choice symbol is actually declared —
every Kconfig symbol guarding the module's `log_config` template, plus its
logging gate (`CONFIG_LOG`, or `CONFIG_NET_LOG` for the networking modules),
is already `=y` on that core. Usually that guard is just the module's own
enable symbol, but two modules nest theirs deeper: `mbedtls` needs
`CONFIG_MBEDTLS_DEBUG=y` on top of `CONFIG_MBEDTLS=y`, and `net_ipv4` needs
`CONFIG_NET_NATIVE=y` on top of `CONFIG_NET_IPV4=y`. Anything else (an
`alp_*` SDK module that has not called `LOG_MODULE_REGISTER()` yet, a module
that lives on another core, a misspelt key) is downgraded to a hint comment
naming the reason, so the fragment always configures.

That precision matters because the failure is silent, not loud: assigning a
choice symbol Zephyr has not declared still leaves the configure at exit 0.
It only warns `The choice symbol … was selected (set =y), but no symbol ended
up as the choice selection`, and the log level is quietly discarded.

### Log mode (`diagnostics.log_mode:`)

```yaml
diagnostics:
  log_level: info
  log_mode: minimal             # minimal | immediate | deferred
```

Emits one member of Zephyr's `LOG_MODE` choice into every Zephyr slice's
`alp.conf`: `CONFIG_LOG_MODE_MINIMAL=y`, `CONFIG_LOG_MODE_IMMEDIATE=y` or
`CONFIG_LOG_MODE_DEFERRED=y`. Omit it to keep the board's default:

| Target | Default log mode |
|---|---|
| E1M-AEN boards (`zephyr/boards/alp/e1m_aen*`) | `minimal` (set in each board's `Kconfig.defconfig`) |
| Other silicon boards (E1M-V2N / V2M M33) | `deferred` (Zephyr's default) |
| native_sim | `immediate` |

On E1M-AEN, `deferred` prints nothing at all when `main()` never yields: the
log thread starves, `printk` goes through the same queue, and a healthy board
shows an empty console (issue #1373). Choose `deferred` there only for an app
that sleeps or yields.

A `log_mode` that contradicts a `LOG_MODE_*` assignment in the app's conf is
refused. Ignored on Yocto slices, like `log_level`.

### Link target (`diagnostics.link:` -- AEN Flow C)

```yaml
diagnostics:
  link: itcm                    # auto (default) | itcm
```

`itcm` makes `tan build` link the image into the Alif Ensemble M55-HE ITCM
(base `0x0`, global window `0x58000000`) so `tan flash --ram` can RAM-run it
with no MRAM write. The planner (tan-cli, ADR-0026) emits the ITCM retarget
Kconfig fragment + devicetree overlay beside the slice's `alp.conf`; the
content mirrors `scripts/bench/aen/aen-flowc-itcm.{conf,overlay}`. Proven on the
E8 M55-HE (E1M-AEN801 / E1M-AEN803) and HE-only: a project with no M55-HE app
(an M55-HP-only one included) or any other SKU is refused
(`build.link-itcm-unsupported`), as is an explicit `linux`/`none`
`diagnostics.console:` (`build.link-itcm-console-conflict`). Details and the
Flow C procedure: `docs/aen-bench-bringup.md`.

### Bootloader (`boot:` -- MCUboot)

```yaml
boot:
  method: mcuboot                # mcuboot | none
  signing:
    algorithm: ecdsa_p256        # ecdsa_p256 | rsa2048 | rsa3072 | ed25519
    key_file: keys/prod_ecdsa_p256.pem
  swap_algorithm: scratch        # scratch | move | overwrite
```

`key_file:` is relative to the directory holding `board.yaml`, must
exist, and names a PRIVATE PEM (not a `.pub.pem`, which cannot sign). A
missing file fails the plan with `OrchestratorError` naming the resolved
path. On AEN (curated sysbuild base) with ECDSA-P256, omitting `signing:`
uses the SDK-anchored default dev key `keys/mcuboot_shared_dev_ecdsa_p256.pem`;
on other families or algorithms no key is passed unless `key_file:` is set,
and sysbuild falls back to MCUboot's built-in key.

Project-wide (one bootloader per device).  The loader emits a
sysbuild.conf overlay with the corresponding `SB_CONFIG_*` lines
(MCUboot signature type, swap algorithm).  See `docs/secure-boot.md`
for the underlying secure-boot contract.

`method:` is optional and **the SoM family supplies its default** --
AEN defaults to `mcuboot`, V2N and V2N-M1 to `none`, because on
the Renesas families U-Boot owns boot and the `boot:` block describes
the U-Boot/FIT chain rather than sysbuild.  The sysbuild overlay is
emitted only for a project that has at least one `os: zephyr` slice:
sysbuild exists only inside a Zephyr build, so a Yocto-only project
gets no `build/alp_sysbuild.conf` at all.

`swap_algorithm:` is likewise optional and **the target's own DT
supplies its default**, not one value for every SKU.  A target whose
`memory_map:` declares a disjoint per-core `<role>_slot0` region
(today every AEN SoM -- metadata/e1m_modules/E1M-AEN301.yaml ..
E1M-AEN801.yaml and E1M-AEN803.yaml, #1069 + #1445 --
both M55 cores share the same physical App MRAM, so slot0 was split
into disjoint per-core windows and the secondary/scratch slot dropped
rather than forced to fit) has no slot1/scratch partition, so it
defaults to single-app boot (`SB_CONFIG_MCUBOOT_MODE_SINGLE_APP=y`)
instead of swap-using-scratch.  Every other target -- no `memory_map:`
override at all, or a `memory_map:` override declared for an unrelated
reason (it does not declare a `<role>_slot0` region) -- keeps the
historical swap-using-scratch default: `scripts/gen_zephyr_board.py`
falls back to the stock two-slot layout when no `<role>_slot0`
region is declared, so a real slot1 and scratch partition exist
regardless of whether `memory_map:` is present.  The one exception
is a DUAL-M55 AEN SoM: since #1446 that is refused at emit time
rather than silently given the symmetric layout, because both cores
would then boot from the same MRAM slot0 address (#1069).  Setting
`swap_algorithm: scratch` (or `move`/`overwrite`) explicitly on a
single-slot target such as E1M-AEN801 is a build-time error -- there
is no slot1/scratch partition for it to use (#1413).

There is no `slots:` / `scratch_size_kib:` / `anti_rollback:` field.
Slot and scratch partition *sizes* are an SDK build-policy choice, not
a per-project field -- MCUboot takes its geometry from the board DT
`partitions {}` node (declare the actual layout via `storage:` below
if you want it explicit in your `board.yaml`); sysbuild has no
`SB_CONFIG_*` symbol for a partition size at all.  `anti_rollback` was
removed rather than fixed: only software downgrade prevention
(`ota.rollback.min_version`) is wired today, and the field's own
description promised the OTP-fused hardware-counter tier, which
isn't built -- a silent SW substitute would have shipped weaker
security than the schema claimed.  For an explicit `method: mcuboot`,
`rsa3072` is rejected at emit time (sysbuild's RSA choice has no
key-length knob); use `rsa2048` or `ecdsa_p256`/`ed25519`.  That
refusal is scoped to the sysbuild path only -- `rsa2048`/`rsa3072`
stay legal on V2N, whose U-Boot/FIT signing never goes
through sysbuild.

### OTA (`ota:` -- Mender / MCUmgr)

```yaml
ota:
  provider: mender               # mender | mcumgr | none
  artifact_name: my-product-1.2.3
  signing_key: keys/mender_artifact.pem
  server:
    url:    https://hosted.mender.io
    tenant: my-tenant
  rollback: { enabled: true, retries: 3, min_version: 1 }
  poll_interval_s: 1800
  storage:
    device: /dev/mmcblk0p        # Yocto-only
    boot_part_mb: 64
    rootfs_ab: true
    total_size_mb: 4096
```

When `ota.provider` is set to anything other than `none`, every
`storage:` partition must pin `offset_kib:`; the validator refuses
otherwise. Rollback fields alone do not enable the rule. It covers
`storage:` partitions only, not the SoM `memory_map:` regions. Unpinned
partitions are allocated in name order, so adding or renaming one would
move OTA slots.

Project-wide, provider-driven dispatch (ADR 0009 resolved):

| Provider   | Yocto emit                              | Zephyr emit                                                                       |
|------------|-----------------------------------------|-----------------------------------------------------------------------------------|
| `mender`   | `MENDER_*` weak-assigns in `local.conf` | `CONFIG_MENDER_MCU_CLIENT=y` + URL/tenant/poll Kconfig (out-of-tree, west.yml)    |
| `hawkbit`  | n/a (Zephyr only)                       | `CONFIG_HAWKBIT=y` + `HAWKBIT_SERVER`/`HAWKBIT_PORT`/`HAWKBIT_USE_TLS` + `HAWKBIT_POLL_INTERVAL` (Zephyr upstream) |
| `mcumgr`   | n/a (Zephyr only)                       | `CONFIG_MCUMGR=y` + GRP_IMG/GRP_OS (transport is the app's call)                  |
| `none`     | OTA disabled                            | OTA disabled                                                                      |

Two `hawkbit` conversions are worth knowing, because the Zephyr symbols do not
take the board.yaml values as written:

- **`server.url` is decomposed.** `CONFIG_HAWKBIT_SERVER` is a *bare host* (it
  feeds `zsock_getaddrinfo()`, the TLS hostname and the HTTP `Host:` header),
  so `https://hosted.mender.io` emits
  `CONFIG_HAWKBIT_SERVER="hosted.mender.io"` plus `CONFIG_HAWKBIT_PORT=443`
  and `CONFIG_NET_SOCKETS_SOCKOPT_TLS=y` + `CONFIG_HAWKBIT_USE_TLS=y`. A value
  with no `://` is taken as an already-bare host. A base path, URL userinfo or
  a non-HTTP scheme is refused — the DDI client has no knob for any of them.
  A `${VAR}` placeholder is refused too (#2696): Zephyr does not expand
  environment variables in a Kconfig fragment, so the firmware would use the
  text `${VAR}` itself as its server name. Write the real host, or set
  `CONFIG_HAWKBIT_SERVER` in the app's own `prj.conf`.
- **`poll_interval_s` is converted to MINUTES.** `CONFIG_HAWKBIT_POLL_INTERVAL`
  is declared in minutes with `range 1 43200`, so `poll_interval_s: 1800`
  emits `CONFIG_HAWKBIT_POLL_INTERVAL=30`. A value that is not a whole number
  of minutes, or that lands outside 60 s … 2592000 s, is refused rather than
  written out of range.

The validator (P2.3 rule 1) requires:
- `provider: mender` → at least one `cores.<id>.os: yocto` OR `cores.<id>.os: zephyr`
- `provider: hawkbit` → at least one `cores.<id>.os: zephyr`
- `provider: mcumgr` → at least one `cores.<id>.os: zephyr`

When `provider: mender` and at least one Zephyr slice is present,
the west-libraries emitter (`--emit west-libraries`) auto-adds a
top-level `mender-mcu-client` west project (name / url / revision / path,
the `mendersoftware/mender-mcu` client) so the customer's `west update`
pulls the module without hand-edits.  It is a project entry, not a
`name-allowlist:` entry: the allowlist only filters projects Zephyr's own
west.yml defines, and Mender's client is not one of them.  Hawkbit and
MCUmgr are upstream Zephyr modules so they don't need a west.yml
entry.

See `docs/ota.md` + `docs/ota-device-contract.md` + ADR 0009.

### Storage partitions (`storage:`)

```yaml
storage:
  - { name: settings,        fs: littlefs, size_kib: 64,  mount: /lfs/settings,
      flash_device: <your SoM's flash device> }
  - { name: app_data,        fs: littlefs, size_kib: 128, mount: /lfs/app,
      flash_device: <your SoM's flash device> }
  - { name: mcuboot_scratch, fs: raw,      size_kib: 32,
      flash_device: <your SoM's flash device> }
  - { name: pinned_low,      fs: raw,      size_kib: 32,
      flash_device: <your SoM's flash device>, offset_kib: 0 }    # explicit offset override
```

`<your SoM's flash device>` above is a placeholder, not a value to copy
verbatim -- see below: no AEN SKU has a working `storage[].flash_device:`
target today (#1556).

Project-wide.  Each entry declares a fixed partition on the
referenced flash device.  Partitions on the same device are
**name-sorted** and allocated **bottom-up, page-aligned to 4 KiB**
so layouts stay byte-stable across rebuilds (the address determinism
property OTA images depend on).  Supply `offset_kib:` to pin an
entry to an explicit offset within the device -- useful for
coexistence with bootloader-managed slots or when migrating a
legacy layout.  Every pin is placed **before** the bump allocator
runs, so the auto-allocated siblings step around it whatever its
name-sort position -- `pinned_low` above sorts after `app_data` and
`mcuboot_scratch` and still gets offset 0.

Auto-placed offsets are stable only while the set of auto-placed names
is unchanged: adding, renaming or removing one re-sorts the list and
moves every later-sorting auto-placed partition, so an OTA'd image would
mount existing littlefs/NVS data at the wrong address.  For a product
that ships, pin `offset_kib:` on every partition whose data must
survive an update; a pinned offset never moves when siblings change.
With `ota.provider` set (not `none`) pinning is required on every
`storage:` entry, not advice; SoM `memory_map:` regions are not covered.

`flash_device:` resolves against the SoM preset in this order:

1. `memory_map:` region names (e.g. `mram_main`, `ocram_low`) --
   either declared on the SoM or auto-derived from the SoC variant's
   `mram_mb` / `sram_banks_kb` (the same resolution `resolve_memory_map()`
   does for IPC carve-outs). As of #1556, a region here can only reach
   `status: ok` when it carries an EXPLICIT, verified `dt_label:`
   override -- see the `dt_label:` caveat below.
2. `on_module.ospi_memories:` keys (e.g. `ospi0`) -- external OSPI
   flash declared on the SoM. This path is NOT yet gated the same way
   (tracked as follow-up, not covered by #1556's fix) -- see the
   `dt_label:` caveat below.

A `memory_map:` region marked `carveout: false` is excluded from
resolution (#1484): that flag also means the region is a partition
*inside* a flash-class node -- on E1M-AEN301..803 that's `mcuboot`,
`he_slot0`, `hp_slot0`, `reserved`, `storage`, and `atoc`, all living
inside the `mram_storage` flash node -- not a flash device with a
Devicetree label of its own. Naming one as `flash_device:` refuses
with a reason instead of silently decorating a DT label that doesn't
exist on the board.

Each of those six regions also carries a `write_authority:` value --
WHO may write the region, and when, a different axis from `carveout:`
(whether the allocator may land shared memory there). On E1M-AEN301..803,
`mcuboot` is `vendor_image`, `he_slot0`/`hp_slot0` are `customer_image`,
`reserved` is `none`, `storage` is `customer_runtime`, and `atoc` is
`secure_enclave` (`mram_main` is `composite`, spanning all six); see
`docs/porting-new-som.md`'s "Field rules" section for the full six-value
enum and the absent-means-unresolved rule.

As of #1365 split B, **`carveout:` is a LEGACY OVERRIDE that must AGREE
with the derived class, not the only signal the allocator reads.**
`scripts/alp_orchestrate/carveout.py` (`resolve_carve_outs()`) and
`scripts/alp_orchestrate/partition.py` (the flash-device resolver) now
derive a region's class against the SoC's declared on-die MRAM aperture
(`scripts/alp_orchestrate/aperture.py`, the same math
`scripts/check_atoc_reservation.py` validates every region against in
CI): a region CONTAINED in the aperture is `flash` regardless of what
`carveout:` says, and is refused as an IPC carve-out target
unconditionally -- no `write_authority:` value makes a contained region
eligible. A region OUTSIDE the aperture that the SoM preset authored
itself needs `write_authority: customer_runtime` to land an IPC
carve-out there. A region the loader DERIVED (SoC-level
`memory_regions`, or the silicon-variant fallback, e.g. every V2N/V2M
row) needs no authority at all: it is RAM by construction. The legacy
`carveout:` flag is honoured VERBATIM only where the derivation can't
resolve an answer -- no aperture declared for this SoC (every non-Alif
SoM), or the region's own `base:` is unresolved (a `"TBD"` placeholder;
every AEN preset's `mram_main` used to be the standing example until
#2053 resolved it, so this fallback has no shipped-preset producer today
-- see `tests/scripts/test_orchestrate_carveout_aperture_ordering.py`'s
`TestUnresolvedLegOrdering` for its direct-call coverage) -- which is
also what keeps every non-Alif SoM's resolution byte-identical to before
this change. In that fallback,
`carveout:` decides BEFORE `write_authority:`: when a region's `base:`
is unresolved and the preset authors both fields, `carveout:` wins (the
conservative, pre-split-B signal), and `write_authority:` is consulted
only when `carveout:` is absent. `carveout: false` is
NOT deprecated or removed by this (doing so would break every existing
`carveout: false` row and any customer copy of the schema); it becomes
the fallback answer instead of the primary one, and a `carveout:` value
that DISAGREES with a resolvable derived class -- `flash`, `ram`, or an
`unclassified` row's `write_authority`-derived answer -- is a metadata
bug, refused loudly and naming both facts, not a silently-honoured
override.

**#2088: `write_authority:` is also enforced, not just derived-from, at
the `flash_device:` resolution step.** `_resolve_flash_device()`
(`scripts/alp_orchestrate/partition.py`) refuses a `memory_map:` region
whose authored `write_authority` is anything other than
`customer_runtime` or `composite` -- `customer_image`/`vendor_image`/
`secure_enclave`/`none` name a region something else owns writes to, and
naming one directly as `flash_device:` is refused with the region, the
value, and the remedy. An ABSENT `write_authority` on an authored region
is refused too, but only where an on-die MRAM aperture resolves for the
SoM (every Alif SoC/variant that declares `soc_flash_base:`) -- mirrors
`carveout.py`'s own `_region_ipc_eligibility()` gate, which enforces the
identical rule the same way; a no-op on every non-Alif SoM (V2N/V2M), none of which author `write_authority` on a derived region in
the first place. `composite` -- the tag a whole-device alias like
`mram_main` carries, meaning "consult the contained rows instead" -- is
not an unconditional pass either: every OTHER `memory_map:` row that
resolves to an address CONTAINED in the alias's own window must declare
its own `write_authority`, and together the contained rows must
CONTIGUOUSLY tile the alias's capacity -- no gap, no overlap -- before
the alias is accepted; summing sizes is not enough, since an overlap of
N bytes plus a hole of N bytes sums correctly while the hole itself
stays unprotected. A resolved row that can't be attributed (a gap none
of the contained rows cover, or two rows overlapping) refuses the whole
alias rather than let a `storage:` entry land unprotected in whatever
band the metadata didn't account for (potentially the
Secure-Enclave-owned `atoc` window). A row whose base or size DOESN'T
resolve at all (`atoc`'s `base: "TBD"` before a SoM is HW-mapped is
exactly this shape) is not immediately fatal on its own: only rows that
DO resolve are walked for the contiguity check, and an unresolved row
is named as a candidate ONLY when a gap remains for it to plausibly
explain. A row whose resolved extent lies OUTSIDE the alias's window is
not the alias's business and is ignored, so an unrelated device sharing
the same `memory_map:` list does not block it -- but if that unrelated
row also confuses `_reserved_spans()`'s own (separate, older) window
derivation into degrading to zero reserved spans, the alias is refused
on that basis too: contained rows that verify safe are worthless if
placement can't actually reserve them.

No AEN SKU has a working `storage[].flash_device:` target today. Neither
candidate the resolver will accept resolves to a verified DT label:

* `mram_main` -- no AEN preset declares a `dt_label:` override for it, so
  it falls back to a Devicetree label of `mram_main`, but the generated
  board tree never defines that node, only `mram_storage` (`grep -rn
  mram_main zephyr/` returns nothing). #1556: `resolve_storage_partitions()`
  now refuses to emit `status: ok` for an entry on an unverified
  `memory_map:` device -- a `storage:` entry targeting `mram_main` blocks
  with a reason naming the unverified label, not just a fabricated
  `dt_label`. (`mram_main` is ALSO 100% tiled on all seven AEN presets --
  `mcuboot` + `he_slot0` + `hp_slot0` + `reserved` + `storage` + `atoc`,
  all `carveout: false`, summing to exactly its own 5632 KiB capacity --
  so on a real preset an entry there blocks on capacity first; the
  dt_label gate is what now ALSO stops it on a SoM/region shape that
  isn't fully tiled, e.g. E1M-V2N101's `ddr_main`, which has room to
  spare and pre-#1556 resolved `status: ok` with a fabricated
  `dt_label: ddr_main` -- `grep -rn ddr_main zephyr/` also returns
  nothing.)
* an `on_module.ospi_memories:` entry (e.g. `ospi0`) -- despite the name
  matching a controller node 1:1 on paper, `ospi0` is the ONLY `ospi<n>`
  label anywhere under `zephyr/`
  (`zephyr/dts/alif/ensemble_e8_peripherals.dtsi:817`), only the four
  E1M-AEN801 and E1M-AEN803 board `.dts` files include it, and there it is the OSPI
  CONTROLLER node (`status = "disabled"`, no flash-chip child) -- not an
  enabled flash device. E1M-AEN301/501/701 have no board tree at all;
  E1M-AEN401/601 have one with no `ospi0` node. #1556 does NOT gate this
  path -- it still resolves `status: ok` with an unverified `dt_label`;
  closing this gap the same way is separate follow-up.

The loader rejects typoed `flash_device:` references at parse time
with the list of known devices for the project's SoM.  When the
referenced device's size is `TBD` (HW-config still owed), the
resolver projects the entry as `status: blocked` in the generated
manifest with a reason that points at the SoM file owing the value.

The planner emits two artefacts per project:

* `dts-partitions.dtsi` -- a DTS overlay that decorates each
  referenced flash device with a `partitions { compatible =
  "fixed-partitions"; ... };` child node carrying every resolved
  partition's `label`, `reg`, and DT phandle (`<name>_partition`).
  Materialised under `build/generated/` alongside
  `dts-reservations.dtsi` (IPC).
* Per-fs Kconfig in each Zephyr slice's `alp.conf`:
  `CONFIG_FILE_SYSTEM=y`, plus `CONFIG_FILE_SYSTEM_LITTLEFS=y` /
  `CONFIG_FAT_FILESYSTEM_ELM=y` / `CONFIG_FILE_SYSTEM_EXT2=y`
  per the `fs:` enum, plus `CONFIG_FS_LITTLEFS_PARTITION_<NAME>=y`
  per littlefs entry.

An optional static C mount table (`--emit storage-mounts-c`)
generates a `fs_mount_t` per entry with a `mount:` declared, plus an
aggregate `alp_storage_mounts[]` array for boot-time iteration.
The build plan carries the same bytes as `generated/storage_mount_table.c` in
`sharedArtefacts` whenever a resolved partition has `mount:` set and `fs` other than `raw`; nothing in
the CMake or Zephyr build reads it, so an app opts in by including it.

Inspect the resolved layout with:

```bash
PYTHONPATH=scripts python3 -m alp_orchestrate --input board.yaml --emit dts-partitions
PYTHONPATH=scripts python3 -m alp_orchestrate --input board.yaml --emit system-manifest \
    | yq '.storage[]'
```

The `system-manifest.yaml` carries every resolved partition's
`offset_kib`, `size_kib`, `dt_label`, `mount`, and (when blocked)
`reason:` so reviewers see the full flash map alongside IPC carve-outs.

### PSA Crypto + TF-M (`security.psa:`)

```yaml
security:
  psa:
    persistent_slots:  32                 # -> CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT
    tfm:               false              # true needs a /ns board target (see below)
    # its_storage / ps_storage / attestation_root: refused until #3218
```

Every field here either reaches the build or is refused at load time;
none is silently ignored.

`persistent_slots` is the size of the key-slot table in Mbed TLS's PSA
Crypto core; persistent and volatile keys share it. It becomes
`CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT` (Zephyr v4.5.0 default 16) in the
`alp.conf` of every Zephyr core that builds PSA Crypto: `libraries:
[mbedtls]`, or `CONFIG_PSA_CRYPTO=y` in the app's `prj.conf`. The value
must be 1–65535. Every Zephyr slice also gets `-DALP_PSA_KEY_SLOTS=<n>`
(empty when the field is unset, so a count cached by an earlier build
is cleared; only the main sysbuild image reads it), so an image that pulls
in PSA Crypto another way (a Kconfig `select`, a snippet, an extra conf
file) fails its configure unless it ends up with the same count. A value
other than 16 is refused when no core visibly builds PSA Crypto; set
`CONFIG_PSA_CRYPTO=y` in the app's `prj.conf` to make it visible.

`its_storage`, `ps_storage` and an `attestation_root` other than `none`
have no clean Zephyr v4.5.0 mapping yet, so any value is refused, citing
#3218. To keep PSA keys across a reset without these fields, see
[persistent-psa-keys.md](persistent-psa-keys.md); such keys are not secret.
The loader still checks the reference first. A
`storage[].flash_device`, `its_storage` or `ps_storage` that names an
`on_module.ospi_memories:` key marked `assembled: false` in that SKU's
`metadata/e1m_modules/<SKU>.yaml` (e.g. E1M-AEN801's `ospi0`/`ospi1`)
is refused with that reason. A non-`none` `attestation_root` with
`tfm: false` is refused as needing a secure side.

Project-wide. `tfm: true` is refused today on every E1M-AEN, V2N and
V2M SKU (#3217). Zephyr v4.5.0 builds TF-M only from inside the app
image of a non-secure (`/ns`) board target that has a TF-M port
(`TFM_BOARD`): `CONFIG_BUILD_WITH_TFM` depends on
`TRUSTED_EXECUTION_NONSECURE` and `TFM_BOARD`. No `alp_e1m_*` board
target has a `/ns` variant, so the loader refuses the flag and names
the targets it found, rather than building firmware with no secure
image. On a project with a `/ns` Zephyr core, the planner appends
`CONFIG_BUILD_WITH_TFM=y` to that core's `alp.conf`. It also adds
`CONFIG_TFM_CMAKE_BUILD_TYPE_<RELEASE|DEBUG|MINSIZEREL>=y` when
`boot.build_type` is set (`--emit tfm-conf` prints the same lines).
Both kinds of line go through the same `prj.conf` contradiction check
as `build:`. When `tfm: false`, PSA Crypto runs entirely non-secure
(mbedTLS-only).

Kconfig drops a value whose dependencies are not met with only a
warning, so `zephyr/cmake/alp_psa_guard.cmake` checks the result at
configure time. The configure fails when the last
`CONFIG_BUILD_WITH_TFM` assignment across the conf files is `y` and the
image has none, for example a `/ns` target with no TF-M port. It also
fails when the resolved `CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT` differs
(compared as numbers, so `0x20` equals `32`) from the last requested
one, or from `persistent_slots` on any image with
`CONFIG_MBEDTLS_PSA_CRYPTO_C=y`.

The TF-M secure partition runs on the same M55-HP core as the
non-secure app via the Armv8-M security extension (TrustZone-M split,
not a separate M55-HE core).  See `docs/adr/0013-tfm-boundary-m55-hp-trustzone.md`
+ `docs/security-audit-plan.md` + ADR 0010.
