# `board.yaml` build-artefact emission

How Python Tan and alp-sdk's reference `scripts/alp_project.py` compile a
resolved `board.yaml` into the per-backend native config: the `tan build` entry point, the
Zephyr `alp.conf` overlay, plain-CMake `-D` args, the Yocto
`local.conf` snippet, `west.yml` library auto-pinning, the
build-time `hw-info-h` identifier header, and the DTS overlay for
board wiring.

See [`docs/board-config.md`](board-config.md) for the landing page.

## How the loader compiles the file

`scripts/alp_project.py` reads `board.yaml`, validates against the
schema, resolves the SoM SKU + board presets, applies overrides,
and emits the requested build artifacts.  Common workflows below.

### `tan` -- validate, generate, and build

The standalone Python [`tan` CLI](https://github.com/alplabai/tan-cli) owns the
normal in-process planner and executor (ADR
[0020](adr/0020-sdk-owns-build-execution.md)). The usual application build
entry point is:

```bash
tan build --project <app-dir>
```

`tan build` validates `<app-dir>/board.yaml` with its relocated planner,
materialises the generated
per-slice configuration and system manifest, then dispatches the
underlying Zephyr / Yocto / baremetal build steps for the enabled
cores.  Companion `tan` verbs (`tan image`, `tan flash`, `tan clean`,
and `tan size`) consume the same build state for bundle, flash, and
sizing workflows. The SDK's
`alp_project.py`, `alp_orchestrate --emit ...`, and `west alp-emit` surfaces
remain the reference implementations for parity, direct SDK maintenance, and
west-centric artefact inspection.

### Zephyr -- generated `alp.conf` layered over `prj.conf`

The loader runs **before** CMake configure, never inside it: an example's
`CMakeLists.txt` carries no `alp_project.py` step (retired in #866 -- it put
intermediate Python on every configure). Whoever starts the build hands the
generated fragment to Zephyr's `EXTRA_CONF_FILE`, which merges it on top of
`prj.conf` at Kconfig time. `prj.conf` itself stays empty -- everything flows
from `board.yaml`.

* **`tan build`** does this for you: the build plan's `configArtefacts`
  materialise each core's `alp.conf` and the plan's `west build` command
  passes it as `-DEXTRA_CONF_FILE` (or `-D<image>_EXTRA_CONF_FILE` on a
  `--sysbuild` slice).
* **twister / a bare `west build` of an SDK example** read the pre-generated
  `<app dir>/generated/alp.conf`, which `scripts/gen_example_alp_conf.py`
  writes (git-ignored); each example's `testcase.yaml` names it first in
  `EXTRA_CONF_FILE`. Run the generator before twister.
* **By hand**, one core at a time (`--core` is required on a multi-core
  `board.yaml`; an unscoped emit sums every core's Kconfig):

```bash
# At your app root, alongside board.yaml + prj.conf:
python3 $ALP_SDK/scripts/alp_project.py \
    --input board.yaml \
    --emit zephyr-conf --core <core-id> \
    --output generated/alp.conf

west build -b <board> . -- -DEXTRA_CONF_FILE=$PWD/generated/alp.conf
```

Keep the fragment under `generated/` (or any non-build-root dir): Zephyr
auto-merges every `*.conf` it finds beside `prj.conf` and in the build root,
which would put it in the merge list twice and ahead of your overlays.

The loader is a pure string templater: it never runs kconfiglib/west, so it
can only reason about a symbol's dependency chain from its own metadata +
`zephyr/kconfigs/*.kconfig` tree, not by asking the real Kconfig solver. The
emitted `alp.conf` is therefore coupled to the alp-sdk module version that
generated it, consistent with `west.yml`'s deliberate per-release module pins
(see [`docs/zephyr-version-policy.md`](zephyr-version-policy.md)) -- an
`alp.conf` generated against one alp-sdk checkout is not a promised-compatible
input to a Zephyr tree built from a different one. A clean cross-version skew
error (rather than a Kconfig "assign to undefined symbol" abort) is #855's
version-detection work, not this loader's.

### Other rendered plan artefacts (reference only)

A zephyr or baremetal slice's `configArtefacts` carries four rendered-text
files after its primary config artefact, in this order: `alp.overlay`
(`--emit dts-overlay --core <id>`), `cmake-args.txt` (`--emit cmake-args --core
<id>` minus the marker line), `alp_hw_info_build.h` (`--emit hw-info-h --core
<id>`) and `alp-west-libs.yml` (`--emit west-libraries --core <id>`). Each is
byte-identical to the standalone render because both call one shared helper, so
`tan` consumes the plan's bytes instead of re-rendering them. They are reference
files: no build command, CMake file or Kconfig in this SDK reads them
(`ALP_HW_BUILD_*` for the firmware still comes from the build itself).
`alp.overlay` is absent, with a `dts-overlay-unavailable` warning, on a board
with no header, and `alp_hw_info_build.h` is absent, with a `hw-info-unavailable`
warning, for a SKU outside the production families; `cmake-args.txt` and
`alp-west-libs.yml` are always present (a slice with no libraries gets a
well-formed empty `alp-west-libs.yml`).

### Plain CMake (baremetal / yocto) -- generated `-D` args (reference / inspection)

The SoC capability profile rides these args too: `-DALP_SOC=<ALP_SOC_...>`
(the SoM silicon's Kconfig-style symbol, e.g. `ALP_SOC_RENESAS_RZV2N_N44`,
from `metadata/registries/silicon-kconfig.json`) makes the top-level
`CMakeLists.txt` define `CONFIG_<symbol>=1` on `alp_sdk_headers`, so
`<alp/soc_caps.h>` resolves `ALP_SOC_REF_STR` and `ALP_HAS()` exactly as a
Zephyr build with `CONFIG_ALP_SOC_*=y` does. The Yocto slice carries the same
value as `ALP_SDK_SOC ?= "..."` in `--emit yocto-conf`; the `alp-sdk` recipe
forwards it as `-DALP_SOC=`. Omitting it leaves the permissive "unknown SoC"
profile (`ALP_SOC_REF_STR` is `"unknown"`).

`--emit cmake-args` renders a slice's would-be `-D` arguments as text: an
on-request surface for inspecting what a baremetal build needs, or for a
build system that parses the lines itself. The same text (minus the section
marker below) is also carried in the build plan as each zephyr/baremetal
slice's `cmake-args.txt` configArtefact, so `tan` does not re-render it. It is **not** a directly
shell-pipeable recipe -- `cmake -B build $(... --emit cmake-args) .` fails
CMake's own argument parser today, for two independent reasons: the CLI's
leading `# --- core: <id> (<os>) ---` section marker
(`scripts/alp_project.py:528` prepends it unconditionally for
`cmake-args`, unlike the `zephyr-conf` branch, which only adds it in the
unscoped multi-core sum case), and the board-facade selector's bare
`-DALP_BOARD_<SLUG>` (a compile-time `#if defined(...)` guard consumed by
`include/alp/board.h`, not a `VAR=value` CMake cache entry -- CMake rejects
a `-D` with no `=value`). Write the output to a file and adapt the lines
into your own CMakeLists.txt / toolchain file instead:

```bash
python3 $ALP_SDK/scripts/alp_project.py \
    --input board.yaml \
    --emit cmake-args \
    --output build/generated/alp-cmake-args.txt
```

Or wire the loader into a `CMakeUserPresets.json` writer if your
build system already drives presets.

**You do not need to do any of that for a `tan build`.** The build plan's
own baremetal slice already carries these settings in the two shapes CMake
actually accepts (alplabai/tan-cli#551): the `NAME=VALUE` lines become real
`-D` cache arguments on the slice's `cmake -S … -B .` configure, and the
bare guards become real compiler definitions through a generated
`build/<core>-baremetal/alp-baremetal.cmake` that the same configure pulls
in with `-DCMAKE_PROJECT_INCLUDE=`. This section is the *inspection*
surface -- for reading what a slice needs, or for a build system that is
not `tan`.

One class of line stays inspection-only: a curated library with an
`integration.baremetal.cmake` section in its
`metadata/libraries/<name>.yaml` contributes a
`# library <name>: <cmake hint>` line, which is prose for a human and not
a `-D` flag at all -- handing it to cmake would make it a stray
source-directory argument. Those lines are therefore dropped from the
slice's configure, so the `_library_layer.baremetal_cmake_args` half of
alplabai/tan-cli#551 is still open. Impact today is zero: no manifest
under `metadata/libraries/` declares a `baremetal` section. Closing it
needs those manifests to carry a machine-readable argument rather than a
hint string.

### Yocto -- generated `local.conf` snippet

```bash
python3 $ALP_SDK/scripts/alp_project.py \
    --input board.yaml \
    --emit yocto-conf \
    --output build/conf/alp-generated.conf
echo 'require alp-generated.conf' >> build/conf/local.conf
```

### west.yml libraries auto-pin (`--emit west-libraries`)

`--emit west-libraries` produces a `west.yml` fragment listing the
Zephyr modules and exact west project pins the board.yaml's library
declarations require.  Zephyr-owned modules (`lvgl`, `mbedtls`,
`cmsis-dsp`, `fs/littlefs`) land in the `zephyr` import
`name-allowlist:`.  ADR 0018 libraries whose manifests carry an
`integration.zephyr.west` pin, such as `aws-iot` and `azure-iot`,
land as concrete `projects:` entries with exact upstream release
tags.  Header-only C++ libraries (`etl`, `fmt`, `nlohmann_json`,
`doctest`) aren't Zephyr modules -- they ride the loader's
compile-time profile hook instead -- so the emitter lists them in a
trailing comment rather than the allowlist.

```bash
python3 $ALP_SDK/scripts/alp_project.py \
    --input board.yaml \
    --emit west-libraries \
    --output build/generated/alp-west-libs.yml
```

Import the fragment from your application's `west.yml`:

```yaml
manifest:
  projects:
    - name: alp-app-libs
      path: alp-app-libs
      import: build/generated/alp-west-libs.yml
```

Run `west update` and only the modules board.yaml actually
references land in the workspace -- the `west.yml` auto-pinning
gap is closed.

### Build-time identifier header (`--emit hw-info-h`)

`--emit hw-info-h` produces an auto-generated companion header to
[`<alp/hw_info.h>`](../include/alp/hw_info.h) that bakes the
customer's board.yaml identifiers into `ALP_HW_BUILD_*` string
macros.  Apps include both headers and pass the compile-time
constants to the runtime check:

```c
#include "alp/hw_info.h"
#include "alp_hw_info_build.h"   /* generated */

alp_hw_info_t info;
alp_hw_info_read(&info);
alp_hw_info_assert_matches_build(&info,
                                 ALP_HW_BUILD_SOM_SKU,
                                 ALP_HW_BUILD_SOM_HW_REV);
```

```bash
python3 $ALP_SDK/scripts/alp_project.py \
    --input board.yaml \
    --emit hw-info-h \
    --output build/generated/alp_hw_info_build.h
```

Macros emitted: `ALP_HW_BUILD_SOM_SKU`, `ALP_HW_BUILD_SOM_FAMILY`,
`ALP_HW_BUILD_SOM_HW_REV`, `ALP_HW_BUILD_OS`, and (when a board
is declared) `ALP_HW_BUILD_BOARD_NAME` +
`ALP_HW_BUILD_BOARD_HW_REV`.

### DTS overlay for board wiring (v0.3)

`--emit dts-overlay` reads the board header at
`include/alp/boards/<board>.h`, finds every `#define X
E1M_<class><N>` macro for the v0.3-scoped classes (I2C, SPI,
UART, PWM, GPIO_IO), and emits a Zephyr `.overlay` declaring:

- One alias per bus channel the board wires (`alp-i2c<N> =
  &i2c<N>;`, `alp-spi<N> = &spi<N>;`, `alp-uart<N> = &uart<N>;`,
  `alp-pwm<N> = &pwm<N>;`).  The trailing comment on each alias
  lists every macro in the board header that references that
  channel.
- An `alp_pins` node with `compatible = "alp,pin-array"` and one
  `gpios` entry per `EVK_PIN_*` macro that resolves to an
  `ALP_E1M_GPIO_IO<N>`.  Each entry's `<&gpioX Y FLAGS>` triplet
  is a TBD placeholder; the trailing comment carries the macro
  name and the E1M IO index so the customer can fill the columns
  in place without renumbering.

```bash
python3 $ALP_SDK/scripts/alp_project.py \
    --input board.yaml \
    --emit dts-overlay \
    --output build/generated/alp.overlay
```

The dts-overlay emitter still synthesizes only the bus aliases and
GPIO pin array above.  Display devices are supported through the
Zephyr devicetree path today, but the board preset or app overlay
must provide the concrete display node.  For SPI TFTs, use Zephyr's
MIPI DBI Type C binding (`compatible = "zephyr,mipi-dbi-spi"`) with
the panel driver child (for example `sitronix,st7789v`), then expose
that child as `zephyr,display` for LVGL and/or `alp-display0` for
`<alp/display.h>`.  Application code stays on LVGL or the portable
display API; it does not initialise the panel driver directly.

First-class display synthesis in the dts-overlay emitter remains a
follow-up once the upstream SoM board files lock the gpio bank/index
columns.  Encoders, cameras, and other non-bus device classes follow
the same rule.

### Routed UARTs in the generated Zephyr board (`--emit zephyr-board`, AEN)

`--emit zephyr-board` enables every E1M UART the project routes in
`e1m_routes.buses` (`E1M_UART<N>`), not only the console. E1M UART0 is
the console and is always wired; each other routed UART gets, in the
generated board tree:

- its Alif UART node set to `status = "okay"` (E1M UART1 is `uart3`),
- a `pinctrl_<node>` group with every routed pad -- RX and CTS carry
  `input-enable`,
- `hw-flow-control;` when both RTS and CTS are routed,
- an `alp-uart<N>` alias, which is what `alp_uart_open()` resolves.

The E1M edge has no RTS/CTS functions, so a UART route entry names the
spare E1M pads the carrier wires to them:

```yaml
e1m_routes:
  buses:
    - { e1m: E1M_UART1, macro: MY_UART_PORT, rts_pad: A19, cts_pad: AB2 }
```

`rts_pad` and `cts_pad` are both-or-neither, must differ, and must not
be a pad another route in the same board already uses (A19 is
`CAN_STBY`, AB2 is `PDM_D1`, so those clash with a routed CAN0 or
PDM1). Each pad resolves through `metadata/pinmux/aen.yaml` to its SoC
pad, then to the RTS/CTS alternate listed in
`metadata/e1m_modules/aen/uart-flow-control.yaml` (schema
`metadata/schemas/aen-uart-flow-control-v1.schema.json`). To support
another UART or pad, add its alternate there; a pad with no alternate
is refused.

Behaviour change: the EVK preset already routes E1M UART1, so a
project on it now gets `uart3` enabled as `alp-uart1` (no RTS/CTS)
without a hand-written overlay. An existing overlay that defines the
same group, node or alias still builds; the definitions merge.

### What the loader does NOT yet do

- **Cross-validation against `metadata/socs/*.json`** -- the loader
  trusts the SKU preset's `silicon:` field; it doesn't yet
  validate that requested features (e.g. 16-bit ADC) match the
  SoC's documented caps.  The `<alp/soc_caps.h>` runtime check
  catches mismatches at `_open` time today.
