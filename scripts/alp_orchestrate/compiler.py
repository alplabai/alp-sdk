# SPDX-License-Identifier: Apache-2.0
"""Per-core compiler choice (`compiler: gnu | llvm`, issue #3200).

`toolchain` is the target identity (`arm-zephyr-eabi`); `compiler` picks the
compiler family that builds it.  Only a Zephyr slice can pick `llvm`
(`validate._enforce_compiler_choice`).  A `gnu` slice gets nothing from this
module, so its plan entry and command are unchanged.

Zephyr v4.5.0 has no `cmake/toolchain/llvm`: the Zephyr SDK's Clang is
`ZEPHYR_TOOLCHAIN_VARIANT=zephyr/llvm`, which FindHostTools.cmake splits into
`ZEPHYR_TOOLCHAIN_VARIANT=zephyr` + `TOOLCHAIN_VARIANT_COMPILER=llvm`.
"""

from __future__ import annotations

import json
from functools import lru_cache
from typing import Optional

from .models import OrchestratorError, Slice
from .paths import METADATA_ROOT

#: The `ZEPHYR_TOOLCHAIN_VARIANT` value that selects the Zephyr SDK's Clang.
LLVM_VARIANT = "zephyr/llvm"

#: Component ids of metadata/toolchains.json.  GNU stays in an llvm slice's
#: list: MCUboot, TF-M and gdb still come from it.
_BASE_COMPONENT = "minimal-sdk"
_LLVM_COMPONENT = "llvm-toolchain"


@lru_cache(maxsize=None)
def _pinned_components() -> frozenset[str]:
    data = json.loads((METADATA_ROOT / "toolchains.json").read_text(
        encoding="utf-8"))
    return frozenset(a["component"]
                     for a in data["zephyrSdk"]["artifacts"])


def resolve_compiler(slice_: Slice, core_entry: dict,
                     project_wide: Optional[str]) -> str:
    """The slice's compiler, highest precedence first: board.yaml
    `cores.<core>.compiler` > project-wide `build.compiler` > SoM
    `topology.<core>.compiler` (already in `slice_.compiler` from the merged
    entry) > `gnu`.

    A project-wide `llvm` reaches Zephyr cores only; a Yocto or bare-metal
    core keeps `gnu` without an error.  An explicit `cores.<core>.compiler:
    llvm` on such a core is still refused by `_enforce_compiler_choice`.
    """
    explicit = (core_entry or {}).get("compiler")
    if explicit:
        return str(explicit)
    if project_wide:
        if project_wide == "llvm" and slice_.os != "zephyr":
            return "gnu"
        return str(project_wide)
    return slice_.compiler


def is_llvm(slice_: Slice) -> bool:
    return slice_.os == "zephyr" and slice_.compiler == "llvm"


def toolchain_components(slice_: Slice) -> list[str]:
    """metadata/toolchains.json component ids an `llvm` slice needs.

    The GNU cross-toolchain id is `<toolchain>-toolchain`; a target with no
    pinned GNU or LLVM row cannot be built with Clang from this SDK pin.
    """
    if not slice_.toolchain:
        raise OrchestratorError(
            f"core '{slice_.core_id}' sets compiler: llvm but has no "
            f"`toolchain` (neither board.yaml cores.{slice_.core_id}."
            f"toolchain nor the SoM preset's topology.{slice_.core_id}."
            f"toolchain), so the GNU toolchain component it also needs "
            f"cannot be named")
    gnu = f"{slice_.toolchain}-toolchain"
    wanted = [_BASE_COMPONENT, gnu, _LLVM_COMPONENT]
    missing = [c for c in wanted if c not in _pinned_components()]
    if missing:
        raise OrchestratorError(
            f"core '{slice_.core_id}' sets compiler: llvm, but "
            f"metadata/toolchains.json pins no {missing} component for "
            f"toolchain '{slice_.toolchain}'")
    return wanted


def zephyr_compiler_defines(slice_: Slice, image: Optional[str]) -> list[str]:
    """`-D` args naming the compiler of a Zephyr slice's application image.

    Every Zephyr slice gets `-DALP_REQUESTED_COMPILER=<gnu|llvm>`, so a gnu
    request against a build dir whose cache still holds Clang fails loudly
    instead of quietly building with Clang.  It stays global: the alp-sdk
    Zephyr module reads it with `zephyr_get(... SYSBUILD LOCAL)`, which gives
    it to the main image only, and fails the configure when the image's real
    compiler differs (zephyr/cmake/alp_compiler_guard.cmake).  Global, so a
    stale image prefix still reaches the guard instead of being ignored.

    An llvm slice also selects Clang.  Under sysbuild (`image` set) the
    variant is image-scoped, so MCUboot keeps GCC.
    """
    if slice_.os != "zephyr":
        return []
    if not is_llvm(slice_):
        return ["-DALP_REQUESTED_COMPILER=gnu"]
    var = "ZEPHYR_TOOLCHAIN_VARIANT"
    if image:
        var = f"{image}_{var}"
    return [f"-D{var}={LLVM_VARIANT}", "-DALP_REQUESTED_COMPILER=llvm"]
