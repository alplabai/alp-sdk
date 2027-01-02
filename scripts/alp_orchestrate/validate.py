#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Cross-field validators (P2.1 + P2.3 of v0.6).

The post-parse consistency rules over a resolved BoardProject / its slices: the
curated-library + TLS-provider sets, boot-signing family support,
`_validate_consistency` (the big cross-field pass), and the per-slice OS-class /
loader-rule enforcement. Pure checks -- they read the model and raise
OrchestratorError; nothing here mutates or emits. Extracted as the #285 validate
seam. The OS-class taxonomy comes from topology.py.
"""

from __future__ import annotations

import json
import sys
from pathlib import Path
from typing import TYPE_CHECKING, Optional

from . import libraries as _library_layer
from .models import OrchestratorError, Slice
from .orchestrator import STOCK_IMAGE_APP, STOCK_SHIM_APP
from .paths import METADATA_ROOT, REPO
from .secure import (PSA_KEY_SLOT_DEFAULT, psa_crypto_cores,
                     psa_key_slot_count, tfm_host_cores, tfm_requested)
from .topology import _core_os_choices, _cross_class_os

if TYPE_CHECKING:
    from .models import BoardProject  # noqa: F401


def _curated_library_names(metadata_root: Path) -> frozenset[str]:
    """The curated `libraries:` set, derived from the real registry instead
    of hand-listed (#1197 WS6-c #610 §6): every metadata/libraries/<name>.yaml
    manifest is reachable either via its legacy token in
    metadata/library-aliases-v1.json (`aliases: {token: canonical}`) or,
    absent an alias entry, via its own name with hyphens folded to
    underscores.  This is the same reachability rule
    scripts/check_library_registry.py's `_registry_vs_curated` cross-checks
    this set against, so the two can no longer drift the way the old
    hand-maintained frozenset did (9 curated libraries silently missing).
    Used by `_validate_consistency()` to reject `extra_libraries:` slugs
    that collide with the curated set (the curated library MUST be
    declared via `libraries:` -- the escape hatch is for non-curated
    entries only)."""
    libdir = metadata_root / "libraries"
    if not libdir.is_dir():
        return frozenset()
    manifests = {p.stem for p in libdir.glob("*.yaml")}
    alias_p = metadata_root / "library-aliases-v1.json"
    aliases: dict[str, str] = {}
    if alias_p.is_file():
        doc = json.loads(alias_p.read_text(encoding="utf-8"))
        aliases = doc.get("aliases") or {}
    reverse_alias = {canonical: token for token, canonical in aliases.items()}
    return frozenset(reverse_alias.get(m, m.replace("-", "_")) for m in manifests)


_CURATED_LIBRARIES: frozenset[str] = _curated_library_names(METADATA_ROOT)


def _boot_signing_supported_for_family(
    family: str,
) -> Optional[frozenset[str]]:
    """Return the allowed `boot.signing.algorithm:` values for a SoM
    family, or None when the family is unknown (caller accepts any
    schema-enum value).

    Per the v0.6 P2.3 cross-field-validator pass:
      - Alif Ensemble (with OPTIGA Trust M as attestation root):
        `ecdsa_p256`, `ed25519` only.  RSA is excluded -- the OPTIGA
        slot type paired with the AEN secure-boot flow is ECC-only.
      - Renesas RZ/V2N (+ V2N + DEEPX): `ecdsa_p256`, `rsa2048`,
        `rsa3072`.  ed25519 is excluded (not in the U-Boot
        fit-signature stack used on V2N today).
      - Unknown families: None (validator falls through to the schema
        enum -- don't block on missing capability data for
        in-development presets).
    """
    f = (family or "").lower()
    if f.startswith("alif-ensemble"):
        return frozenset({"ecdsa_p256", "ed25519"})
    if f.startswith("renesas-rzv2n"):
        return frozenset({"ecdsa_p256", "rsa2048", "rsa3072"})
    return None


# TLS providers acceptable for `cores.<id>.iot.tls: true` (rule 3).
# A library named `mbedtls` or `bearssl` in either `libraries:` or
# `extra_libraries:` satisfies the requirement.
_TLS_PROVIDERS: frozenset[str] = frozenset({"mbedtls", "bearssl"})


def _validate_consistency(project: "BoardProject") -> None:
    """Cross-field validation that the schema can't express cleanly.

    Runs after the project is fully assembled by `load_board_yaml()`.
    Raises `OrchestratorError` for hard violations; emits stderr
    `WARN: ...` lines for soft signals (rules 4 + 5).

    Rules (v0.6 P2.3):

    1. `ota.provider: mender` requires at least one
       `cores.<id>.os: yocto` slice.  Reason: server-mode Mender is a
       Yocto-only flow today; the Zephyr-side dispatch
       (Mender-MCU-client) lands separately per ADR 0009.
    2. `boot.signing.algorithm:` must be in the SoM family's supported
       set (see `_boot_signing_supported_for_family`).  Unknown
       families pass through (don't block on missing capability data).
    3. `cores.<id>.iot.tls: true` requires `libraries:` (curated,
       project-wide OR `cores:`-scoped -- both channels checked via
       `libraries.scoped_names`, #1359 follow-up) OR `extra_libraries:`
       (open-set) to include `mbedtls` or `bearssl`.
    4. WARNING (not error): `cores.<id>.inference.default_arena_kib`
       larger than `cores.<id>.memory.heap_kib`; inference may OOM.
    5. WARNING (not error): `cores.<id>.power.sleep_mode != disabled`
       with no `wakeup_sources:` declared; device will sleep but can't
       wake.
    6. `cores.<id>.build:` / `cache:` / `runtime:` /
       `memory.workqueue_stack_kib` only on a Zephyr core (#3204), and
       `cache.<x>: true` only on a core that has that cache.
    7. `security.psa.tfm: true` needs a Zephyr core on a `/ns` board
       target (#3217; see `_enforce_tfm_target`).
    8. Every `security.psa` value set must reach the build
       (`_enforce_psa_fields_wired`).

    Also enforces the `extra_libraries:` invariants the schema can't
    cleanly express (P2.1):

      - Exactly one of `kconfig:` / `profile:` per entry.
      - Names globally unique across every core's `extra_libraries:`.
      - Names don't collide with the curated `libraries:` enum.
      - `profile:` paths resolve to a real file (repo-relative).

    The curated set is recomputed against `project.effective_metadata_root()`
    (NOT the module-level `_CURATED_LIBRARIES`, which stays pinned to the
    SDK's own in-tree metadata/ for `check_library_registry.py`'s
    self-consistency gate) so an `--metadata-root` override's own curated
    libraries collide correctly instead of the SDK's in-tree set (#1485).
    """
    curated_libraries = _curated_library_names(
        project.effective_metadata_root())

    # ---- extra_libraries invariants (P2.1) -----------------------
    seen_names: dict[str, str] = {}    # name -> first core_id seen on
    for core_id, slice_ in project.cores.items():
        for idx, entry in enumerate(slice_.extra_libraries):
            name = entry.get("name")
            if not isinstance(name, str) or not name:
                raise OrchestratorError(
                    f"core '{core_id}' extra_libraries[{idx}]: missing "
                    f"or non-string `name:`")
            has_kc = "kconfig" in entry and entry.get("kconfig") is not None
            has_pf = "profile" in entry and entry.get("profile") is not None
            if has_kc == has_pf:
                # Both set OR both unset -- reject.
                raise OrchestratorError(
                    f"core '{core_id}' extra_libraries entry '{name}' "
                    f"must declare exactly one of `kconfig:` or "
                    f"`profile:` (got "
                    f"{'both' if has_kc and has_pf else 'neither'}).  "
                    f"Inline `kconfig:` is the fast path; `profile:` "
                    f"points at a hw-backends.yaml-style file.")
            if name in curated_libraries:
                raise OrchestratorError(
                    f"core '{core_id}' extra_libraries entry '{name}' "
                    f"collides with the curated `libraries:` enum; "
                    f"declare curated libraries via "
                    f"`cores.{core_id}.libraries:` instead.")
            if name in seen_names:
                raise OrchestratorError(
                    f"core '{core_id}' extra_libraries entry '{name}' "
                    f"collides with the same name on core "
                    f"'{seen_names[name]}'; extra_libraries names "
                    f"must be globally unique across all cores.")
            seen_names[name] = core_id
            if has_pf:
                prof = entry.get("profile")
                if not isinstance(prof, str) or not prof:
                    raise OrchestratorError(
                        f"core '{core_id}' extra_libraries entry "
                        f"'{name}' has non-string `profile:`")
                try:
                    prof_path = (REPO / prof).resolve()
                    prof_is_file = prof_path.is_file()
                except (OSError, RuntimeError) as e:
                    # A symlink loop (ELOOP) surfaces differently per
                    # platform: on POSIX, `Path.resolve()` detects the
                    # cycle itself and raises `RuntimeError` before
                    # `Path.is_file()` is ever reached; on Windows,
                    # `.resolve()` returns without raising and it's
                    # `Path.is_file()` that raises a plain `OSError`
                    # (`WinError 1920`, "The file cannot be accessed
                    # by the system") -- confirmed on both platforms
                    # against a real symlink loop, not a mock. `.is_file()`
                    # also re-raises `PermissionError` (an `OSError`
                    # subclass) on EACCES rather than swallowing it
                    # like ENOENT/ENOTDIR/EBADF/ELOOP -- the "same
                    # defect class" note in issue #1961. Same treatment
                    # as every other extra_libraries invariant in this
                    # loop: a clean OrchestratorError a `board.yaml`
                    # load can report, not an unhandled crash out of
                    # the loader.
                    raise OrchestratorError(
                        f"core '{core_id}' extra_libraries entry "
                        f"'{name}' `profile: {prof}` could not be "
                        f"resolved: {e}") from e
                if not prof_is_file:
                    raise OrchestratorError(
                        f"core '{core_id}' extra_libraries entry "
                        f"'{name}' `profile: {prof}` does not resolve "
                        f"to a file at {prof_path}")

    # ---- Rule 1: ota.provider requires a compatible slice -------
    # Provider-driven dispatch (ADR 0009 follow-up resolved):
    #   mender   -> Yocto (server-mode) OR Zephyr (Mender-MCU-client)
    #   hawkbit  -> Zephyr (upstream Hawkbit DDI client)
    #   mcumgr   -> Zephyr (upstream MCUmgr / SMP)
    ota = project.ota or {}
    provider = (ota.get("provider") or "").lower() if isinstance(ota, dict) else ""
    if provider == "mender":
        has_target = any(s.os in ("yocto", "zephyr")
                         for s in project.cores.values())
        if not has_target:
            raise OrchestratorError(
                "ota.provider: mender requires at least one "
                "cores.<id>.os: yocto (server-mode Mender) OR "
                "cores.<id>.os: zephyr (Mender-MCU-client); none "
                "found.  See ADR 0009 for the provider-driven "
                "dispatch.")
    elif provider == "hawkbit":
        if not any(s.os == "zephyr" for s in project.cores.values()):
            raise OrchestratorError(
                "ota.provider: hawkbit requires at least one "
                "cores.<id>.os: zephyr (Hawkbit DDI client is in "
                "Zephyr upstream); none found.")
    elif provider == "mcumgr":
        if not any(s.os == "zephyr" for s in project.cores.values()):
            raise OrchestratorError(
                "ota.provider: mcumgr requires at least one "
                "cores.<id>.os: zephyr (MCUmgr is Zephyr's SMP "
                "transport for OTA); none found.")

    # ---- OTA + storage: every partition pins its offset (#2988) --
    # Unpinned partitions are allocated in name order, so adding or
    # renaming one MOVES later ones -- fatal for a shipped OTA layout.
    if provider and provider != "none":
        unpinned = [e.name for e in project.storage if e.offset_kib is None]
        if unpinned:
            raise OrchestratorError(
                "ota.provider is set, so every storage[] partition must pin "
                "`offset_kib:` (unpinned partitions shift when another is "
                "added or renamed, moving OTA slots; SoM memory_map regions "
                "are not covered by this rule); missing on: "
                + ", ".join(sorted(unpinned)) + ".")

    # ---- Rule 2: boot.signing.algorithm supported by SoM family --
    boot = project.boot or {}
    sign = (boot.get("signing") or {}) if isinstance(boot, dict) else {}
    algo = ((sign.get("algorithm") or "").lower()
            if isinstance(sign, dict) else "")
    if algo:
        family = (project.som_preset.get("family") or "")
        supported = _boot_signing_supported_for_family(family)
        if supported is not None and algo not in supported:
            raise OrchestratorError(
                f"boot.signing.algorithm: {algo} is not supported by "
                f"SoM family '{family}'; supported algorithms for "
                f"this family: {sorted(supported)}.  Edit "
                f"boot.signing.algorithm or pick a SoM family that "
                f"supports {algo}.")

    # ---- Rule 3: iot.tls: true requires mbedtls/bearssl ----------
    for core_id, slice_ in project.cores.items():
        if not (slice_.iot or {}).get("tls"):
            continue
        libs = set(_library_layer.scoped_names(project, slice_=slice_))
        extras = {e.get("name") for e in slice_.extra_libraries
                  if isinstance(e.get("name"), str)}
        if not (libs & _TLS_PROVIDERS) and not (extras & _TLS_PROVIDERS):
            raise OrchestratorError(
                f"core '{core_id}' has iot.tls: true but neither "
                f"`libraries:` nor `extra_libraries:` declares a TLS "
                f"provider (mbedtls or bearssl).  Add one of these "
                f"to cores.{core_id}.libraries: (curated) or "
                f"cores.{core_id}.extra_libraries: (open-set).")

    # ---- Rule 4: inference arena > heap is a WARN ----------------
    for core_id, slice_ in project.cores.items():
        arena_kib = (slice_.inference or {}).get("default_arena_kib")
        heap_kib = (slice_.memory or {}).get("heap_kib")
        if (isinstance(arena_kib, int) and isinstance(heap_kib, int)
                and arena_kib > heap_kib):
            print(
                f"WARN: cores.{core_id}.inference.default_arena_kib="
                f"{arena_kib} > cores.{core_id}.memory.heap_kib="
                f"{heap_kib}; inference may OOM",
                file=sys.stderr,
            )

    # ---- Rule 5: sleep_mode != disabled with no wakeup_sources --
    for core_id, slice_ in project.cores.items():
        pwr = slice_.power or {}
        sleep_mode = (pwr.get("sleep_mode") or "disabled").lower()
        wake = pwr.get("wakeup_sources") or []
        if sleep_mode != "disabled" and not wake:
            print(
                f"WARN: cores.{core_id}.power.sleep_mode={sleep_mode} "
                f"but no wakeup_sources: declared; device will sleep "
                f"but cannot wake",
                file=sys.stderr,
            )

    # ---- Rule 6: per-core build choices are Zephyr-only (#3204) ---
    for core_id, slice_ in project.cores.items():
        _enforce_zephyr_build_choices(project, core_id, slice_)

    # ---- Rule 7: security.psa.tfm needs a TF-M capable target ----
    _enforce_tfm_target(project)

    # ---- Rule 8: every security.psa field set must take effect ----
    _enforce_psa_fields_wired(project)


# Tracked follow-up for the security.psa fields with no Zephyr v4.5.0 wiring.
_PSA_UNWIRED_ISSUE = "#3218"


def _enforce_psa_fields_wired(project: "BoardProject") -> None:
    """Refuse a `security.psa` value that no build input would carry (#3217).

    - `persistent_slots` becomes CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT on every
      core the planner can see builds Mbed TLS's PSA Crypto
      (`psa_crypto_cores`); a core it cannot see (a Kconfig `select`, a
      snippet, an extra conf the app adds) is caught at configure time by
      zephyr/cmake/alp_psa_guard.cmake via -DALP_PSA_KEY_SLOTS.  A
      non-default value with no visible core is refused here: the slices
      are separate builds, so no configure step sees them all and can tell
      that none built PSA Crypto.  The refusal may be stricter than needed
      (PSA Crypto pulled in by a `select` only); naming CONFIG_PSA_CRYPTO=y
      in the app's prj.conf makes it visible and is harmless.
    - `its_storage` / `ps_storage` / `attestation_root` have no clean
      Zephyr v4.5.0 mapping yet (#3218); any value is refused.  A non-`none`
      `attestation_root` also needs `tfm: true`.
    """
    psa = (project.security or {}).get("psa") or {}
    if not psa:
        return
    slots = psa_key_slot_count(project)
    if (slots is not None and slots != PSA_KEY_SLOT_DEFAULT
            and not psa_crypto_cores(project)):
        raise OrchestratorError(
            f"board.yaml `security.psa.persistent_slots: {slots}` sets "
            f"CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT, but no Zephyr core in this "
            f"project visibly builds Mbed TLS's PSA Crypto (add `mbedtls` "
            f"to `libraries:`, or set CONFIG_PSA_CRYPTO=y in the app's "
            f"prj.conf (not on a TF-M core) -- also when a Kconfig select "
            f"already enables it), "
            f"so the value could do nothing.  Drop `persistent_slots` or "
            f"build PSA Crypto.")
    for field in ("its_storage", "ps_storage"):
        if psa.get(field) is not None:
            raise OrchestratorError(
                f"board.yaml `security.psa.{field}: {psa[field]}` is not "
                f"wired to the build yet: Zephyr v4.5.0 has no setting that "
                f"maps a board.yaml region onto the PSA "
                f"{'ITS' if field == 'its_storage' else 'PS'} backing store "
                f"(tracked in {_PSA_UNWIRED_ISSUE}).  Remove "
                f"`security.psa.{field}`.  To keep PSA keys across a reset "
                f"on E1M-AEN, see docs/persistent-psa-keys.md in the SDK "
                f"(such keys are not secret).")
    att = str(psa.get("attestation_root") or "none").lower()
    if att == "none":
        return
    if not psa.get("tfm"):
        raise OrchestratorError(
            f"board.yaml `security.psa.attestation_root: {att}` needs a "
            f"secure side, but `security.psa.tfm` is false.  Set "
            f"`attestation_root: none`.")
    raise OrchestratorError(
        f"board.yaml `security.psa.attestation_root: {att}` is not wired to "
        f"the build yet (tracked in {_PSA_UNWIRED_ISSUE}).  Set "
        f"`attestation_root: none`.")


def _enforce_tfm_target(project: "BoardProject") -> None:
    """Refuse `security.psa.tfm: true` when no core can build TF-M (#3217).

    Zephyr v4.5.0 builds TF-M only from a non-secure app image
    (`CONFIG_BUILD_WITH_TFM` depends on `TRUSTED_EXECUTION_NONSECURE` and a
    `TFM_BOARD` port), i.e. on a `/ns` board target.  Without one the flag
    built nothing and said nothing, so it is refused here instead.
    """
    if not tfm_requested(project) or tfm_host_cores(project):
        return
    targets = sorted(f"{core_id}: {s.board}"
                     for core_id, s in project.cores.items()
                     if s.os == "zephyr" and s.board)
    raise OrchestratorError(
        "board.yaml `security.psa.tfm: true` needs a Zephyr core whose "
        "board target is a non-secure (`/ns`) variant with a TF-M port "
        "(Zephyr's TFM_BOARD); Zephyr v4.5.0 builds TF-M only from inside "
        f"such an image.  SoM {project.sku} has none "
        f"(Zephyr targets: {', '.join(targets) or 'none'}).  Set "
        "`tfm: false` (PSA Crypto then runs non-secure, mbedTLS-only) or "
        "pick a SoM whose board target has a `/ns` variant.  See "
        "docs/adr/0013-tfm-boundary-m55-hp-trustzone.md.")


# Per-core blocks whose only emitter is the Zephyr alp.conf (#3204).  The
# older `memory:` / `power:` blocks are silently ignored off Zephyr; these are
# refused instead, so a Yocto or bare-metal core never carries a setting that
# looks applied and is not.
_ZEPHYR_ONLY_CORE_BLOCKS = ("build", "cache", "runtime")

# Cortex-M cores whose Zephyr CPU symbol selects CPU_HAS_DCACHE and
# CPU_HAS_ICACHE (arch/arm/core/cortex_m/Kconfig, Zephyr v4.5.0).  On any
# other core CONFIG_DCACHE / CONFIG_ICACHE have an unmet `depends on`, so a
# `=y` would be dropped with only a Kconfig warning (the #874 class).
_CORES_WITH_CACHES = frozenset({"cortex-m52", "cortex-m55", "cortex-m85"})


def _soc_core_type(project: "BoardProject", core_id: str) -> str:
    """Lower-case `type` of `core_id` in the SoC spec, or "" when unknown."""
    for core in (project.soc_spec or {}).get("cores") or []:
        if core.get("id") == core_id and isinstance(core.get("type"), str):
            return core["type"].lower()
    return ""


def _enforce_zephyr_build_choices(project: "BoardProject", core_id: str,
                                  slice_: Slice) -> None:
    """Refuse the #3204 build-choice fields where they cannot take effect."""
    if slice_.os == "off":
        return
    set_blocks = [f"{name}:" for name in _ZEPHYR_ONLY_CORE_BLOCKS
                  if getattr(slice_, name)]
    if (slice_.memory or {}).get("workqueue_stack_kib") is not None:
        set_blocks.append("memory.workqueue_stack_kib")
    if slice_.os != "zephyr":
        if set_blocks:
            raise OrchestratorError(
                f"core '{core_id}' (os: {slice_.os}) sets "
                f"{', '.join(set_blocks)}, which only a Zephyr slice can "
                f"use (each maps to Zephyr Kconfig in the core's alp.conf). "
                f"Remove it from cores.{core_id}.")
        return
    cache = slice_.cache or {}
    wanted = [key for key in ("dcache", "icache") if cache.get(key) is True]
    if wanted:
        core_type = _soc_core_type(project, core_id)
        if core_type and core_type not in _CORES_WITH_CACHES:
            raise OrchestratorError(
                f"core '{core_id}' ({core_type}) sets cache."
                f"{'/'.join(wanted)}: true, but this core has no such "
                f"cache (Zephyr's CONFIG_DCACHE / CONFIG_ICACHE depend on "
                f"CPU_HAS_DCACHE / CPU_HAS_ICACHE).  Drop the key or set "
                f"it to false.")


def _enforce_os_matches_core_class(slice_: Slice, core_type: str) -> None:
    """The runtime follows the core class and is not user-selectable
    (issue #95): a Cortex-A core runs Yocto/Linux, a Cortex-M core runs
    Zephyr/RTOS.  A board.yaml may only disable a core (`off`) or drop it to
    no-OS (`baremetal`); selecting the *other* class's OS is rejected.
    """
    if slice_.os in _cross_class_os(core_type):
        raise OrchestratorError(
            f"core '{slice_.core_id}' ({core_type or 'unclassified'}): its runtime "
            f"is determined by the core class (Cortex-A -> Yocto/Linux, "
            f"Cortex-M -> Zephyr/RTOS) and is not selectable. Set os: 'off' to "
            f"disable it or 'baremetal' for no-OS firmware -- got os: '{slice_.os}'.")


#: `toolchain:` values that name a compiler rather than a target identity.
#: Before #3200 `toolchain: llvm` was accepted and only renamed the plan's
#: toolchain id -- the build still ran GCC.
_COMPILER_NAMES_AS_TOOLCHAIN = ("llvm", "clang", "zephyr/llvm")


def _enforce_compiler_choice(slice_: Slice) -> None:
    """`build.compiler` (issue #3200): a resolved compiler is gnu or llvm,
    and Clang is never spelled as `toolchain: llvm`."""
    if slice_.os == "off":
        return
    # Defensive: the schema enum already limits build.compiler, but a loader
    # caller that skips schema validation must not quietly build with GCC.
    if slice_.compiler not in ("gnu", "llvm"):
        raise OrchestratorError(
            f"core '{slice_.core_id}': compiler '{slice_.compiler}' is not "
            f"gnu or llvm (check board.yaml build.compiler)")
    toolchain = (slice_.toolchain or "").strip().lower()
    if toolchain in _COMPILER_NAMES_AS_TOOLCHAIN:
        raise OrchestratorError(
            f"core '{slice_.core_id}': `toolchain: {slice_.toolchain}` names "
            f"a compiler, but `toolchain` is the target identity "
            f"(e.g. arm-zephyr-eabi) and never selected Clang -- the build "
            f"ran GCC.  Set the project-wide `build.compiler: llvm` and drop "
            f"the `toolchain:` override.")


def _enforce_loader_rules(slice_: Slice, metadata_root: Path) -> None:
    """Loader rules from spec §4.5: every non-off slice must declare
    enough to actually build."""
    if slice_.os == "off":
        return
    if slice_.os == "zephyr":
        if not slice_.app:
            raise OrchestratorError(
                f"core '{slice_.core_id}': os: zephyr requires `app:` "
                f"pointing at a prj.conf / CMakeLists.txt directory")
    elif slice_.os == "baremetal":
        # #1889: a core with no `app:` of its own still resolves one --
        # `_resolve_topology_for_core` (loader.py) merges the SoM
        # topology default OVER a project entry that omits `app:`, and
        # every topology default is one of the two stock tokens below
        # (`alp-stock-shim` for a Cortex-M slot, `alp-image-edge` for a
        # Cortex-A slot) -- see every metadata/e1m_modules/<SKU>.yaml
        # `topology:` block. Neither is a bare-metal app (the shim's
        # CMakeLists.txt is `find_package(Zephyr REQUIRED)`; the image
        # token is a bitbake recipe name, not a directory), and there is
        # no third, bare-metal-flavoured stock default anywhere in the
        # tree. Left unchecked, `not slice_.app` is always False here --
        # the inherited token is truthy -- so this whole branch never
        # fires for a preset-backed core.
        #
        # It is NOT a quiet skip, though: reran the exact #1889 fixture
        # (`m55_he: os: baremetal`, no `app:`, under `preset: e1m-evk`)
        # through `emit_build_plan` on the pre-fix parent commit
        # (1c3c8e46) and confirmed `orchestrator._slice_command` does
        # NOT return None here -- `slice_.app` is truthy, so the
        # baremetal branch's `if not slice_.app: return None` guard
        # never triggers either. Instead `_resolve_app_path` resolves
        # `alp-stock-shim` to the real `${SDK_ROOT}/firmware/alp-stock-shim`
        # directory (the Cortex-M shim's own zephyr app) and the branch
        # emits a genuine, non-null `cmake -S
        # ${SDK_ROOT}/firmware/alp-stock-shim -B .` configure command plus
        # a `cmake --build .` postCommand -- a wrong-target build, not a
        # skip. Running that emitted configure line for real dies loudly
        # inside the shim's own `find_package(Zephyr REQUIRED)`
        # (CMakeLists.txt calls it) with `CMake Error: BOARD is not being
        # defined`, because a bare `cmake` invocation carries none of the
        # `west build -b <board>` context Zephyr's CMake package needs.
        # The Cortex-A / `alp-image-edge` shape fails the same way for a
        # different reason: `_resolve_app_path` has no special case for
        # it, so it resolves to the literal, nonexistent
        # `${PROJECT_ROOT}/alp-image-edge` directory and the configure
        # dies on "source directory does not exist" instead. Either way
        # the slice reaches the executor with a real command and fails
        # there -- confusingly, on the wrong target -- rather than being
        # carried as `command: null` and silently dropped.
        if slice_.app in (STOCK_SHIM_APP, STOCK_IMAGE_APP):
            other_os = "zephyr" if slice_.app == STOCK_SHIM_APP else "yocto"
            raise OrchestratorError(
                f"core '{slice_.core_id}': os: baremetal requires `app:` "
                f"pointing at a CMakeLists.txt directory -- `{slice_.app}` "
                f"is the {other_os} stock default (inherited from the SoM "
                f"topology preset when no `app:` was given), and there is "
                f"no bare-metal stock default to fall back to")
        if not slice_.app:
            raise OrchestratorError(
                f"core '{slice_.core_id}': os: baremetal requires `app:` "
                f"pointing at a CMakeLists.txt directory")
    elif slice_.os == "yocto":
        if not slice_.app and not slice_.image:
            raise OrchestratorError(
                f"core '{slice_.core_id}': os: yocto requires either "
                f"`app:` (custom recipe) or `image:` (stock recipe)")
    elif slice_.os not in _core_os_choices(metadata_root):
        raise OrchestratorError(
            f"core '{slice_.core_id}': unknown os '{slice_.os}'")
