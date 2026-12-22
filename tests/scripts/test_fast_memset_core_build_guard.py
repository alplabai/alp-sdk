# SPDX-License-Identifier: Apache-2.0
"""
Build-time guard for the memset() override (issue #3205):
src/common/alp_fast_memset_core.c and src/zephyr/fast_memset.c.

Compiles both files for a hard-float Cortex-M55 with the Zephyr SDK's GCC and
Clang and checks the objects:

  - the core calls no memset / __aeabi_memset / __aeabi_memclr. A compiler
    that turns one of its loops into such a call makes memset() recurse until
    the stack overflows. Compiled WITHOUT -ffreestanding: that flag hides the
    rewrite on both compilers, so the check would pass with the guard
    attribute gone.
  - neither file contains an FP or MVE instruction. memset() runs before the
    coprocessor is enabled and inside interrupt handlers. Compiled with the
    full M55 FPU/MVE feature set, where both compilers do vectorise the core
    unless zephyr/CMakeLists.txt's flag stops them.
  - the override defines every name that picolibc and compiler-rt could
    otherwise supply.

The last test compiles the core with each protection removed and expects the
matching check to fail, so none of the above can pass vacuously.

Skips (does not fail) for a compiler that is not installed. The ztest under
tests/unit/fast_memset is the correctness gate and needs neither.
"""
import glob
import os
import re
import shutil
import subprocess
from pathlib import Path

import pytest

REPO_ROOT = Path(__file__).resolve().parents[2]
CORE_C = REPO_ROOT / "src" / "common" / "alp_fast_memset_core.c"
OVERRIDE_C = REPO_ROOT / "src" / "zephyr" / "fast_memset.c"
MODULE_CMAKE = REPO_ROOT / "zephyr" / "CMakeLists.txt"

_COMMON_FLAGS = [
    "-std=c17",
    "-mcpu=cortex-m55",
    "-mthumb",
    "-mfloat-abi=hard",
    "-O2",
    "-Wall",
    "-Wextra",
    "-Werror",
    "-fno-strict-aliasing",
    "-fno-common",
    "-ffunction-sections",
    "-I",
    str(CORE_C.parent),
]

# Must match the COMPILE_OPTIONS in zephyr/CMakeLists.txt.
_SHARED_FILE_FLAGS = ["-fno-stack-protector", "-fno-lto"]
_NO_FP_FLAG = {"gcc": "-mgeneral-regs-only", "clang": "-mno-implicit-float"}
_TARGET_FLAGS = {
    "gcc": ["-mfpu=auto", "-specs=picolibc.specs"],
    "clang": ["--target=arm-none-eabi"],
}

_NAMES = {
    "memset",
    "__aeabi_memset",
    "__aeabi_memset4",
    "__aeabi_memset8",
    "__aeabi_memclr",
    "__aeabi_memclr4",
    "__aeabi_memclr8",
}

# Any v-prefixed mnemonic, or the ldc/stc form in which binutils prints some
# MVE loads and stores. Anchored to the mnemonic column.
_FP_MVE_INSN_RE = re.compile(
    r"^\s*[0-9a-f]+:\t[0-9a-f ]+\t(v[a-z0-9.]+|ldc\w*|stc\w*)\b", re.MULTILINE
)


def _find_in_sdk(name: str) -> str | None:
    """Find a Zephyr SDK tool on PATH, in $ZEPHYR_SDK_INSTALL_DIR or in a usual place."""
    roots = [
        os.environ.get("ZEPHYR_SDK_INSTALL_DIR"),
        *sorted(glob.glob(os.path.expanduser("~/zephyr-sdk-*")), reverse=True),
        *sorted(glob.glob("/opt/zephyr-sdk-*"), reverse=True),
    ]
    subdirs = ("gnu/arm-zephyr-eabi/bin", "arm-zephyr-eabi/bin", "llvm/bin")
    for root in filter(None, roots):
        for subdir in subdirs:
            candidate = os.path.join(root, subdir, name)
            if os.path.isfile(candidate) and os.access(candidate, os.X_OK):
                return candidate
    # A host clang may lack the Arm target, so PATH is only for the GNU tools.
    return shutil.which(name) if name.startswith("arm-zephyr-eabi-") else None


def _run(*cmd) -> str:
    result = subprocess.run(
        [str(c) for c in cmd], capture_output=True, text=True, encoding="utf-8"
    )
    assert result.returncode == 0, f"{cmd}:\n{result.stdout}\n{result.stderr}"
    return result.stdout


def _tool(name: str) -> str:
    path = _find_in_sdk(name)
    if path is None:
        pytest.skip(f"{name} (Zephyr SDK) not found on this host")
    return path


def _compile(compiler: str, source: Path, out_dir: Path, *, no_fp: bool = True) -> Path:
    cc = _tool("arm-zephyr-eabi-gcc" if compiler == "gcc" else "clang")
    obj = out_dir / f"{source.stem}.o"
    flags = [*_TARGET_FLAGS[compiler], *_COMMON_FLAGS, *_SHARED_FILE_FLAGS]
    if no_fp:
        flags.append(_NO_FP_FLAG[compiler])
    _run(cc, *flags, "-c", source, "-o", obj)
    return obj


def _undefined(obj: Path) -> set[str]:
    out = _run(_tool("arm-zephyr-eabi-nm"), "-u", obj)
    return {line.split()[-1] for line in out.splitlines() if line.strip()}


def _disassemble(obj: Path) -> str:
    return _run(_tool("arm-zephyr-eabi-objdump"), "-dr", obj)


@pytest.fixture(params=["gcc", "clang"])
def compiler(request) -> str:
    return request.param


def test_flags_match_the_module_cmake():
    text = MODULE_CMAKE.read_text(encoding="utf-8")
    start = text.index("if(CONFIG_ALP_SDK_FAST_MEMSET)")
    block = text[start : text.index("\nendif()", start)]
    for flag in [*_NO_FP_FLAG.values(), *_SHARED_FILE_FLAGS]:
        assert flag in block, f"{flag} is missing from the fast_memset COMPILE_OPTIONS"


def test_core_does_not_call_memset(compiler, tmp_path):
    undefined = _undefined(_compile(compiler, CORE_C, tmp_path))
    assert not undefined, f"the core must be self-contained, it references {undefined}"


def test_no_fp_or_mve_instruction(compiler, tmp_path):
    for source in (CORE_C, OVERRIDE_C):
        disasm = _disassemble(_compile(compiler, source, tmp_path))
        assert not _FP_MVE_INSN_RE.findall(disasm), f"FP/MVE in {source.name}:\n{disasm}"


def test_core_stores_doublewords(compiler, tmp_path):
    """The point of the override: a bulk loop of strd, not of single str."""
    disasm = _disassemble(_compile(compiler, CORE_C, tmp_path))
    assert len(re.findall(r"\tstrd\t", disasm)) >= 7, disasm


def test_override_defines_every_name(compiler, tmp_path):
    obj = _compile(compiler, OVERRIDE_C, tmp_path)
    out = _run(_tool("arm-zephyr-eabi-nm"), "--defined-only", obj)
    strong = {line.split()[2] for line in out.splitlines() if line.split()[1] == "T"}
    assert strong == _NAMES
    assert _undefined(obj) == {"alp_fast_memset_core"}


def test_the_checks_can_fail(compiler, tmp_path):
    """Remove each protection in turn; the matching check must notice."""
    source = CORE_C.read_text(encoding="utf-8")
    unguarded = source.replace("ALP_FAST_MEMSET_NO_IDIOM void", "void")
    assert unguarded != source
    mutant = tmp_path / "unguarded.c"
    mutant.write_text(unguarded, encoding="utf-8")
    assert _undefined(_compile(compiler, mutant, tmp_path)) & _NAMES

    vectorised = _compile(compiler, CORE_C, tmp_path, no_fp=False)
    assert _FP_MVE_INSN_RE.findall(_disassemble(vectorised))
