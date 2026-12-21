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


def _run(t: Tree, map_text: str | None, readelf_text: str | None = None, *,
         allow: str = ALLOW, errors: str | None = None,
         readelf: str | None = None) -> subprocess.CompletedProcess:
    """`errors` is appended to the readelf output (stdout and stderr are one
    stream) and makes readelf exit 1.  `map_text=None` writes no map."""
    tmp = t.work.parent
    map_file = t.link / "zephyr.map"
    if map_text is not None:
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
        out_file.write_text((readelf_text or "") + (errors or ""),
                            encoding="utf-8")
        defs["ALP_READELF_OUTPUT"] = out_file.as_posix()
        if errors is not None:
            defs["ALP_READELF_EXIT"] = "1"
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
    r = _run(t, _gnu_map(t), "readelf: Error: out of memory\n" + _gnu_readelf(t),
             errors="")
    assert r.returncode != 0
    assert _outputs_gone(t)


def test_unnamed_error_goes_to_the_preceding_file(t):
    """An error naming no file is about the last `File:` header: a linked
    object here, so it fails."""
    err = "readelf: Error: Unable to read in 0x40 bytes of section headers\n"
    r = _run(t, _gnu_map(t), _gnu_readelf(t) + _gnu_member(t.isr, None) + err,
             errors="")
    assert r.returncode != 0
    assert "Unable to read in 0x40 bytes" in _flat(r)
    assert _outputs_gone(t)


# GNU readelf 2.43.1 (Zephyr SDK 1.0.1) on a Clang -flto member, verbatim:
# the `File:` header, then an error that does not name the member, exit 1.
GNU_BITCODE = ("readelf: Error: This is a LLVM bitcode file - try extracting "
               "and then using llvm-bcanalyzer\n")


def test_unlinked_bitcode_member_only_warns(t):
    out = _gnu_readelf(t) + f"\nFile: {t.libodd('bc.o')}\n" + GNU_BITCODE
    r = _run(t, _gnu_map(t), out, errors="")
    assert r.returncode == 0, r.stderr
    flat = _flat(r)
    assert "did not pull in; ignored" in flat
    # Named by the `File:` header the unnamed error was attributed to.
    assert f"{t.libodd('bc.o')}: readelf: Error: This is a LLVM bitcode" in flat


def test_linked_bitcode_member_warns_unchecked(t):
    """GNU readelf: the error follows the member's header."""
    gm = _gnu_map(t).replace("(odd.o)", "(bc.o)")
    out = (_gnu_readelf(t) + f"\nFile: {t.libodd('bc.o')}\n" + GNU_BITCODE)
    r = _run(t, gm, out, errors="")
    assert r.returncode == 0, r.stderr
    flat = _flat(r)
    assert "are LLVM bitcode" in flat
    assert f"{t.libodd('bc.o')}" in flat
    assert all(o.exists() for o in t.outputs)


def test_linked_bitcode_object_llvm_readelf_warns_unchecked(t):
    """llvm-readelf 19 names the file in a warning and exits 0."""
    out = (_llvm_readelf(t) +
           f"llvm-readelf: warning: '{t.isr}': bitcode files are not "
           "supported\n")
    r = _run(t, _lld_map(t), out)
    assert r.returncode == 0, r.stderr
    assert f"are LLVM bitcode, which carries no Arm build attributes" \
        in _flat(r)


def test_missing_map_fails_and_deletes_outputs(t):
    r = _run(t, None, _gnu_readelf(t))
    assert r.returncode != 0
    assert "zephyr.map' does not exist" in _flat(r)
    assert _outputs_gone(t)


# ---- LTO: the map names the linker's deleted LTO object -------------------

def _gnu_lto_map(t: Tree, ltrans: str) -> str:
    """A GNU ld -flto map, in the shape GCC 14 / binutils 2.43.1 writes it
    (cut from a CONFIG_LTO=y aen-core-microbench build): the input sections
    come from the ltrans object and, with -g, a `.debug.temp.o` early-debug
    object per input; the IR objects are only in the archive-member list and
    the LOAD lines."""
    return f"""\
Archive member included to satisfy reference by file (symbol)

app/libapp.a(main.c.obj)      zephyr/CMakeFiles/zephyr_final.dir/isr_tables.c.obj (symbol from plugin) (main)
{t.odd.as_posix()}(odd.o)
                              app/libapp.a(main.c.obj) (symbol from plugin) (odd)

Memory Configuration

Name             Origin             Length             Attributes
FLASH            0x80000000         0x00040000         xr

Linker script and memory map

LOAD zephyr/CMakeFiles/zephyr_final.dir/isr_tables.c.obj
LOAD {ltrans}
LOAD app/libapp.a
LOAD {t.odd.as_posix()}
.text           0x80010000     0x5c38
 .text          0x80010000       0x40 {ltrans}
 .text.memcpy   0x80010074       0x30 {t.sdk_libc.as_posix()}(libc_string_memcpy.o)
 .debug_info    0x00000000       0x1e /tmp/ccKCBga6.debug.temp.o
LOAD linker stubs
"""


LTRANS = "/tmp/ccEKMdTO.ltrans0.ltrans.o"
LTRANS_WIN = r"C:\Users\x\AppData\Local\Temp\ccEKMdTO.ltrans0.ltrans.o"


def _lto_readelf(t: Tree, override: dict | None = None) -> str:
    rows = {
        t.isr: "small",
        t.libapp("main.c.obj"): "small",
        t.libapp("unused.c.obj"): "int",
        t.libodd("odd.o"): "small",
        t.libc("libc_string_memcpy.o"): "small",
    }
    rows.update(override or {})
    return "".join(_gnu_member(p, v) for p, v in rows.items())


@pytest.mark.parametrize("ltrans", [LTRANS, LTRANS_WIN])
def test_gnu_lto_reads_load_lines_and_archive_members(t, ltrans):
    # isr_tables is a real object; the fixture archives would be skipped.
    Path(t.isr).write_bytes(b"\x7fELF")
    r = _run(t, _gnu_lto_map(t, ltrans), _lto_readelf(t))
    assert r.returncode == 0, r.stderr
    flat = _flat(r)
    assert "app: 4 packed object(s) (LTO: inputs read from" in flat
    assert all(o.exists() for o in t.outputs)


def test_gnu_lto_int_ir_member_fails(t):
    Path(t.isr).write_bytes(b"\x7fELF")
    r = _run(t, _gnu_lto_map(t, LTRANS),
             _lto_readelf(t, {t.libodd("odd.o"): "int"}))
    assert r.returncode != 0
    assert f"{t.libodd('odd.o')}: int" in _flat(r)
    assert _outputs_gone(t)


def test_gnu_lto_missing_non_temp_input_still_fails(t):
    Path(t.isr).write_bytes(b"\x7fELF")
    t.odd.unlink()
    r = _run(t, _gnu_lto_map(t, LTRANS), _lto_readelf(t))
    assert r.returncode != 0
    # Named by its LOAD line or its archive-member entry.
    assert f"names the input '{t.odd.as_posix()}" in _flat(r)
    assert _outputs_gone(t)


def test_gnu_lto_missing_ir_object_fails(t):
    """An IR object given on the command line is only in a LOAD line."""
    Path(t.isr).unlink()
    r = _run(t, _gnu_lto_map(t, LTRANS), _lto_readelf(t))
    assert r.returncode != 0
    assert ("names the input 'zephyr/CMakeFiles/zephyr_final.dir/"
            "isr_tables.c.obj'") in _flat(r)
    assert _outputs_gone(t)


def test_gnu_lto_skips_linker_script_load(t):
    """A LOAD of a linker script standing in for a library (`GROUP(...)`)
    is not an object; readelf would fail on it."""
    Path(t.isr).write_bytes(b"\x7fELF")
    script = t.work / "libc.so"
    script.write_text("GROUP ( libc.a libm.a )\n", encoding="utf-8")
    m = _gnu_lto_map(t, LTRANS).replace(
        "LOAD app/libapp.a\n", "LOAD app/libapp.a\nLOAD libc.so\n")
    r = _run(t, m, _lto_readelf(t))
    assert r.returncode == 0, r.stderr
    assert "libc.so" not in _flat(r)
    assert "app: 4 packed object(s)" in _flat(r)


@pytest.mark.parametrize("temp", ["zephyr.elf.lto.o",
                                  "zephyr.elf.lto.main.c.o",
                                  "ld-temp.o", "lto.tmp"])
def test_lld_lto_warns_and_passes(t, temp):
    """lld 19 (Zephyr SDK 1.0.1) names the LTO object `<output>.lto.o`, or
    `<output>.lto.<input>.o` for ThinLTO; older lld `ld-temp.o`/`lto.tmp`."""
    m = _lld_map(t) + (f"80020000 80020000       10     4         "
                       f"{temp}:(.text.main)\n")
    r = _run(t, m, _llvm_readelf(t))
    assert r.returncode == 0, r.stderr
    flat = _flat(r)
    assert f"linked with LTO ({temp})" in flat
    assert "app: 4 packed object(s)" in flat


def test_lto_temp_name_that_exists_is_checked(t):
    """-save-temps keeps the LTO object: it is then an ordinary input."""
    kept = t.work / "zephyr.elf.lto.o"
    kept.write_bytes(b"\x7fELF")
    m = _lld_map(t) + ("80020000 80020000       10     4         "
                       "zephyr.elf.lto.o:(.text.main)\n")
    out = _llvm_readelf(t) + _llvm_member(kept.as_posix(), 2)
    r = _run(t, m, out)
    assert r.returncode != 0
    assert f"{kept.as_posix()}: int" in _flat(r)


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


def _real_lto_link(tmp: Path, a_flag: str, save_temps: bool = False) -> Path:
    """A real GCC -flto link: b.o calls f() from liba.a(a.o), both IR objects.
    The map's input sections then all name the deleted ltrans object; with
    `save_temps` (-g -save-temps) the ltrans and early-debug objects are kept,
    and the ltrans object alone says nothing about liba.a(a.o)."""
    d = tmp / "lto (x)"
    d.mkdir()
    (d / "a.c").write_text(
        "enum m { A, B }; struct s { enum m m; char c; };\n"
        "int f(void) { return (int)sizeof(struct s); }\n", encoding="utf-8")
    (d / "b.c").write_text(
        "int f(void);\nvoid _start(void) { f(); for (;;) { } }\n",
        encoding="utf-8")
    cc = [_tool("gcc"), "-mcpu=cortex-m55", "-O2", "-flto"]
    if save_temps:
        cc.append("-g")
    subprocess.run(cc + [a_flag, "-c", "a.c", "-o", "a.o"], cwd=d, check=True)
    subprocess.run(cc + ["-c", "b.c", "-o", "b.o"], cwd=d, check=True)
    subprocess.run([_tool("ar"), "rcs", "liba.a", "a.o"], cwd=d, check=True)
    link = cc + ["-nostdlib", "-Wl,-Map=lto.map", "b.o", "liba.a",
                 "-o", "lto.elf"]
    if save_temps:
        link.append("-save-temps")
    subprocess.run(link, cwd=d, check=True)
    text = (d / "lto.map").read_text(encoding="utf-8")
    assert ".ltrans0.ltrans.o" in text and "liba.a(a.o)" in text
    if save_temps:
        assert (d / "lto.elf.ltrans0.ltrans.o").exists()
    return d


def _run_real_lto(d: Path) -> subprocess.CompletedProcess:
    cmd = ["cmake", f"-DALP_MAP_FILE={(d / 'lto.map').as_posix()}",
           f"-DALP_WORKDIR={d.as_posix()}", f"-DALP_READELF={_tool('readelf')}",
           f"-DALP_OUTPUTS={(d / 'lto.elf').as_posix()}", "-DALP_IMAGE=app",
           f"-DALP_ENUM_SIZE_ALLOW={ALLOW}", "-P", str(CHECK)]
    return subprocess.run(cmd, capture_output=True, text=True,
                          encoding="utf-8")


@real_readelf
def test_real_gnu_lto_save_temps_int_ir_member_fails(tmp_path):
    """The kept ltrans object is packed; the int IR member must still be
    found through the archive-member list."""
    d = _real_lto_link(tmp_path, "-fno-short-enums", save_temps=True)
    r = _run_real_lto(d)
    assert r.returncode != 0, r.stdout
    assert f"{(d / 'liba.a').as_posix()}(a.o): int" in _flat(r)
    assert not (d / "lto.elf").exists()


@real_readelf
def test_real_gnu_lto_save_temps_packed_passes(tmp_path):
    d = _real_lto_link(tmp_path, "-fshort-enums", save_temps=True)
    r = _run_real_lto(d)
    assert r.returncode == 0, r.stderr
    assert "(LTO: inputs read from" in _flat(r)
    assert (d / "lto.elf").exists()


@real_readelf
def test_real_gnu_lto_linker_script_load_is_skipped(tmp_path):
    """Real readelf fails on a `GROUP(...)` script, so it must not be passed
    one from a LOAD line."""
    d = _real_lto_link(tmp_path, "-fshort-enums")
    (d / "libc.so").write_text("GROUP ( liba.a )\n", encoding="utf-8")
    m = d / "lto.map"
    m.write_text(m.read_text(encoding="utf-8").replace(
        "LOAD b.o\n", "LOAD b.o\nLOAD libc.so\n"), encoding="utf-8")
    r = _run_real_lto(d)
    assert r.returncode == 0, r.stderr
    assert "app: 2 packed object(s)" in _flat(r)


@real_readelf
def test_real_gnu_lto_link_packed_passes(tmp_path):
    d = _real_lto_link(tmp_path, "-fshort-enums")
    r = _run_real_lto(d)
    assert r.returncode == 0, r.stderr
    assert "app: 2 packed object(s) (LTO: inputs read from" in _flat(r)
    assert (d / "lto.elf").exists()


@real_readelf
def test_real_gnu_lto_link_int_ir_object_fails(tmp_path):
    d = _real_lto_link(tmp_path, "-fno-short-enums")
    r = _run_real_lto(d)
    assert r.returncode != 0, r.stdout
    assert f"{(d / 'liba.a').as_posix()}(a.o): int" in _flat(r)
    assert not (d / "lto.elf").exists()


# ---- the guard's post-build command line ----------------------------------

def _generators() -> list[str]:
    gens = []
    if shutil.which("ninja"):
        gens.append("Ninja")
    if os.name != "nt" and shutil.which("make"):
        gens.append("Unix Makefiles")
    return gens


@pytest.mark.parametrize("gen", _generators())
def test_guard_command_survives_parentheses_in_paths(tmp_path, gen):
    """alp_enum_size_guard.cmake's post-build command, run the way Zephyr runs
    it (extra_post_build_commands on a POST_BUILD, not VERBATIM), from a
    source and build tree whose paths hold `(`, `)` and spaces.  /bin/sh used
    to stop at `(` before the checker ran.  The map names no input, so the
    checker fails on purpose, which proves it ran with its inputs file."""
    guard = ROOT / "zephyr" / "cmake" / "alp_enum_size_guard.cmake"
    src = tmp_path / "par(en) src"
    bld = tmp_path / "par(en) build"
    src.mkdir()
    (src / "CMakeLists.txt").write_text(f"""\
cmake_minimum_required(VERSION 3.20)
project(t NONE)
macro(zephyr_get)
endmacro()
set(CONFIG_ARM y)
set(COMPILER gcc)
set(CMAKE_READELF readelf)
set(APPLICATION_SOURCE_DIR "${{CMAKE_CURRENT_SOURCE_DIR}}")
set(KERNEL_ELF_NAME zephyr.elf)
set(KERNEL_MAP_NAME zephyr.map)
file(WRITE "${{PROJECT_BINARY_DIR}}/zephyr.map" "Linker script and memory map\\n")
file(WRITE "${{PROJECT_BINARY_DIR}}/zephyr.elf" "x")
include([==[{guard.as_posix()}]==])
get_property(cmds GLOBAL PROPERTY extra_post_build_commands)
add_custom_target(t ALL)
add_custom_command(TARGET t POST_BUILD COMMAND ${{CMAKE_COMMAND}} -E echo hi
                   ${{cmds}} COMMAND_EXPAND_LISTS)
""", encoding="utf-8")
    subprocess.run(["cmake", "-G", gen, "-S", str(src), "-B", str(bld)],
                   check=True, capture_output=True)
    r = subprocess.run(["cmake", "--build", str(bld)], capture_output=True,
                       text=True, encoding="utf-8")
    flat = _flat(r)
    assert "Syntax error" not in flat and "unexpected" not in flat, flat
    assert "found no linker input" in flat, flat
    assert not (bld / "zephyr.elf").exists()
