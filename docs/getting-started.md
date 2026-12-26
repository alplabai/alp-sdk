# Getting started with the Alp SDK

This walkthrough takes you from "git clone" to a working
`gpio-button-led` build, cross-compiled for its real E1M-AEN801
target.  No `alp-studio` required — the SDK supports hand-written
firmware as a first-class consumer.

> **Rendered version:** the full SDK documentation site lives at
> [**docs.alplab.ai/sdk/introduction**](https://docs.alplab.ai/sdk/introduction).
> This in-repo markdown is the source of truth; the site mirrors
> it with cross-version navigation + search.  Stuck on something?
> Open a [GitHub issue](https://github.com/alplabai/alp-sdk/issues).

> **One user CLI: `tan`.** The SDK's `board.yaml` remains the project source of
> truth. Python Tan owns the normal in-process planner and executor; alp-sdk
> owns the metadata, schemas, generated contracts, and reference emitters used
> to keep that relocated planner in parity (ADR
> [0020](adr/0020-sdk-owns-build-execution.md)).
>
> - **`tan` CLI** — the planner and build executor, in a standalone public repo
>   ([`alplabai/tan-cli`](https://github.com/alplabai/tan-cli)).
>   `tan build --project <app-dir>` fans the app's `board.yaml` out
>   into per-core build slices in process, runs the full pre-flight (schema validation, SoC
>   caps, hw_info header) and delegates to `west build` for the real
>   SoM `board.yaml` names; there is no separate `--board`/`--core`
>   selector, the target comes from the project itself.  This is the headline
>   [README Quickstart](../README.md#quickstart) — if you just want
>   a hello-world running in two minutes, start there. As of `tan-cli`
>   [v0.5.0](https://github.com/alplabai/tan-cli/releases/tag/v0.5.0) (current
>   release: [v0.6.0](https://github.com/alplabai/tan-cli/releases/tag/v0.6.0)),
>   the published release installer (`curl -fsSL
>   https://raw.githubusercontent.com/alplabai/tan-cli/main/install.sh | sh`
>   on Linux/macOS, `irm
>   https://raw.githubusercontent.com/alplabai/tan-cli/main/install.ps1 | iex`
>   on Windows) installs the real
>   Python `tan` directly — it no longer resolves the frozen Rust v0.4.1
>   release. Four prebuilt archives ship (Windows x64, Linux x64 glibc, macOS
>   x64/arm64); other hosts install from source. Most users should just run
>   the release installer above and skip the "fastest path" block below —
>   this walkthrough's own source-build steps exist to exercise the exact
>   clone-and-build path this repo's own CI validates (and are how you'd
>   pick up a `tan-cli` fix that hasn't been tagged yet), not because the
>   release is behind. Alp's `tan` is
>   not distributed on PyPI, and the bare name `tan` there belongs to an
>   unrelated project (`200` for it: `tan` v23.7.0, "The compromising code
>   formatter") -- `pip install tan` does not get you this tool. `alp-tan`
>   is not registered there either (`404` for it, not a reservation
>   placeholder).
> - **Native Python commands** — `tan
>   init` scaffolds a project, `tan validate` checks a `board.yaml`,
>   `tan generate --target zephyr-conf` (one of twelve supported targets
>   — see [`docs/cli.md`](cli.md) for the full list) regenerates a
>   single build artefact, plus `tan monitor` / `tan model` /
>   `tan new-som` / `tan explain` / `tan faultdecode` / `tan doctor`.
>   Only `migrate`, `lock`, and `quality` still forward to west commands.
>   The full verb reference lives in [`docs/cli.md`](cli.md).
>
> Every `board.yaml`-driven `tan build --project <app-dir>` runs
> through the same loader and validator, whichever real SoM the
> project targets.  The surviving west-extension commands (`west
> alp-migrate`, `west alp-lock`, `west alp-quality`, `west alp-emit`)
> are unaffected by the build-executor move.

If you'd rather skim, here's the source-build path in one block (the
release installer above is the faster route if you just want the tool —
this is the clone-and-build path CI itself exercises):

> Needs `git` and Python 3.12+ already on PATH -- a from-scratch host (a
> bare container, a fresh VM) needs those installed first; see the
> per-platform one-liners under "1. Prerequisites" below
> (`sudo apt install -y git curl` on Debian/Ubuntu).

```bash
mkdir alp-workspace && cd alp-workspace
git clone https://github.com/alplabai/alp-sdk
cd alp-sdk
git clone --branch dev https://github.com/alplabai/tan-cli ../../tan-cli
python3 -m venv ../../tan-cli/.venv
../../tan-cli/.venv/bin/python -m pip install ../../tan-cli/python
export PATH="$PWD/../../tan-cli/.venv/bin:$PATH"
tan bootstrap --sdk-root "$PWD"
tan build --project examples/peripheral-io/gpio-button-led --sdk-root "$PWD"
```

- The checkout goes into an empty folder, because `tan bootstrap` builds the
  west workspace around it.
- `tan bootstrap` runs once per host. It installs west, the Zephyr workspace,
  the Python packages and the `arm-zephyr-eabi` cross toolchain pinned in
  [`metadata/toolchains.json`](../metadata/toolchains.json).
- `tan build` takes `--sdk-root` because `tan sdk install` and
  `tan sdk switch` are not ported yet.

The build is for the example's real SoM (E1M-AEN801). Flash it and open a
serial monitor to see output like:

```text
[gpio] init button=BOARD_PIN_ENCODER_SW, led=BOARD_PIN_LED_RED
...
[gpio] done
```

`tan bootstrap` is the canonical fresh-clone setup and runs natively on
Linux, macOS, **and Windows** (PowerShell) for the Zephyr-on-M workflow this
walkthrough uses -- it no longer shells out to `bootstrap.sh` (that POSIX-only
refusal was retired; see tan-cli's `bootstrap.windows-unsupported` issue code,
now reserved-but-unused). Only the Yocto/A-class path needs WSL2 (Ubuntu); see
[`docs/cross-platform-setup.md`](cross-platform-setup.md) §4/§5 for the native
Windows walkthrough and the Yocto/WSL2 split. Python Tan performs the
bootstrap phases from the SDK's `metadata/bootstrap.json` on every host: it
creates the Zephyr workspace one level up from `alp-sdk/` (or under
`--workspace <dir>`, relocating the checkout there first if needed), runs
`west update --narrow`, installs the Zephyr Python dependencies and SDK
extras, and reports any missing host prerequisites. It also installs the
pinned Zephyr SDK with the `arm-zephyr-eabi` toolchain into
`~/.alp/toolchains/` (a download of a few hundred MB), where `tan build`
finds it without any environment variable. On native Windows that step needs
7-Zip on PATH.

The Zephyr packages installed are the ones that building, signing, flashing
and running `twister` need (Zephyr's `requirements-base.txt` plus a few
extras). Zephyr's optional tools, such as `pyocd`, `gcovr` and `spsdk`, are
not included; install one into the workspace venv when you need it, for
example `pip install pyocd`.

`scripts/bootstrap.sh` (and its PowerShell twin `scripts/bootstrap.ps1`
-- see [`docs/cross-platform-setup.md`](cross-platform-setup.md) §4)
sets up the same workspace without `tan`, which is what CI and a host that
has no `tan` yet use.  It does not install the cross toolchain: add that by
hand as section 1 shows.  Use `tan bootstrap` when you can. It is the
SDK's documented user command surface (ADR
[0020](adr/0020-sdk-owns-build-execution.md)) and the only one of the two
that sets up everything a build needs.

Note the venv is **not** something you activate by hand for a build:
the build plan carries the per-slice `PATH` additions, so `tan build`
resolves `west` itself.

To run `west build` yourself, activate the venv first, and then tell Zephyr
where `tan bootstrap` put the toolchain. Zephyr does not search
`~/.alp/toolchains/`; only `tan build` does. From the `alp-sdk` checkout:

```bash
source ../.venv/bin/activate
export ZEPHYR_SDK_INSTALL_DIR="$HOME/.alp/toolchains/zephyr-sdk-1.0.1-arm-zephyr-eabi"
```

In Windows PowerShell:

```powershell
..\.venv\Scripts\Activate.ps1
$env:ZEPHYR_SDK_INSTALL_DIR = "$HOME\.alp\toolchains\zephyr-sdk-1.0.1-arm-zephyr-eabi"
```

`tan build` validates the example's `board.yaml` with Tan's relocated planner,
generates the build-time config from it, and
delegates to `west build`.  The rest of this document explains *why*
each step is what it is so you can adapt it to your own project.

For a full local verification pass (everything CI runs short of
real-hardware HIL), see [`docs/testing.md`](testing.md):

```bash
bash scripts/test-all.sh
```

## Linux / Yocto path — start here

Everything below targets the **Zephyr / MCU side**: M-class cores
plus `native_sim` on your host.  If you came here for the **Linux
side** of a V2N / V2N-M1 SoM — a kernel + root filesystem for the
Cortex-A55 cluster — that is a separate flow with different
constraints, worth knowing before you allocate an afternoon:

- **The Renesas BSP is license-gated.**  The build consumes the
  RZ/V2N AI SDK BSP Source Code package (v8.00; take the file name from your Renesas download page),
  fetched from your own Renesas account.  alp-sdk does not (and
  cannot) redistribute it.
- **Disk + host:** budget **~60 GB free** and a **Linux host or
  WSL2 Ubuntu** — Yocto does not build on native Windows or macOS.
- The bootloader is production-flashed by Alp Lab; you build only
  kernel + rootfs.

Start at [`docs/build-yocto-v2n.md`](build-yocto-v2n.md) for the
V2N-specific BSP / deploy / verification detail, and
[`meta-alp-sdk/README.md`](../meta-alp-sdk/README.md) for the layer
assembly.  The Zephyr sections below still apply to the same SoM's
M33 core — the two paths coexist on one module.

## 1. Prerequisites

The SDK is supported on **macOS**, **Windows**, and **Linux** --
pick whichever you already have.  Tooling versions are identical
across hosts for `native_sim` and day-to-day iteration; real-silicon
Zephyr builds are the one platform-specific exception, and only on
Intel Macs (see below).

**Intel Macs can build and run `native_sim`** (host-toolchain build,
no Zephyr SDK involved) **but not real-silicon Zephyr images or
`tan build`.**  The pinned Zephyr SDK ships no `macos-x86_64` host
build (dropped in `1.0.0`; `macos-aarch64` is not a substitute --
Rosetta translates x86_64 *for* Apple Silicon, not the reverse, and
macOS has no WSL2 fallback).  Real-silicon builds need a Linux host
instead -- see
[`docs/cross-platform-setup.md`](cross-platform-setup.md).

| Tool        | Version          | Notes                                                    |
|-------------|------------------|----------------------------------------------------------|
| Zephyr      | v4.5.0 (stable)  | Pinned by `west.yml`; see [`docs/zephyr-version-policy.md`](zephyr-version-policy.md). |
| Python      | 3.10+ for SDK bootstrap tools; 3.12+ for current Tan source and Zephyr builds | 3.10 is `bootstrap.sh`/`.ps1`'s and `pyproject.toml`'s support **floor**. The Python Tan port and Zephyr v4.5.0's `cmake/modules/python.cmake` require 3.12, so use 3.12+ for the documented end-to-end path; see [`docs/cross-platform-setup.md`](cross-platform-setup.md) §1.1. Dev/CI standardise on the repo-root `.python-version` **pin** (currently 3.12). |
| Python deps | `pyyaml`, `jsonschema`, `imgtool` | All installed by `scripts/bootstrap.sh`; manual install: `pip install pyyaml jsonschema imgtool`. |
| CMake       | 3.28+            | Zephyr v4.5.0 refuses to configure with an older CMake (`prerequisites.cmakeMinVersion` in `metadata/bootstrap.json`). Ubuntu 22.04's apt CMake is 3.22 -- use `pip install cmake` or the Kitware APT repo there. |
| C compiler  | GCC 11+ / Clang 14+ | `native_sim` builds; cross-toolchain for real silicon. |
| west        | 1.2+             | `pip install west` if your distro doesn't ship it.       |

Per-platform install one-liners follow.  On macOS and Linux they leave out
`pip3 install west`: bootstrap installs west into the workspace venv, and
a system-wide `pip3 install` fails outright with Homebrew's Python 3.12 and
on Ubuntu 24.04 (PEP 668, externally managed environment).

macOS (Homebrew):

```bash
brew install cmake ninja python git curl
```

Linux (Debian / Ubuntu):

```bash
sudo apt install -y cmake ninja-build python3 python3-pip python3-venv git curl xz-utils wget
```

`scripts/bootstrap.sh` refuses to run on Linux without `xz-utils` and
`wget`: GNU tar runs a standalone `/usr/bin/xz` to unpack the Zephyr SDK
archive, and the SDK's own `setup.sh` checks for `wget` (issue #949).

Windows, with PowerShell:

```powershell
winget install -e --id Kitware.CMake
winget install -e --id Ninja-build.Ninja
winget install -e --id Python.Python.3.12
winget install -e --id 7zip.7zip
pip install west
```

If `7z` is not found in a new PowerShell window afterwards, add
`C:\Program Files\7-Zip` to PATH.

Windows, with WSL2 (then use the Linux instructions inside Ubuntu):

```powershell
wsl --install -d Ubuntu
```

**Verify your setup first.** Before building anything, run Tan's read-only
build/flash readiness preflight. It checks the SDK and project, the resolved
west/Zephyr workspace and pin, the effective Python floor, host prerequisites,
the Zephyr SDK, and programming tools. Each problem includes a fix hint:

```bash
tan doctor
```

Add `--format json` for a machine-readable report.

It is HW-free (no build and no flash), so it is safe to run anytime. An
unhealthy environment exits 4. `--build` remains accepted for compatibility
with v0.4 callers but no longer changes the checklist. As of tan v0.6.0,
interactive `--fix` (it needs a TTY on both stdin and
stderr) can run manifest remedies: a remedy that needs no elevation (macOS
`brew`, Windows `winget`) runs for any caller; a `sudo`-prefixed remedy
(Linux `apt`/`dnf`) is refused with the command printed to run by hand for
a non-root caller, and has the literal `sudo ` prefix stripped and the rest
run for a caller who is already root; and without a TTY there are no
repairs.

Every `west build` needs Ninja, so install it before continuing if the report
cannot find it:

| Host    | Command                                      |
|---------|----------------------------------------------|
| Linux   | `sudo apt-get install -y ninja-build`        |
| macOS   | `brew install ninja`                         |
| Windows | `winget install -e --id Ninja-build.Ninja`   |

See [`docs/cli.md`](cli.md#tan-doctor) for the
current check contract and [`docs/troubleshooting.md`](troubleshooting.md) for
the failures each check prevents.

Real-silicon builds also need a JTAG / SWD probe matching your board, and
the Zephyr SDK toolchain.  Its pinned version/URL/sha256 live in
[`metadata/toolchains.json`](../metadata/toolchains.json), the
single source (see `docs/zephyr-version-policy.md`).

**`tan bootstrap` installs the toolchain. If you ran it, skip this step.**
Install it by hand only if you used `scripts/bootstrap.sh` /
`scripts/bootstrap.ps1` instead, or on arm64 Linux, where `tan bootstrap`
skips it.  An Intel Mac or an arm64 Windows PC has no Zephyr SDK build at
this version, so build on an x86_64 Linux host.  `west` lives in
the workspace venv, so activate that first.  From the west workspace's
top-level directory (the alp-sdk checkout's parent):

```bash
source .venv/bin/activate
west sdk install --gnu-toolchains arm-zephyr-eabi --no-hosttools \
    --install-dir "$PWD/zephyr-sdk"
export ZEPHYR_SDK_INSTALL_DIR="$PWD/zephyr-sdk"
```

In Windows PowerShell:

```powershell
.venv\Scripts\Activate.ps1
west sdk install --gnu-toolchains arm-zephyr-eabi --no-hosttools --install-dir "$PWD\zephyr-sdk"
$env:ZEPHYR_SDK_INSTALL_DIR = "$PWD\zephyr-sdk"
```

Select the alp-sdk checkout with `--sdk-root` when you build:

```bash
tan build --project <app-dir> --sdk-root <path-to-this-alp-sdk-checkout>
```

Python Tan resolves SDKs in this order: `--sdk-root`, the project's
`.alp/sdk-path`, a sibling checkout, then `ALP_SDK_ROOT`. `tan sdk install` and
`tan sdk switch` currently refuse with `sdk.not-ported`; do not use the old
persistent-selection commands during the port. See
[`docs/boards/e1m-evk.md`](boards/e1m-evk.md) for the EVK's wiring.

> **Note for Windows users.**  The repo's `.gitattributes` pins
> LF on every source file -- a fresh clone gets identical bytes
> on PowerShell, WSL, and macOS / Linux, so clang-format-diff CI
> doesn't trip on a Windows checkout.

## 2. Two consumer paths

alp-sdk is standalone — nothing in this walkthrough requires
alp-studio.  Both consumer paths below are first-class; pick
whichever fits.  ADR
[0001](adr/0001-wrapper-on-top-of-zephyr.md) explains the
rationale.

### 2.1 Standalone (this walkthrough)

You write Zephyr / Yocto / bare-metal app code directly against
`<alp/...>` headers.  Pick instance IDs from the pinout namespace
for your form factor: `<alp/e1m_pinout.h>` exposes E1M IDs such as
`ALP_E1M_I2C0` / `ALP_E1M_PWM3`; `<alp/e1m_x_pinout.h>` exposes
the parallel E1M-X IDs such as `ALP_E1M_X_I2C0` /
`ALP_E1M_X_PWM3`.  Your app stays portable within that form factor
and SoM family.  The rest of this document covers this path.

### 2.2 alp-studio codegen (optional, on top of alp-sdk)

alp-studio is a consumer that sits on top of alp-sdk: its pin
allocator reads the SoM preset + `pad_routes:` from this repo's
`metadata/e1m_modules/<SKU>.yaml`, ingests block manifests, and
emits the same `<alp/...>` calls you'd write by hand.  Switching
to studio at any point is non-destructive — your standalone app
keeps working alongside the studio-generated code.  See
`alplabai/alp-studio` (not a public GitHub repo).

## 3. Set up a Zephyr workspace

**`tan bootstrap` does everything in this section. If you ran it, go to
section 4.**  The steps below set the workspace up by hand; the last one
adds the toolchain.

The SDK is a Zephyr **module** — your build pulls Zephyr,
modules, and the SDK in one go via `west`.  The steps use a virtual
environment, because a system-wide `pip3 install` is refused on
Ubuntu 24.04 and with Homebrew's Python (see §1).  In Windows PowerShell,
create it with `python -m venv .venv` and activate it with
`.venv\Scripts\Activate.ps1`:

```bash
mkdir alp-workspace && cd alp-workspace
python3 -m venv .venv
source .venv/bin/activate
pip install west
west init -m https://github.com/alplabai/alp-sdk
west update --narrow -o=--depth=1
pip install -r zephyr/scripts/requirements-base.txt jsonschema imgtool
west zephyr-export
```

Keep that order: `west zephyr-export` imports `jsonschema` and fails
without it.  Activate the environment again in each new shell.  The
environment needs Python 3.12 or newer: check `python3 --version` first,
and if it is older (macOS ships its own), create the environment with a
versioned command such as `python3.12 -m venv .venv`.

After this:

- `alp-workspace/zephyr/`    Zephyr v4.5.0 (pinned via the SDK's `west.yml`).
- `alp-workspace/modules/`   Zephyr's standard modules (HAL, libs).
- `alp-workspace/alp-sdk/`   This repo, mounted as a Zephyr module.

`west update --narrow -o=--depth=1` keeps the clone shallow —
saves ~30 GB of unrelated git history.

The steps above get you Zephyr itself, not a cross toolchain — every
example below targets a real SoM, so install the Zephyr SDK's
`arm-zephyr-eabi` too (one-time, still from `alp-workspace` with the
virtual environment active; section 1 has the PowerShell form):

```bash
west sdk install --gnu-toolchains arm-zephyr-eabi --no-hosttools \
    --install-dir "$PWD/zephyr-sdk"
export ZEPHYR_SDK_INSTALL_DIR="$PWD/zephyr-sdk"
```

Importing alp-sdk via `west init -m` also surfaces the SDK's
surviving west-extension commands — `west alp-migrate` (board.yaml
schema migration), `west alp-lock` (dependency lockfile), `west
alp-quality` (the quality-task registry), and `west alp-emit` (the
read-only artefact inspector), all registered via
`scripts/west-commands.yml`.  Building is not one of them: the rest
of this walkthrough uses the standalone `tan` CLI
([`alplabai/tan-cli`](https://github.com/alplabai/tan-cli)), which
plans from alp-sdk's metadata in process and drives `west build` itself.
alp-sdk's `alp_orchestrate --emit build-plan` remains the reference/parity
producer. See [`docs/cli.md`](cli.md) for the full Tan verb reference.

## 4. First build: the GPIO example

Every example in `examples/` carries a **`board.yaml`** — the
single declarative file the loader compiles into Kconfig
fragments, DTS overlays, and the build-time hw_info header.  `tan
build` does the pre-flight + delegates to `west build`:

```bash
cd alp-workspace
tan build --project alp-sdk/examples/peripheral-io/gpio-button-led \
    --sdk-root "$PWD/alp-sdk"
```

`--sdk-root` selects the checkout for this invocation. A committed
`.alp/sdk-path` can provide the same project-local selection when you control
the application repository.

What this does:

- `--project alp-sdk/examples/peripheral-io/gpio-button-led` — the
  application directory.  Each example under `examples/` ships a
  `board.yaml` + an empty `prj.conf` + a plain CMakeLists.txt; `tan`
  runs the loader and hands the generated `alp.conf` to the build.  See
  [`docs/board-config-schema.md`](board-config-schema.md) for the
  schema.
- The target comes entirely from that `board.yaml` — there is no
  `--board` selector.  This example's `board.yaml` targets a real
  SoM (`E1M-AEN801`), so this build cross-compiles and needs the
  Zephyr SDK toolchain pinned in
  [`metadata/toolchains.json`](../metadata/toolchains.json).
  `board.yaml`'s `som.sku` is pattern-locked to real SoM SKUs
  (`metadata/schemas/board.schema.json`) — `native_sim` is not a
  `board.yaml` target; it's reached through twister /
  `testcase.yaml`'s `platform_allow`, a separate mechanism.

`tan build` walks four steps under the hood, driven by Tan's relocated
in-process planner. The SDK's `alp_orchestrate --emit build-plan` path is kept
as its reference/parity producer:

1. **Validates** the app's `board.yaml` (schema + SoM SKU preset +
   board preset + `hw_rev` / SDK-version compatibility window) — run
   `tan validate` first for the full check, including the advisory
   `peripherals:` vs SoC caps cross-check; `tan build` plans in-process
   and never spawns the SDK validator.
2. **Materialises** every generated artefact the plan carries,
   including the build-time hw_info header at
   `<build>/generated/alp_hw_info_build.h` so apps that include
   it pick up the `ALP_HW_BUILD_*` macros.
3. **Sets** `EXTRA_ZEPHYR_MODULES` + `ALP_SDK_ROOT` (plus any
   `envAppendPath` entries the plan carries) so the application's
   CMakeLists.txt resolves the SDK without per-customer overrides.
4. **Delegates** to `west build`, then — for a `native_sim` target —
   runs the produced binary (`build/native_sim/zephyr/zephyr.exe`)
   directly and streams its stdout; no separate `tan run` step is
   needed.

The application image builds at `-O2` (`CONFIG_SPEED_OPTIMIZATIONS`), not
Zephyr's `-Os`: alp-sdk makes speed the default for every image that enables
the SDK (#3205). MCUboot keeps `-Os`. To build an app for size instead, add
`CONFIG_SIZE_OPTIMIZATIONS=y` to its `prj.conf` (or `optimization: size` under
the core's `build:` block in `board.yaml`; see
[`board-config-features.md`](board-config-features.md#per-slice-build-choices-coresidbuild--cache--runtime)).

This example targets real silicon, so `tan build` above only cross-compiles
it (step 4's "runs the produced binary" applies to a `native_sim` target,
not this one) — flash it and open a serial monitor to see illustrative
output like this (exact ordering/timing may vary):

```
*** Booting Zephyr OS build v4.5.0 ***
[gpio] init button=BOARD_PIN_ENCODER_SW, led=BOARD_PIN_LED_RED
[gpio] led=0 status=0
[gpio] led=1 status=0
[gpio] led=0 status=0
[gpio] led=1 status=0
[gpio] is_pressed -> status=0 pressed=1
[gpio] done
```

`status=0` means `ALP_OK`.  `pressed=1` is gpio_emul's default
"input is low" report; on a real button it depends on the
press state.

## 5. Read the example

Open `alp-sdk/examples/peripheral-io/gpio-button-led/src/main.c`.  Every
example app is annotated as teaching material — the comments
spell out:

- What each `alp_*_open` config field means and what the alternative
  values would do.
- Why specific values were chosen (timing, geometry, mode).
- What `alp_last_error()` returns on each failure mode.
- Lifecycle expectations of `*_close`.

Read the `gpio-button-led` example through, then look at
`<alp/blocks/button_led.h>` to see what API the example is
calling into.  The button_led helper (`alp_button_led_*`) is
SDK-level; the underlying primitives (`alp_gpio_*`) are in
`<alp/peripheral.h>`.

## 6. Run more examples

Every wrapped peripheral has a corresponding example:

```bash
for ex in peripheral-io/pwm-led-fade peripheral-io/adc-voltmeter \
          peripheral-io/i2c-scanner peripheral-io/spi-loopback \
          peripheral-io/uart-echo peripheral-io/uart-rx-ringbuf \
          peripheral-io/can-loopback peripheral-io/qenc-readout \
          power-timing/counter-alarm power-timing/rtc-clock \
          power-timing/wdt-feed audio/i2s-tone; do
    tan build --sdk-root "$PWD/alp-sdk" --project alp-sdk/examples/$ex
done
```

`--sdk-root` applies to each invocation, so the loop needs no persistent
per-project pointer.

On `native_sim` most peripherals don't have emul controllers
(only I²C / SPI / GPIO / UART do).  The examples that target
unwrapped peripherals exit after printing the
`alp_last_error()` diagnostic — that's expected and proves the
wrapper plumbing compiles + links cleanly.

## 6.5. Pull in a curated third-party library

Need a GUI, DSP, or serialization library?  Add one line to your
project's `board.yaml` — the top-level `libraries:` key (ADR 0018):

```yaml
som:
  sku: E1M-AEN801
libraries: [lvgl, cmsis-dsp]   # curated third-party libraries
cores:
  m55_hp:
    app: ./src
```

Each name resolves to a manifest under
[`metadata/libraries/`](../metadata/libraries/); the loader emits the
right wiring per OS (Zephyr `CONFIG_LVGL=y` in `alp.conf`, Yocto
`IMAGE_INSTALL` for the A-cores, …) and refuses a library the target
can't run, naming the failing constraint.  Check what's selected and
whether it's compatible — run this from *your project's* directory
(the one containing the `board.yaml` above): the `libraries` line only
appears when `doctor` is run where it can find that `board.yaml`:

```bash
cd <your-project-dir>
tan doctor
```

The `libraries` line reports each library's tier, licence and fit.

`doctor`'s library check only handles the bare-string `libraries: [name,
...]` form shown above today; the dict form (`- name: lvgl` / `cores:
[...]`, also schema-valid and what several in-tree examples use) currently
makes it abort with an uncaught error instead of reporting — a `doctor.py`
fix, not a docs one, tracked separately.

The curated set today: `lvgl`, `cmsis-dsp`, `cmsis-nn`, `nanopb`,
`zcbor`, `modbus` (all Tier A), plus a growing Tier B (recipe-only) set
including `cmsis-stream`, `cmsis-cv`, and `arm-2d`.  See
[`metadata/libraries/README.md`](../metadata/libraries/) for
the full list and how to add one.

## 7. Targeting real silicon

Real board files ship in-tree under [`zephyr/boards/alp/`](../zephyr/boards/alp/)
(exposed via `zephyr/module.yml`'s `board_root: zephyr` — no external
repo to wait on).  There is no `--board` flag: the target comes from
the project's `board.yaml` `som.sku` field, which `tan build` resolves
to the qualified Zephyr board string for you.  Point `board.yaml` at
E1M-AEN801 (Alif Ensemble E8, M55-HE) —

```yaml
som:
  sku: E1M-AEN801
```

— then build and flash the same way:

```bash
tan build --project alp-sdk/examples/peripheral-io/gpio-button-led
tan flash alp-sdk/examples/peripheral-io/gpio-button-led
```

or point it at E1M-V2N101 (Renesas RZ/V2N, Cortex-M33 system manager)
instead:

```yaml
som:
  sku: E1M-V2N101
```

```bash
tan build --project alp-sdk/examples/peripheral-io/gpio-button-led
tan flash alp-sdk/examples/peripheral-io/gpio-button-led
```

Once the board is running, `tan monitor --port <port>` opens its
serial console (run it portless to list the host's serial ports;
`--baud` overrides the 115200 default) — `tan monitor` never builds
anything, so it's unaffected by the executor split.  See
[`docs/cli.md`](cli.md) for `tan`'s full verb reference.

Each example's `boards/` directory has an overlay that maps
the example's `alp,pin-array` slots to specific EVK pins.  The
overlay applies automatically when you build for the matching
board.

For SoMs without an EVK board file yet, write your own:

1. Create a board file in-tree under
   [`zephyr/boards/alp/`](../zephyr/boards/alp/) (or a private
   board layer) — `zephyr/module.yml`'s `board_root: zephyr`
   exposes it to Zephyr's board scanner without any external repo.
2. Define the `alp,pin-array` node + `alp-i2cN` / `alp-spiN` /
   `alp-pwmN` / etc. aliases in your board's DTS.
3. Add a `boards/<your_board>.overlay` to the example with any
   board-specific pin remapping.

`docs/porting-new-som.md` covers the full porting checklist.

### Building with Clang/LLVM (AEN)

Status: experimental, not the default yet (#3200).  GCC
(`arm-zephyr-eabi`) stays the default and the reference build.  The
measurements behind the switch are published in
[bench/cpu-benchmarks.md](bench/cpu-benchmarks.md).

The Zephyr SDK 1.0.1 ships Clang 19 next to GCC, as a separate
`toolchain_llvm_<host>` archive that extracts to `<sdk>/llvm/`.  Its
URL, size and sha256 are pinned in
[`metadata/toolchains.json`](../metadata/toolchains.json) as the
`llvm-toolchain` rows (ADR 0021, 2026-12-20 Amendment).  `tan
bootstrap` does not install it yet, so add it to a Zephyr SDK 1.0.1
install yourself before building with Clang:

1. In `metadata/toolchains.json`, find the `llvm-toolchain` row for your
   host (`linux-x86_64`, `windows-x86_64` or `macos-aarch64`) and
   download `zephyrSdk.baseUrl` followed by that row's `filename`, for
   example
   `https://github.com/zephyrproject-rtos/sdk-ng/releases/download/v1.0.1/toolchain_llvm_linux-x86_64.tar.xz`.
2. Check the archive against the row's `sha256` before extracting it,
   and stop if they differ:

   | Host    | Command                                                           |
   |---------|-------------------------------------------------------------------|
   | Linux   | `sha256sum toolchain_llvm_linux-x86_64.tar.xz`                    |
   | macOS   | `shasum -a 256 toolchain_llvm_macos-aarch64.tar.xz`               |
   | Windows | `Get-FileHash -Algorithm SHA256 toolchain_llvm_windows-x86_64.7z` |

3. Extract it in the SDK root so the result is `<sdk>/llvm/` next to
   `<sdk>/gnu/`, for example
   `tar -xJf toolchain_llvm_linux-x86_64.tar.xz -C "$ZEPHYR_SDK_INSTALL_DIR"`
   (on Windows, `7z x toolchain_llvm_windows-x86_64.7z -o<sdk>`).

Use a Zephyr SDK you installed yourself (for example with `west sdk
install` as in section 1) and point `ZEPHYR_SDK_INSTALL_DIR` at it.  Do
not add `llvm/` to tan's own store
(`~/.alp/toolchains/zephyr-sdk-1.0.1-arm-zephyr-eabi/`): `tan bootstrap`
deletes and recreates that directory whenever its install goes stale
(with tan 0.9.0-rc2 or later, when a row it installs for this host
changes; with an older tan, when any byte of
`metadata/toolchains.json` changes), and a hand-added `llvm/` there is
lost.

Select Clang for the whole build through Zephyr's `<variant>/<compiler>`
form of the toolchain variable:

```bash
ZEPHYR_TOOLCHAIN_VARIANT=zephyr/llvm tan build --project alp-sdk/examples/peripheral-io/gpio-button-led
```

Zephyr also reads the same choice as the CMake definition
`TOOLCHAIN_VARIANT_COMPILER=llvm` (with `ZEPHYR_TOOLCHAIN_VARIANT=zephyr`),
which `tan build` passes through with its `-D` option.

For a `board.yaml` project, select Clang in `board.yaml` instead, once for
the whole project:

```yaml
build:
  compiler: llvm        # gnu (default) | llvm
```

Every Zephyr core of the project then builds with Clang; Yocto and
bare-metal cores ignore the field.  There is no per-core choice: cores
that share structures over IPC must agree on their C ABI, and one compiler
for the whole project guarantees it.  The build plan passes the variant to
each core's application image only
(`-D<app_image>_ZEPHYR_TOOLCHAIN_VARIANT=zephyr/llvm` under sysbuild), so
MCUboot stays on GCC.  Every Zephyr core also gets
`-DALP_REQUESTED_COMPILER=gnu` or `=llvm`, and the configure fails if the
image ended up on the other compiler, for example a build directory that
still holds Clang after you switched back to `gnu` (rebuild with
`--pristine`).  A sysbuild image other than the application that ends up
on Clang also fails; `-DALP_SKIP_COMPILER_CHECK=ON` skips that check.
With `gnu` (or no request), native_sim's host compiler is not checked, and
a compiler other than GCC or Clang (armclang, IAR) only gets a CMake
warning that alp-sdk's check does not cover it.
`toolchain: llvm` is refused: `toolchain` names the target
(`arm-zephyr-eabi`), not the compiler.  `build.compiler` needs tan
0.9.0-rc4 or later: an older `tan build` ignores it and builds with GCC,
and refuses a plan from `python -m alp_orchestrate --emit build-plan`
passed with `--plan-from` (`build.plan-token-unresolved`, #3223).

Setting `ZEPHYR_TOOLCHAIN_VARIANT=zephyr/llvm` in the environment moves
every image to Clang, so a sysbuild build with MCUboot now fails its
configure on the MCUboot image.  Use `build.compiler: llvm` there.  No
AEN, V2N or V2M board target builds TF-M (Zephyr builds TF-M only for a
non-secure `/ns` board target, and these boards have none).

What to know before you use it:

- **Enum size.**  GCC for Arm makes an enum only as large as its values
  need; Clang makes every enum 4 bytes.  alp-sdk adds `-fshort-enums`
  to every Clang Cortex-M build (from the alp-sdk Zephyr module's
  `zephyr/cmake/` directory) so its objects match GCC-built prebuilt
  libraries such as hal_alif's `libisp_gcc.a`.  The LLVM toolchain's own
  C and C++ libraries are built with 4-byte enums; the comment in that
  CMake file records what was checked.  After every link, GCC or Clang,
  the build reads each linked object's enum size and fails, naming the
  object and deleting the image files, when one is not packed: typically
  a library you prebuilt with Clang without `-fshort-enums`.  Rebuild it
  with `-fshort-enums`.  If you checked that none of its enums cross into
  your code, allow its file name instead; the value is a CMake regex
  matched against the file name, so anchor it with `^` and `$` or it
  also allows `libfoo.a.bak` and `mylibfoo.a`.  The double quotes keep
  `^` and `$` literal in bash, cmd and PowerShell alike:

  ```sh
  tan build -D "ALP_ENUM_SIZE_ALLOW_EXTRA=^libfoo[.]a$"
  ```

  `tan build -D ALP_SKIP_ENUM_SIZE_CHECK=ON` skips the check.  Both are
  CMake cache variables, so `west build ... -- -DALP_SKIP_ENUM_SIZE_CHECK=ON`
  works too.  With LTO (`build.lto: true`) a Clang build cannot check
  prebuilt LLVM bitcode inputs, which carry no enum size, and prints a
  warning saying so; prebuilt ELF objects and archives are still checked.
- **Orphan sections.**  The link keeps Zephyr's
  `--orphan-handling=warn`.  lld always reports `.symtab`, `.strtab`
  and `.shstrtab` (and, in C++ images, `__lcxx_override`) as orphans,
  which is harmless.  Any other `is being placed in` line in the link
  output means a section no linker script rule names: check it, it may
  be a DMA buffer outside the memory it needs.
- **MCUboot** stays on GCC; the alp-sdk Zephyr module fails the
  configure of an MCUboot image that ended up on Clang.
- **Image size.**  A Clang image is larger than the same image built
  with GCC.  Two causes were measured on `examples/aen/aen-evk-demo`
  for the M55-HE: the picolibc that ships with the Zephyr SDK's LLVM
  toolchain, and Clang's code generation.  An image linked into the
  256 KB ITCM can therefore fit with GCC and overflow `FLASH` with
  Clang.  `aen-evk-demo`, `aen-trace-runner` and
  `aen-trace-runner/hp_vision` did, by 10216-30900 B, and so did
  `ai-object-detection-realtime` on the RZ/V2N CM33, by 37509 B of
  its RAM-resident image, and `edgeai-vision-aen` on the M55-HP.  Each now
  defaults to `CONFIG_SIZE_OPTIMIZATIONS_AGGRESSIVE` (`-Oz`) when
  Clang builds it, in the example's own `Kconfig`, and keeps its GCC
  setting.  Do the same in your application if a Clang image does not
  fit:

  ```kconfig
  choice COMPILER_OPTIMIZATIONS
  	default SIZE_OPTIMIZATIONS_AGGRESSIVE if "$(TOOLCHAIN_VARIANT_COMPILER)" = "llvm" && !DEBUG && !COVERAGE
  endchoice

  source "Kconfig.zephyr"
  ```
- **Twister marks an lld overflow as an error.**  Twister recognises
  only the GNU ld overflow message, so it skips a GCC image that does
  not fit.  The same image built with Clang, overflowing in lld, is
  reported as an error.  Pass `--overflow-as-errors` to report both as
  errors, as the Clang CI job does.

## 8. Vendor licences when integrating against real silicon

The SDK itself ships under Apache-2.0 (see `LICENSE`).  Once you
target a specific silicon backend, you also pull source from the
vendor's public SDK -- and each vendor's terms apply to that
source.  All three vendor SDKs in the v1.0 matrix are **publicly
source-visible on GitHub** with steady release cadences, but the
licence flavour differs.  Customer projects should be clear about
which licence applies to which subtree before shipping.

| Vendor       | SDK repo                                                                                | Latest tag        | Licence shape                                                                                                                                                                                                                                                            |
|--------------|------------------------------------------------------------------------------------------|-------------------|--------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| **Alif**     | [`alifsemi/sdk-alif`](https://github.com/alifsemi/sdk-alif) + 58 sibling repos           | v2.3.0-rc1        | Two-bucket: forks of upstream OSS keep upstream licensing (`zephyr_alif` / `hal_alif` / `cmsis_alif` / `mcuboot_alif` / `matter_alif` Apache-2.0; `meta-alif*` Yocto layers MIT).  Differentiating drivers (`sdk-alif`, `alif_dave2d-driver`, ML eval kit, ISP helpers) ride a **vendor-specific "Alif Semiconductor Software License Agreement"** -- source-visible but with Alif's terms. |
| **Renesas**  | [`renesas/rzv-fsp`](https://github.com/renesas/rzv-fsp)                                  | v3.1.0 (Mar 2025) | **BSD-3-Clause** for the MPU BSP / Board BSP / HAL / generic middleware (the parts the SDK consumes).  `rzv2n_evk` board support included.  A handful of pre-compiled middleware modules (e.g. `rm_zmod4xxx`) ship under Renesas's own software-licence agreement -- per-component table in the FSP repo's `LICENSE.md`.                                                                          |
| **DEEPX**    | [`DEEPX-AI`](https://github.com/DEEPX-AI) (30+ repos)                                    | dx_rt 2026-05-11   | Two-bucket: firmware images (`dx_fw`) Apache-2.0; model zoo (`dx-modelzoo`) MIT.  Runtime (`dx_rt`), app templates (`dx_app`), Linux PCIe driver (`dx_rt_npu_linux_driver`), Windows runtime (`dx_rt_windows`) **source-visible but customer-only** -- restricted to "customers supplied with DEEPX NPU".  Yocto recipes (`meta-deepx-m1`) have no LICENSE file -- ask DEEPX before redistributing. |

### What this means for *your* project

- **You can clone, study, and develop against** every repo above
  without signing anything -- they're all on public GitHub.
- **For shipping production firmware / Yocto images** that
  redistribute vendor source, check each component's licence
  text before stripping or relicensing.  The SDK's own
  Apache-2.0 sits cleanly on top of all three; what you have to
  manage is what *you* redistribute downstream.
- **`chips/deepx_dxm1/`** is our own Apache-2.0 thin host
  driver; it does *not* redistribute DEEPX runtime code.  When
  you flip `CONFIG_ALP_SDK_CHIP_DEEPX_DXM1=y` you become the
  party who fetches `dx_rt` from the DEEPX repo (as a DEEPX NPU
  customer) -- the SDK only links against headers.
- **The DRP-AI compiler toolchain (Renesas) + DEEPX
  meta-deepx-m1 LICENSE clarification** are still open
  vendor-side -- see [`docs/vendor-partnerships.md`](vendor-partnerships.md)
  for the current state.

The SDK's CI consumes only the permissively-licensed (Apache /
BSD / MIT) subtrees of each vendor SDK so the public build is
unencumbered.  Customer integrations that need the
vendor-licensed bits add them to their own west.yml / Yocto
recipes, not to ours.

### How each vendor SDK reaches your Zephyr build

The vendor SDKs land in your workspace through three different
paths.  Critically, **Alif is the exception** -- it does NOT
ship as a `hal_*` module inside Zephyr's manifest, so the
default `west update` skips it.

| Vendor   | Zephyr v4.4 import path                            | What you need to do                                                                                     |
|----------|----------------------------------------------------|---------------------------------------------------------------------------------------------------------|
| **Renesas (RZ/V)** | `hal_renesas` (in Zephyr's own west.yml)   | Nothing extra.  Our `name-allowlist` lets Zephyr import it; `drivers/rz/fsp/src/rzv/bsp/mcu/rzv2n/` is what the V2N + V2N-M1 paths consume. |
| **Alif (Ensemble)** | `hal_alif` (in our west.yml, from Alif's own GitHub) + upstream Zephyr `boards/alif/` | **Simpler than v3.7.**  HAL drivers come from `alifsemi/hal_alif v2.4.0` (Apache-2.0) which we pin as a top-level project — fetched on every `west update`.  Upstream Zephyr v4.4 also ships the stock Alif Ensemble board files under `boards/alif/` (`ensemble_e8_dk`, `ensemble_e1c_dk`, `balletto_b1_dk`) -- those target Alif's own EVKs, not the E1M board.  The AEN-specific board files (`alp_e1m_aen801_m55_he`, `alp_e1m_aen801_m55_hp`, `alp_e1m_aen803_m55_he`, `alp_e1m_aen803_m55_hp`, `alp_e1m_aen401_m55_hp`, `alp_e1m_aen601_m55_hp`) ship in-tree at [`zephyr/boards/alp/`](../zephyr/boards/alp/) -- no separate overlay or repo needed.  Two Alif drivers (`alif_dave2d-driver`, `alif_image-processing-lib`) are vendor-licensed and sit in the `vendor-sdks` opt-in group; enable when you need DAVE2D / Helium image kernels.  See `docs/vendor-partnerships.md` §Alif for the migration history. |
| **DEEPX (DX-M1)**  | Out of Zephyr scope (Linux-side runtime).  | The on-device NPU runs from a Linux PCIe driver, not a Zephyr backend.  `chips/deepx_dxm1/` is the **host-side** Zephyr code that brings up the M1 from the Renesas A55 cluster; `dx_rt` itself rides on Linux/Yocto.  See `examples/v2n/v2n-m1-deepx-inference/` and the customer-side integration notes in `docs/vendor-partnerships.md` §DEEPX. |

### Bare-metal / non-Zephyr customers

If you're not using Zephyr -- a bare-metal MCU build, a Yocto
image that talks directly to silicon, or a custom RTOS -- the
`vendor-sdks` group pins the bare-metal-side vendor source
trees + the Alif vendor-licensed drivers behind one
opt-in:

```bash
west update --group-filter +vendor-sdks
```

`modules/hal/alif/` is always there. The group adds
`modules/vendors/rzv-fsp/`, `modules/drivers/dave2d/` and
`modules/lib/aipl/`.

For Renesas the `vendor-sdks` pin (`rzv-fsp`)
duplicates `hal_renesas` --
intentional, so bare-metal customers don't have to dig through
Zephyr's module organisation.  The Alif vendor-licensed pieces
(`alif_dave2d-driver`, `alif_image-processing-lib`) are
distinct from the Apache-2.0 `hal_alif` -- they're only
fetched when a customer opts in to the `vendor-sdks` group.

## Reproducing a build with alp.lock

`west alp-lock` writes `alp.lock` — a deterministic, public-safe record of the
workspace's SDK version, west project pins, curated library versions, Python
requirements, and metadata digests. It contains no local paths or credentials.

**It is generated on demand, not committed (#1576).** `digests.metadata` is a
single hash over the whole `metadata/**` tree, so two PRs touching *different*
metadata files rewrote that one digest line from different bases and
conflicted on it by construction — the whole-tree hash carries no information
about which file changed, only that something did, so it couldn't tell two
non-conflicting edits apart. `build_lock` is a pure function of tracked files
(`scripts/alp_lock/__init__.py`), so any consumer can regenerate the identical
document from whichever commit they need it for. CI enforces that the
generator itself keeps working — `west alp-lock --check` now builds a lock in
memory and schema-validates it (nonzero on a broken generator or a
local/abs-path leak) rather than diffing against a tracked copy, because
there is no tracked copy to diff against.

A tagged **release still ships one**: `.github/workflows/release.yml`
generates `alp.lock` before packaging the source tarball and folds it into
the archive, so a consumer with only the tarball — not a git checkout — still
gets it without running the generator themselves.

`sdk.version` and the west pins lock the SDK identity you build against. The
lock no longer records an `sdk.revision` (#1615) — a git HEAD written into a
file that is then committed is stale the moment it lands — and every remaining
input is file-derived, so regenerating over an unchanged tree reproduces the
document byte for byte. A lock generated before that change still verifies
clean. For "which SDK commit produced *this artifact*", use the build receipt
(`scripts/build_receipt.py`), whose `source.sdkRevision` and `source.sdkDirty`
are resolved against a real build rather than baked into a committed file —
worth reaching for between release tags, where many commits share one
`sdk.version` and the lock's digests cover `metadata/**` but not `src/` or
`include/`. The lock does not yet pin resolved commit SHAs or toolchain
container identities (tracked follow-ups).

**Alp Platform pin (optional).** When the workspace is pinned to an Alp
Platform release with tan's platform command (tan 0.8.0 and later, shipping
with the 26.11 platform line), the lock gains
`"platform": {"version": "27.2.0", "manifestSha256": "<64 hex>"}`, the version
and the sha256 of the pin file `<west topdir>/.alp/platform.yaml` (no `.west/`
above the SDK: `<sdk root>/.alp/platform.yaml`). With no pin the key is absent
and existing locks verify unchanged. `verify_lock` reports a pin that was
added, removed or changed, plus a `platform.components.alp-sdk` entry when the
pin's `alp-sdk` version differs from `sdk.version`. The pin path is never
written into the lock, and a malformed pin (bad YAML, wrong `schema`, or a
version not in `YY.M.MICRO[-rcN]` form, e.g. zero-padded `27.02.0`) is a
`LockError`. Pinning a platform changes the SBOM serial, which is derived from
the whole lock.

To inspect a lock locally — e.g. to see what a release tarball would carry —
run `west alp-lock` (or `python3 scripts/west_commands/alp_lock.py
--workspace .`); it writes `./alp.lock`, which `.gitignore` keeps out of any
commit.

## 9. SoC capability validation

The SoC choice flows from `board.yaml`'s `som.sku` field
automatically (board.yaml, current since v0.6) — the loader
resolves the MPN to the silicon ref (`alif:ensemble:e8` for
`E1M-AEN801`) and emits the matching
`CONFIG_ALP_SOC_ALIF_ENSEMBLE_E8=y` line, so you never set it by
hand.  The validator also cross-checks every entry in
`peripherals:` against the SoC's `metadata/socs/<vendor>/<family>/<part>.json`
caps -- a board.yaml asking for `i2s` on a SoC that doesn't route
I²S is reported by `tan validate` as an `ALP-B010` **warning**
(`scripts/validate_board_yaml.py` still exits 0; the check is advisory
because SoC peripheral metadata is incomplete for some parts and some
peripherals are board-side). `tan build` does not re-run this
cross-check at all.

At runtime, the documented caps drive the per-`*_open` validation:
e.g. `alp_adc_open` with `resolution_bits = 16` on a 12-bit SoC
returns NULL with `alp_last_error() == ALP_ERR_OUT_OF_RANGE`.  See
ADR [0002](adr/0002-error-mechanism.md) for the diagnostic contract.

## 10. Editing in VS Code

Two complementary surfaces:

**The SDK's `.vscode/` config** (`extensions`, `settings`, `tasks`,
`c_cpp_properties`) is set up for Zephyr-module + plain-CMake
development.  See the "Using with VS Code" section in
[`README.md`](../README.md).

**The `alplabai.alp-sdk` extension** ([source: `alplabai/alp-sdk-vscode`](https://github.com/alplabai/alp-sdk-vscode))
adds schema-aware `board.yaml` editing (autocomplete on SKUs,
boards, libraries; inline diagnostics from `validate_board_yaml.py`
in the Problems panel), a GUI configurator panel with dropdowns
for supported SoM presets + boards, `tan` wrappers (build / flash /
run native_sim), per-OS dependency bootstrap, and a one-keypress
*Alp: Generate all* command for the four emit modes (`zephyr-conf`,
`dts-overlay`, `cmake-args`, `yocto-conf`).  Install from the
[VS Code Marketplace](https://marketplace.visualstudio.com/items?itemName=alplabai.alp-sdk)
for normal use.  To build from source instead (a separate repo --
there is no `vscode/` directory in alp-sdk itself):

```bash
git clone https://github.com/alplabai/alp-sdk-vscode && cd alp-sdk-vscode
pnpm install && pnpm run package
code --install-extension alp-sdk-*.vsix
```

Note: this is a **pnpm workspace, not npm** -- don't run `npm install` /
`npm run package` against it.

Key tasks (Command Palette → **Tasks: Run Task**):

- `validate · metadata` — runs `validate_metadata.py`.
- `regen · soc_caps.h` / `regen · ABI snapshot` — regenerate
  generated artefacts after touching `metadata/` or `include/`.
- `twister · all` — runs the full ztest + example suite under
  `native_sim`.
- `west build · edgeai-vision-aen` / `iot-connected-camera` —
  builds the end-to-end reference apps.

## 11. Where to go next

- **[`docs/board-config-schema.md`](board-config-schema.md)** -- the
  authoritative `board.yaml` schema reference.  Start here when
  you're ready to write your own app's `board.yaml`.
- **[`docs/board-config-emit.md`](board-config-emit.md)** -- the
  recipe table for every loader emit mode (`zephyr-conf`,
  `cmake-args`, `yocto-conf`, `dts-overlay`, `hw-info-h`,
  `west-libraries`).
- **Per-peripheral examples**: [`examples/`](../examples/README.md)
  -- 50+ example apps covering the `<alp/*.h>` peripheral classes,
  each driven by a matching `board.yaml`.
- **End-to-end reference apps**:
  [`examples/aen/edgeai-vision-aen/`](../examples/aen/edgeai-vision-aen/)
  (camera → Ethos-U inference → display) and
  [`examples/connectivity/iot-connected-camera/`](../examples/connectivity/iot-connected-camera/)
  (camera → DRP-AI → MQTT publish).  Both use the same board.yaml
  workflow at a larger scale.
- **Hardware identification + production-test**:
  [`<alp/hw_info.h>`](../include/alp/hw_info.h) for the runtime
  on-module EEPROM-manifest API; `scripts/program_eeprom.py`
  for the factory programmer.
- **Recommended third-party libraries** that pair with the SDK
  (CMSIS-DSP, ETL, fmt, nlohmann_json, doctest, LittleFS, LVGL,
  MbedTLS): [`docs/recommended-libraries.md`](recommended-libraries.md).
- **CC3501E Wi-Fi/BLE coprocessor bridge** (E1M-AEN family):
  [`docs/cc3501e-bridge.md`](cc3501e-bridge.md).
- **Zephyr-version policy** -- when LTS bumps drive new alp-sdk
  releases: [`docs/zephyr-version-policy.md`](zephyr-version-policy.md).
- **Architecture overview**: [`docs/architecture.md`](architecture.md)
- **Architecture decision records**: [`docs/adr/`](adr/)
- **Hardware specs**: [`alplabai/e1m-spec`](https://github.com/alplabai/e1m-spec)
- **Per-version roadmap**: [`VERSIONS.md`](../VERSIONS.md)
- **Contributor guide**: [`CONTRIBUTING.md`](../CONTRIBUTING.md)
- **Testing coverage map**: [`docs/testing.md`](testing.md)
- **Verification ledger** (⏳/🟡/✅): [`docs/test-plan.md`](test-plan.md)
- **Secure boot chain + key lifecycle**: [`docs/secure-boot.md`](secure-boot.md)
- **OTA strategy** (Yocto Mender + Zephyr-side provider dispatch): [`docs/ota.md`](ota.md)
