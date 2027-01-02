# Hardware-in-loop (HiL) smoke tests

Real-silicon verification harness.  The layout is two-tier:

| Directory                          | Role                                                |
|------------------------------------|-----------------------------------------------------|
| [`_common/`](_common/)             | Portable smoke specs that work on every E1M SoM.  One per peripheral example under `examples/`. |
| `<sku>-<board>/`                 | Per-board directory.  Carries a `_runner.yaml` (board target, flash method -- no serial port default, see below) and ANY SoM-specific specs that don't apply to other SoMs. |

A runner script ([`run_smoke.py`](run_smoke.py)) reads the specs
and drives the hardware.  When invoked against a board directory
(e.g. `tests/hil/aen801-evk/`), it walks `_common/` + the board's
own specs, using the board's `_runner.yaml` for every spec.  A
board-local spec named identically to a shared one **overrides**
it (per-board tuning).

This complements (not replaces) `tests/zephyr/` and `tests/scripts/`:

| Surface              | Where               | What it proves                          |
|----------------------|---------------------|------------------------------------------|
| `tests/scripts/`     | Pure host           | The loader / validator / schemas behave |
| `tests/zephyr/`      | `native_sim/native/64` ZTEST | The SDK's failure-paths are sensible (NULL args, NOSUPPORT, etc.) |
| `tests/hil/`         | **Real silicon**    | The SDK's *happy* paths actually drive the I/O the wrapper claims they drive |

A row in `docs/test-plan.md` flips from `⏳` to `✅` only after a
HiL spec under this tree passes against the matching board.

---

## What you need

| Item          | Spec                                                        |
|---------------|-------------------------------------------------------------|
| **SoM**       | One supported per smoke-spec directory (today: AEN801)      |
| **Board**   | The E1M EVK that matches (today: E1M-EVK -- 35x35 reference)|
| **Debug**     | SEGGER J-Link or Alif's recommended SWD adapter on J2       |
| **Serial**    | USB-C from the EVK exposes the UART, but the device node it lands on is bench- and session-specific -- see "Serial port" below; never assume `/dev/ttyACM0` (on the AEN801 bench that's the DPS-150 power supply, not a console) |
| **Power**     | 12 V barrel jack OR USB-C from the runner host              |
| **Toolchain** | Zephyr workspace at `$ZEPHYR_BASE` + the per-SoM board file |

The per-SoM Zephyr board target for SoMs that already have an in-tree
board dir (e.g. `alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he` for
AEN801) lives at [`zephyr/boards/alp/`](../../zephyr/boards/alp/) --
no external module needed.  SoMs marked "pending" in the table below
have no board dir yet; point the runner at your own DT overlay via
`--board` and `--west-args` in the meantime (the runner is
target-agnostic).

### Serial port

No spec or `_runner.yaml` in this tree hardcodes a serial device --
resolve it at run time with `--serial-port <path>` or the
`ALP_HIL_SERIAL_PORT` env var (`run_smoke.py --help`).  Two reasons a
fixed default would be actively wrong, not just imprecise:

- On the AEN801 bench, `/dev/ttyACM0` is the **DPS-150 programmable
  power supply**, not a console.  The app console is UART5; the
  SE-UART is a separate device again.
- The bench fronts both with **labgrid**, which allocates a ser2net
  port fresh on reservation *acquire* -- it differs every session, so
  even the correct raw `/dev/ttyUSB*` path from last week's session
  won't be this week's.

See [`docs/ci/HW-IN-LOOP.md`](../../docs/ci/HW-IN-LOOP.md) for the
full bench-run contract.

---

## Quick start

Wire the board (J-Link on J2, USB-C on the host), then from the SDK
root:

```bash
# Lint every spec for AEN801 (12 from _common/, plus any board-specific specs).
# No hardware needed.
python3 tests/hil/run_smoke.py --validate tests/hil/aen801-evk/

# Dry-run -- print every `west build` / `west flash` command without
# running them.  Useful to confirm board targets + paths.
python3 tests/hil/run_smoke.py --dry-run tests/hil/aen801-evk/

# Real run.  Builds, flashes, captures serial, asserts.  --serial-port
# (or ALP_HIL_SERIAL_PORT) is required here -- see "Serial port" below.
python3 tests/hil/run_smoke.py --serial-port "$ALP_HIL_SERIAL_PORT" tests/hil/aen801-evk/

# V2N101 mode -- pulls in 12 portable specs + 2 V2N-specific ones
# (GD32 bridge ping, on-module TMP112).
python3 tests/hil/run_smoke.py tests/hil/v2n101-x-evk/

# Suppress the portable set -- run ONLY board-specific specs.
python3 tests/hil/run_smoke.py --no-common tests/hil/v2n101-x-evk/

# One spec at a time:
python3 tests/hil/run_smoke.py tests/hil/_common/gpio-button-led.yaml
```

The runner exits 0 if every spec passed, 1 if any failed, 2 on
invocation error (missing spec dir, malformed YAML, etc.).

## Currently supported boards

Each entry below ships a `_runner.yaml` with a board target.  Six of
these already have a real Zephyr board dir in-tree at
[`zephyr/boards/alp/`](../../zephyr/boards/alp/) (per the SoM
preset's `topology.<core>.board` field) -- their qualified target
(`<board>/<soc>/<core>`) is usable today.  The rest have no board
dir yet ("pending" below); override per-invocation with `--board`
or by editing the dir's `_runner.yaml` once a target exists.

| Board dir              | SoM          | Board       | In-tree | Board target                                          |
|------------------------|--------------|---------------|---------|--------------------------------------------------------|
| `aen301-evk/`          | E1M-AEN301   | E1M-EVK       | pending | `alp_e1m_aen301_m55_hp` (unqualified placeholder)     |
| `aen401-evk/`          | E1M-AEN401   | E1M-EVK       | yes     | `alp_e1m_aen401_m55_hp/ae402fa0e5597le0/rtss_hp`      |
| `aen501-evk/`          | E1M-AEN501   | E1M-EVK       | pending | `alp_e1m_aen501_m55_hp` (unqualified placeholder)     |
| `aen601-evk/`          | E1M-AEN601   | E1M-EVK       | yes     | `alp_e1m_aen601_m55_hp/ae612fa0e5597ls0/rtss_hp`      |
| `aen701-evk/`          | E1M-AEN701   | E1M-EVK       | pending | `alp_e1m_aen701_m55_hp` (unqualified placeholder)     |
| `aen801-evk/`          | E1M-AEN801   | E1M-EVK       | yes     | `alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he` (HE), `alp_e1m_aen801_m55_hp/ae822fa0e5597ls0/rtss_hp` (HP) |
| `v2n101-x-evk/`        | E1M-V2N101   | E1M-X-EVK     | yes     | `alp_e1m_v2n101_m33_sm/r9a09g056n48gbg/cm33`          |
| `v2n102-x-evk/`        | E1M-V2N102   | E1M-X-EVK     | pending | `alp_e1m_v2n102_m33_sm` (unqualified placeholder)     |
| `v2n103-x-evk/`        | E1M-V2N103   | E1M-X-EVK     | pending | `alp_e1m_v2n103_m33_sm` (unqualified placeholder)     |
| `v2m101-x-evk/`        | E1M-V2M101   | E1M-X-EVK     | yes     | `alp_e1m_v2m101_m33_sm/r9a09g056n48gbg/cm33`          |
| `v2m102-x-evk/`        | E1M-V2M102   | E1M-X-EVK     | pending | `alp_e1m_v2m102_m33_sm` (unqualified placeholder)     |
| `v2m103-x-evk/`        | E1M-V2M103   | E1M-X-EVK     | pending | `alp_e1m_v2m103_m33_sm` (unqualified placeholder)     |

---

## Spec format

Each `*.yaml` file under `<sku>-<board>/` describes one smoke test:

```yaml
# tests/hil/aen801-evk/gpio-button-led.yaml
schema_version: 1
name: gpio-button-led
description: Verifies GPIO read (button) + GPIO write (LED) end-to-end.

# The example to build and flash.  Paths are repo-relative.
example: examples/peripheral-io/gpio-button-led

# Zephyr board target.  When omitted, defaults to the per-directory
# default declared in <dir>/_runner.yaml.
board: alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he

# Serial assertion: capture `duration_s` seconds of output after flash;
# the test passes iff every `expect_contains` string is present (case-
# insensitive) and no `expect_absent` string appears.
serial:
  duration_s: 15
  baud:       115200
  expect_contains:
    - "Alp SDK"
    - "alp_gpio_open ok"
    - "button=PRESSED"
    - "led=ON"
  expect_absent:
    - "ALP_ERR_"             # any error code in the log fails the test
    - "PANIC"
    - "ASSERT"
```

Per-directory defaults live in `<sku>-<board>/_runner.yaml`:

```yaml
schema_version: 1
board:    alp_e1m_aen801_m55_he/ae822fa0e5597ls0/rtss_he
flash_method: westflash         # or pyocd-flash
defaults:
  serial:
    baud:       115200
    duration_s: 15
```

The runner merges per-spec values on top of these.  A `serial_port:`
key is accepted here too if you want to pin one for your own bench,
but the shipped `_runner.yaml` files deliberately omit it -- see
"Serial port" above.

### Linux (A55) examples: `flash_method: ssh-run`

V2N-family examples that run on the Cortex-A55 under Linux (anything
touching BRD_I2C, which the CM33 must never master) set
`flash_method: ssh-run` in their spec.  There is no west build and no
serial console: build the example for the target first (Yocto or the SDK
toolchain), put the binary in one directory named after the example
directory, then run

```sh
python tests/hil/run_smoke.py tests/hil/v2m103-x-evk --no-common     --ssh-host root@<board-ip> --artifact-dir <dir-with-binaries>
```

The runner copies each binary to `/tmp/` on the target with `scp`, runs
it over `ssh -tt`, and applies the spec's `serial:` expectations to its
output.  The run is stopped after `serial.duration_s`, so an example that
loops forever (`v2n-power-monitor`) still finishes; the pty keeps its
stdout line-buffered, so nothing it printed is lost when it is stopped.  `--ssh-host` falls back to `ALP_HIL_SSH_HOST`; like the serial
port, it has no default.

The verdict is the `serial:` expectations on the output **and** the example's
exit status: a non-zero exit fails the spec (a crash after the PASS banner no
longer passes).  The one exception is rc 143 (SIGTERM from the bounded-run
stop), accepted only when the spec sets `serial.runs_until_killed: true` -- use
it for examples that loop forever by design (`v2n-power-monitor`).  Anywhere
else 143 means the example hung and was killed, and fails.

A spec that needs a fixture the bench may not have sets `serial.skip_on: <marker>`
and prints that marker when the fixture is missing.  A spec on hold prints it
always (`v2m103-can-two-node`, #2332: connect nothing to the CAN ports).
The runner then reports `SKIP`, never `PASS`: a skipped spec is not counted as
passed, and a run in which nothing passed exits 1.  A non-zero exit or a
forbidden string still fails the spec.

#### Passing argv and extra files (`ssh_args:` / `ssh_files:`)

An `ssh-run` example that takes filename argv besides its own binary --
`v2n-drpai-inference <model.tar> <frame0.bin> [frame1.bin ...]` is the
one that needs this today -- declares two optional keys:

```yaml
flash_method: ssh-run

# Remote paths, passed as argv to the binary in that order.
ssh_args:
  - "/tmp/model.tar"
  - "/tmp/frame0.bin"

# Extra inputs to scp alongside the binary before it runs.  `local` is
# relative to --artifact-dir (same directory the binary itself is
# named after); `remote` is the absolute path on the target -- match it
# to the corresponding ssh_args entry above.
ssh_files:
  - local: model.tar
    remote: /tmp/model.tar
  - local: frame0.bin
    remote: /tmp/frame0.bin
```

Both default to empty when omitted -- every other `ssh-run` spec in this
tree (no argv, no extra files) is unaffected. `ssh_files` are scp'd
after the binary and before it runs; the real run fails cleanly with
"ssh_files input not found" if a declared `local` file isn't under
`--artifact-dir`. `ssh_args` values are shell-quoted before reaching the
remote invocation, so a path is passed through unmangled. The
`serial.duration_s` bound and `ssh -tt` pty still apply exactly as
above -- only the invoked command line changes.

#### Programs no image recipe packages

No meta-alp-sdk recipe packages `v2n-soc-temperature` or `v2n-pmic-inspect`,
so build them yourself.  With an image whose `libalp_sdk.so` matches your
checkout, follow "Manual build in the Yocto SDK" in the example's README and
put the binary in `--artifact-dir` under the example directory's name.

With an older image (the die temperature call arrived in v0.17.0), link
statically.  From the repo root, in the SDK environment:

```sh
cmake -S . -B build-static -DCMAKE_TOOLCHAIN_FILE=$OECORE_NATIVE_SYSROOT/usr/share/cmake/OEToolchainConfig.cmake \
      -DALP_OS=yocto -DALP_SDK_BUILD_SHARED=OFF
cmake --build build-static --target alp_sdk
for e in v2n-soc-temperature v2n-pmic-inspect; do
  $CC -O2 -static -Iinclude examples/v2n/$e/src/main.c \
      chips/act8760/act8760.c chips/da9292/da9292.c chips/tps628640/tps628640.c \
      -Wl,--whole-archive build-static/libalp_sdk.a -Wl,--no-whole-archive \
      -lpthread -lm -o <artifact-dir>/$e
done
```

The link line above is enough when the configure step found none of the
optional libraries (zcbor, OpenSSL, ALSA, libmosquitto, OpenAMP).  When it found
some, add them to the link.  The static C library (`libc.a`) must be in the
sysroot.  The runner copies each program to `/tmp/` on the target.

#### Checking the running image (`ssh_command:`)

For facts about the booted Linux image (dmesg, `/dev` nodes, systemd)
there is no binary to build.  A spec may carry `ssh_command:` instead of
`example:` -- a read-only shell one-liner the runner runs over plain
`ssh <host> <command>`; `serial:` expectations apply to its output.  No
`--artifact-dir`, no scp.  `ssh_command` excludes `example`, `ssh_args`
and `ssh_files`.  Print a marker (`echo HIL_..._OK`) from the command
rather than matching the command's own text.

The one-liner must also exit 0: a non-zero status fails the spec, as does an
ssh connection failure (255).  End the script with a command that exits 0 -- a
final `echo HIL_..._DONE` or `|| true` -- so a trailing `cond && echo MARKER`
or `kill $pid` on an already-gone process does not fail on status alone.

```sh
python tests/hil/run_smoke.py tests/hil/v2m103-x-evk --no-common --ssh-host root@<bench-host>
```

---

## What this tree does NOT do

- **No CI-driven runs.**  CI does not drive the bench.  This runner is
  invoked by hand, under a held labgrid reservation; the bench-run
  contract (hardware, serial-port resolution, the capture helper) is
  documented in [`docs/ci/HW-IN-LOOP.md`](../../docs/ci/HW-IN-LOOP.md).
- **No fixture model.**  Specs that need external probes (logic
  analyser for I²S tone capture, USB sound card for audio loopback,
  external relay for power cycling) are tracked under future
  `*-fixture.yaml` spec files; the v0 scope is what a bare EVK can
  exercise via serial output alone.
- **No retry on failure.**  Flakes get an explicit `tags: [flaky]`
  in the spec and the runner skips them with a SKIP marker; the
  expectation is to investigate and unflake within the release cycle
  (matches the quarantine policy in `docs/ci/HW-IN-LOOP.md`).

---

## Adding a new SoM

1. Create `tests/hil/<sku>-<board>/_runner.yaml` with the
   per-directory defaults (board target, flash method -- no
   `serial_port:`, see "Serial port" above).  The 12 portable specs in
   `_common/` apply automatically.
2. Add SoM-specific YAML specs alongside `_runner.yaml` for the
   peripherals only that SoM has (e.g. V2N's GD32 supervisor bridge,
   V2M's DEEPX NPU bring-up, AEN's CC3501E Wi-Fi).
3. Run `python tests/hil/run_smoke.py --validate tests/hil/<sku>-<board>/`
   to confirm every spec parses against the board target.
4. A person with bench access runs it for real under a held labgrid
   reservation (`--serial-port`/`ALP_HIL_SERIAL_PORT`, per
   [`docs/ci/HW-IN-LOOP.md`](../../docs/ci/HW-IN-LOOP.md)) and attaches
   the result to the PR that adds the board -- there is no CI runner
   label to register any more.
5. Once that bench run passes, flip the relevant rows in
   `docs/test-plan.md` from `⏳` to `✅`.

## Adding a new portable peripheral

When `examples/<peripheral-name>/` lands a new peripheral demo that
works on every E1M SoM:

1. Drop `tests/hil/_common/<peripheral-name>.yaml` with the
   `expect_contains` strings sourced from the example's printf
   output.
2. The test `test_shipped_common_dir_has_one_spec_per_peripheral`
   in `tests/scripts/test_hil_run_smoke.py` enforces that every
   required peripheral has a spec; add the entry there too.
3. The spec automatically applies to every board dir on the next
   run.

## Declarative-block coverage (v0.6+)

In addition to the per-peripheral smoke specs, `_common/` carries
one spec per **declarative board.yaml block** the orchestrator
emits CONFIG_* for.  Each spec confirms the CONFIG_* lines reach
real silicon -- not just that the schema accepts the block.

| Spec                          | board.yaml block            | What it asserts on serial                                                       |
|-------------------------------|-----------------------------|---------------------------------------------------------------------------------|
| `boot_mcuboot.yaml`           | `boot:`                     | MCUboot banner is the first boot stage; signature type matches the declared algorithm; app boots cleanly. |
| `memory_stacks.yaml`          | `cores.<id>.memory:`        | `CONFIG_MAIN_STACK_SIZE` / `_ISR_STACK_SIZE` byte counts print on boot; no stack-overflow events. |
| `power_sleep_wake.yaml`       | `cores.<id>.power:`         | PM subsystem activates; device enters declared `sleep_mode`; wakes from a declared `wakeup_sources:` entry. |
| `diagnostics_modules.yaml`    | `diagnostics.modules:`      | Per-module log levels filter at runtime -- `alp_iot: debug` -> `<dbg>` lines appear; `alp_security: off` -> module silent. |

The block-coverage specs run in the same explicitly-invoked bench pass
as the peripheral specs (see [`docs/ci/HW-IN-LOOP.md`](../../docs/ci/HW-IN-LOOP.md)
-- CI does not drive this).  An adjacent host-side test --
`tests/scripts/test_hil_blocks_coverage.py` -- cross-checks each
spec against the orchestrator's emit code so a schema field that
the emit silently drops fails on a normal CI machine, before anyone
ever gets to the bench with it.

### Optional spec flag: `pending_hardware_support:`

When a block requires a probe the existing HiL rig doesn't carry
(e.g. an inline ammeter for current-draw assertions during deep
sleep), the spec sets `pending_hardware_support: <gap-id>` and
falls back to serial-trace assertions.  The flag documents the gap
in-tree so the spec can be sharpened once the probe lands.  Today
only `power_sleep_wake.yaml` carries the flag
(`pending_hardware_support: deep-sleep-current-draw`).
