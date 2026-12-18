### Fixed — bootstrap no longer needs a C compiler on Linux and macOS (#3188)

**`tan bootstrap`, `scripts/bootstrap.sh` and `scripts/bootstrap.ps1` install only the Zephyr Python packages you need to build, sign, flash and run `twister`.** Zephyr v4.5.0's full `requirements.txt` also installs its contributor checks. One of those, `tree-sitter-cmake`, has no Linux or macOS wheel, so bootstrap failed with `Failed building wheel for tree-sitter-cmake` on a machine without a C compiler and the Python headers. `zephyr.requirementsPath` in `metadata/bootstrap.json` now names `requirements-base.txt`, and `pip.sdkExtras` adds the packages `twister` imports (`ply`, `natsort`, `junitparser`, `pytest`). `tan` v0.8.0 reads both, so it installs the new set without an update.

A new workspace therefore no longer contains Zephyr's optional tools. Install the ones you use into the workspace venv, for example `pip install pyocd`:

- Flashing, debugging and device tools: `pyocd`, `spsdk`, `lpc_checksum`.
- Coverage and reports: `gcovr`, `coverage`, `junit2html`, `plotly`, `graphviz`.
- Libraries: `numpy`, `opencv-python`, `Pillow`, `cbor` (`cbor2` is still installed), `zeroconf`, `spdx-tools`, `GitPython`, `PyGithub`.
- Linters and contributor checks: `clang-format`, `gitlint-core`, `mypy`, `pylint`, `ruff`, `sphinx-lint`, `tree-sitter`, `unidiff`, `vermin`, `yamllint`.

Existing workspaces keep what they have.

The bootstrap scripts now run `west zephyr-export` after the Python packages are installed, and warn if it fails. Since Zephyr v4.5.0 the command needs `jsonschema`, so on a new workspace it failed and the scripts carried on.

`tan bootstrap` in v0.8.0 still runs that command too early and ignores the failure (tan-cli#1616). `tan build` is not affected. If you run CMake or `west build` yourself without `ZEPHYR_BASE` set, activate the workspace venv and run `west zephyr-export` once from the workspace directory after bootstrap.

The manual setup steps in `docs/getting-started.md`, `docs/cross-platform-setup.md` and `docs/troubleshooting.md` install `jsonschema` first too, and the Linux and macOS steps now use a virtual environment, because Ubuntu 24.04 and Homebrew refuse a system-wide `pip3 install`.
