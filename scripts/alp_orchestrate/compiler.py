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


def is_llvm(slice_: Slice) -> bool:
    return slice_.os == "zephyr" and slice_.compiler == "llvm"


def toolchain_components(slice_: Slice) -> list[str]:
    """metadata/toolchains.json component ids an `llvm` slice needs.

    The GNU cross-toolchain id is `<toolchain>-toolchain`; a target with no
    pinned GNU or LLVM row cannot be built with Clang from this SDK pin.
    """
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
    """`-D` args selecting Clang for the slice's application image.

    Under sysbuild (`image` set) the variant is image-scoped, so MCUboot and
    TF-M keep GCC.  `ALP_REQUESTED_COMPILER` stays global: the alp-sdk Zephyr
    module reads it with `zephyr_get(... SYSBUILD LOCAL)`, which gives it to
    the main image only, and fails the configure when the image's real
    compiler differs (zephyr/cmake/alp_compiler_guard.cmake).  Global, so a
    stale image prefix still reaches the guard instead of being ignored.
    """
    if not is_llvm(slice_):
        return []
    var = "ZEPHYR_TOOLCHAIN_VARIANT"
    if image:
        var = f"{image}_{var}"
    return [f"-D{var}={LLVM_VARIANT}", "-DALP_REQUESTED_COMPILER=llvm"]
