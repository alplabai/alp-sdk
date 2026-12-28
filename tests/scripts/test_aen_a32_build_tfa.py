# SPDX-License-Identifier: Apache-2.0
"""Tests for the restart of the AEN A32 Linux chain (#3289): the `tfa` step of
scripts/aen_a32/build.sh, the restart patch, and the root file system scripts.

The real `tfa` step needs the vendor TF-A tree, a cross compiler and the internal
patch. Here it runs on a tiny stand-in repository: each patch adds one file, and
the Makefile writes a "BL32" of the size that a test asks for.
"""
from __future__ import annotations

import hashlib
import os
import re
import shutil
import subprocess
import sys
import tarfile
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
BUILD = REPO / "scripts" / "aen_a32" / "build.sh"
FW = REPO / "firmware" / "aen-a32-linux"
SLOT = 0xE000  # 0x80002000 (BL32) to 0x80010000 (device tree)

MAKEFILE = """\
bl32:
\tmkdir -p build/devkit_e7/debug
\thead -c $(FAKE_SIZE) /dev/zero > build/devkit_e7/debug/bl32.bin
\techo $(ALIF_PSCI_SYSTEM_RESET) > reset-switch
"""

needs_tools = pytest.mark.skipif(
    sys.platform != "linux" or not all(map(shutil.which, ("bash", "git", "make"))),
    reason="build.sh is a Linux host script; needs bash, git and make")


def _git(cwd: Path, *args: str) -> str:
    return subprocess.run(
        ["git", "-c", "user.name=t", "-c", "user.email=t@example.com",
         "-c", "commit.gpgsign=false", *args],
        cwd=cwd, check=True, capture_output=True, encoding="utf-8").stdout.strip()


@pytest.fixture()
def tree(tmp_path):
    """A checkout with build.sh, a stand-in TF-A and one patch per directory."""
    sdk, tfa = tmp_path / "sdk", tmp_path / "tfa"
    public = sdk / "firmware" / "aen-a32-linux" / "tfa"
    internal = (tmp_path / "internal" / "vendors" / "alif-ensemble" / "e1m-aen-a32"
                / "patches" / "tfa")
    for d in (public, internal, tfa, sdk / "scripts" / "aen_a32"):
        d.mkdir(parents=True)
    shutil.copy(BUILD, sdk / "scripts" / "aen_a32")

    _git(tfa, "init", "-q")
    (tfa / "Makefile").write_text(MAKEFILE, encoding="utf-8")
    _git(tfa, "add", "-A")
    _git(tfa, "commit", "-q", "-m", "base")
    base = _git(tfa, "rev-parse", "HEAD")
    for name, where in (("public", public), ("internal", internal)):
        (tfa / name).write_text(name, encoding="utf-8")
        _git(tfa, "add", "-A")
        _git(tfa, "commit", "-q", "-m", name)
        _git(tfa, "format-patch", "-q", "-1", "-o", str(where))
        _git(tfa, "reset", "-q", "--hard", base)

    pins = (FW / "pins.env").read_text(encoding="utf-8")
    pins = re.sub(r"(?m)^TFA_BASE=.*$", f"TFA_BASE={base}", pins)
    (public.parent / "pins.env").write_text(pins, encoding="utf-8")
    return tmp_path


def _build(tree: Path, size: int = 1024, **env: str) -> subprocess.CompletedProcess:
    full = {k: v for k, v in os.environ.items() if k != "ALP_A32_REBOOT"}
    full.update(ALP_AEN_A32_HW="aen803-r3", ALP_SDK_INTERNAL=str(tree / "internal"),
                TFA_SRC=str(tree / "tfa"), OUT_DIR=str(tree / "out"), JOBS="1",
                FAKE_SIZE=str(size), **env)
    full.pop("WORK_DIR", None)
    return subprocess.run(
        ["bash", str(tree / "sdk" / "scripts" / "aen_a32" / "build.sh"), "tfa"],
        env=full, capture_output=True, encoding="utf-8", check=False)


@needs_tools
def test_public_patches_are_applied_before_the_internal_ones(tree):
    r = _build(tree)
    assert r.returncode == 0, r.stderr
    log = _git(tree / "out" / "src" / "tfa", "log", "--reverse", "--format=%s")
    assert log.split() == ["base", "public", "internal"]


@needs_tools
def test_bl32_must_fit_below_the_device_tree(tree):
    assert _build(tree, SLOT).returncode == 0
    image = tree / "out" / "images" / "bl32-hr.bin"
    assert image.stat().st_size == SLOT
    image.unlink()

    r = _build(tree, SLOT + 1)
    assert r.returncode != 0 and "over the 57344-byte slot" in r.stderr
    assert not image.exists()


@needs_tools
@pytest.mark.parametrize("env,want", [({}, "1"), ({"ALP_A32_REBOOT": "1"}, "1"),
                                      ({"ALP_A32_REBOOT": "0"}, "0")])
def test_restart_switch_reaches_tfa(tree, env, want):
    assert _build(tree, **env).returncode == 0
    got = (tree / "out" / "src" / "tfa" / "reset-switch").read_text(encoding="utf-8")
    assert got.strip() == want


@needs_tools
def test_unknown_restart_switch_is_refused(tree):
    r = _build(tree, ALP_A32_REBOOT="no")
    assert r.returncode != 0 and "ALP_A32_REBOOT" in r.stderr


# --- the restart handler itself --------------------------------------------
#
# The handler's code is cut out of the patch and compiled for the host, with a
# pretend mailbox. The register map is written down here a second time on
# purpose, so that a wrong register in the patch is noticed.

HARNESS = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#undef __dead2 /* the macOS headers have one too */
#define __dead2 __attribute__((noreturn))
#define U(x) x##U
#define SYS_COUNTER_FREQ_IN_TICKS 100000000UL
#define CPU_INTR_S_STAT 0x00
#define CPU_INTR_S_SET 0x0C
#define PLAT_SDK700_MHU0_SEND 0x1B800000U
#define PLAT_SDK700_MHU0_RECV 0x1B810000U
#define MHU_V2_ACCESS_REQUEST(a) mmio_write_32((a) + 0xF88, 0x1)
#define MHU_V2_IS_ACCESS_READY(a) (mmio_read_32((a) + 0xF8C) & 0x1)
#define ERROR(...) printf("ERROR %llu\n", (unsigned long long)(now / 100000000ULL))
#define console_flush() ((void)0)
#define dsb() printf("dsb\n")

static uint64_t now;		/* 100 MHz ticks */
static uint32_t word;		/* the unread word in the channel */
static uint64_t busy_until, ready_at;
static int se_reads, se_restarts;

/* One counter read takes 1 us here. */
static uint64_t read_cntpct_el0(void)
{
	now += 100;
	if (now > 40ULL * 100000000ULL) {
		exit(0);
	}
	return now;
}

static uint32_t mmio_read_32(uintptr_t a)
{
	if (a == 0x1B800F8C) {
		return now >= ready_at;
	}
	if (a == 0x1B800000) {
		if (busy_until != 0 && now >= busy_until) {
			busy_until = 0;
			word = 0;
		}
		return word;
	}
	printf("bad read %lx\n", (unsigned long)a);
	exit(1);
}

static void mmio_write_32(uintptr_t a, uint32_t v)
{
	printf("%08lx=%08x\n", (unsigned long)a, v);
	if (a == 0x1B80000C) {
		if (word != 0) {
			printf("posted over an unread word\n");
			exit(1);
		}
		word = v;
		if (se_reads) {
			word = 0;
		}
		if (se_restarts) {
			exit(0);
		}
	}
}

@CODE@

int main(int argc, char **argv)
{
	const char *mode = argv[argc - 1];

	se_restarts = !strcmp(mode, "restart") || !strcmp(mode, "busy") || !strcmp(mode, "late");
	se_reads = !strcmp(mode, "ignored");
	if (!strcmp(mode, "busy")) {
		word = 0x1234;
		busy_until = 5000000;	/* 50 ms */
	}
	if (!strcmp(mode, "late")) {
		ready_at = 5000000;
	}
	if (!strcmp(mode, "never-ready")) {
		ready_at = UINT64_MAX;
	}
	ensemble_system_reset();
}
"""

PAGE = 0x027FE000
CLEAR, REQUEST = "1b810008=ffffffff", "1b800f88=00000001"
POST = f"1b80000c={PAGE:08x}"
MESSAGE = [f"{PAGE:08x}=000001f8", f"{PAGE + 4:08x}=00000000", "dsb", POST]


def _patch() -> str:
    return "".join(p.read_text(encoding="utf-8") for p in sorted((FW / "tfa").glob("*.patch")))


def _added(text: str) -> str:
    return "\n".join(line[1:] for line in text.splitlines()
                     if line.startswith("+") and not line.startswith("+++"))


@pytest.fixture(scope="module")
def handler(tmp_path_factory):
    cc = shutil.which("cc") or shutil.which("gcc")
    if cc is None or sys.platform == "win32":
        pytest.skip("needs a host C compiler")
    added = _added(_patch())
    page = re.search(r"#if ALIF_SOC_E8\n(#define MHU0_PAYLOAD_ADDR.*)", added).group(1)
    code = re.search(r"#if ALIF_PSCI_SYSTEM_RESET\n(#define.*?)\n#endif /\*", added, re.S).group(1)
    d = tmp_path_factory.mktemp("handler")
    (d / "h.c").write_text(HARNESS.replace("@CODE@", page + "\n" + code), encoding="utf-8")
    subprocess.run([cc, "-O2", "-Wall", "-Werror", "-o", str(d / "h"), str(d / "h.c")], check=True)

    def run(mode: str) -> "list[str]":
        r = subprocess.run([str(d / "h"), mode], capture_output=True, encoding="utf-8",
                           timeout=60, check=False)
        assert r.returncode == 0, r.stdout[-300:]
        return r.stdout.splitlines()
    return run


@pytest.mark.parametrize("mode", ["restart", "busy", "late"])
def test_handler_sends_the_restart_request(handler, mode):
    """Also when the mailbox is busy with an older word, or ready only later:
    then nothing is written before the channel is free."""
    assert handler(mode) == [CLEAR, REQUEST, *MESSAGE]


def test_handler_never_posts_over_an_unread_word(handler):
    out = handler("unread")
    assert out.count(POST) == 1 and out.count(MESSAGE[0]) == 1


def test_handler_repeats_a_request_that_was_read(handler):
    assert 30 <= handler("ignored").count(POST) <= 40  # in 40 s


@pytest.mark.parametrize("mode", ["unread", "ignored", "never-ready"])
def test_handler_reports_once_and_goes_on(handler, mode):
    out = handler(mode)
    errors = [int(line.split()[1]) for line in out if line.startswith("ERROR")]
    assert len(errors) == 1 and 14 <= errors[0] <= 18
    assert REQUEST in out[out.index(f"ERROR {errors[0]}"):]
    if mode == "never-ready":
        assert POST not in out


def test_message_page_is_right_above_bl32():
    """BL32 has 0x20000 bytes of SRAM, and the page follows it. Linux uses the
    memory below BL32, so no other place is free."""
    pins = (FW / "pins.env").read_text(encoding="utf-8")
    base = int(re.search(r"^TRUSTED_SRAM_BASE=(\S+)$", pins, re.MULTILINE).group(1), 0)
    page = re.search(r"#if ALIF_SOC_E8\n#define MHU0_PAYLOAD_ADDR\s+(\S+)", _added(_patch()))
    assert int(page.group(1), 0) == base + 0x20000 == PAGE


def test_handler_is_the_psci_reset_hook():
    assert ("#if ALIF_PSCI_SYSTEM_RESET\n\t.system_reset = ensemble_system_reset,\n#endif"
            in _added(_patch()))


# --- the root file system --------------------------------------------------

def test_process_1_is_busybox_init():
    """BusyBox reboot, halt and poweroff only send process 1 a signal."""
    root = FW / "rootfs"
    assert (root / "init").read_text(encoding="utf-8").splitlines()[-1] == "exec /sbin/init"
    config = (root / "busybox.config").read_text(encoding="utf-8").splitlines()
    assert {"CONFIG_INIT=y", "CONFIG_FEATURE_USE_INITTAB=y"} <= set(config)

    inittab = (root / "etc" / "inittab").read_text(encoding="utf-8").splitlines()
    assert "ttyS0::respawn:/bin/sh" in inittab  # no "press Enter" question
    assert "::sysinit:/etc/init.d/rcS" in inittab


BUSYBOX_MAKEFILE = """\
oldconfig:
\tmkdir -p include && touch include/autoconf.h
install:
\tmkdir -p $(CONFIG_PREFIX)/bin $(CONFIG_PREFIX)/sbin $(CONFIG_PREFIX)/usr/sbin
\techo the real busybox > $(CONFIG_PREFIX)/bin/busybox
\tfor a in sbin/init sbin/halt sbin/poweroff; do ln -s ../bin/busybox $(CONFIG_PREFIX)/$$a; done
\tln -s ../../bin/busybox $(CONFIG_PREFIX)/usr/sbin/poweroff
"""


@needs_tools
def test_poweroff_is_a_script_that_halts(tree):
    """The module cannot switch itself off. Runs the rootfs step on a stand-in
    BusyBox, with the image tool replaced."""
    sdk_fw = tree / "sdk" / "firmware" / "aen-a32-linux"
    shutil.copytree(FW / "rootfs", sdk_fw / "rootfs")
    src, work, shim = tree / "busybox-src", tree / "work", tree / "shim"
    for d in (src, work, shim):
        d.mkdir()
    (src / "Makefile").write_text(BUSYBOX_MAKEFILE, encoding="utf-8")
    ball = work / "busybox-1.36.1.tar.bz2"
    with tarfile.open(ball, "w:bz2") as tar:
        tar.add(src, "busybox-1.36.1")
    pins = (sdk_fw / "pins.env").read_text(encoding="utf-8")
    digest = hashlib.sha256(ball.read_bytes()).hexdigest()
    (sdk_fw / "pins.env").write_text(
        re.sub(r"(?m)^BUSYBOX_SHA256=.*$", f"BUSYBOX_SHA256={digest}", pins), encoding="utf-8")
    fakeroot = shim / "fakeroot"
    fakeroot.write_text('#!/bin/sh\nfor out; do :; done\n: >"$out"\n', encoding="utf-8")
    fakeroot.chmod(0o755)

    r = subprocess.run(
        ["bash", str(tree / "sdk" / "scripts" / "aen_a32" / "build.sh"), "rootfs"],
        env={**os.environ, "PATH": f"{shim}:{os.environ['PATH']}", "WORK_DIR": str(work),
             "ALP_AEN_A32_HW": "aen803-r3", "OUT_DIR": str(tree / "out"), "JOBS": "1"},
        capture_output=True, encoding="utf-8", check=False)
    assert r.returncode == 0, r.stderr
    root = tree / "out" / "rootfs"
    assert (root / "bin" / "busybox").read_text(encoding="utf-8") == "the real busybox\n"
    script = root / "sbin" / "poweroff"
    assert list(root.rglob("poweroff")) == [script] and not script.is_symlink()
    assert os.access(script, os.X_OK)
    assert script.read_text(encoding="utf-8").splitlines()[-1] == 'exec /sbin/halt "$@"'


def test_restart_patch_only_changes_the_bsd_platform_files():
    """Other files of the vendor tree have a licence that does not let us
    publish changes to them."""
    board = "plat/alif/board/devkit_e7/"
    assert set(re.findall(r"^diff --git a/(\S+) b/\S+$", _patch(), re.MULTILINE)) == {
        board + "common/devkit_e7_pm.c",
        board + "common/include/platform_def.h",
        board + "platform.mk",
    }
