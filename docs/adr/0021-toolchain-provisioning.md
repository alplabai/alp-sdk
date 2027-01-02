# 0021. Toolchain provisioning: pin upstream, never rehost; onboard per lane

Status: Proposed — see **Amendments** below (2026-10-10 E1M-NX9101 / i.MX 93 removal; 2026-07-26) for the Arm GNU
Toolchain open-evidence answer, the tokened-toolchain-root-injection wording
correction, and the item-2 injection-set / dtc-gperf corrections.
Date: 2026-07-25
Deciders: alpCaner

## Amendment (2026-12-21 — a post-link check holds every Zephyr Arm image to packed enums)

#3215. One compiler per project (below) keeps the cores' enum sizes equal
only while every Clang object comes through `alp_clang.cmake`. A library
prebuilt with Clang, or out-of-tree code compiled without `-fshort-enums`,
has 4-byte enums. lld does not compare the Arm build attribute
`Tag_ABI_enum_size` and GNU ld only warns, so it links.

- **The check.** `zephyr/cmake/alp_enum_size_guard.cmake` adds a post-build
  command (Zephyr's `extra_post_build_commands`) to every AArch32 image built
  with GCC or Clang in a workspace that has the alp-sdk module, MCUboot
  included, whether or not it sets `CONFIG_ALP_SDK`. After the final link,
  `alp_enum_size_check.cmake` runs the toolchain's `readelf -A`
  (`arm-zephyr-eabi-readelf` or `llvm-readelf`, both formats parsed) on every
  object and archive member the link map names, and fails the build when one
  is not "Packed", naming each such object. Objects with no tag (assembly) or
  tag 0 are ignored. Every failure deletes the image files (`zephyr.elf`,
  `.hex`, `.bin` and the other flashable formats), so nothing flashable is
  left from a rejected image and the next build links and checks again.
- **Fails rather than skips.** The input field of each map line is read
  whole, so paths with spaces and parentheses (`OneDrive - Alp Lab`,
  `Program Files (x86)`) work. A map input that does not exist (relative
  paths are tried against the build directory and `build/zephyr`, where the
  Ninja and Makefile generators link), a map with no input, or a readelf
  error fails the build. The one exception is a readelf error on an archive
  member the linker did not pull in (GNU readelf exits 1 on a non-ELF member),
  which only warns. An image whose inputs carry no tag at all warns. A
  missing link map fails too.
- **LTO.** With `CONFIG_LTO` the map's input sections name the LTO code
  generator's object, a deleted linker temporary (GNU `*.ltrans0.ltrans.o`
  and, with `-g`, `*.debug.temp.o`; lld `<output>.lto.o`); those names are
  skipped, any other missing input still fails. With GNU ld the inputs are
  read from the map's `LOAD` lines and archive-member list instead; GCC's
  LTO objects are ELF and carry the tag. lld's map names no input that went
  into LTO and Clang's LTO objects are LLVM bitcode with no build
  attributes, so a Clang LTO image warns that they were not checked and
  passes: every source the build compiles gets `-fshort-enums`, and only a
  prebuilt bitcode library escapes it. Linked
  bitcode that readelf meets warns the same way; unlinked bitcode archive
  members are ignored like any other unlinked member.
- **Packed everywhere, not a cross-core comparison.** The issue proposed
  recording each image's measured enum size and having the orchestrator
  refuse cores that disagree. Instead every image is held to Packed: GCC is
  Packed by default and `alp_clang.cmake` makes Clang Packed, so cores agree
  without a cross-image step. The system manifest records the layout each
  image is built for: each `os: zephyr` slice with toolchain
  `arm-zephyr-eabi` gains the optional `enum_size: packed` (additive under
  `schema_version` 1). It is a plan-time value, not a measurement; the
  post-link check is what fails a build that breaks it.
- **Why the link map.** Zephyr builds the final link's library list from
  generator expressions and target properties that are final only at
  generate time. The map, written by GNU ld and lld alike, names exactly the
  inputs that reached the image, prebuilt archives included, and leaves out
  archive members nobody referenced. The ELF's own attribute section is no
  use: the linker merges the inputs' values and drops the odd one.
- **Allowed by default:** the Clang toolchain's runtime libraries (`libc.a`,
  `libm.a`, `libc++.a`, `libc++abi.a`, `libunwind.a`, `libclang_rt.*.a`) and
  hal_alif's `libjpeg_hantro_sw_llvm.a`, which are 4-byte-enum builds that
  `alp_clang.cmake` checked for enums crossing into the image.
  `-DALP_ENUM_SIZE_ALLOW_EXTRA=<regex>` allows more file names after the same
  review; `-DALP_SKIP_ENUM_SIZE_CHECK=ON` skips the check.
- **Measured** on Zephyr v4.5.0 + Zephyr SDK 1.0.1: a Clang
  `aen-mcuboot-smoke` sysbuild build passes (application: 267 Packed inputs
  plus 60 allowed from `libc.a` and `libclang_rt.builtins.a`; GCC MCUboot:
  138 Packed), GCC `aen-core-microbench` (109) and `edgeai-vision-aen` (548,
  links TensorFlow Lite Micro) builds pass, and an application linking an
  archive under `odd dir (x)/` with one object compiled by Clang without
  `-fshort-enums` fails naming `libodd.a(odd.o): int` and leaves no
  `zephyr.elf`, `.hex` or `.bin`. The check takes 0.20 s on
  `edgeai-vision-aen`'s 1977468-byte map.

## Amendment (2026-12-20 — project-wide `build.compiler` selects LLVM; the plan names the components)

#3200 step 3. The compiler is chosen once per project with a new field, not
with `toolchain`:

- **`build.compiler: gnu | llvm`**, top level in board.yaml. Absent means
  `gnu`. `llvm` moves every Zephyr core of the project to the Zephyr SDK's
  Clang; Yocto and bare-metal cores ignore the field (no error). There is no
  per-core `cores.<core>.compiler` and no SoM `topology.<core>.compiler`
  default: both schemas refuse the key.
- **Why one compiler per project.** Cores of one system share C structures
  over IPC. GCC and Clang disagree on ABI details unless every flag lines up
  (Zephyr v4.5.0 passes no `-fshort-enums` for `zephyr/llvm`, while
  `arm-zephyr-eabi-gcc` has it on by default; only alp-sdk's
  `alp_clang.cmake` makes the enum sizes match). One compiler for every core
  keeps the ABI identical across cores. It is also the one setting a
  customer learns; a SoM vendor does not offer a mixed-compiler system.
- **`toolchain` is not the compiler.** `toolchain` keeps meaning the target
  identity (`arm-zephyr-eabi`, `poky-glibc`), which feeds `targetTriple`,
  `-DALP_TOOLCHAIN=`, the system manifest and the build receipt.
  `toolchain: llvm` (or `clang`, `zephyr/llvm`) used to be accepted and still
  built with GCC; the loader now refuses it and points at `build.compiler:
  llvm`. The previous amendment's "per-core `toolchain: zephyr/gnu` escape
  hatch" becomes the project-wide `build.compiler: gnu`.
- **The variant is image-scoped, not slice env.** Zephyr v4.5.0 has no
  `cmake/toolchain/llvm`; the Zephyr SDK's Clang is
  `ZEPHYR_TOOLCHAIN_VARIANT=zephyr/llvm`, which Zephyr splits into
  `ZEPHYR_TOOLCHAIN_VARIANT=zephyr` plus `TOOLCHAIN_VARIANT_COMPILER=llvm`.
  For a sysbuild slice the plan passes
  `-D<app_image>_ZEPHYR_TOOLCHAIN_VARIANT=zephyr/llvm`, which only the
  application image reads, so MCUboot and every other sysbuild image stay on
  GCC. A slice env variable would have reached every image. Without sysbuild
  it is the plain
  `-DZEPHYR_TOOLCHAIN_VARIANT=zephyr/llvm`.
- **A configure guard checks the result.** Every Zephyr slice, gnu or llvm,
  passes `-DALP_REQUESTED_COMPILER=<gnu|llvm>` (global, not image-prefixed).
  `zephyr/cmake/alp_compiler_guard.cmake` reads it with `zephyr_get(...
  SYSBUILD LOCAL)` (the main image only) and fails the configure when the
  image configured a different compiler: a stale `CMakeCache.txt` in either
  direction (measured: a build dir configured for llvm, re-run with the gnu
  plan, fails instead of quietly building with Clang), a variant set in the
  environment, or an image prefix that names the wrong image. It also fails a
  non-main sysbuild image (MCUboot) that configured Clang unrequested;
  `-DALP_SKIP_COMPILER_CHECK=ON` opts out of that rule. With a `gnu` request
  or none, the guard does not judge two kinds of toolchain: host toolchains
  (native_sim) pass silently, and any compiler other than GCC or Clang
  (armclang, IAR) passes with a CMake warning, so a customer's supported
  Zephyr toolchain keeps building. An `llvm` request is always checked, so it
  never builds quietly with GCC or another compiler.
- **The plan names the toolchain components.** An llvm slice carries
  `toolchain.variant: "zephyr/llvm"`, `toolchain.compiler: "clang"` and
  `toolchain.components: ["minimal-sdk", "arm-zephyr-eabi-toolchain",
  "llvm-toolchain"]` (ids from `metadata/toolchains.json`), and the plan
  carries `executionPolicy.missingToolchainComponent: "fail"`. tan picks an
  SDK directory that has every listed component, and fails, never skips, when
  none does. These keys are additive under build-plan `schemaVersion` 1 and
  are emitted only when a slice selects `llvm`. A plan with no llvm core
  differs from before only by the `-DALP_REQUESTED_COMPILER=gnu` command arg.
- **Measured** on Zephyr v4.5.0 + Zephyr SDK 1.0.1 for
  `examples/aen/aen-mcuboot-smoke` on `alp_e1m_aen801_m55_he` with MCUboot:
  the application image's `CMakeCache.txt` has
  `CMAKE_C_COMPILER=<sdk>/llvm/bin/clang` and `TOOLCHAIN_VARIANT_COMPILER=llvm`;
  MCUboot's has `<sdk>/gnu/arm-zephyr-eabi/bin/arm-zephyr-eabi-gcc` and
  `TOOLCHAIN_VARIANT_COMPILER=gnu`.
- **TF-M.** No AEN, V2N or V2M board target in this repo builds TF-M. Zephyr
  v4.5.0's `BUILD_WITH_TFM` depends on `TRUSTED_EXECUTION_NONSECURE` and a
  `TFM_BOARD`, which only non-secure (`/ns`) board targets on its list have;
  no `alp_e1m_*` board has one. Should one gain it, Zephyr builds TF-M from
  inside the application image with the application's compiler
  (`modules/trusted-firmware-m/CMakeLists.txt` picks `toolchain_ATFE.cmake`
  from `<sdk>/llvm/bin` for `TOOLCHAIN_VARIANT_COMPILER=llvm`), so TF-M would
  follow `build.compiler`, not stay on GCC. board.yaml `security.psa.tfm:
  true` therefore takes effect only on a `/ns` target with a `TFM_BOARD`,
  which none of our boards has; when TF-M is built, it follows
  `build.compiler`.
- **Corrections to the amendment below** (LLVM toolchain pinned, kept as
  history): TF-M does not stay on GCC on Zephyr v4.5.0, it follows
  `build.compiler`; the per-core `toolchain: zephyr/gnu` escape hatch is now
  the project-wide `build.compiler: gnu`; and "a core selects
  `zephyr/llvm`" now means the project sets `build.compiler: llvm`.

GCC stays the default. Changing the default to `llvm` is #3200 step 5.

## Amendment (2026-12-20 — the Zephyr SDK LLVM toolchain is pinned; tan must install it)

`metadata/toolchains.json` now pins a third component, `llvm-toolchain`: the
Zephyr SDK 1.0.1 LLVM/Clang toolchain, one row per host, at the same upstream
`baseUrl` (#3200 step 2). Sizes are the GitHub release-asset sizes; sha256
values are copied from upstream's `sha256.sum` for v1.0.1.

| Host | Archive | Size (bytes) |
|---|---|---|
| `linux-x86_64` | `toolchain_llvm_linux-x86_64.tar.xz` | 263061912 |
| `windows-x86_64` | `toolchain_llvm_windows-x86_64.7z` | 300884587 |
| `macos-aarch64` | `toolchain_llvm_macos-aarch64.tar.xz` | 284398880 |

Each archive extracts to one top-level `llvm/` directory, which belongs at
`<sdk>/llvm/` beside `gnu/`. Upstream's `toolchain_llvm_linux-aarch64.tar.xz`
is left out for the same reason as the GNU linux-aarch64 archive: nothing
here reads it. The three rows above are an exception to the manifest's "add
a row only once something reads it" rule: they land ahead of their readers,
which are named and scheduled — tan-cli's toolchain install (#3200 step 2)
and the `zephyr/llvm` CI leg (#3200 step 4).

What this changes:

- **Tier and licence.** Tier A, like the other rows: a sha256-verified
  hermetic archive with no elevation. `licence` is null: sdk-ng builds the
  archive from its `llvm` and `picolibc` submodules, so it has no single SPDX
  id (the #1603 rule). It is roughly 2.6x to 3.8x the GNU `arm-zephyr-eabi`
  archive for the same host; upstream ships one LLVM archive per host, not
  one per target as it does for GNU.
- **GNU stays installed.** `arm-zephyr-eabi` is still needed for `gdb`,
  MCUboot and TF-M (which stay on GCC), and the per-core
  `toolchain: zephyr/gnu` escape hatch. Installing LLVM never replaces it.
- **tan must install it, and a missing LLVM fails.** tan does not install it
  yet (tan-cli follow-up). tan's toolchain phase must download and verify the
  `llvm-toolchain` row the same way it does the GNU row (2026-10-21
  Amendment). Until the default flips in #3200 step 5, tan installs LLVM only
  when a core selects `zephyr/llvm`. Once a core uses `zephyr/llvm` (selected,
  or by default), a missing or hash-mismatched LLVM toolchain fails `tan
  bootstrap` and `tan build`; it is never skipped with a warning.
- **Measure before tan ships the install.** `measuredFootprint.extractedBytes`
  covers the GNU install only. The extracted size of `llvm/` must be measured
  and recorded there before tan installs LLVM, or tan's disk-space preflight
  undercounts what the install needs. **Now measured** (2026-12-20, #3200
  step 3): `du -sb llvm/` of each pinned archive is in
  `measuredFootprint.extractedBytes.llvmToolchain` -- linux-x86_64
  1735066632 B, windows-x86_64 2586074070 B, macos-aarch64 2187223758 B (the
  macOS figure was measured on ext4, not APFS). The longest path inside
  `llvm/` is 168 characters in the linux and windows archives, which
  matters for Windows' 260-character limit once the store prefix is added.
  `scripts/check_toolchain_lock.py` fails a host that has an
  `llvm-toolchain` row but no figure. Method and file counts are in
  `measuredFootprint.notes`.
- **Pin, don't rehost** is unchanged: origin URL plus sha256, no mirror.
- **The default compiler is still GCC.** No core selects `zephyr/llvm` until
  #3200 step 5; this amendment only pins the toolchain.
- **Needs tan 0.9.0-rc2 or later.** From tan 0.9.0-rc2 the toolchain stamp
  covers only the rows tan installs for the running host (tan-cli#1634,
  #1635), so adding the `llvm-toolchain` rows leaves existing installs valid.
  An older tan's `ToolchainManifest.digest()` hashes the whole of
  `metadata/toolchains.json`, so this edit makes its `tan bootstrap` stamp
  stale although the version is still 1.0.1: `tan doctor` reports the
  toolchain check failing against a different pin, and `tan build` stops
  injecting `ZEPHYR_SDK_INSTALL_DIR`, so configure can fail unless another
  Zephyr SDK is visible. With an older tan, re-run `tan bootstrap` once; it
  downloads the minimal bundle and the GNU toolchain again.

## Amendment (2026-12-18 — bootstrap installs `requirements-base.txt`)

Where the Context below says `tan bootstrap` installs Zephyr's
`requirements.txt`, it now installs `requirements-base.txt` plus the
`pip.sdkExtras` list, both named in `metadata/bootstrap.json`. Since Zephyr
v4.5.0 the full file needs a C compiler on Linux and macOS (#3188).

## Amendment (2026-10-21 — Lane 1 P1: tan downloads the pinned archives itself, not `west sdk install --install-dir`)

Since tan-cli#1558 (tan-cli#1556), `tan bootstrap`'s toolchain phase downloads
both pinned archives itself: the Zephyr SDK **minimal bundle**, and the
`arm-zephyr-eabi` toolchain (since tan-cli#1496). Each is hashed against the
sha256 pins in `metadata/toolchains.json` while it streams. The minimal bundle
is extracted, checked to hold exactly one top-level `zephyr-sdk-<v>/`
directory, and moved into the artifact-keyed store; the toolchain lands in its
`gnu/`. The design is unchanged (artifact-keyed store, hermetic install, sha256
lockfile, no PATH mutation); only the tool that fetches the archives changed.

`west sdk install` was retained as Lane 1 P1 (see Alternatives) until
tan-cli#1556, then replaced. With tan's flags (`--no-gnu-toolchains
--no-hosttools --install-dir <tmp>`) it did four things, of which only the
third was wanted:

1. `fetch_releases`: a rate-limited GitHub API call.
2. `fetch_sdk_info`: CMake `FindZephyr-sdk` discovery. When the pinned version
   was found anywhere (CMake package registry incl. Windows HKCU, `/usr`,
   `/usr/local`, `/opt`, `~`, a `bin` dir on `PATH`), west ignored
   `--install-dir` and reused that copy (tan-cli#1552, tan-cli#1556).
3. Download, verify, extract and move the minimal bundle, verified against the
   release `sha256.sum`, not alp-sdk's pin.
4. `setup -c`: registered the temporary install dir in the CMake package
   registry, a dead entry once tan moved the dir (tan-cli#1553).

Extraction parity was measured before the switch: all three pinned bundles
match their `metadata/toolchains.json` pins, and tan's
`tarfile(filter="data")` extractor and system `tar` produce identical trees
(`macos-aarch64`: 1344 entries, 21 symlinks, none absolute; `linux-x86_64`: 19
entries; the `windows-x86_64` `.7z` extracts to the single top-level dir).

Not affected: `west init` / `west update` / `west zephyr-export` in `tan
bootstrap`; standalone users without tan can still run `west sdk install` by
hand, and `tan doctor`'s `zephyrSdk` fix still names that command. The
original text below is kept as the history of the decision.

## Amendment (2026-10-10 — E1M-NX9101 / i.MX 93 removed)

E1M-NX9101 and the NXP i.MX 93 port were removed in #2781 / #2782 (67ed22d86; the module was never produced). Lane 2 (Yocto on Cortex-A) now covers RZ/V2N / V2M only; read "(RZ/V2N, i.MX 93)" below accordingly.

## Amendment (2026-08-26 — the dtc/gperf-consumer citation named a retired file)

The dtc/gperf open-evidence Amendment below (2026-07-26) names its
consumers as "`scripts/alp_cli/doctor.py`'s `_check_dtc` / `_check_gperf`
hints and `metadata/bootstrap.json`'s `manualInstallHints.windows.note`."
`scripts/alp_cli/doctor.py` is gone — alp-sdk#1367/#1368 deleted it along
with the rest of the `alp_cli` command-line wrappers (ADR 0020's Amendment
item 8). `metadata/bootstrap.json`'s `manualInstallHints.windows.note`
still carries the corrected wording and is unaffected. The host-tool check
itself is now `tan doctor`'s job — a generic host-tools presence check
(`git`/`cmake`/`ninja`/`dtc`/`gperf`/`vendorToolchain`/...,
`python/tan/commands/doctor_cmd.py` in `tan-cli`), not a `dtc`/`gperf`-named
function; this ADR's earlier text should not be read as pinning specific
function names in the live tool.

## Amendment (2026-08-26 — both 2026-08-07 blockers cleared at tan-cli v0.6.0-rc1)

Corrects the 2026-08-07 Amendment's "Net effect" paragraph: both halves of
the blocker it named are now closed, so the Lane-1 P1 env-injection half is
no longer resolver-blocked.

- **The resolver landed.** `python/tan/commands/build/toolchain.py`'s
  `resolve_toolchain_root()` is the Python port of
  `crate::toolchain::resolve_toolchain_root` (tan-cli#547) and is wired at
  `python/tan/commands/build_cmd.py:1497` as `toolchain_root=toolchain.root`.
  No live call site in the shipped `python/tan/` package still passes
  `toolchain_root=None`; the only two occurrences of that literal left in
  `python/tan/` are prose in `build/toolchain.py`'s own module docstring
  and `doctor_cmd.py` narrating the old, now-closed state. (`python/tests/`
  carries the other 28 of the tree's 30 occurrences at `v0.6.0-rc1`,
  several as live call sites, e.g. `test_build_token_substitution.py:38,60,80`
  and `test_plan_tokens.py:53` — expected, since those tests exercise the
  pre-resolver default explicitly; this claim is scoped to the shipped
  package, not the test suite.)
- **The `--materialise` demotion silence is also closed**, by tan-cli#565:
  `_demoted_artefact_issues()` (`build_cmd.py:1406`) reports a demoted
  artefact as an `Issue` in the envelope when `mode == _MODE_MATERIALISE`
  (`build_cmd.py:1545-1549`), instead of the silent, policy-blind drop the
  2026-08-07 Amendment's repro described.
- **Shipped in tan-cli `v0.6.0-rc1`** (tagged 2026-08-14; `TAN_VERSION` at
  `python/tan/version.py:49`), a real, existing tag.

**Net effect on this ADR's Lane-1 P1 env-injection half.** No longer
resolver-blocked or silence-blocked. Whether to move this ADR off
`Proposed` is a decision on its remaining merits, not on either blocker
named above.

## Amendment (2026-08-07 — a substitution-set token existing is not the same as it resolving; the Python executor line still hardcodes `toolchain_root=None`)

Corrects the 2026-07-26 "drop `-DCMAKE_MAKE_PROGRAM`..." Amendment's read of
tan-cli#86 (merged the same day) as settling this landing site. It settled
the schema-vs-substitution-set question — `${TOOLCHAIN_ROOT}` is no longer an
*unknown* token — but not the resolution question, and the two are different
blockers.

- **What tan-cli#86 actually ported.** Its files —
  `crates/tan-cli/src/toolchain.rs`,
  `crates/tan-cli/src/commands/build/token_substitution.rs`,
  `crates/tan-cli/src/main.rs`, `crates/tan-cli/src/commands/doctor.rs`,
  `crates/tan-core/src/plan_tokens.rs` — sit entirely under `crates/`,
  tan-cli's FROZEN Rust oracle, kept only as the release-contract reference
  now that the shipping `tan` (from `v0.5.0-rc1`) is the Python program under
  `python/tan/`. The oracle genuinely resolves a toolchain root end-to-end —
  proven by running it (tan-cli#505's evidence block): with
  `ZEPHYR_SDK_INSTALL_DIR` unset it demotes correctly, and on a host where the
  SDK is actually installed it resolves the real path and no demotion
  happens at all.
- **The shipping Python line only got half of it.**
  `python/tan/commands/build/token_substitution.py` recognises
  `${TOOLCHAIN_ROOT}` as a known token name (`:164`), so a plan naming it no
  longer hard-fails with an unknown-token `PlanTokenError` — that half of the
  port landed. The *value* feeding it never did:
  `python/tan/commands/build_cmd.py:1173-1178` (live `dev`,
  `433046c558e0fe0ea55d5f354ee248d413b81be1`, 2026-08-07) reads

  ```python
  # NOT YET PORTED: `crate::toolchain::resolve_toolchain_root`. Left
  # unresolved rather than guessed -- resolution is lazy, so a plan
  # that never names ${TOOLCHAIN_ROOT} (every SDK plan today) is
  # unaffected, and one that does is demoted per its own
  # executionPolicy instead of built against the host root.
  toolchain_root=None,
  ```

  so on the Python executor line every host demotes every slice naming
  `${TOOLCHAIN_ROOT}`, unconditionally — not "when the host has no
  detectable toolchain," which is what the oracle's lazy design and this
  ADR's own wording both imply.
- **The demotion is not the benign skip it sounds like on `--materialise`.**
  On `--execute` it correctly routes through `executionPolicy.missingTool`
  (default skip), the same seam the oracle uses. On `--materialise`,
  `build_cmd.py`'s `_MODE_MATERIALISE` branch binds the `demotions` return
  value and never reads it (tan-cli#505 item 3, measured repro): a demoted
  slice's `configArtefacts` are silently absent from the envelope's
  `written` list, `issues: []`, exit 0, `ok: true` — byte-identical whether
  `executionPolicy.missingTool` is `"skip"` or `"fail"`, i.e. the policy is
  not consulted on this path at all. The repro's own stated consequence: "A
  CI step that materialises then runs `west build` for that core gets
  default Kconfig instead of the project's, i.e. wrong firmware, with no
  signal on either side." That is a data-loss-shaped failure for a
  consumer, not a skipped build.
- **Net effect on this ADR's Lane-1 P1 env-injection half.** Still correctly
  not landed. Not blocked by a closed schema (unchanged: `slices[].env` /
  `slices[].toolchain` stay `additionalProperties: false`,
  `slices[].command.args` stays open) and no longer blocked by an unknown
  token on either the oracle or the Python line's *parser*. It is blocked by
  the Python executor line's *resolver* — `build_cmd.py`'s
  `toolchain_root=None` — which has no tracking issue of its own yet;
  [alp-sdk#1286](https://github.com/alplabai/alp-sdk/issues/1286) records
  this from the alp-sdk side.

## Amendment (2026-08-03 — Python Tan owns the active host checks)

The provisioning policy is unchanged, but exact Tan implementation paths in
the historical body now refer to the frozen v0.4.1 Rust oracle. The active
Python consumers are `python/tan/commands/doctor_cmd.py` (including
`ZEPHYR_SDK_INSTALL_VERSION` and the effective Python-floor checks) and
`python/tan/commands/bootstrap_cmd.py` (including `WORKSPACE_BLOCKING`). Keep
their tan-cli tests in parity with alp-sdk's `metadata/toolchains.json` and
`metadata/bootstrap.json` when either contract changes. The active structured
spelling is `tan doctor --format json`; `tan doctor --json` in the historical
body below names the superseded v0.4 surface.

## Amendment (2026-07-26 — answer the Arm GNU Toolchain open-evidence question)

"Open evidence"'s second bullet below asks whether the Arm GNU Toolchain is
required by any shipping path other than baremetal, framed against the
"Automate the Arm GNU Toolchain install" alternative: if nothing else needs
it, the `manualInstallHints` item *disappears* rather than gets automated.
Answered while fixing `docs/cross-platform-setup.md`'s over-narrow
GD32-only scoping:

- **Three paths need it, so the entry is scoped, not deleted.** Rebuilding
  the E1M-X V2N / V2N-M1 GD32 bridge firmware (`docs/gd32-bridge.md`,
  `docs/bring-up-v2n.md`, `docs/tutorials/07-recovering-a-bricked-bridge.md`);
  building the CC3501E bridge firmware's silicon-free stub target
  (`cc3501e-bridge-firmware:README.md`, `cc3501e-bridge-firmware:toolchain/arm-none-eabi.cmake`
  -- the CC3501E's *production* image builds with TI `ticlang`, not this
  toolchain); and hand-written bare-metal firmware targeting a real
  M-class core (`ALP_OS=baremetal`, no Zephyr).
- **This ADR's own "other than baremetal" framing rested on an imprecise
  premise.** What CI calls `baremetal` (`.github/workflows/pr-plain-cmake.yml`)
  is a host-toolchain compile smoke -- it configures and builds
  `-DALP_OS=baremetal` with the **host's own** compiler, not a cross
  toolchain, and proves nothing about a cross-compiled bare-metal build.
  No cross-compiled bare-metal recipe ships in-tree today. So "baremetal"
  as written in that bullet does not, by itself, need an Arm toolchain --
  it is hand-written bare-metal firmware *targeting real M-class silicon*
  (which the in-repo job does not exercise) that needs one.
- **Net effect:** the `manualInstallHints` entry stays -- scoped to the
  three paths above, not deleted -- and this remains a documentation-scope
  answer, not a decision to automate the install; that stays future work.
  `docs/cross-platform-setup.md` §2.3/§3.4/§4.3 and
  `metadata/bootstrap.json`'s `manualInstallHints.windows.note` carry the
  three-path scoping; ADR 0012's own Amendment cross-references this one.

## Amendment (2026-07-26 — tokened toolchain-root injection, not absolute paths)

Corrects the Decision section's toolchain-injection mechanism (the
**"Never mutate PATH."** paragraph: "Resolve absolute paths and inject
them..."). This is a correction of *mechanism*, not a reversal of the
decision -- the headline and its consequences still stand; only the word
"absolute" was wrong.

- **Read "resolve absolute paths and inject them" as tokened
  toolchain-root injection, resolved by the executor.** The build-plan
  already has the right mechanism for this, just not applied here yet:
  `metadata/schemas/build-plan-v1.schema.json`'s `planPathMode` (issue #865)
  states that the `tokened` mode means "every checkout/project-anchored absolute
  path this plan would otherwise embed is instead a literal `${SDK_ROOT}` /
  `${PROJECT_ROOT}` / `${PYTHON}` token ... tan-cli (PR #24) substitutes them
  at materialise time, rather than the SDK baking in this run's absolute
  checkout path." A toolchain root is the same class of fact: a
  `${TOOLCHAIN_ROOT}`-style token emitted in the plan, substituted by `tan`
  at materialise time exactly like the three tokens above -- not a literal
  absolute path baked in by alp-sdk.
- **"Never mutate PATH" and both stated consequences still stand.** No
  editor restart after an install, and two SDK versions coexisting on one
  host, are both delivered by tokened injection exactly as they would be by
  literal-absolute-path injection -- the token still resolves to an
  absolute path on the executor's host at the moment of use, and PATH is
  still never touched. Only the wire representation of that path was wrong.
- **This has no alp-sdk-only slice.** Both landing sites are closed,
  `additionalProperties: false` contracts: `slices[].toolchain`
  (`build-plan-v1.schema.json`) requires exactly
  `[targetTriple, compiler, sysroot, id]`, and `slices[].env` permits only
  `ALP_SDK_ROOT`. Widening
  either is a Wave-C contract edit, and `tan-core`'s build-plan parser
  (`crates/tan-core/src/build_plan.rs`) models only the core slice today --
  zero references to `toolchain` anywhere in it -- so an alp-sdk-side emit
  would be a schema field nothing on the consumer side reads. It needs a
  coordinated `tan` change first, and per [ADR 0020](0020-sdk-owns-build-execution.md)'s
  Amendment item 3, a Wave-C contract edit at unchanged `schemaVersion` must
  ship additive-optional with a strict-producer / tolerant-consumer rollout,
  the same way `executionPolicy` was corrected there.
- **The two Lane 1 P1 halves separated in practice.** This ADR's Decision
  fuses "the `sha256` lockfile" and "build-plan path injection" into one
  Lane 1 P1 bullet. Only the lockfile half shipped
  (`metadata/toolchains.json`, #962) -- it had a self-contained alp-sdk
  deliverable; the injection half does not, for the reason above, and stays
  open.
- **Footprint figures corrected.** The Alternatives entry ("Key the
  toolchain store by SDK version") and the Open evidence bullet
  below both carry an unmeasured estimate -- ~1 GB (minimal SDK +
  `arm-zephyr-eabi`) to ~17 GB (full bundle) -- sourced from a
  `pr-twister.yml` comment, never a measurement. Measured, linux-x86_64,
  minimal SDK + `arm-zephyr-eabi` (`metadata/toolchains.json`'s
  `measuredFootprint`): **172403720 bytes** compressed download (~164 MiB)
  and **2026739200 bytes** extracted on disk (~1.89 GiB), of which
  `hosttools/` is **1242632545 bytes** and `gnu/arm-zephyr-eabi/` is
  **784086497 bytes**. The estimate was wrong in both directions at once
  because it conflated the two numbers: ~6x too high on download, ~2x too
  low on disk.
- **Design consequence the measurement exposes.** `hosttools/` is 61% of
  the on-disk footprint -- larger than the compiler itself -- and it is what
  carries `dtc`. `west sdk install` installs it by default
  (`scripts/west_commands/sdk.py:452`:
  `if not args.interactive and not args.no_hosttools`). `--no-hosttools`
  nearly halves the on-disk store but loses `dtc`, which is exactly this
  ADR's still-open `dtc`/`gperf`-on-Windows question below. Recorded as a
  trade-off; not resolved here.

## Amendment (2026-07-26 — drop `-DCMAKE_MAKE_PROGRAM` from item 2's injection set; correct the previous amendment's schema claim; answer the dtc/gperf open-evidence bullet)

Three corrections; none reverses the Decision's headline.

- **Item 2's injection triple becomes a pair.** The Decision's **"Never
  mutate PATH."** paragraph names `-DCMAKE_MAKE_PROGRAM`,
  `ZEPHYR_SDK_INSTALL_DIR`, and `ZEPHYR_TOOLCHAIN_VARIANT`. Drop
  `-DCMAKE_MAKE_PROGRAM`: there is nothing for it to point at. `ninja` is a
  `prerequisites.windows` / winget tool (`metadata/bootstrap.json`), not a
  Zephyr SDK artifact -- this ADR's Context section already says so
  ("`west sdk install` does not ship `ninja`"), and
  `metadata/toolchains.json` lists only the minimal SDK and
  `arm-zephyr-eabi`. So a `${TOOLCHAIN_ROOT}/.../ninja`-style token would
  resolve to nothing on every host, and tan's contract deliberately folds a
  blank toolchain root to unresolved precisely so such a path cannot degrade
  silently. The real problem `-DCMAKE_MAKE_PROGRAM` appeared to solve -- an
  editor spawned before winget's `PATH` update lands, so CMake's generator
  search misses `ninja` -- is a host-runtime fact only the executor knows at
  spawn time; under ADR 0020's split that is tan's business, not plan
  content. The remaining pair, `ZEPHYR_SDK_INSTALL_DIR` /
  `ZEPHYR_TOOLCHAIN_VARIANT`, is unaffected -- both point at a real,
  `metadata/toolchains.json`-pinned Zephyr SDK artifact.
- **The Tier A row and the Decision's package-manager paragraph were never
  in tension -- Tier A's label is about elevation, not delivery
  mechanism.** The Tier A table's Contents column lists `ninja`, `cmake`,
  `dtc`, and `gperf` alongside the Zephyr SDK and `arm-zephyr-eabi`; the
  Decision's **"Signed package manager stays primary for the small host
  tools"** paragraph names `ninja` as one of those tools, and the dtc/gperf
  bullet below establishes that `dtc` and `gperf` are winget-delivered too
  -- so, read as "hermetic archive contents," the row disagrees with the
  Decision text on three tools, not the one this ADR flagged before. But
  Tier A's Rule column is "install after one consent click" -- a statement
  about *elevation and consent friction*, not about *which mechanism*
  delivers the tool. A user-scope winget install satisfies "no elevation,
  one consent click" exactly as a hermetic-archive unpack would, so the row
  and the Decision paragraph were never actually opposed; the row was
  underspecified about mechanism, not wrong about tier membership. Marked
  at the table itself, not just asserted here: the Tier A row now carries a
  footnote naming `ninja`, `dtc`, and `gperf` as package-manager-delivered
  and forward-pointing to this amendment, so a reader going top-down from
  the table hits the pointer instead of an unmarked ambiguity.
- **Correcting the previous ("tokened toolchain-root injection") Amendment's
  schema claim.** It states "both landing sites are closed,
  `additionalProperties: false` contracts", naming `slices[].toolchain` and
  `slices[].env`. That is accurate for those two, but with
  `-DCMAKE_MAKE_PROGRAM` dropped, the landing site that actually mattered
  for it was never either of those -- it was `slices[].command.args`
  (`build-plan-v1.schema.json`), a plain
  `{"type": "array", "items": {"type": "string"}}`: an open, unconstrained
  string array, not a closed contract needing a Wave-C schema edit to
  accept a new argument value.
  The previous Amendment's *conclusion* -- that this needed a coordinated
  `tan` change first -- still held, but for a different reason than the one
  it gave: the `${TOOLCHAIN_ROOT}` token simply did not exist in tan's
  substitution set until tan-cli#86, not because a schema was closed
  against it. The "closed contract" reasoning should not be inherited into
  future readings of that Amendment for this landing site.

  Schema-open is not gate-free, though. Seam-1 verifies command and env
  **shape** against the frozen oracle (ADR 0020's Amendment item 4 retune),
  so any new arg landing in `slices[].command.args` (or a new key landing in
  `slices[].env`) needs a comparator normalization entry in
  `tests/parity/seam1_field_diff.py` (confirmed present at that path) *and*
  its tan-cli vendored twin (`tan-cli/tests/parity/seam1_field_diff.py`,
  kept in lockstep per that Amendment's own instruction), plus regenerating
  `tests/fixtures/emit-snapshots/*.build-plan.snap`
  (`scripts/check_emit_snapshots.py`) -- otherwise a live plan carrying the
  new arg either silently diverges from the frozen oracle seam-1 diffs
  against, or the emit-snapshot gate flags stale goldens. (`*.zephyr-conf.snap`
  holds generated Kconfig content, unaffected by a command-arg change, so it
  is not part of this regeneration.)
- **Answering the Open evidence dtc/gperf bullet.** Settled without a clean
  Windows VM. `hosttools_windows-x86_64.7z` is the right asset to inspect
  because `west sdk install` installs hosttools by default unless
  `--no-hosttools` (`scripts/west_commands/sdk.py:452`, already established
  in the 2026-07-26 "tokened toolchain-root injection" Amendment above),
  not because it happens to be the only asset published. It is a
  **separately published** sdk-ng v1.0.1 asset (104312951 bytes),
  `sha256`-verified against upstream's own published `sha256.sum`
  (`b5aca806f7d3de696317db1c3902003421d366a083cb8d68f276c60f655ceaf0`), and
  listed with `7z l`: **1486 entries, 21 executables** (`openocd.exe`, 19x
  `qemu-*.exe`, `wget.exe`) -- **zero** matches for `dtc`, `gperf`,
  `device-tree`, or `devicetree` anywhere in the listing. The equivalent
  Linux hosttools bundle at the same SDK version
  (`hosttools/sysroots/x86_64-pokysdk-linux/usr/bin/dtc` in a local
  extracted `zephyr-sdk-1.0.1` tree) **does** ship `dtc`. So, for the two
  hosts actually inspected (`windows-x86_64`, `linux-x86_64`): the Zephyr
  SDK ships `dtc` on Linux but not on Windows, and ships `gperf` on
  neither -- `macos-aarch64`, also pinned in `metadata/toolchains.json`,
  was not inspected here. This is consistent with Zephyr's own
  native-Windows guide winget-installing `oss-winget.dtc` and
  `oss-winget.gperf` as a load-bearing step, not redundancy. Method
  recorded because it is reusable and cheaper than this ADR assumed:
  `hosttools_*` is a separately published asset, so the question was
  answerable by downloading and listing it from any host with `7z` -- no
  clean Windows VM required. Consumers:
  `scripts/alp_cli/doctor.py`'s `_check_dtc` / `_check_gperf` hints and
  `metadata/bootstrap.json`'s `manualInstallHints.windows.note` now state
  this plainly instead of the (false) "bundled with the Zephyr SDK on
  Windows" claim they carried before. The `.7z`-self-extraction half of
  that same Open evidence bullet stays answered-as-already-recorded, not
  newly answered here: `manualInstallHints.windows.note`'s pre-existing
  "7-Zip must already be on PATH..." line already states west delegates
  `.7z` extraction to patoolib, which shells out to an external
  7z/7za/7zr/7zz/7zzs/unar binary with no pure-Python fallback. The Arm GNU
  Toolchain bullet is untouched, exactly as the first (2026-07-26) Amendment
  above left it.

  This does not resolve the toolchain-store keying question (Alternatives,
  "Key the toolchain store by SDK version") or the Lane 0 prebuilt-blink
  question -- only the dtc/gperf bundle-contents question is settled.

## Context

Alp Lab sells modules, and a module vendor is judged on **time-to-first-blink**:
how long a customer takes from an unboxed EVK to running code, with no
documentation read.  NXP (MCUXpresso Installer) and Nordic (nRF Connect
Toolchain Manager) both ship one-click host provisioning.  A vendor whose
tooling is worse loses the design-in even when the silicon is better, and every
field-application hour spent on "install ninja" is margin gone.

Today the SDK stops one layer short of that.  `tan bootstrap` (native,
cross-platform since tan-cli#55) owns the Python layer — `.venv`, `west`,
`west init -l` + `west update`, `west zephyr-export`, Zephyr's
`requirements.txt`, the SDK's pip extras — and needs no elevation.  Everything
*below* that layer is declared but never installed:

- `metadata/bootstrap.json` declares `prerequisites.windows:
  ["git", "cmake", "python", "ninja"]` and `prerequisites.posix:
  ["git", "cmake", "python3", "ninja", "xz", "wget"]` — **names only**, no
  install commands.
- tan hardcodes the winget IDs per tool
  (`crates/tan-cli/src/commands/bootstrap/steps.rs`: `Git.Git`,
  `Kitware.CMake`, `Python.Python.3.12`, `Ninja-build.Ninja`), formats them
  into `"Missing required tools:"`, and exits non-zero.  It never runs them.
- `manualInstallHints.windows` states the policy outright: the Arm GNU
  Toolchain and the Zephyr SDK (`west sdk install`) are *"separate manual,
  one-time installs on native Windows -- not auto-installed by bootstrap.ps1"*.
- `docs/cross-platform-setup.md` §4.1 (winget lines) and §4.3 (download the Arm
  installer from arm.com by hand) are the human workaround for exactly this.

Observed on a real Windows 11 host, 2026-07-25: SDK v0.13.0 installed and
active, `cmake` / `git` / `python 3.11` / `winget` present, `ninja` absent —
bootstrap refused.  `dtc` and `gperf` were also absent.  The VS Code task
terminal rendered tan's non-zero exit as `failed to launch (exit code: 1)`,
which reads as if the binary never started.

Two facts constrain the fix more than they first appear:

1. **The extension already has fix plumbing.**  `src/toolchain.ts`'s
   `runToolchainFix(fixId)` calls `fixCommand(fixId, host())` from
   `@alp-sdk/core/toolchain/bootstrapPlan` and handles three kinds —
   `pointer` (open a URL), `guide` (per-OS quick-pick; the current host's
   command is runnable in a terminal), `bootstrap` — and
   `src/toolchain/doctorPanel.ts` already routes a `runToolchainFix` message.
   The missing-tool path simply never reaches it.
2. **`west sdk install` does not ship `ninja`.**  It is the right tool for the
   Zephyr SDK and `arm-zephyr-eabi`, but it would not have fixed the failure
   above.  It does not deliver `dtc` or `gperf` on native Windows either
   (verified; see Open evidence and the 2026-07-26 "drop
   `-DCMAKE_MAKE_PROGRAM`..." Amendment above).

## Decision

**Ownership.** Provisioning *logic* lives in tan; the *pins and install
commands* live in alp-sdk metadata; the extension is a renderer over
`tan doctor --json`.  This is ADR 0020's split applied one layer down — a
hardcoded install table in tan is the same hand-port drift RFC #843 already
cost us once.

**Do not rehost toolchain binaries.**  Pin upstream canonical URLs plus a
`sha256` per artifact in a lockfile and download from origin.  Mirror only as
an explicit enterprise/offline fallback, with corresponding source alongside.

**Key the cache by artifact, not by SDK version.**
`~/.alp/toolchains/<artifact>-<version>/` (e.g. `zephyr-sdk-0.17.0-arm-zephyr-eabi`),
and each SDK version's lockfile *references* artifacts.  `ALP_TOOLCHAIN_ROOT`
overrides the root for bench machines and CI.

**Signed package manager stays primary for the small host tools** (`git`,
`cmake`, `ninja`) — hermetic archives are primary only for the large pinned
compilers, which tan downloads itself, hash-checked against the pins in
`metadata/toolchains.json` (tan-cli#1556, see the 2026-10-21 Amendment).  Vendoring the Python interpreter is worth it regardless: it
kills the Microsoft-Store alias and the version-drift traps.

**Never mutate PATH.**  Resolve absolute paths and inject them
(`-DCMAKE_MAKE_PROGRAM`, `ZEPHYR_SDK_INSTALL_DIR`,
`ZEPHYR_TOOLCHAIN_VARIANT`).  The injection is *emitted by alp-sdk's
build-plan* and *consumed by tan*.  Consequences: no editor restart after an
install, and two SDK versions coexist on one host.

**Three tiers, one consent screen** listing artifact, source, size and licence:

| Tier | Contents | Rule |
|---|---|---|
| A — hermetic, no elevation | Zephyr SDK + `arm-zephyr-eabi`, `ninja`\*, `cmake`, `dtc`\*, `gperf`\*, west + pip deps, `tan` | install after one consent click |
| B — needs elevation | J-Link / WinUSB drivers, Linux udev rules, WSL2 enablement | prompt once, **skippable**, and show the command with a "Run for me" button |
| C — licence-gated third party | DEEPX DX-M1 SDK, vendor NPU compilers | never silently fetched; show licence, then verify |

\* `ninja`, `dtc`, and `gperf` are delivered by the signed package manager
(winget/apt/brew), not unpacked from a hermetic archive -- see the
2026-07-26 "drop `-DCMAKE_MAKE_PROGRAM`..." Amendment above. Tier A
membership here means "no elevation, one consent click," not "shipped as
a hermetic archive" -- delivery mechanism and elevation are independent
axes, and this row was never actually in tension with the Decision's
package-manager paragraph below.

The rule is **never *require* copying a command** — not "never print one".
Corporate security teams want to see what will run, and J-Link's licence likely
forbids silent redistribution without a Segger agreement.

**`tan doctor --json` is a versioned contract.**  It rides the existing
envelope (`{command, ok, exitCode, project, data, issues}`) and gets a golden
fixture + key-set conformance gate, the same protection the `--emit kconfig`
contract has.  The Toolchain Doctor panel becomes the onboarding surface: every
requirement with a state (Ready / Will install / Needs you), one "Fix all", a
per-row "why".

**Sequence per lane, not globally.**  The three customer paths have different
first rungs, and a single P0/P1/P2 list mis-prioritises two of them.

- **Lane 0 — prebuilt blink (runs parallel to everything).**  A signed
  prebuilt image per SKU, flashed by `tan` with an extension button, before any
  toolchain exists.  Proves board, cable, driver and flash path in minutes and
  decouples first success from a 1 GB+ download.  This is the highest-leverage
  item and it is absent from the SDK today.
- **Lane 1 — Zephyr on Cortex-M.**
  - *P0a (extension)* — run `tan doctor` **before** spawning the bootstrap
    terminal and render the envelope's `issues` as Fix buttons through the
    existing `runToolchainFix`.  A missing `ninja` stops reading as
    `failed to launch (exit code: 1)`.  Small delta; the plumbing exists.
  - *P0b (alp-sdk + tan)* — `prerequisites.install.{windows,posix,macos}` in
    `metadata/bootstrap.json` (the shape `nativeLibHints.command` already
    uses), and `tan doctor --fix` executes them.  This is what actually fixes
    the observed host.
  - *P1* — tan's own pinned download of the Zephyr SDK minimal bundle and the
    `arm-zephyr-eabi` toolchain archive into the artifact-keyed store (was
    `west sdk install --install-dir` until tan-cli#1556), the
    `sha256` lockfile, and build-plan path injection.
- **Lane 2 — Yocto on Cortex-A** (RZ/V2N, i.MX 93).  First rung is a
  **published container image** (plus WSL2 distro provisioning on Windows), not
  archives: a home-directory archive set cannot express a Yocto host.  Per
  ADR 0010 and ADR 0012 this lane is Linux-only by upstream constraint.

**Cross-cutting requirements** for the downloader and doctor, cheap now and
expensive as support tickets later:

- Honour the system proxy and custom CA bundles.  A TLS-intercepting middlebox
  rewrites a download and the `sha256` fails — the error must say
  *proxy/CA interference*, never *corrupt download*.
- Resumable partial downloads and idempotent re-entry; a consent flow on a slow
  link will be abandoned mid-way.
- Doctor checks `LongPathsEnabled`, spaces in `%USERPROFILE%` (Zephyr has
  historically broken there), non-admin accounts (Tier A must need zero
  elevation — winget user-scope installs comply), and `windows-arm64`, which has
  **no official Zephyr SDK host build** and must be routed to WSL2-aarch64 with
  a clear message.  Apple silicon is fine.
- Two users on one bench machine duplicate the per-user store.  Acceptable;
  `ALP_TOOLCHAIN_ROOT` is the escape hatch.

## Alternatives

**Rehost every artifact on Alp Lab infrastructure.**  Buys immunity to upstream
URL churn and one origin for air-gapped export.  Rejected: GPLv3 corresponding-
source obligations for the GCC-based toolchains, an Arm EULA review, bandwidth
and uptime we would own, a download domain with zero AV reputation, and TLS-
intercepting middleboxes distrusting it.  Pinning upstream inherits upstream's
provenance and carries no legal surface; its only real loss — an upstream
deleting a release — is covered by the fallback mirror.

**Hermetic archives for everything, including the small tools.**  Best on
reproducibility.  Rejected for the small tools: Windows Defender and SmartScreen
quarantine unsigned `ninja.exe` / `arm-*-gcc.exe` unpacked into a user profile,
a failure discovered only on customer hosts.  Kept for the large pinned
compilers, which are `sha256`-verified and SDK-managed.

**Key the toolchain store by SDK version** (`~/.alp/toolchains/<sdk-version>/`).
Rejected: duplicates roughly 1 GB (minimal SDK + `arm-zephyr-eabi`) to ~17 GB
(full bundle) per SDK release, and migrating customer machines off a wrong
layout later is miserable while choosing the right one now is free.  Keyed by
artifact, the matrix scales with *architectures and NPU vendors*, not SKUs —
one Cortex-M toolchain serves every Alif/Renesas/NXP module.

**One global P0/P1/P2 ordering.**  Rejected: it front-loads the Zephyr lane and
files containers as polish, but for an A-core customer the container *is*
onboarding.

**`west sdk install` as the first step.**  Rejected as *first*: it does not
ship `ninja`, so it does not fix the failure we actually observed.  Retained as
Lane 1 P1 — Apache-2.0, upstream URLs, `--install-dir` and toolchain subsetting
already proven by our own `pr-twister.yml`
(`west sdk install --gnu-toolchains arm-zephyr-eabi --no-hosttools`), and it may
remove the separately-managed Arm GNU Toolchain from the Zephyr path entirely.

**Automate the Arm GNU Toolchain install.**  Deferred pending evidence: if no
shipping path other than baremetal needs it, the `manualInstallHints` item
*disappears* rather than gets automated — the cheapest fix available.

## Open evidence

These block P1 tickets, not P0:

- ~~Contents of the Zephyr SDK **Windows** bundle at the pinned version:
  does `west sdk install` deliver `dtc` and `gperf` on win-x64, and does it
  self-extract `.7z` on a host with no 7-Zip?  Test on a clean Windows
  VM.~~ **Answered** — see the 2026-07-26 "drop `-DCMAKE_MAKE_PROGRAM`..."
  Amendment above: for the hosts inspected (`windows-x86_64`,
  `linux-x86_64`), neither `dtc` nor `gperf` ships in the Windows hosttools
  bundle — the archive `west sdk install` installs by default — verified
  via `7z l` against a `sha256`-checked `hosttools_windows-x86_64.7z`, no
  clean Windows VM needed. The `.7z`-self-extraction half was already
  answered before this amendment, not newly here:
  `manualInstallHints.windows.note`'s pre-existing "7-Zip must already be
  on PATH..." line already states west delegates `.7z` extraction to
  patoolib, which shells out to an external 7z/7za/7zr/7zz/7zzs/unar binary
  with no pure-Python fallback.
- Is the Arm GNU Toolchain required by any shipping path other than baremetal?
- ~~Real per-artifact sizes for our minimal set.  The ~17 GB figure is a
  comment in `pr-twister.yml`, not a measurement.~~ **Answered** — see the
  2026-07-26 "tokened toolchain-root injection" Amendment above;
  `metadata/toolchains.json`'s `measuredFootprint` carries the real numbers.

## Consequences

Good:

- First success stops depending on a toolchain download at all (Lane 0), and
  the common Windows blocker becomes a button instead of a printed command.
- No PATH mutation means no editor restart and no "reopen PowerShell" step, and
  side-by-side SDK versions become possible rather than accidental.
- Install commands live in one place all three executors read, so
  `bootstrap.sh`, `bootstrap.ps1` and tan cannot drift.
- The `sha256` lockfile, embedded in `tan support-bundle`, lets a customer prove
  their CI matches ours — what an industrial qualification audit asks for.
- Offline export/import is nearly free once Tier A is archives.

Bad / costs:

- A lockfile per SDK release is a new maintenance surface, and upstream URL
  churn now breaks builds until the pin moves.
- The consent screen and Tier B elevation flow are real UI work that cannot be
  skipped without breaking corporate-host trust.
- Tier C stays manual by law, so NPU onboarding remains multi-step.
- Doctor grows host-specific checks (long paths, spaced home, arm64) that only
  earn their keep on customer machines we cannot test directly.

## Related

- [ADR 0012](0012-cross-platform-developer-host.md) — cross-platform developer
  host; Linux required only for Yocto.  This ADR automates what 0012 documented.
- [ADR 0020](0020-sdk-owns-build-execution.md) — Python Tan owns the normal
  relocated planner and executor; alp-sdk retains the reference producer.
- [ADR 0010](0010-heterogeneous-os-orchestration.md) — why Lane 2 is Linux-only.
- `docs/cross-platform-setup.md` — the manual per-OS steps this replaces.
