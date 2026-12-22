@page docs_ci_index CI policy

# docs/ci/

CI policy + auxiliary documentation for the Alp SDK.

The actual GitHub Actions workflow files live at
[`/.github/workflows/`](../../.github/workflows/) (where GitHub
requires them).  This directory holds the **policy notes,
self-hosted-runner setup, and helper scripts** that the workflows
reference.

## Workflows shipped

`.github/workflows/` carries **28** workflow files as of this revision
(counted via `ls .github/workflows/*.yml .github/workflows/*.yaml
2>/dev/null | wc -l`; recount before trusting this number, it moves
every time a workflow is added or retired).  The table below is a
**curated subset** — the gates most PRs interact with directly — not
an exhaustive list; the directory linked above is authoritative.  Two
rows that used to live here were
dropped because the workflow no longer exists: `issue-auto-label.yml`
(deleted; see the `chore(ci): remove issue-auto-label workflow`
commit) and `nightly-aen-hil.yml` (retired — CI does not drive the AEN
bench; see [`HW-IN-LOOP.md`](HW-IN-LOOP.md) for the bench-run contract
that replaced it).

The `dev merge queue` ruleset is **disabled** (#3184): every gate below runs
on the PR itself. Several workflows keep a `merge_group:` trigger so the
queue can be re-enabled; what a row says about `merge_group` applies only
then.

| Workflow                                                                       | Trigger          | Status     | What it gates                                                                                  |
|--------------------------------------------------------------------------------|------------------|------------|------------------------------------------------------------------------------------------------|
| [`pr-twister.yml`](../../.github/workflows/pr-twister.yml)                        | PR + push to `main` + nightly + manual | active     | On a PR into `dev` or `main`, `scripts/select_checks.py` decides from the changed files: the full suite in 8 shards, or, when it proves no native_sim build input changed, only shard 1's Zephyr-oracle checks. The aggregator `twister · native_sim/native/64` fails unless `select` and the shards both succeeded. Runs on `ubuntu-latest` (no docker container) with `ZEPHYR_TOOLCHAIN_VARIANT=host` so native_sim uses the runner's stock gcc.  west init + west update (cached), twister against `tests/zephyr/**` + `examples/**` on `native_sim/native/64`.  PR fails if any ztest fails. |
| [`nightly-cloud-sdks.yml`](../../.github/workflows/nightly-cloud-sdks.yml)        | nightly + manual | active     | Not a PR gate and not a required context.  Clones the two `extras-cloud` pins from `west.yml` (AWS IoT Device SDK for Embedded C, Azure SDK for C) and runs `tests/zephyr/cloud_sdks` on `native_sim/native/64`, building the `CONFIG_ALP_AWS_IOT` / `CONFIG_ALP_AZURE_IOT` glue; fails if the test is skipped.  `pr-twister` never fetches the group, so the test skips there. |
| [`pr-twister-llvm.yml`](../../.github/workflows/pr-twister-llvm.yml)              | nightly + manual + PR (paths) | active (advisory) | Not a required context.  Builds every `examples/**` twister scenario that targets the AEN801/AEN803 M55-HE and M55-HP, AEN401 M55-HP or V2N101/V2M101 Cortex-M33 with the Zephyr SDK's Clang (the `llvm-toolchain` row of `metadata/toolchains.json`), in 16 shards, with the arguments a `build.compiler: llvm` slice passes; MCUboot stays on GCC.  An example with no scenario for these targets is not built: see "Examples the Clang job does not build" below.  Runs twister with `--overflow-as-errors`, so a GNU ld or imgtool size overflow fails the shard instead of being skipped, and with `--quarantine-list scripts/ci/twister-llvm-quarantine.yaml` for the known failures listed below the table; a shard that built nothing fails.  A PR runs it only when it touches `west.yml`, `zephyr/CMakeLists.txt`, the Clang build glue in `zephyr/cmake/`, `zephyr/patches*`, `metadata/toolchains.json`, the example Kconfig files that pick `-Oz` under Clang, the micro-ROS patches, the quarantine list or the workflow (#3200). |
| [`pr-fast-mem-guards.yml`](../../.github/workflows/pr-fast-mem-guards.yml)        | PR (paths) + manual | active (advisory) | Not a required context.  Runs the build guards of the `memcpy()` and `memset()` overrides (`tests/scripts/test_fast_mem*_build_guard.py`): each compiles its override with the Zephyr SDK's GCC, and the `memset()` one also with its Clang, and checks the object for recursion and FP/MVE instructions.  Sets `ALP_REQUIRE_ZEPHYR_SDK=1`, so a missing toolchain fails instead of skipping.  A PR runs it only when it touches an override, a guard, `zephyr/CMakeLists.txt`, `metadata/toolchains.json` or the workflow (#2285, #3205). |
| [`pr-plain-cmake.yml`](../../.github/workflows/pr-plain-cmake.yml)                | PR + push | active | Plain-CMake builds for `ALP_OS=baremetal`, `ALP_OS=baremetal -DALP_SOM={aen,v2n}`, and `ALP_OS=yocto` with `ALP_BUILD_TESTS=ON`.  Installs `libmosquitto-dev` + `libasound2-dev` + `libssl-dev` + `pkg-config` so the Yocto-side wrappers (MQTT, ALSA audio, OpenSSL security) compile + their ctest binaries run. Also the `abidiff` job (`scripts/check_abidiff.py`): **advisory** (not in the `plain-cmake · all` verdict, so it never blocks a merge; skipped on `merge_group` to save the full-history checkout + two builds).  Before the first tag of a new minor it compares against the previous minor in report-only mode and says so in a GitHub Actions warning annotation; with no release tag at all it fails.  Reviewed, time-boxed exceptions live in [`docs/abi/abidiff-waivers.yaml`](../abi/abidiff-waivers.yaml) (`symbol`, `kind`, `reason`, `issue`, `until`; the format is in the file header): a covered change is dropped and printed as `waived:`, anything else still fails, and a malformed or expired waiver fails the gate. The trigger is unfiltered (a `detect` job holds the path list) and the static-named summary `plain-cmake · all` (#2972) is required on `main` only (cost: ~10 build jobs per run); on `merge_group` the build jobs run when `detect` finds a watched path, with the `add_subdirectory()` consumer capped to its `none` leg. |
| [`pr-static-analysis.yml`](../../.github/workflows/pr-static-analysis.yml)        | PR + push        | active     | `clang-format-diff` on changed lines + `shellcheck` over every shipped `*.sh` (repo-wide `git ls-files` sweep over `*.sh`, issue #1550; `-x -S warning` for `scripts/bench/**` and `scripts/test-all.sh`, `-S error` elsewhere), both in the `clang-format-diff` job so a shellcheck defect hard-blocks too (`clang-format · diff-only` is one of `dev`'s required contexts; a separate job's context is not) + `cppcheck` informational pass over `src/` + `chips/` in its own non-required job. |
| [`pr-generated-files.yml`](../../.github/workflows/pr-generated-files.yml)        | PR + push | active | Catches drift in `<alp/soc_caps.h>` (re-runs `scripts/gen_soc_caps.py`) and `docs/abi/*.json` (re-runs `scripts/abi_snapshot.py`). Unfiltered trigger + `detect` job; summary `generated-files · all` (#2972) is required on `dev` and `main`. |
| [`pr-metadata-validate.yml`](../../.github/workflows/pr-metadata-validate.yml)    | PR + push | active | Validates every `metadata/socs/**/*.json` against the schema via `scripts/validate_metadata.py` + smoke-tests `scripts/alp_project.py` against `metadata/templates/board.yaml.example`, and hosts the `scripts/check_*.py` gate sweep + the `tests/scripts` pytest suite. There is no path filter: the checks read files across the whole repo, so the `validate` job runs on every PR into and push to `dev` and `main` (#3186). The static-named summary job `metadata-validate · all` always reports, passes only when `validate` succeeded, and is a required context on `dev` and `main`. On `merge_group` the gate steps re-run, with changelog citations graded against the queue's `base_sha`, but the pytest sweep is skipped (it ran on the PR). |
| [`pr-doc-drift.yml`](../../.github/workflows/pr-doc-drift.yml) | PR + push | active | The `scripts/check_doc_*.py` / diagnostic / version-doc parity sweep in one `doc-drift` job. Unfiltered trigger; the static-named summary job `doc-drift · all` (`if: always()`) is a required context on `dev` and `main` (#2972). |
| [`pr-doxygen.yml`](../../.github/workflows/pr-doxygen.yml)                        | PR + push | active | Generates Doxygen HTML from `include/alp/**`.  Runs with `FAIL_ON_WARNINGS=YES` — zero warnings required; PR fails on any warning. Unfiltered trigger + `detect` job (path list pinned to the Doxyfile `INPUT` by `test_doxygen_paths_cover_input.py`); summary `doxygen · all` (#2972) is required on `dev` and `main`. |
| [`pr-abi-snapshot.yml`](../../.github/workflows/pr-abi-snapshot.yml) | PR to `main`/`release/**` | active | Informational pre-1.0 ABI snapshot diff (posts a PR comment). Unfiltered trigger + `detect` job; summary `abi-snapshot · all` (#2972) is required on `main`. On `merge_group` the diff is not applicable and the summary passes with a log line. |
| [`coverity.yml`](../../.github/workflows/coverity.yml)                            | weekly + manual  | active     | Coverity Scan submission against <https://scan.coverity.com/projects/alplabai-alp-sdk>.  Secrets (`COVERITY_TOKEN`, `COVERITY_EMAIL`) provisioned; project name in the `COVERITY_PROJECT` Actions variable.       |
| [`pr-bitbake.yml`](../../.github/workflows/pr-bitbake.yml)                        | PR to `main` (paths) | active | Dispatch bridge to the private `alp-sdk-internal` repo's self-hosted Yocto runner — see [`runner-architecture.md`](runner-architecture.md). |
| [`onramp-clean-container.yml`](../../.github/workflows/onramp-clean-container.yml)| PR (paths) + weekly + manual + `run-full-quickstart` label | active | Runs the documented first-install journey (`docs/getting-started.md` §1–4) inside a genuinely bare `ubuntu:24.04` container — no apt package this job doesn't itself install. `prereqs-and-bootstrap` (every relevant PR) proves `bash scripts/bootstrap.sh` refuses with actionable hints then succeeds. `full-quickstart-build` (weekly cron + `workflow_dispatch` — both inert until this file reaches the default branch — or a PR carrying the `run-full-quickstart` label) walks the rest: installs `tan`, `tan bootstrap` (which also installs the cross toolchain), `tan build --sdk-root` (plus a `tan init` scaffold and a build of it), and asserts a real `zephyr.elf` came out. See issue #949. |
| [`pr-tan-build.yml`](../../.github/workflows/pr-tan-build.yml) | PR | active | Builds one Zephyr example per SoM family (AEN `gpio-button-led`, V2N `rpmsg-v2n`) through the pinned tan-cli release's `tan build --format json` (`TAN_REF`); fails on `ok:false`, a non-`ok` Zephyr slice, or a missing `zephyr.elf`; uploads the envelope. Unfiltered trigger + `detect` job; summary `tan-build · all` (#2972) is required on `dev` and `main`. Bump `TAN_REF` in the workflow whenever tan-cli cuts a release. |
| [`pr-bootstrap-distro-install.yml`](../../.github/workflows/pr-bootstrap-distro-install.yml)| PR + manual | active | Unfiltered trigger + `detect` job: the matrix runs on a PR into `dev` or `main` when the manifest, its schema, the bootstrap scripts or this workflow changed; summary `distro install · all` always reports. Container-job proof for `metadata/bootstrap.json`'s `prerequisites.install.linux` (issue #1464): a 3-leg matrix (`debian:12`/apt, `fedora:42`/dnf, `rockylinux:9`/dnf) derives the install commands from the manifest at run time, actually runs them, and asserts every declared tool lands on `PATH` — the admission bar that keeps a guessed package name from ever shipping. |

### Known failures in the Clang job

These builds fail with Clang and with GCC.  `pr-twister-llvm.yml` passes
them to twister through
[`scripts/ci/twister-llvm-quarantine.yaml`](../../scripts/ci/twister-llvm-quarantine.yaml),
which skips them with the issue below as the reason, so any other failure
turns a shard red.  Change the list and this table together, and remove an
entry once its issue is fixed.  The GCC job (`pr-twister-aen.yml`) does not
show the three `RAM` overflows, because twister without
`--overflow-as-errors` marks a GNU ld region overflow as skipped.

| Scenario | Target | Failure | Issue |
|---|---|---|---|
| `alp_sdk.example.acoustic_anomaly_wind_turbine.aen_build` | AEN801 M55-HE | `RAM` region overflow | #3229 |
| `alp_sdk.example.acoustic_safety_events.aen_build` | AEN801 M55-HE | `RAM` region overflow | #3229 |
| `alp_sdk.examples.audio_wake_word.aen` | AEN801 M55-HE | `RAM` region overflow | #3229 |
| `alp_sdk.examples.microros_ros2_v2n.m33_sm` | V2N101 CM33 | The application's warnings-as-errors reach micro-ROS's `rcutils`.  GCC stops on `-Werror=unused-parameter` in `error_handling_helpers.h`; Clang stops on `-Werror,-Wstrict-prototypes` in `src/allocator.c:101` | #3230 |

### Examples the Clang job does not build

69 of the 180 example apps have no twister scenario for the job's seven
targets, so the job never builds them with Clang.  #3256 lists all of them
and tracks closing the gap before Clang becomes the default compiler.  Most
are portable examples whose scenarios target only `native_sim` or other
boards, although their `board.yaml` names an AEN or V2N module.  The apps
written for one AEN or V2N board come first:

- No `testcase.yaml`: `aen/aen-inference-energy`,
  `aen/aen-inference-latency`, `aen/aen-npu-inference`,
  `aen/aen-npu-inference-alif`, `aen/aen-npu-inference-alp`,
  `aen/aen-npu-inference-person-mram`, `aen/aen-trace-runner/probe/camera`,
  `aen/aen-trace-runner/probe/fillrate`, `aen/aen-trace-runner/probe/npu`,
  `aen/aen-trace-runner/sound`, `peripheral-io/usb-host-storage`.
- A `testcase.yaml` with no scenario for these targets:
  `aen/aen-analog-validate`, `aen/aen-cc3501e-ble-gatt`,
  `aen/aen-cc3501e-bringup`, `aen/aen-cc3501e-companion-tour`,
  `aen/aen-cc3501e-gatt-register`, `aen/aen-cc3501e-gpio`,
  `aen/aen-eeprom-manifest`, `aen/aen-eeprom-provision`,
  `aen/aen-secure-element-sign`, `aen/edgeai-vision-aen`,
  `connectivity/iot-connected-camera`, `multicore/rpmsg-aen/m55_hp`, `v2n/v2n-board-id-readout`,
  `v2n/v2n-eeprom-manifest-dump`, `v2n/v2n-gd32-bridge-functional`,
  `v2n/v2n-gd32-bridge-hil-soak`, `v2n/v2n-gd32-bridge-loopback`,
  `v2n/v2n-gd32-bridge-ping`, `v2n/v2n-gd32-swd-flash`,
  `v2n/v2n-pwm-fan-control`.

## Workflows planned

On-silicon verification (AEN, V2N/V2N-M1, ...) is deliberately **not**
in this table any more: CI does not drive the bench.  It is an
explicitly-invoked run under a held labgrid reservation, with its
result attached to the PR or release that needs it — see
[`HW-IN-LOOP.md`](HW-IN-LOOP.md).

| Workflow                                                                       | Target version | Notes                                                                                              |
|--------------------------------------------------------------------------------|----------------|----------------------------------------------------------------------------------------------------|
| `release-abi-snapshot.yml`                                                     | v1.0           | Diffs `include/alp/**` ABI against the previous tag's snapshot; fails on breaking changes after v1.0. |
| `release-publish-doxygen.yml`                                                  | v1.0           | Pushes Doxygen HTML to `gh-pages` on every release tag.                                            |

## Helper scripts

- [`scripts/validate_metadata.py`](../../scripts/validate_metadata.py) — runs
  the `pr-metadata-validate` check.  Local invocation:
  ```bash
  pip install jsonschema
  python3 scripts/validate_metadata.py
  ```
- [`scripts/extract_pdf.py`](../../scripts/extract_pdf.py) — pypdf
  text extraction used during datasheet ingestion (not in CI; dev tool).
- [`scripts/abi_snapshot.py`](../../scripts/abi_snapshot.py) — generates a
  stable ABI fingerprint from `include/alp/**`.  Re-run by
  `pr-generated-files.yml` to catch drift; gates `include/alp/**`
  diffs against `docs/abi/v<MINOR>-snapshot.json` — the snapshot for the
  version `metadata/sdk_version.yaml` declares (`v0.17-snapshot.json`
  today) — after v1.0.
- [`scripts/bootstrap.sh`](../../scripts/bootstrap.sh) — fresh-clone
  developer setup (west workspace + Python deps + apt hints).
  Not in CI; the CI workflows install equivalents inline.
- [`scripts/test-all.sh`](../../scripts/test-all.sh) — single-command
  local verifier (ctest + twister + clang-format + metadata-validate +
  Doxygen + the required `scripts/check_*.py` gate registry, see
  `--list-required-gate-scripts`).  It covers the GitHub-hosted,
  hardware-free PR gates; it does **not** cover the self-hosted/bitbake
  build (`pr-bitbake.yml`), the GD32 / CC3501E bridge-firmware builds,
  or the AEN onramp quickstart container — those still need a push
  through CI (or their own local invocation) to exercise.  See
  [`docs/testing.md`](../testing.md).  (The VS Code extension's
  build lives in [`alplabai/alp-sdk-vscode`](https://github.com/alplabai/alp-sdk-vscode)
  since the 2026-05-12 split; its own CI runs there.)

## Runner topology

- **GitHub-hosted**: PR-time workflows (`pr-twister`,
  `pr-metadata-validate`, `pr-doxygen`).  Run on
  `ubuntu-latest`; PR-twister deliberately uses the runner's
  stock gcc (`ZEPHYR_TOOLCHAIN_VARIANT=host`), not the
  `ghcr.io/zephyrproject-rtos/ci` Docker image.
- **Self-hosted (heavy builds)**: the bitbake (Yocto) job never attaches
  a runner to this **public** repo.  It runs on a self-hosted runner
  registered to the **private** `alp-sdk-internal` repo, triggered by a
  dispatch bridge (`pr-bitbake.yml`); results post back as commit
  statuses on the PR.  See [`runner-architecture.md`](runner-architecture.md)
  for the full model.
- **No HIL runner, public or private.**  On-silicon verification is
  not CI at all: SETOOLS is license-gated and must not be redistributed
  to a shared runner, and the bench is a strictly serial,
  labgrid-reservation-gated resource — no runner-based flow is lawful
  or workable here.  It is an explicitly-invoked bench run instead; see
  [`HW-IN-LOOP.md`](HW-IN-LOOP.md) for that contract.

## When to add a new workflow

Match additions to the matrix in [`VERSIONS.md`](../../VERSIONS.md):

- A new SoM family in the build matrix → a corresponding bench-run
  entry (`tests/hil/<sku>-<board>/`), not a CI workflow — see
  [`HW-IN-LOOP.md`](HW-IN-LOOP.md).
- A new public-API surface → matching twister scenario, plus an
  ABI-snapshot row once we cross v1.0.
- A new metadata schema bump → the `pr-metadata-validate` job
  starts validating against the new schema in addition to v1.

Workflow filenames follow `{stage}-{target}.yml` for the per-PR,
nightly, and release gates; other stages carry their own prefix:

- `pr-`, `nightly-`, `release` — the gates above (e.g. `pr-twister`,
  `nightly-cloud-sdks`, `release.yml`).
- Other standing workflows use their own stage prefix
  (`cross-platform-zephyr.yml`, `dispatch-tan-parity.yml`,
  `parity-seam1.yml`, `coverity.yml`, `onramp-clean-container.yml`).

Every job needs a `timeout-minutes:` (#1477 -- GitHub's implicit
360-minute runner default otherwise applies silently). Every job's ceiling
must stay strictly above the sum of its own step-level `timeout-minutes:`
plus 1 minute for each step that has none, or a step running late can
still be killed by the job-level timeout before its own fires --
`tests/scripts/test_tier_a_workflow_step_timeouts.py` enforces both, over
every file under `.github/workflows/`. Derive each ceiling from real
observed run durations (`gh api .../actions/runs/<id>/jobs`), not a guess;
comment the derivation at the site for anything non-obvious.

## Branch protection (required contexts)

`dev` requires exactly these status contexts. It does **not** require a PR to
be up to date with `dev` (`strict` is `false`), and the `dev merge queue`
ruleset is disabled (#3184). Each context is a static-named job that reports
on every PR, so requiring it never blocks a path-unrelated PR (#1474); it
also reports on `merge_group`, so the queue could be re-enabled without
hanging (#1415):

- `clang-format · diff-only` (`pr-static-analysis.yml`)
- `distro install · all` (`pr-bootstrap-distro-install.yml`)
- `twister · native_sim/native/64` (`pr-twister.yml`)
- `python-smoke · all` (`cross-platform-zephyr.yml`)
- `metadata-validate · all` (`pr-metadata-validate.yml`)
- `doc-drift · all` (`pr-doc-drift.yml`)
- `generated-files · all` (`pr-generated-files.yml`)
- `doxygen · all` (`pr-doxygen.yml`)
- `tan-build · all` (`pr-tan-build.yml`)

`main` requires the same nine plus `plain-cmake · all` (`pr-plain-cmake.yml`; main
only, for cost) and `abi-snapshot · all` (`pr-abi-snapshot.yml` only triggers on PRs to
`main` and `release/**`, so it must not be required on `dev`). `main` does require a PR
to be up to date (`strict` is `true`).

Read the live settings with
`gh api repos/alplabai/alp-sdk/branches/<branch>/protection/required_status_checks`.

Never require a matrix-interpolated job name or a path-filtered job directly.
