# Local CI: running twister + smoke builds on your dev box

This is the page for: *"how do I reproduce the GitHub Actions
twister run on my own machine so I'm not waiting on push → CI
roundtrip every iteration?"*

The CI workflow (`.github/workflows/pr-twister.yml`) runs natively
on `ubuntu-latest` (no docker container) with `ZEPHYR_TOOLCHAIN_VARIANT=host`
so the `native_sim/native/64` build uses the runner's stock gcc.
That makes the CI ~5 min and avoids the 17 GB Zephyr CI Docker image.
Doing the same setup on a dev box once gives you a ~30-second
iteration cycle for the same checks.

## What you need

| Piece                          | Why                                                 |
|--------------------------------|-----------------------------------------------------|
| Zephyr v4.5.0 (pinned)         | Twister, board files, the kernel itself.            |
| Zephyr SDK 1.0.1 (arm-eabi)    | Cross-compiler for the `*.aen` scenarios — optional for native_sim. |
| System gcc + g++               | `native_sim/native/64` builds use host gcc (CI does the same). |
| `dtc` (devicetree compiler)    | Preprocesses board `.dts` files.                    |
| `gperf`                        | Kconfig hash tables.                                |
| Python (3.12+ to actually build; 3.10+ runs `west`/project loader/pytest) | Zephyr v4.5.0's own `cmake/modules/python.cmake` hardcodes a 3.12 floor -- twister and any real `west build` configure through it and refuse below that, independent of `metadata/bootstrap.json`'s `prerequisites.pythonMinVersion` (still 3.10 -- see [`docs/cross-platform-setup.md`](cross-platform-setup.md) §1.1 for why it isn't raised to match). |
| `west` (`pip install west`)    | Manifest tool that owns the workspace.              |

The SDK supports two host layouts:

- **WSL2 on Windows** (required for `native_sim` builds; upstream
  Zephyr supports native_sim on Linux/macOS only — there is no
  native-Windows native_sim target).
- **Pure Windows** (works for the cross-compiled `*.aen` scenarios
  only; falls back to MSYS2 for host tools).

Pick whichever matches your day-to-day workflow.  You can have
both side-by-side -- the Windows-side and WSL-side Zephyr
workspaces don't share files.

## Path A — WSL2 (recommended for full CI parity)

This is the path that matches GitHub Actions exactly.

1. **Make sure WSL2 + Ubuntu are installed.**
   `wsl --status` should report at least one Ubuntu distribution.
   If not: `wsl --install -d Ubuntu` from an elevated PowerShell.

2. **Inside WSL Ubuntu, install the build deps** (once), with `west` in a
   virtual environment, because Ubuntu 24.04 refuses a `pip3 install` into
   the system Python:
   ```sh
   sudo apt update
   sudo apt install -y python3-pip python3-venv git cmake ninja-build \
                       gcc g++ device-tree-compiler gperf
   python3 -m venv ~/zephyrproject/.venv
   source ~/zephyrproject/.venv/bin/activate   # repeat in each new shell
   pip install west
   ```

3. **Clone Zephyr v4.5.0 into your home directory.**  This keeps
   the workspace on WSL's native ext4 (Linux file-system speed),
   not the slower 9P mount of `C:\`:
   ```sh
   west init -m https://github.com/zephyrproject-rtos/zephyr --mr v4.5.0 ~/zephyrproject
   cd ~/zephyrproject
   west update
   pip install -r zephyr/scripts/requirements-base.txt \
               -r zephyr/scripts/requirements-build-test.txt \
               -r zephyr/scripts/requirements-run-test.txt
   ```
   Zephyr's full `requirements.txt` also installs its contributor checks,
   one of which (`tree-sitter-cmake`) compiles from source and needs the
   Python headers (`python3-dev`).  Twister does not use them.

4. **Clone alp-sdk onto WSL's native ext4 and hook it in via
   `EXTRA_ZEPHYR_MODULES`.**  Keep the checkout under your WSL home
   (`~/dev/alp-sdk`) rather than on a `/mnt/c/...` Windows path —
   the native-ext4 clone avoids the slow 9P interop bridge and cuts
   per-build configure time dramatically (see "What's slow on WSL"
   below):
   ```sh
   git clone https://github.com/alplabai/alp-sdk ~/dev/alp-sdk
   ```
   Add the following lines to your shell rc file (`<your-shell-rc>`
   -- see [`docs/cross-platform-setup.md`](cross-platform-setup.md)
   section 5 for the per-shell file name on each OS) so every
   shell has them:
   ```sh
   export ZEPHYR_BASE=$HOME/zephyrproject/zephyr
   export ZEPHYR_TOOLCHAIN_VARIANT=host
   export EXTRA_ZEPHYR_MODULES=$HOME/dev/alp-sdk
   ```
   If you must work against a Windows-side checkout instead, point
   `EXTRA_ZEPHYR_MODULES` at its `/mnt/c/...` path — but expect the
   slower builds described below.
   For `*.aen` cross-compiled scenarios you also need the Zephyr
   SDK; install it under `~/zephyr-sdk-1.0.1/` and add:
   ```sh
   export ZEPHYR_SDK_INSTALL_DIR=$HOME/zephyr-sdk-1.0.1
   ```

5. **Run twister.**  `-i` starts an interactive shell. Ubuntu's
   default rc file returns early in any other shell, so the variables
   from step 4 would be missing:
   ```sh
   wsl -d Ubuntu -- bash -ic '
     source ~/zephyrproject/.venv/bin/activate &&
     cd ~/dev/alp-sdk &&
     python3 scripts/gen_example_alp_conf.py &&
     python3 $ZEPHYR_BASE/scripts/twister \
        --testsuite-root examples \
        -p native_sim/native/64 \
        --build-only'
   ```
   For a single example, add `-s alp_sdk.examples.<name>.native_sim`.

Build artefacts land in `twister-out/` under the checkout.

### What's slow on WSL

If you work against a Windows-side checkout, WSL2 reads
`/mnt/c/...` over a 9P interop bridge.  CMake's configure step does
~hundreds of `stat()` calls, which adds ~5-10 s per build over the
native-ext4 path.  This is exactly why step 4 puts the checkout on
native ext4 (`~/dev/alp-sdk`) -- compilation drops to ~10 s per
build versus the `/mnt/c` path.

## Path B — Pure Windows

This is the path for cross-compiled builds only (Alif Ensemble,
Renesas V2N targets via arm-zephyr-eabi).  Native_sim
builds are not supported on Windows by upstream Zephyr.

1. **Install Python 3.12+** from python.org (the Microsoft Store
   variant works but the launcher has worse PATH ergonomics).  A
   cross-compiled `west build` configures through Zephyr's own
   `cmake/modules/python.cmake` the same as `native_sim` does, so it
   needs the same 3.12 floor -- see [`docs/cross-platform-setup.md`](cross-platform-setup.md)
   §1.1.

2. **`pip install west`** in your user site-packages:
   ```pwsh
   python -m pip install --user --upgrade west
   ```
   Then add the user Scripts dir to your User PATH (one-time):
   ```pwsh
   $scripts = (python -c "import sysconfig; print(sysconfig.get_paths()['scripts'])")
   [Environment]::SetEnvironmentVariable('Path', "$([Environment]::GetEnvironmentVariable('Path','User'));$scripts", 'User')
   ```

3. **Install MSYS2** (https://www.msys2.org) and grab the host
   tools the SDK build invokes:
   ```sh
   pacman -S mingw-w64-x86_64-gcc mingw-w64-x86_64-dtc mingw-w64-x86_64-gperf
   ```
   Add `C:\msys64\mingw64\bin` to your User PATH.

4. **Initialise the Zephyr workspace** somewhere off `C:\`'s root
   (Windows MAX_PATH bites long build paths):
   ```pwsh
   west init -m https://github.com/zephyrproject-rtos/zephyr --mr v4.5.0 C:\dev\zephyrproject
   cd C:\dev\zephyrproject
   west update
   python -m pip install --user -r zephyr\scripts\requirements.txt
   ```

5. **Install the Zephyr SDK 1.0.1** (minimal + arm-zephyr-eabi
   only is enough; ~1.5 GB).  Download from
   `github.com/zephyrproject-rtos/sdk-ng/releases/v1.0.1`,
   extract `zephyr-sdk-1.0.1_windows-x86_64_minimal.7z` to
   `C:\dev\zephyr-sdk-1.0.1\`, then unpack the
   `toolchain_windows-x86_64_arm-zephyr-eabi.7z` into the same
   directory.  Register with CMake:
   ```pwsh
   cd C:\dev\zephyr-sdk-1.0.1
   cmake -P cmake\zephyr_sdk_export.cmake
   ```

6. **Persist env vars** (User scope -- survives reboots):
   ```pwsh
   [Environment]::SetEnvironmentVariable('ZEPHYR_BASE', 'C:\dev\zephyrproject\zephyr', 'User')
   [Environment]::SetEnvironmentVariable('ZEPHYR_SDK_INSTALL_DIR', 'C:\dev\zephyr-sdk-1.0.1', 'User')
   [Environment]::SetEnvironmentVariable('ZEPHYR_TOOLCHAIN_VARIANT', 'zephyr', 'User')
   [Environment]::SetEnvironmentVariable('EXTRA_ZEPHYR_MODULES', 'C:\dev\alp-sdk', 'User')
   ```

7. **Run a cross-compiled build** to confirm everything's wired:
   ```pwsh
   py -3 scripts\gen_example_alp_conf.py examples\peripheral-io\drone-autopilot
   west build -b alp_e1m_aen801_m55_hp/ae822fa0e5597ls0/rtss_hp examples\peripheral-io\drone-autopilot -- -DEXTRA_CONF_FILE=generated/alp.conf
   ```

`native_sim` builds on Windows will fail at the DTS preprocess
step with `Could not find CMAKE_C_COMPILER using the following
names: gcc` (it expects a POSIX gcc; MSYS2 doesn't satisfy
Zephyr's expected layout for `native_sim`).  Cross to the WSL
path for those.

## Faster reruns of `test-all.sh`

Twister is most of a `bash scripts/test-all.sh --target dev` run. Four things
keep it short:

- **Overlap.** When twister runs, it starts in the background. The read-only
  stages (clang-format, shellcheck, bash32-parse, metadata, the gate scripts,
  the parallel half of pytest, ...) run as a bounded pool of at most
  `ALP_GATE_STAGE_JOBS` (default 4) at once, slowest first, whether or not
  twister runs -- so a docs-only run that skips twister still overlaps its
  slow stages with each other. Their output is captured and printed in the
  usual stage order at the end. The stages that write the checkout --
  `generated-files`, `alp-lock`, `abi-strict` (main) and the
  `pytest-repo-writes` row (the `repo_writes` pytest modules) -- run only
  after twister and the whole pool have finished, because regenerating headers
  under a live twister build flakes it. Every stage line and SUMMARY row
  carries its wall seconds. The overlap is skipped automatically when
  `ALP_TWISTER_JOBS` is set (the memory-tight signal) or `MemAvailable` is
  below `ALP_GATE_MIN_MEM_KB` (default 12 GiB), and `ALP_GATE_SERIAL=1` turns
  it off by hand for debugging: one stage at a time, live output, one
  `pytest-scripts` row.
- **No double work.** pytest tests marked `gate_duplicate` re-run, from
  pytest, exactly the live-repo check that a gate stage of the same
  `test-all.sh` run runs (public-private, `check_emit_snapshots.py`,
  `check_zephyr_conf_parity.py`). A full `test-all.sh` run deselects them
  whenever it schedules those stages; if one of those stages cannot run it
  shows as `[GAP]` (exit 2), so nothing is dropped silently. The two gate
  scripts' `byte-identical` success line, which the pytest twins also
  asserted, is required by the `required-gate-scripts` stage itself.
  `--zephyr-only` and a plain `pytest tests/scripts/` (CI) still run the
  pytest twins.

- **Change-aware selection, and a smoke subset instead of the full set.** The
  twister stage (in the default run and in `--target dev`) first asks
  `scripts/select_checks.py` whether the change
  leaves every native_sim build input alone. It diffs against the merge base
  with `origin/dev` (so `git fetch origin dev` first; `--select-base REF`
  uses another ref) and counts uncommitted and untracked files too. A docs,
  changelog, Yocto-layer or pytest-only change skips twister. Anything the
  script cannot prove irrelevant does **not** run the full ~270-config set
  locally: it runs a bounded **smoke** subset -- the suites the changed files
  sit in plus a fixed set (`SMOKE_SUITES` in `scripts/select_checks.py`: the
  core peripheral API, one chip-driver suite, the console, an errno and a
  registry unit test, and `hello-world`), about 2-3 minutes on a warm
  `ccache`. The stage row reads `PASS (smoke; full set runs in CI)` and the
  summary ends with a note, so a local green is never mistaken for full
  twister coverage. The full set is CI's job: `pr-twister.yml` runs it in eight
  shards on the PR (CI never uses the smoke mode). Pass `--full` to
  run the whole set locally; `--target main` always does. See what it
  decided, and why:

  ```sh
  python3 scripts/select_checks.py --base origin/dev --worktree --local
  ```

- **A warm ccache in any checkout.** Zephyr uses `ccache` when it is on
  `PATH`. `test-all.sh` exports `CCACHE_BASEDIR=<checkout>` and
  `CCACHE_NOHASHDIR=1` unless your ccache config already sets `base_dir`, so
  objects built in one clone or worktree are hits in the next one at a
  different path. Reusing one checkout (`git fetch` + `git checkout`) rather
  than re-cloning also saves the clone itself. `twister-out/` is NOT
  reused: `test-all.sh` deletes and rebuilds it every run
  (`--clobber-output`, so a long-lived checkout does not pile up
  `twister-out.1`, `.2`, ... at several GB each). That is deliberate:
  each example's `generated/alp.conf` is pre-generated from `board.yaml`
  and `metadata/` (`scripts/gen_example_alp_conf.py`) outside CMake's
  dependency graph, so an incremental twister rebuild (`--no-clean`) could
  miss a metadata change.

## Cheap pre-push checks (no toolchain needed)

You don't need any of the above to catch the most common CI
breakers.  Before pushing:

```sh
# YAML syntax across every testcase / metadata file
python -c "import yaml,glob; [yaml.safe_load(open(f)) for f in glob.glob('examples/**/testcase.yaml', recursive=True)]"
python -c "import yaml,glob; [yaml.safe_load(open(f)) for f in glob.glob('metadata/**/*.yaml', recursive=True)]"

# Loader smoke (serial). CI runs it faster in two phases: a parallel sweep,
# then the modules that write into the checkout on their own. Never run bare
# `-n` over tests/scripts (see tests/scripts/conftest.py _REPO_WRITER_MODULES):
#   pytest tests/scripts/ -q -n auto -m "not repo_writes"
#   pytest tests/scripts/ -q -m repo_writes
pytest tests/scripts/ -q

# Doc drift: dead SDK-symbol refs in docs + docs-index integrity
python scripts/check_doc_drift.py
```

These run in seconds and catch 80% of the regressions that
require a CI roundtrip otherwise -- the YAML indentation bugs,
the metadata schema violations, the loader's emitter logic.

## See also

- [`docs/getting-started.md`](getting-started.md) -- one-shot setup
  walkthrough for the **consumer** path (you're using the SDK in
  an application).  This page is the **contributor** equivalent.
- [`docs/zephyr-version-policy.md`](zephyr-version-policy.md) --
  why we pin to v4.5.0.
- [`docs/troubleshooting.md`](troubleshooting.md) -- diagnostic
  cookbook for common build failures.
