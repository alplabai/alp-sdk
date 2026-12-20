# SPDX-License-Identifier: Apache-2.0
"""`zephyr/cmake/alp_enum_size_check.cmake` (alp-sdk#3215) must fail the build
when an object the linker pulled into a Zephyr Arm image has enums that are
not packed (Tag_ABI_enum_size), and name that object.

Runs the check with `cmake -P` on fixture link maps and fixture `readelf -A`
output (the check's ALP_READELF_OUTPUT test hook), in both formats it meets:
GNU ld map + arm-zephyr-eabi-readelf (GCC images) and lld map + llvm-readelf
(Clang images).  The fixtures are cut from real Zephyr v4.5.0 / Zephyr SDK
1.0.1 AEN builds; the real post-build hook was measured on those builds (see
the #3215 PR).

Run locally:

    python -m pytest tests/scripts/test_zephyr_enum_size_check.py -v
"""

from __future__ import annotations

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

LIBC = "/sdk/llvm/lib/clang-runtimes/arm-none-eabi/armv8.1m.main_soft_nofp/lib/libc.a"

# GNU ld map: archive members in the "included to satisfy" block and in the
# memory map, standalone objects in the memory map, a member whose path the
# section name pushes onto its own line.
GNU_MAP = """\
Archive member included to satisfy reference by file (symbol)

app/libapp.a(main.c.obj)      (--whole-archive)
zephyr/libzephyr.a(cbprintf.c.obj)
                              (--whole-archive)
/sdk/gnu/arm-zephyr-eabi/lib/thumb/v8-m.main/nofp/libc.a(libc_string_memcpy.o)
                              zephyr/libzephyr.a(cbprintf.c.obj) (memcpy)

Memory Configuration

Linker script and memory map

LOAD zephyr/CMakeFiles/zephyr_final.dir/isr_tables.c.obj
LOAD app/libapp.a
 .text          0x80010000       0x40 zephyr/CMakeFiles/zephyr_final.dir/isr_tables.c.obj
 .text.main     0x80010040       0x20 app/libapp.a(main.c.obj)
 .text.a_very_long_section_name_that_wraps
                0x80010060       0x10 zephyr/libzephyr.a(cbprintf.c.obj)
 .text.memcpy   0x80010070       0x30 /sdk/gnu/arm-zephyr-eabi/lib/thumb/v8-m.main/nofp/libc.a(libc_string_memcpy.o)
 *(.text.odd.o)
"""

LLD_MAP = f"""\
     VMA      LMA     Size Align Out     In      Symbol
80010000 80010000      fc0     4 rom_start
80010000 80010000       40     4         zephyr/CMakeFiles/zephyr_final.dir/isr_tables.c.obj:(.text)
80010040 80010040       20     4         app/libapp.a(main.c.obj):(.text.main)
80010060 80010060       10     4         zephyr/libzephyr.a(cbprintf.c.obj):(.text.cbprintf)
80010070 80010070       30     4         {LIBC}(memcpy.o):(.text.memcpy)
800100a0 800100a0       10     4         /prebuilt/libodd.a(odd.o):(.text.odd_size)
"""


def _gnu_member(path: str, value: str) -> str:
    return (f"\nFile: {path}\nAttribute Section: aeabi\nFile Attributes\n"
            f"  Tag_CPU_name: \"cortex-m55\"\n"
            f"  Tag_ABI_align_needed: 8-byte\n"
            f"  Tag_ABI_enum_size: {value}\n"
            f"  Tag_CPU_unaligned_access: v6\n")


def _gnu_asm(path: str) -> str:
    """An assembly object: attributes, but no Tag_ABI_enum_size."""
    return (f"\nFile: {path}\nAttribute Section: aeabi\nFile Attributes\n"
            f"  Tag_CPU_name: \"cortex-m55\"\n")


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


GNU_LIBC = "/sdk/gnu/arm-zephyr-eabi/lib/thumb/v8-m.main/nofp/libc.a"


def _gnu_readelf(**override: str) -> str:
    rows = {
        "zephyr/CMakeFiles/zephyr_final.dir/isr_tables.c.obj": "small",
        "app/libapp.a(main.c.obj)": "small",
        "zephyr/libzephyr.a(cbprintf.c.obj)": "small",
        f"{GNU_LIBC}(libc_string_memcpy.o)": "small",
        # In the archive, never pulled in: must not count.  In an archive
        # the allow list does not cover, so counting it would fail.
        "app/libapp.a(unused.c.obj)": "int",
    }
    rows.update(override)
    return "".join(_gnu_member(p, v) for p, v in rows.items())


def _llvm_readelf(**override: int) -> str:
    rows = {
        "zephyr/CMakeFiles/zephyr_final.dir/isr_tables.c.obj": 1,
        "app/libapp.a(main.c.obj)": 1,
        "zephyr/libzephyr.a(cbprintf.c.obj)": 1,
        f"{LIBC}(memcpy.o)": 2,
        "/prebuilt/libodd.a(odd.o)": 1,
    }
    rows.update(override)
    return "".join(_llvm_member(p, v) for p, v in rows.items())


def _run(tmp_path: Path, map_text: str, readelf_text: str,
         allow: str = ALLOW, elf: bool = False) -> subprocess.CompletedProcess:
    map_file = tmp_path / "zephyr.map"
    map_file.write_text(map_text, encoding="utf-8")
    out_file = tmp_path / "readelf.txt"
    out_file.write_text(readelf_text, encoding="utf-8")
    defs = {
        "ALP_MAP_FILE": map_file.as_posix(),
        "ALP_WORKDIR": tmp_path.as_posix(),
        "ALP_READELF_OUTPUT": out_file.as_posix(),
        "ALP_IMAGE": "app",
        "ALP_ENUM_SIZE_ALLOW": allow,
    }
    if elf:
        elf_file = tmp_path / "zephyr.elf"
        elf_file.write_bytes(b"\x7fELF")
        defs["ALP_ELF"] = elf_file.as_posix()
    cmd = ["cmake"] + [f"-D{k}={v}" for k, v in defs.items()]
    cmd += ["-P", str(CHECK)]
    return subprocess.run(cmd, capture_output=True, text=True,
                          encoding="utf-8")


def _flat(r: subprocess.CompletedProcess) -> str:
    return " ".join((r.stdout + r.stderr).split())


def test_gcc_image_all_packed_passes(tmp_path):
    r = _run(tmp_path, GNU_MAP, _gnu_readelf())
    assert r.returncode == 0, r.stderr
    assert "app: 4 packed object(s)" in _flat(r)


def test_unpulled_archive_member_is_ignored(tmp_path):
    """libapp.a(unused.c.obj) is int but the map never names it."""
    r = _run(tmp_path, GNU_MAP, _gnu_readelf())
    assert r.returncode == 0, r.stderr
    assert "unused.c.obj" not in _flat(r)
    assert "allowed" not in _flat(r)


def test_gcc_image_with_int_member_fails_naming_it(tmp_path):
    r = _run(tmp_path, GNU_MAP,
             _gnu_readelf(**{"app/libapp.a(main.c.obj)": "int"}))
    assert r.returncode != 0
    flat = _flat(r)
    assert "image 'app' links 1 object(s) whose enums are not packed" in flat
    assert "app/libapp.a(main.c.obj): int" in flat
    assert "-DALP_SKIP_ENUM_SIZE_CHECK=ON" in flat


def test_int_standalone_object_fails(tmp_path):
    obj = "zephyr/CMakeFiles/zephyr_final.dir/isr_tables.c.obj"
    r = _run(tmp_path, GNU_MAP, _gnu_readelf(**{obj: "int"}))
    assert r.returncode != 0
    assert f"{obj}: int" in _flat(r)


def test_forced_to_int_fails(tmp_path):
    r = _run(tmp_path, GNU_MAP,
             _gnu_readelf(**{"zephyr/libzephyr.a(cbprintf.c.obj)":
                             "forced to int"}))
    assert r.returncode != 0
    assert "zephyr/libzephyr.a(cbprintf.c.obj): forced-int" in _flat(r)


def test_unused_tag_and_asm_objects_are_ignored(tmp_path):
    text = (_gnu_readelf(**{"app/libapp.a(main.c.obj)": "unused"})
            .replace(_gnu_member("zephyr/libzephyr.a(cbprintf.c.obj)",
                                 "small"),
                     _gnu_asm("zephyr/libzephyr.a(cbprintf.c.obj)")))
    r = _run(tmp_path, GNU_MAP, text)
    assert r.returncode == 0, r.stderr
    assert "app: 2 packed object(s)" in _flat(r)


def test_clang_image_allows_toolchain_libc(tmp_path):
    """llvm-readelf format: the Int32 picolibc member is on the allow list."""
    r = _run(tmp_path, LLD_MAP, _llvm_readelf())
    assert r.returncode == 0, r.stderr
    assert ("app: 4 packed object(s), 1 allowed non-packed object(s) from "
            "libc.a") in _flat(r)


def test_clang_prebuilt_int32_library_fails_naming_it(tmp_path):
    r = _run(tmp_path, LLD_MAP,
             _llvm_readelf(**{"/prebuilt/libodd.a(odd.o)": 2}))
    assert r.returncode != 0
    flat = _flat(r)
    assert "/prebuilt/libodd.a(odd.o): int" in flat
    assert "links 1 object(s)" in flat


def test_external_int32_fails(tmp_path):
    r = _run(tmp_path, LLD_MAP,
             _llvm_readelf(**{"app/libapp.a(main.c.obj)": 3}))
    assert r.returncode != 0
    assert "app/libapp.a(main.c.obj): forced-int" in _flat(r)


def test_empty_allow_list_flags_toolchain_libc(tmp_path):
    r = _run(tmp_path, LLD_MAP, _llvm_readelf(), allow="")
    assert r.returncode != 0
    assert f"{LIBC}(memcpy.o): int" in _flat(r)


def test_allow_list_matches_file_name_only(tmp_path):
    """An extra regex for libodd.a lets the prebuilt through."""
    r = _run(tmp_path, LLD_MAP,
             _llvm_readelf(**{"/prebuilt/libodd.a(odd.o)": 2}),
             allow=ALLOW + r"|^libodd\.a$")
    assert r.returncode == 0, r.stderr
    assert "from libc.a, libodd.a" in _flat(r)


def test_failure_deletes_the_elf(tmp_path):
    """So the next build relinks and checks again instead of calling the
    failed ELF up to date."""
    r = _run(tmp_path, LLD_MAP,
             _llvm_readelf(**{"/prebuilt/libodd.a(odd.o)": 2}), elf=True)
    assert r.returncode != 0
    assert not (tmp_path / "zephyr.elf").exists()


def test_pass_keeps_the_elf(tmp_path):
    r = _run(tmp_path, LLD_MAP, _llvm_readelf(), elf=True)
    assert r.returncode == 0, r.stderr
    assert (tmp_path / "zephyr.elf").exists()
