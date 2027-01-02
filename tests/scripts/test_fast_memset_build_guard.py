# SPDX-License-Identifier: Apache-2.0
"""
Build-time guard for the memset() override, src/zephyr/fast_memset.c (issue
#3205).

Compiles it for a Cortex-M55 with the FPU on, with the Zephyr SDK's GCC and
Clang, at -O2 and -O3, for the hard-float and the softfp ABI, and checks the
object:

  - no function calls memset / __aeabi_memset* / __aeabi_memclr*. A compiler
    that turns a fill loop into such a call makes memset() recurse until the
    stack overflows. Compiled WITHOUT -ffreestanding: that flag hides the
    rewrite on both compilers, so the check would pass with the guard
    attribute gone.
  - no FP or MVE instruction. memset() runs before the coprocessor is enabled
    and inside interrupt handlers. Compiled with the full M55 FPU/MVE feature
    set, where both compilers vectorise a plain fill loop unless
    zephyr/CMakeLists.txt's flag stops them.
  - the byte stores of a fill shorter than 8 bytes stay byte stores. The
    destination may be unaligned there, and GCC merges them into one word
    store unless told not to.
  - function instrumentation and coverage add nothing to any function.
  - the file defines every name that picolibc and compiler-rt could otherwise
    supply.

test_the_checks_can_fail removes each protection and expects the matching
check to fail, so none of the above can pass vacuously.

Skips a compiler that is not installed, because most jobs that sweep
tests/scripts have no Zephyr SDK. ALP_REQUIRE_ZEPHYR_SDK=1 turns the skip into
a failure; .github/workflows/pr-fast-mem-guards.yml, which installs both
toolchains, sets it. The ztest under tests/unit/fast_memset is the
correctness gate and needs neither.
"""
import glob
import os
import re
import shutil
import subprocess
from pathlib import Path
from typing import NamedTuple

import pytest

REPO_ROOT = Path(__file__).resolve().parents[2]
SOURCE = REPO_ROOT / "src" / "zephyr" / "fast_memset.c"
MODULE_CMAKE = REPO_ROOT / "zephyr" / "CMakeLists.txt"

_COMMON_FLAGS = [
    "-std=c17",
    "-mcpu=cortex-m55",
    "-mthumb",
    "-Wall",
    "-Wextra",
    "-Werror",
    "-fno-strict-aliasing",
    "-fno-common",
    "-ffunction-sections",
]

# Must match the COMPILE_OPTIONS in zephyr/CMakeLists.txt.
_NO_UNALIGNED_FLAG = "-mno-unaligned-access"
_NO_FP_FLAG = {"gcc": "-mgeneral-regs-only", "clang": "-mno-implicit-float"}
_OTHER_FILE_FLAGS = ["-fomit-frame-pointer", "-fno-stack-protector", "-fno-lto"]

_TARGET_FLAGS = {
    "gcc": ["-mfpu=auto", "-specs=picolibc.specs"],
    "clang": ["--target=arm-none-eabi"],
}

# What CONFIG_INSTRUMENTATION and CONFIG_COVERAGE add to every file.
_INSTRUMENT_FLAGS = {
    "gcc": [["-finstrument-functions"], ["-fprofile-arcs", "-ftest-coverage"]],
    "clang": [
        ["-finstrument-functions"],
        ["--coverage"],
        ["-fprofile-instr-generate", "-fcoverage-mapping"],
    ],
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

# Every function in the file and the only symbols its code may refer to.
# fill_end() is a function of its own with GCC only.
_COMMON_REFERENCES = {
    "alp_fast_memset": {"fill_large"},
    "__aeabi_memset": {"alp_fast_memset"},
    "__aeabi_memclr": {"alp_fast_memset"},
}
_EXPECTED_REFERENCES = {
    "gcc": {**_COMMON_REFERENCES, "fill_large": {"fill_end"}, "fill_end": set()},
    "clang": {**_COMMON_REFERENCES, "fill_large": set()},
}

# Any v-prefixed mnemonic, or the ldc/stc form in which binutils prints some
# MVE loads and stores. Anchored to the mnemonic column.
_FP_MVE_INSN_RE = re.compile(
    r"^\s*[0-9a-f]+:\t[0-9a-f ]+\t(v[a-z0-9.]+|ldc\w*|stc\w*)\b", re.MULTILINE
)


class Build(NamedTuple):
    compiler: str
    opt: str
    float_abi: str


def _find_in_sdk(name: str) -> str | None:
    """Find a tool in $ZEPHYR_SDK_INSTALL_DIR, in a usual SDK place or on PATH."""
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
        why = f"{name} (Zephyr SDK) not found on this host"
        if os.environ.get("ALP_REQUIRE_ZEPHYR_SDK") == "1":
            pytest.fail(f"ALP_REQUIRE_ZEPHYR_SDK=1 but {why}")
        pytest.skip(why)
    return path


def _compile(
    build: Build,
    out_dir: Path,
    *extra: str,
    source: Path = SOURCE,
    drop: str | None = None,
) -> Path:
    """Compile `source` as zephyr/CMakeLists.txt does, plus `extra`, less `drop`."""
    cc = _tool("arm-zephyr-eabi-gcc" if build.compiler == "gcc" else "clang")
    obj = out_dir / "fast_memset.o"
    flags = [
        *_TARGET_FLAGS[build.compiler],
        *_COMMON_FLAGS,
        build.opt,
        f"-mfloat-abi={build.float_abi}",
        *extra,
        _NO_UNALIGNED_FLAG,
        _NO_FP_FLAG[build.compiler],
        *_OTHER_FILE_FLAGS,
    ]
    _run(cc, *(f for f in flags if f != drop), "-c", source, "-o", obj)
    return obj


def _disassemble(obj: Path, *args: str) -> str:
    return _run(_tool("arm-zephyr-eabi-objdump"), "-dr", *args, obj)


def _references(obj: Path, compiler: str) -> dict[str, set[str]]:
    """For each function of the file, the symbols its own code refers to. Reads
    them one by one, because Clang's --coverage also adds start-up functions."""
    result = {}
    for function in _EXPECTED_REFERENCES[compiler]:
        out = _disassemble(obj, "-j", f".text.{function}")
        assert f"<{function}>:" in out, out
        result[function] = set(re.findall(r"R_ARM_\w+\s+([^\s+-]+)", out))
    return result


# Cuts the function off after the n < 8 path, so its object holds no other store.
_SHORT_PATH_ONLY = ("if (n < 8U) {", "if (n >= 8U) {\n\t\treturn dst;\n\t}\n\t{")


def _stores(obj: Path) -> list[str]:
    """The store mnemonics in alp_fast_memset(), without condition or width."""
    disasm = _disassemble(obj, "-j", ".text.alp_fast_memset")
    return re.findall(r"\t(str[bhd]?|stm)\w*(?:\.\w)?\t", disasm)


@pytest.fixture(params=["hard", "softfp"])
def float_abi(request) -> str:
    return request.param


@pytest.fixture(params=["-O2", "-O3"])
def opt(request) -> str:
    return request.param


@pytest.fixture(params=["gcc", "clang"])
def build(request, opt, float_abi) -> Build:
    return Build(request.param, opt, float_abi)


def test_flags_match_the_module_cmake():
    text = MODULE_CMAKE.read_text(encoding="utf-8")
    start = text.index("if(CONFIG_ALP_SDK_FAST_MEMSET)")
    block = text[start : text.index("\nendif()", start)]
    for flag in [_NO_UNALIGNED_FLAG, *_NO_FP_FLAG.values(), *_OTHER_FILE_FLAGS]:
        assert flag in block, f"{flag} is missing from the fast_memset COMPILE_OPTIONS"


def test_no_call_back_into_memset(build, tmp_path):
    expected = _EXPECTED_REFERENCES[build.compiler]
    assert _references(_compile(build, tmp_path), build.compiler) == expected


def test_no_fp_or_mve_instruction(build, tmp_path):
    disasm = _disassemble(_compile(build, tmp_path))
    assert not _FP_MVE_INSN_RE.findall(disasm), disasm


def test_short_fill_keeps_byte_stores(build, tmp_path):
    # Seven bytes (4 + 2 + 1), each stored on its own.
    source = _mutant(tmp_path, _SHORT_PATH_ONLY)
    assert _stores(_compile(build, tmp_path, source=source)) == ["strb"] * 7


def test_no_instrumentation(build, tmp_path):
    expected = _EXPECTED_REFERENCES[build.compiler]
    for flags in _INSTRUMENT_FLAGS[build.compiler]:
        obj = _compile(build, tmp_path, *flags)
        assert _references(obj, build.compiler) == expected, flags


def test_block_loop_is_minimal(build, tmp_path):
    """The point of the override: eight strd and one pointer step per 64 bytes.
    One more instruction in this loop costs about a cycle per block."""
    disasm = _disassemble(_compile(build, tmp_path), "-j", ".text.fill_large")
    insns = re.findall(r"^\s*([0-9a-f]+):\t[0-9a-f ]+\t(\S+)(.*)$", disasm, re.MULTILINE)
    end = next(i for i, insn in enumerate(insns) if insn[1] == "le")
    target = re.search(r"lr, ([0-9a-f]+)", insns[end][2])[1]
    start = next(i for i, insn in enumerate(insns) if insn[0] == target)
    assert [insn[1] for insn in insns[start:end]] == ["strd"] * 8 + ["adds"], disasm


def test_defines_every_name(build, tmp_path):
    out = _run(_tool("arm-zephyr-eabi-nm"), "--extern-only", _compile(build, tmp_path))
    symbols = {line.split()[-1]: line.split()[-2] for line in out.splitlines()}
    assert symbols == dict.fromkeys(_NAMES | {"alp_fast_memset"}, "T")


def _mutant(out_dir: Path, *edits: tuple[str, str]) -> Path:
    """A copy of the source with each (old, new) text replaced."""
    text = SOURCE.read_text(encoding="utf-8")
    for old, new in edits:
        assert old in text, f"{old} is gone from {SOURCE.name}"
        text = text.replace(old, new)
    path = out_dir / "mutant.c"
    path.write_text(text, encoding="utf-8")
    return path


def test_the_checks_can_fail(build, tmp_path):
    """Remove each protection in turn; the matching check must notice."""
    # Neither compiler rewrites today's block loop, so try the loop a later
    # edit is most likely to add. The attribute must keep it a loop.
    byte_loop = (
        "\tif (n % 64U != 0U) {\n",
        "\tfor (size_t i = 0; i < n % 64U; i++) ((uint8_t *)w)[i] = (uint8_t)v;\n"
        "\tif (n % 64U != 0U) {\n",
    )
    no_idiom = {
        "gcc": '"no-tree-loop-distribute-patterns", ',
        "clang": '__attribute__((no_builtin("memset")))',
    }[build.compiler]
    obj = _compile(build, tmp_path, source=_mutant(tmp_path, byte_loop))
    assert not _references(obj, build.compiler)["fill_large"] & _NAMES
    obj = _compile(build, tmp_path, source=_mutant(tmp_path, byte_loop, (no_idiom, "")))
    assert _references(obj, build.compiler)["fill_large"] & _NAMES

    # The same loop is one that both compilers vectorise without the flag.
    mutant = _mutant(tmp_path, byte_loop)
    obj = _compile(build, tmp_path, source=mutant)
    assert not _FP_MVE_INSN_RE.findall(_disassemble(obj))
    obj = _compile(build, tmp_path, source=mutant, drop=_NO_FP_FLAG[build.compiler])
    assert _FP_MVE_INSN_RE.findall(_disassemble(obj))

    # Clang does not merge these stores today; the flag keeps it that way.
    if build.compiler == "gcc":
        short = _mutant(tmp_path, _SHORT_PATH_ONLY)
        stores = _stores(_compile(build, tmp_path, source=short, drop=_NO_UNALIGNED_FLAG))
        assert set(stores) - {"strb"}, stores

    attribute = "__attribute__((no_instrument_function, no_profile_instrument_function))"
    mutant = _mutant(tmp_path, (attribute, ""))
    expected = _EXPECTED_REFERENCES[build.compiler]
    for flags in _INSTRUMENT_FLAGS[build.compiler]:
        obj = _compile(build, tmp_path, *flags, source=mutant)
        assert _references(obj, build.compiler) != expected, flags
