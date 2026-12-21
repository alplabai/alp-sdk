# SPDX-License-Identifier: Apache-2.0
"""`zephyr/cmake/alp_enum_size_check.cmake` (alp-sdk#3215) must fail the build
when an object the linker pulled into a Zephyr Arm image has enums that are
not packed (Tag_ABI_enum_size), and name that object.

Runs the check with `cmake -P` on fixture link maps in both formats it meets,
GNU ld (GCC images) and lld (Clang images).  The map is always parsed and
every input must exist on disk; most tests then substitute fixture `readelf
-A` output (the ALP_READELF_OUTPUT hook) in both readelf formats.  The
`real_readelf` tests run the Zephyr SDK's own GCC and readelf when one is
installed.  The fixtures are cut from real Zephyr v4.5.0 / Zephyr SDK 1.0.1
AEN builds.

Run locally:

    python -m pytest tests/scripts/test_zephyr_enum_size_check.py -v
"""

from __future__ import annotations

import glob
import os
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
CHECK = ROOT / "zephyr" / "cmake" / "alp_enum_size_check.cmake"

pytestmark = pytest.mark.skipif(shutil.which("cmake") is None,
                                reason="cmake not installed")

# The default allow list alp_enum_size_guard.cmake passes.
ALLOW = (r"^(libc|libm|libc\+\+|libc\+\+abi|libunwind|libclang_rt\.[^/]*"
         r"|libjpeg_hantro_sw_llvm)\.a$")

# Paths with spaces and parentheses, as on a customer machine.
SDK_DIR = "sdk/Program Files (x86)/lib"
ODD_DIR = "OneDrive - Alp Lab (work)/prebuilt"


class Tree:
    """A link: work dir (ALP_WORKDIR), link dir (ALP_LINKDIR), and absolute
    input paths with spaces and parentheses."""

    def __init__(self, tmp: Path) -> None:
        self.work = tmp / "build"
        self.link = self.work / "zephyr"
        self.sdk_libc = tmp / SDK_DIR / "libc.a"
        self.odd = tmp / ODD_DIR / "libodd.a"
        for p in (self.work / "app" / "libapp.a",
                  self.link / "libzephyr.a",
                  self.link / "CMakeFiles" / "zephyr_final.dir" / "isr_tables.c.obj",
                  self.sdk_libc, self.odd):
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(b"!<arch>\n")
        self.outputs = [self.link / n for n in ("zephyr.elf", "zephyr.hex",
                                                 "zephyr.bin")]
        for o in self.outputs:
            o.write_bytes(b"x")

    # How readelf names each input: the resolved path the check passes it.
    def libapp(self, m: str) -> str:
        return f"{self.work.as_posix()}/app/libapp.a({m})"

    def libzephyr(self, m: str) -> str:
        return f"{self.link.as_posix()}/libzephyr.a({m})"

    @property
    def isr(self) -> str:
        return (f"{self.work.as_posix()}/zephyr/CMakeFiles/zephyr_final.dir/"
                "isr_tables.c.obj")

    def libc(self, m: str) -> str:
        return f"{self.sdk_libc.as_posix()}({m})"

    def libodd(self, m: str) -> str:
        return f"{self.odd.as_posix()}({m})"


def _gnu_map(t: Tree) -> str:
    """GNU ld: the input field is the rest of the line after the size; a long
    section name pushes the line onto the next one.  libzephyr.a is relative
    to the link dir only (a Makefile-generator link)."""
    return f"""\
Archive member included to satisfy reference by file (symbol)

app/libapp.a(main.c.obj)      (--whole-archive)
{t.sdk_libc.as_posix()}(libc_string_memcpy.o)
                              libzephyr.a(cbprintf.c.obj) (memcpy)

Discarded input sections

 .ARM.exidx     0x00000000       0x10 {t.odd.as_posix()}(odd.o)

Memory Configuration

Name             Origin             Length             Attributes
FLASH            0x80000000         0x00040000         xr

Linker script and memory map

LOAD zephyr/CMakeFiles/zephyr_final.dir/isr_tables.c.obj
.text           0x80010000     0x5c38
 *(.text)
 .text          0x80010000       0x40 zephyr/CMakeFiles/zephyr_final.dir/isr_tables.c.obj
                0x80010000                _isr_table
 .text.main     0x80010040       0x20 app/libapp.a(main.c.obj)
 .text.a_very_long_section_name_that_wraps
                0x80010060       0x10 libzephyr.a(cbprintf.c.obj)
 *fill*         0x80010070        0x2
 .text.memcpy   0x80010074       0x30 {t.sdk_libc.as_posix()}(libc_string_memcpy.o)
 .text.odd      0x800100a4       0x10 {t.odd.as_posix()}(odd.o)
 *(.text.odd.o)
.glue_7         0x800100b4        0x0
 .glue_7        0x800100b4        0x0 linker stubs

log_mpsc_pbuf_area
                0x2000003c        0x0 load address 0x802b4994
"""


def _lld_map(t: Tree) -> str:
    return f"""\
     VMA      LMA     Size Align Out     In      Symbol
80010000 80010000      fc0     4 rom_start
80010000 80010000       40     4         zephyr/CMakeFiles/zephyr_final.dir/isr_tables.c.obj:(.text)
80010000 80010000        0     1                 _isr_table
80010040 80010040       20     4         app/libapp.a(main.c.obj):(.text.main)
80010060 80010060       10     4         libzephyr.a(cbprintf.c.obj):(.text.cbprintf)
80010070 80010070       30     4         {t.sdk_libc.as_posix()}(memcpy.o):(.text.memcpy)
800100a0 800100a0       10     4         {t.odd.as_posix()}(odd.o):(.text.odd_size)
       0        0       80     4         <internal>:(.symtab)
"""


def _gnu_member(path: str, value: str | None) -> str:
    tag = f"  Tag_ABI_enum_size: {value}\n" if value else ""
    return (f"\nFile: {path}\nAttribute Section: aeabi\nFile Attributes\n"
            f"  Tag_CPU_name: \"cortex-m55\"\n"
            f"  Tag_ABI_align_needed: 8-byte\n{tag}"
            f"  Tag_CPU_unaligned_access: v6\n")


def _llvm_member(path: str, value: int) -> str:
    desc = {0: "Not Permitted", 1: "Packed", 2: "Int32",
            3: "External Int32"}[value]
    return (f"\nFile: {path}\nBuildAttributes {{\n  FormatVersion: 0x41\n"
            f"  Section 1 {{\n    Vendor: aeabi\n    FileAttributes {{\n"
            f"      Attribute {{\n        Tag: 18\n        Value: 2\n"
            f"        TagName: ABI_PCS_wchar_t\n"
            f"        Description: 4-byte\n      }}\n"
            f"      Attribute {{\n        Tag: 26\n        Value: {value}\n"
            f"        TagName: ABI_enum_size\n"
            f"        Description: {desc}\n      }}\n    }}\n  }}\n}}\n")


def _gnu_readelf(t: Tree, override: dict | None = None) -> str:
    rows = {
        t.isr: "small",
        t.libapp("main.c.obj"): "small",
        t.libzephyr("cbprintf.c.obj"): "small",
        t.libc("libc_string_memcpy.o"): "small",
        t.libodd("odd.o"): "small",
        # In the archive, never pulled in: must not count.  In an archive
        # the allow list does not cover, so counting it would fail.
        t.libapp("unused.c.obj"): "int",
    }
    rows.update(override or {})
    return "".join(_gnu_member(p, v) for p, v in rows.items())


def _llvm_readelf(t: Tree, override: dict | None = None) -> str:
    rows = {
        t.isr: 1,
        t.libapp("main.c.obj"): 1,
        t.libzephyr("cbprintf.c.obj"): 1,
        t.libc("memcpy.o"): 2,
        t.libodd("odd.o"): 1,
    }
    rows.update(override or {})
    return "".join(_llvm_member(p, v) for p, v in rows.items())


def _run(t: Tree, map_text: str, readelf_text: str | None = None, *,
         allow: str = ALLOW, errors: str | None = None,
         readelf: str | None = None) -> subprocess.CompletedProcess:
    tmp = t.work.parent
    map_file = t.link / "zephyr.map"
    map_file.write_text(map_text, encoding="utf-8")
    defs = {
        "ALP_MAP_FILE": map_file.as_posix(),
        "ALP_WORKDIR": t.work.as_posix(),
        "ALP_LINKDIR": t.link.as_posix(),
        "ALP_IMAGE": "app",
        "ALP_ENUM_SIZE_ALLOW": allow,
        "ALP_OUTPUTS": ";".join(o.as_posix() for o in t.outputs),
    }
    if readelf:
        defs["ALP_READELF"] = readelf
    else:
        out_file = tmp / "readelf.txt"
        out_file.write_text(readelf_text or "", encoding="utf-8")
        defs["ALP_READELF_OUTPUT"] = out_file.as_posix()
        if errors is not None:
            err_file = tmp / "readelf.err"
            err_file.write_text(errors, encoding="utf-8")
            defs["ALP_READELF_ERRORS"] = err_file.as_posix()
    cmd = ["cmake"] + [f"-D{k}={v}" for k, v in defs.items()]
    cmd += ["-P", str(CHECK)]
    return subprocess.run(cmd, capture_output=True, text=True,
                          encoding="utf-8")


def _flat(r: subprocess.CompletedProcess) -> str:
    return " ".join((r.stdout + r.stderr).split())


def _outputs_gone(t: Tree) -> bool:
    return not any(o.exists() for o in t.outputs)


@pytest.fixture
def t(tmp_path: Path) -> Tree:
    return Tree(tmp_path)


def test_gcc_image_all_packed_passes(t):
    r = _run(t, _gnu_map(t), _gnu_readelf(t))
    assert r.returncode == 0, r.stderr
    assert "app: 5 packed object(s)" in _flat(r)
    assert all(o.exists() for o in t.outputs)


def test_unpulled_archive_member_is_ignored(t):
    """libapp.a(unused.c.obj) is int but the map never names it."""
    r = _run(t, _gnu_map(t), _gnu_readelf(t))
    assert r.returncode == 0, r.stderr
    assert "unused.c.obj" not in _flat(r)
    assert "allowed" not in _flat(r)


def test_gcc_image_with_int_member_fails_naming_it(t):
    r = _run(t, _gnu_map(t), _gnu_readelf(t, {t.libapp("main.c.obj"): "int"}))
    assert r.returncode != 0
    flat = _flat(r)
    assert "image 'app': links 1 object(s) whose enums are not packed" in flat
    assert f"{t.libapp('main.c.obj')}: int" in flat
    assert "-DALP_SKIP_ENUM_SIZE_CHECK=ON" in flat


def test_int_object_in_path_with_spaces_and_parens_fails(t):
    """The review's reproducer: a path cut at a space or parenthesis must not
    drop the object."""
    r = _run(t, _gnu_map(t), _gnu_readelf(t, {t.libodd("odd.o"): "int"}))
    assert r.returncode != 0
    assert f"{t.libodd('odd.o')}: int" in _flat(r)


def test_int_standalone_object_fails(t):
    r = _run(t, _gnu_map(t), _gnu_readelf(t, {t.isr: "int"}))
    assert r.returncode != 0
    assert f"{t.isr}: int" in _flat(r)


def test_forced_to_int_fails(t):
    r = _run(t, _gnu_map(t),
             _gnu_readelf(t, {t.libzephyr("cbprintf.c.obj"): "forced to int"}))
    assert r.returncode != 0
    assert f"{t.libzephyr('cbprintf.c.obj')}: forced-int" in _flat(r)


def test_unused_tag_and_asm_objects_are_ignored(t):
    r = _run(t, _gnu_map(t),
             _gnu_readelf(t, {t.libapp("main.c.obj"): "unused",
                              t.libzephyr("cbprintf.c.obj"): None}))
    assert r.returncode == 0, r.stderr
    assert "app: 3 packed object(s)" in _flat(r)


def test_missing_input_fails_instead_of_skipping(t):
    """A map input that does not exist is an unchecked input."""
    t.odd.unlink()
    r = _run(t, _gnu_map(t), _gnu_readelf(t))
    assert r.returncode != 0
    flat = _flat(r)
    assert f"names the input '{t.libodd('odd.o')}', which is neither" in flat
    assert _outputs_gone(t)


def test_unrecognised_map_fails(t):
    r = _run(t, "this is not a link map\n", "")
    assert r.returncode != 0
    assert "found no linker input" in _flat(r)
    assert _outputs_gone(t)


def test_no_tag_anywhere_warns(t):
    r = _run(t, _gnu_map(t), "")
    assert r.returncode == 0, r.stderr
    assert "carries Tag_ABI_enum_size, so nothing was checked" in _flat(r)


def test_clang_image_allows_toolchain_libc(t):
    """lld map + llvm-readelf: the Int32 picolibc member is allowed."""
    r = _run(t, _lld_map(t), _llvm_readelf(t))
    assert r.returncode == 0, r.stderr
    assert ("app: 4 packed object(s), 1 allowed non-packed object(s) from "
            "libc.a") in _flat(r)


def test_clang_prebuilt_int32_library_fails_naming_it(t):
    r = _run(t, _lld_map(t), _llvm_readelf(t, {t.libodd("odd.o"): 2}))
    assert r.returncode != 0
    flat = _flat(r)
    assert f"{t.libodd('odd.o')}: int" in flat
    assert "links 1 object(s)" in flat
    assert _outputs_gone(t)


def test_external_int32_fails(t):
    r = _run(t, _lld_map(t), _llvm_readelf(t, {t.libapp("main.c.obj"): 3}))
    assert r.returncode != 0
    assert f"{t.libapp('main.c.obj')}: forced-int" in _flat(r)


def test_empty_allow_list_flags_toolchain_libc(t):
    r = _run(t, _lld_map(t), _llvm_readelf(t), allow="")
    assert r.returncode != 0
    assert f"{t.libc('memcpy.o')}: int" in _flat(r)


def test_allow_list_matches_file_name_only(t):
    r = _run(t, _lld_map(t), _llvm_readelf(t, {t.libodd("odd.o"): 2}),
             allow=ALLOW + r"|^libodd\.a$")
    assert r.returncode == 0, r.stderr
    assert "from libc.a, libodd.a" in _flat(r)


def test_readelf_error_on_unpulled_member_only_warns(t):
    err = f"readelf: Error: {t.libodd('junk.txt')}: Failed to read file header\n"
    r = _run(t, _gnu_map(t), _gnu_readelf(t), errors=err)
    assert r.returncode == 0, r.stderr
    assert "did not pull in; ignored" in _flat(r)


def test_readelf_error_on_pulled_member_fails(t):
    err = f"readelf: Error: {t.libodd('odd.o')}: Failed to read file header\n"
    r = _run(t, _gnu_map(t), _gnu_readelf(t), errors=err)
    assert r.returncode != 0
    assert "failed (exit 1)" in _flat(r)
    assert _outputs_gone(t)


def test_readelf_other_error_fails(t):
    r = _run(t, _gnu_map(t), _gnu_readelf(t),
             errors="readelf: Error: out of memory\n")
    assert r.returncode != 0
    assert _outputs_gone(t)


# ---- the real Zephyr SDK GCC + readelf, when installed --------------------

def _sdk_gnu_bin() -> Path | None:
    found = shutil.which("arm-zephyr-eabi-readelf")
    if found:
        return Path(found).parent
    roots = [os.environ.get("ZEPHYR_SDK_INSTALL_DIR", "")]
    roots += glob.glob(str(Path.home() / "zephyr-sdk-*"))
    for root in roots:
        b = Path(root) / "gnu" / "arm-zephyr-eabi" / "bin"
        if (b / "arm-zephyr-eabi-readelf").exists() or \
                (b / "arm-zephyr-eabi-readelf.exe").exists():
            return b
    return None


SDK_BIN = _sdk_gnu_bin()
real_readelf = pytest.mark.skipif(SDK_BIN is None,
                                  reason="Zephyr SDK GCC not installed")


def _tool(name: str) -> str:
    return str(SDK_BIN / f"arm-zephyr-eabi-{name}")


def _real_tree(tmp: Path, enum_flag: str) -> tuple[Path, Path]:
    """A GNU-style map naming one member of an archive under a path with a
    space and parentheses.  The archive also holds a non-ELF member the
    linker never pulls (GNU readelf exits 1 on it)."""
    d = tmp / "sp ace (x)"
    d.mkdir()
    src = d / "odd.c"
    src.write_text("enum m { A, B }; struct s { enum m m; char c; };\n"
                   "int odd(void) { return (int)sizeof(struct s); }\n",
                   encoding="utf-8")
    obj = d / "odd.o"
    subprocess.run([_tool("gcc"), "-mcpu=cortex-m55", enum_flag, "-c",
                    str(src), "-o", str(obj)], check=True)
    junk = d / "junk.txt"
    junk.write_text("not an object\n", encoding="utf-8")
    lib = d / "libodd.a"
    subprocess.run([_tool("ar"), "rcs", str(lib), str(obj), str(junk)],
                   check=True)
    map_file = tmp / "zephyr.map"
    map_file.write_text(
        "Linker script and memory map\n\n"
        f" .text          0x10000010        0x8 {lib.as_posix()}(odd.o)\n",
        encoding="utf-8")
    return map_file, lib


def _run_real(tmp: Path, map_file: Path) -> subprocess.CompletedProcess:
    elf = tmp / "zephyr.elf"
    elf.write_bytes(b"x")
    cmd = ["cmake", f"-DALP_MAP_FILE={map_file.as_posix()}",
           f"-DALP_WORKDIR={tmp.as_posix()}", f"-DALP_READELF={_tool('readelf')}",
           f"-DALP_OUTPUTS={elf.as_posix()}", "-DALP_IMAGE=app",
           f"-DALP_ENUM_SIZE_ALLOW={ALLOW}", "-P", str(CHECK)]
    return subprocess.run(cmd, capture_output=True, text=True,
                          encoding="utf-8")


@real_readelf
def test_real_readelf_int_object_under_space_and_parens_fails(tmp_path):
    map_file, lib = _real_tree(tmp_path, "-fno-short-enums")
    r = _run_real(tmp_path, map_file)
    assert r.returncode != 0, r.stdout
    flat = _flat(r)
    assert f"{lib.as_posix()}(odd.o): int" in flat
    assert not (tmp_path / "zephyr.elf").exists()


@real_readelf
def test_real_readelf_packed_object_passes_despite_unpulled_junk(tmp_path):
    map_file, _ = _real_tree(tmp_path, "-fshort-enums")
    r = _run_real(tmp_path, map_file)
    assert r.returncode == 0, r.stderr
    flat = _flat(r)
    assert "app: 1 packed object(s)" in flat
    assert "junk.txt" in flat          # warned about, not fatal
    assert (tmp_path / "zephyr.elf").exists()
