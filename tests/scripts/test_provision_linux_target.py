"""provision.linux_target: every helper driven through a scripted SSH runner
(FakeSSH replays stdout per command regex). All identity values are
synthetic; storage part identifiers are neutral."""

from __future__ import annotations

import gzip
import hashlib
import re
import shutil
import subprocess
import sys
import zlib
from pathlib import Path
from types import SimpleNamespace

import pytest

from provision import gates
from provision import linux_target as lt
from provision.bench import BenchError
from .provision_fakes import FakeConsole

UNIQUE_ID = "a5 5a 00 11 22 33 44 55 66 77 88 99 aa bb cc 00"   # synthetic


def _hx(data: bytes) -> str:
    return " ".join(f"0x{b:02x}" for b in data)


def _i2cdetect(addrs: set[int], first: int = 0x03, last: int = 0x77) -> str:
    rows = ["     0  1  2  3  4  5  6  7  8  9  a  b  c  d  e  f"]
    for base in range(0, 0x80, 0x10):
        cells = []
        for a in range(base, base + 0x10):
            if a < first or a > last:
                cells.append("  ")
            elif a in addrs:
                cells.append("UU" if a == 0x52 else f"{a:02x}")
            else:
                cells.append("--")
        rows.append(f"{base:02x}: " + " ".join(cells))
    return "\n".join(rows) + "\n"


class FakeSSH:
    """subprocess.run stand-in. responses: [(regex over the remote command,
    stdout | (rc, stdout) | (rc, stdout, stderr) | list of those, popped per
    call | callable(cmd))]. A 2-tuple gets a default "boom" stderr on
    failure; a 3-tuple names its own stderr (e.g. a specific sysfs error
    message a caller needs to match on)."""

    def __init__(self, responses):
        self.responses = [(re.compile(p), r) for p, r in responses]
        self.commands: list[str] = []
        self.argvs: list[list[str]] = []

    def __call__(self, argv, **kw):
        self.argvs.append(argv)
        if argv[0] == "scp":
            return subprocess.CompletedProcess(argv, 0, "", "")
        cmd = argv[-1]
        self.commands.append(cmd)
        for rx, resp in self.responses:
            if rx.search(cmd):
                if isinstance(resp, list):
                    resp = resp.pop(0) if len(resp) > 1 else resp[0]
                if callable(resp):
                    resp = resp(cmd)
                if isinstance(resp, tuple) and len(resp) == 3:
                    rc, out, err = resp
                elif isinstance(resp, tuple):
                    rc, out = resp
                    err = "" if rc == 0 else "boom"
                else:
                    rc, out, err = 0, resp, ""
                return subprocess.CompletedProcess(argv, rc, out, err)
        raise AssertionError(f"unexpected command: {cmd}")


def target(responses) -> tuple[lt.LinuxTarget, FakeSSH]:
    fake = FakeSSH(responses)
    return lt.LinuxTarget("unit", runner=fake), fake


def md5(b: bytes) -> str:
    return hashlib.md5(b).hexdigest()


# --- runner ---------------------------------------------------------------------

def test_run_argv_and_check():
    t, fake = target([("true", "ok\n"), ("false", (1, ""))])
    assert t.run("true").stdout == "ok\n"
    argv = fake.argvs[0]
    assert argv[0] == "ssh" and "BatchMode=yes" in argv
    assert argv[-2:] == ["root@unit", "true"]
    with pytest.raises(BenchError, match="rc=1"):
        t.run("false")
    assert t.run("false", check=False).rc == 1


def test_ssh_children_never_consume_stdin():
    seen = {}

    def runner(argv, **kw):
        seen.update(kw)
        return subprocess.CompletedProcess(argv, 0, "", "")
    lt.LinuxTarget("unit", runner=runner).run("true")
    assert seen["stdin"] is subprocess.DEVNULL    # a piped operator answer must reach the prompt


def test_run_timeout_is_bench_error():
    def runner(argv, **kw):
        raise subprocess.TimeoutExpired(argv, 1)
    with pytest.raises(BenchError, match="timed out"):
        lt.LinuxTarget("unit", runner=runner).run("sleep 9", timeout=1)


def test_md5_uses_offset_and_size():
    t, fake = target([("md5sum", "11" * 16 + "  -\n")])
    t.md5("/dev/mtd1", 0x1A0000, 16)
    assert fake.commands[-1] == lt.DROP_CACHES + "; dd if=/dev/mtd1 bs=1 skip=1703936 count=16 2>/dev/null | md5sum"
    t.md5("/dev/mtd1", 0, 4097)
    assert fake.commands[-1] == (lt.DROP_CACHES + "; { dd if=/dev/mtd1 bs=4096 skip=0 count=1 2>/dev/null; "
                                 "dd if=/dev/mtd1 bs=1 skip=4096 count=1 2>/dev/null; } | md5sum")


def test_md5_drops_caches_before_the_dd():
    t, fake = target([("md5sum", "11" * 16 + "  -\n")])
    t.md5("/dev/mtd1")
    assert fake.commands[-1].startswith(lt.DROP_CACHES + "; dd ")


def test_md5_refuses_an_empty_read():
    # a busybox without `head -c` / short device used to hash "" and look like a mismatch
    t, _ = target([("md5sum", "d41d8cd98f00b204e9800998ecf8427e  -\n")])
    with pytest.raises(BenchError, match="read 0 of 16 bytes"):
        t.md5("/dev/mtd1", 0, 16)


# --- console ---------------------------------------------------------------------

def test_console_login_and_discover_host():
    con = FakeConsole([
        (r"^\r$", "\r\nunit login: "),
        (r"^root\r$", "root\r\nroot@unit:~# "),
        (r"^export TERM=dumb", "export TERM=dumb\r\n# "),
        (r"^systemctl is-system-running", "systemctl is-system-running\r\nrunning\r\n# "),
        (r"ip -4 -o addr show scope global", "ip -4 -o addr show scope global\r\n2: eth0    inet 10.0.0.7/24 brd 10.0.0.255 scope global eth0\r\n# "),
    ])
    lt.console_login(con)
    assert lt.discover_host(con) == "10.0.0.7"


KERNEL_LOG = "[   13.500308] Bluetooth: MGMT ver 1.22"


def test_console_login_resyncs_when_a_printk_lands_after_the_prompt(monkeypatch):
    """The real cold_boot_test cycle 3 failure: `root@e1m-v2m103:~# [   13.500308] Bluetooth: ...`
    never ends in a prompt; a newline makes the shell print a fresh one."""
    con = FakeConsole([
        (r"^\r$", "\r\ne1m login: "),
        (r"^root\r$", f"root\r\nroot@e1m-v2m103:~# {KERNEL_LOG}"),
        (r"^\r$", "\r\nroot@e1m-v2m103:~# "),
        (r"^export TERM=dumb", "export TERM=dumb\r\n# "),
        (r"^systemctl is-system-running", "systemctl is-system-running\r\nrunning\r\n# "),
    ])
    monkeypatch.setattr(lt, "CONSOLE_SETTLE_S", 0.01)
    lt.console_login(con, timeout=2.0)
    assert con.written.count("\r") == 2          # the first newline and one resync


def test_console_resync_is_bounded_and_a_prompt_in_a_log_line_still_never_matches():
    con = FakeConsole([(r"^\r$", f"something # {KERNEL_LOG}")] * (lt.RESYNC_TRIES + 1))
    con.send_line("")
    with pytest.raises(BenchError, match="no match"):
        lt._expect_answering_cpr(con, {"shell": lt._SHELL}, 0.4)
    assert len(con.written) == 1 + lt.RESYNC_TRIES


def test_console_login_refuses_password():
    con = FakeConsole([(r"^\r$", "login: "), (r"^root\r$", "Password: ")])
    with pytest.raises(BenchError, match="password"):
        lt.console_login(con)


# --- block devices ------------------------------------------------------------------

def test_resolve_emmc_by_type_not_index():
    # SD enumerated first, eMMC second, boot areas share the card's type
    out = "mmcblk0 SD\nmmcblk1 MMC\nmmcblk1boot0 MMC\nmmcblk1boot1 MMC\n"
    t, _ = target([("device/type", out)])
    assert lt.resolve_emmc(t) == "/dev/mmcblk1"


@pytest.mark.parametrize("out", ["mmcblk0 SD\n", "mmcblk0 MMC\nmmcblk1 MMC\n"])
def test_resolve_emmc_needs_exactly_one(out):
    t, _ = target([("device/type", out)])
    with pytest.raises(BenchError, match="exactly one eMMC"):
        lt.resolve_emmc(t)


def test_root_device_resolves_dev_root():
    t, _ = target([("mountpoint -d /", "179:2\n"),
                   ("readlink", "/sys/devices/platform/soc/15c10000.mmc/mmc_host/mmc0/mmc0:aaaa/block/mmcblk0/mmcblk0p2\n")])
    assert lt.root_device(t) == "/dev/mmcblk0p2"


# --- xSPI ------------------------------------------------------------------------------

def test_mtd_write_verify(tmp_path):
    img = tmp_path / "fip.bin"
    img.write_bytes(b"\xa5" * 0x12345)
    good = md5(img.read_bytes())
    t, fake = target([("erasesize", "65536\n"), ("mtd1/size", "4194304\n"),
                      ("md5sum", f"{good}  -\n"), ("flash_erase|mtd_debug|rm -f", "")])
    assert lt.mtd_write_verify(t, 1, img, limit=lt.CM33_REGION_OFFSET) == good
    assert "flash_erase /dev/mtd1 0 2" in fake.commands
    assert "mtd_debug write /dev/mtd1 0 74565 /tmp/fip.bin" in fake.commands
    assert fake.commands[-1] == "rm -f /tmp/fip.bin"


def test_mtd_write_refuses_to_erase_into_cm33_region(tmp_path):
    img = tmp_path / "fip.bin"
    img.write_bytes(b"\0" * (lt.CM33_REGION_OFFSET + 1))
    t, fake = target([("erasesize", "65536\n")])
    with pytest.raises(ValueError, match="0x1a0000"):
        lt.mtd_write_verify(t, 1, img, limit=lt.CM33_REGION_OFFSET)
    assert not any("flash_erase" in c for c in fake.commands)


def test_mtd_write_readback_mismatch(tmp_path):
    img = tmp_path / "bl2.bin"
    img.write_bytes(b"\x01" * 100)
    good = md5(img.read_bytes())
    t, _ = target([("erasesize", "65536\n"), ("mtd0/size", "393216\n"),
                   ("md5sum", [f"{good}  -\n", "0" * 32 + "  -\n"]), ("flash_erase|mtd_debug|rm -f", "")])
    with pytest.raises(BenchError, match="readback"):
        lt.mtd_write_verify(t, 0, img)


# --- eMMC boot + EXT_CSD ----------------------------------------------------------------

EXTCSD = """Boot write protection [BOOT_WP]: 0x00
Boot bus Conditions [BOOT_BUS_CONDITIONS: 0x{a:02x}]
Boot configuration bytes [PARTITION_CONFIG: 0x{b:02x}]
Extended CSD rev 1.8 [EXT_CSD_REV: 0x08]
"""


def test_emmc_boot_force_ro_restored_on_failure(tmp_path):
    img = tmp_path / "bl2_mmc.bin"
    img.write_bytes(b"\x02" * 512)
    t, fake = target([("boot0/size", "8192\n"), ("md5sum", f"{md5(img.read_bytes())}  -\n"), ("force_ro|rm -f", ""),
                      (r"^dd ", (1, ""))])
    with pytest.raises(BenchError):
        lt.emmc_boot_write_verify(t, "/dev/mmcblk1", img, 1)
    assert "echo 1 > /sys/block/mmcblk1boot0/force_ro" in fake.commands


def test_emmc_boot_write_verify(tmp_path):
    img = tmp_path / "fip.bin"
    img.write_bytes(b"\x03" * 1000)
    good = md5(img.read_bytes())
    t, fake = target([("boot0/size", "8192\n"), ("md5sum", f"{good}  -\n"),
                      ("force_ro|rm -f|^dd |drop_caches", "")])
    assert lt.emmc_boot_write_verify(t, "/dev/mmcblk1", img, 0x300) == good
    assert "dd if=/tmp/fip.bin of=/dev/mmcblk1boot0 bs=512 seek=768 && sync" in fake.commands
    # the readback must come from the media: caches dropped between the write and the md5
    md5_cmd = lt.DROP_CACHES + "; dd if=/dev/mmcblk1boot0 bs=1 skip=393216 count=1000 2>/dev/null | md5sum"
    assert md5_cmd in fake.commands
    assert fake.commands.index("dd if=/tmp/fip.bin of=/dev/mmcblk1boot0 bs=512 seek=768 && sync") < fake.commands.index(md5_cmd)


def test_set_boot_config_verifies():
    t, fake = target([("mmc boot", ""), ("extcsd read", EXTCSD.format(a=2, b=8))])
    lt.set_boot_config(t, "/dev/mmcblk1")
    assert fake.commands[:2] == ["mmc bootbus set single_backward x1 x8 /dev/mmcblk1",
                                 "mmc bootpart enable 1 0 /dev/mmcblk1"]
    t, _ = target([("mmc boot", ""), ("extcsd read", EXTCSD.format(a=0, b=0x48))])
    with pytest.raises(BenchError, match=r"\[179\]=0x48"):
        lt.set_boot_config(t, "/dev/mmcblk1")


def test_rootfs_write_verify_streams_and_compares(tmp_path):
    raw = bytes(range(256)) * 64
    wic = tmp_path / "rootfs.wic.gz"
    wic.write_bytes(gzip.compress(raw))
    t, fake = target([("gunzip", ""), ("rereadpt", ""), ("md5sum", f"{md5(raw)}  -\n"), ("drop_caches", "")])
    assert lt.rootfs_write_verify(t, "/dev/mmcblk1", wic)["rootfs_md5"] == md5(raw)
    assert fake.commands[0] == "gunzip -c | dd of=/dev/mmcblk1 bs=4M && sync"
    assert fake.commands[-1].startswith(lt.DROP_CACHES + "; ")  # readback from the media, not the page cache
    assert fake.commands[-1] == f"{lt.DROP_CACHES}; dd if=/dev/mmcblk1 bs=4096 skip=0 count={len(raw) // 4096} 2>/dev/null | md5sum"


# --- I2C + the N24S128 selector table ------------------------------------------------------

def test_unsealed_0x58_frame_refused():
    t, fake = target([])
    frame = gates.I2cFrame(0x58, b"\x02\x00", 16)
    with pytest.raises(ValueError, match="identity_frame"):
        lt.i2c_transfer(t, 0, frame)
    assert fake.commands == []


@pytest.mark.parametrize("write,read_len", [(b"\x06\x00\x1d", 0), (b"\x06\x00", 0), (b"\x06\x00\x00", 1)])
def test_selector_0x06_write_impossible_even_if_marked_sealed(write, read_len):
    t, fake = target([])
    forged = SimpleNamespace(addr=0x58, write=write, read_len=read_len, sealed=True)
    with pytest.raises(ValueError, match="0x06"):
        lt.i2c_transfer(t, 0, forged)
    assert fake.commands == []


def test_every_identity_frame_emits_no_0x06_write():
    t, fake = target([(r"i2ctransfer -y 0 w2@0x58 0x00 0x00 r64", _hx(b"\xff" * 64)),
                      (r"i2ctransfer -y 0 w2@0x58 0x02 0x00 r16", _hx(bytes.fromhex(UNIQUE_ID))),
                      (r"i2ctransfer -y 0 w2@0x58 0x0[46] 0x00 r1", "0xfd"),
                      (r"i2ctransfer -y 0 w\d+@0x58", "")])
    for op in gates.IdentityOp:
        payload = b"\x00" * 64 if op is gates.IdentityOp.SECURE_PAGE_WRITE else b""
        lt.i2c_transfer(t, 0, gates.identity_frame(op, payload))
    sel6 = [c for c in fake.commands if re.search(r"@0x58 0x06", c)]
    assert sel6 == ["i2ctransfer -y 0 w2@0x58 0x06 0x00 r1"]


def test_i2c_transfer_refuses_0x50_and_i2c_set_refuses_eeprom_and_clkgen():
    t, fake = target([])
    with pytest.raises(ValueError):
        lt.i2c_transfer(t, 0, gates.I2cFrame(0x50, b"\x00\x00", 1))
    for addr in (0x50, 0x58, 0x69):
        with pytest.raises(ValueError):
            lt.i2c_set(t, 0, addr, 0, 0)
    assert fake.commands == []


def test_eeprom_write_pages_chunks_and_verifies():
    data = bytes(range(128))
    t, fake = target([(r"w\d+@0x50 0x00 0x[0-7]0 0x", ""), (r"w2@0x50 0x00 0x00 r128", _hx(data))])
    lt.eeprom_write_pages(t, 0, 0, data)
    writes = [c for c in fake.commands if "until" in c]
    assert len(writes) == 8
    assert all(c.startswith("i2ctransfer -y 0 w18@0x50 ") and "|| exit 2" in c for c in writes)
    assert writes[1].split(" || ")[0].split()[4:6] == ["0x00", "0x10"]


def test_eeprom_write_pages_never_crosses_a_chunk_boundary():
    data = b"\xaa" * 20
    t, fake = target([(r"until", ""), (r"r20", _hx(data))])
    lt.eeprom_write_pages(t, 0, 8, data)
    sizes = [re.search(r"w(\d+)@", c)[1] for c in fake.commands if "until" in c]
    assert sizes == ["10", "14"]          # 8 + 12 bytes, split at 0x10
    with pytest.raises(ValueError):
        lt.eeprom_write_pages(t, 0, 0, data, page=24)


@pytest.mark.skipif(sys.platform.startswith("win") or shutil.which("bash") is None,
                    reason="needs a POSIX shell (Windows bash is WSL/Git-Bash with different fd semantics)")
def test_eeprom_ack_poll_exits_zero_after_retries():
    """The poll loop used to end with a false `[ n -ge N ] && exit 3` as its last
    command, so a write needing >=1 poll retry returned rc=1. Run the generated
    shell against a fake i2ctransfer that NACKs the first two polls."""
    data = b"Z" * 16
    fake_i2c = ('c=0; i2ctransfer() { case "$3" in w2@*) c=$((c+1)); [ $c -gt 2 ] || return 1;; esac; '
                'return 0; }; ')

    def sh(cmd):
        p = subprocess.run(["bash", "-c", fake_i2c + cmd], capture_output=True, text=True, encoding="utf-8", check=False)
        return p.returncode, p.stdout, p.stderr

    t, fake = target([(r"until", sh), (r"r16", _hx(data))])
    lt.eeprom_write_pages(t, 0, 0, data)              # rc 0 despite two NACKed polls
    cmd = next(c for c in fake.commands if "until" in c)
    assert "; if [ $n -ge" in cmd and "; fi; done" in cmd and "&& exit 3" not in cmd


def test_target_ssh_ignores_host_keys():
    fake = FakeSSH([(r"true", "")])
    t = lt.LinuxTarget("unit", runner=fake)
    t.run("true")
    t.put(Path("a"), "/tmp/a")
    for argv in fake.argvs:
        for o in ("StrictHostKeyChecking=no", "UserKnownHostsFile=/dev/null", "LogLevel=ERROR", "BatchMode=yes"):
            assert o in argv
        assert not any("HostKeyAlias" in a for a in argv)


def test_cid_identity_of_the_em_dcid_fixture_equals_the_sysfs_form():
    from tests.scripts.test_provision_scif_writer import CID_OUT
    from provision import scif_writer as sw

    cid = sw.parse_cid(CID_OUT)
    # sysfs as a host that drops the CRC7 + end-bit byte shows it, reserved bits set
    sysfs = "15fd00414C50544553210a1b2c3d9300\n"
    assert lt.cid_identity(sysfs) == lt.cid_identity(cid["emmc_cid_raw"]) == "150100414c50544553210a1b2c3d93"
    assert lt.cid_identity(sysfs) != lt.cid_identity("16" + cid["emmc_cid_raw"][2:])
    with pytest.raises(ValueError):
        lt.cid_identity("xyz")


def test_eeprom_write_pages_readback_mismatch():
    t, _ = target([(r"until", ""), (r"r16", _hx(b"\xff" * 16))])
    with pytest.raises(BenchError, match="0x0000"):
        lt.eeprom_write_pages(t, 0, 0, b"\x00" * 16)


def test_secure_page_write_polls_then_verifies():
    page = bytes(range(64))
    wr = gates.identity_frame(gates.IdentityOp.SECURE_PAGE_WRITE, page)
    rd = gates.identity_frame(gates.IdentityOp.SECURE_PAGE_READ)
    t, fake = target([(r"w66@0x58", ""), (r"r64", [(1, ""), _hx(page)])])
    assert lt.secure_page_write_verify(t, 0, wr, rd) == page
    assert len([c for c in fake.commands if "r64" in c]) == 2


def test_i2c_scan_counts_uu():
    t, _ = target([("i2cdetect -y -r 8", _i2cdetect({0x1E, 0x25, 0x52}))])
    assert lt.i2c_scan(t, 8) == {0x1E, 0x25, 0x52}


def test_act88760_release_only_when_held():
    t, fake = target([("i2cget -y -f 8 0x25 0x10", ["0x88", "0x88", "0x08"]), ("i2cset", "")])
    assert lt.act88760_gpio4_held(t, 8)
    lt.act88760_gpio4_release(t, 8)
    assert "i2cset -y 8 0x25 0x10 0x08" in fake.commands
    t, fake = target([("i2cget -y -f 8 0x25 0x10", "0x08")])
    with pytest.raises(BenchError, match="refusing"):
        lt.act88760_gpio4_release(t, 8)
    assert not any("i2cset" in c for c in fake.commands)


def test_expected_i2c_and_check():
    preset = {"on_module": {"i2c_devices": {
        "brd_i2c": {"devices": [{"address_7bit": "0x1E"}, {"address_7bit": "0x4D", "assembled": "optional"}]},
        "e1m_i2c0": {"devices": [{"address_7bit": "0x50"}, {"address_7bit": "0x58"}]}}}}
    exp = lt.expected_i2c(preset, {"eeprom": 0, "brd": 8, "pmic": 8})
    assert exp == {8: {0x1E}, 0: {0x50, 0x58}}
    t, _ = target([("i2cdetect -y -r 0", _i2cdetect({0x40, 0x50, 0x58, 0x69})),
                   ("i2cdetect -y -r 8", _i2cdetect(set())),
                   (re.escape("i2cdetect -y -r 8 0x1e 0x1e >/dev/null 2>&1; i2cdetect -y -r 8 0x1e 0x1e"), _i2cdetect(set(), 0x1E, 0x1E))])
    assert lt.i2c_check(t, exp) == ["i2c-8: missing 0x1e"]


def test_i2c_check_wakes_a_part_that_nacks_while_asleep():
    # Bench, E1M-V2M103 2026W38-0001: the OPTIGA Trust M at 0x30 NACKs the
    # first access after idle and ACKs one made right after it, but sleeps
    # again between separate SSH commands. One full scan missed it and the
    # SoM-presence gate refused a healthy unit.
    wake = "i2cdetect -y -r 8 0x30 0x30 >/dev/null 2>&1; i2cdetect -y -r 8 0x30 0x30"
    t, fake = target([(re.escape(wake), _i2cdetect({0x30}, 0x30, 0x30)),
                      ("i2cdetect -y -r 8", _i2cdetect({0x1E, 0x25}))])
    assert lt.i2c_check(t, {8: {0x1E, 0x25, 0x30}}) == []
    assert fake.commands.count(wake) == 1
    assert not any("-q" in c for c in fake.commands)


def test_i2c_scan_span_keeps_columns():
    # i2cdetect pads out-of-range cells with blanks; a whitespace split
    # would read row 0x10's lone "1e" as 0x10.
    t, _ = target([("i2cdetect -y -r 8 0x1e 0x1e", _i2cdetect({0x1E}, 0x1E, 0x1E))])
    assert lt.i2c_scan(t, 8, (0x1E, 0x1E)) == {0x1E}


# --- clock generator (5L35023B) -------------------------------------------------------

def _clkgen_i2cget(image: bytes):
    def resp(cmd):
        m = re.search(r"i2cget -y -f \d+ 0x69 (0x[0-9a-fA-F]+)", cmd)
        return f"0x{image[int(m[1], 16)]:02x}"
    return resp


def test_clkgen_read_image_matches_fixed_up_otp():
    image = bytearray(lt.CLKGEN_OTP_IMAGE)
    image[0x1F], image[0x21], image[0x24] = 0xC7, 0xC0, 0x8F
    t, _ = target([(r"i2cget -y -f \d+ 0x69 0x\w+", _clkgen_i2cget(bytes(image)))])
    got = lt.clkgen_read_image(t, 8)
    assert got == bytes(image)
    assert lt.clkgen_diff(got) == []


def test_clkgen_diff_reports_mismatch_and_missing_fixup():
    factory = bytes(lt.CLKGEN_OTP_IMAGE)  # OTP image with the U-Boot fixup NOT applied
    bad = lt.clkgen_diff(factory)
    assert all(any(f"reg {r}:" in b for b in bad) for r in ("0x1f", "0x21", "0x24"))


def test_clkgen_diff_rejects_wrong_length():
    with pytest.raises(ValueError, match="37 bytes"):
        lt.clkgen_diff(b"\x00" * 10)


# --- DX-M1 NPU (V2M-only) --------------------------------------------------------------
# The shipping V2N image has no libgpiod/gpioset (CONFIG_GPIO_SYSFS=y only),
# so lines are driven via /sys/class/gpio. P75/PA6 = "10410000.pinctrl" chip,
# base 416, within-chip lines 61/86 -> global 477/502 (silicon-verified).

# a chip's own device dir + a named line whose device resolves under it --
# the "belongs to this chip" shape most tests below reuse (both P75 and PA6
# live under the same gpiochip0 hog on the real board).
_CHIP_DEV = "/sys/devices/platform/soc/10410000.pinctrl"
_HOG_DEV = _CHIP_DEV + "/gpiochip0"


def _named_ownership_responses(named: str, named_dev: str = _HOG_DEV):
    return [
        (rf"^readlink -f /sys/class/gpio/gpiochip416/device$", _CHIP_DEV + "\n"),
        (rf"^readlink -f {re.escape(named)}/device$", named_dev + "\n"),
    ]


def test_sysfs_gpio_line_name():
    assert lt._sysfs_gpio_line_name(61) == "P75"
    assert lt._sysfs_gpio_line_name(86) == "PA6"
    assert lt._sysfs_gpio_line_name(52) == "P64"


def test_pinctrl_chip_base_reads_live_base_by_label():
    t, _ = target([
        (r"^for d in /sys/class/gpio/gpiochip\*", "/sys/class/gpio/gpiochip416 10410000.pinctrl\n"
                                                    "/sys/class/gpio/gpiochip398 gd32-bridge-gpio\n"),
        (r"^cat /sys/class/gpio/gpiochip416/base$", "416\n"),
    ])
    assert lt._pinctrl_chip_base(t, "10410000.pinctrl") == 416


def test_pinctrl_chip_base_raises_when_label_not_found():
    t, _ = target([
        (r"^for d in /sys/class/gpio/gpiochip\*", "/sys/class/gpio/gpiochip398 gd32-bridge-gpio\n"),
    ])
    with pytest.raises(BenchError, match="no /sys/class/gpio/gpiochip"):
        lt._pinctrl_chip_base(t, "10410000.pinctrl")


@pytest.mark.parametrize("line,name", [(52, "P64"), (53, "P65")])
def test_sysfs_gpio_dir_refuses_the_deepx_rail_before_any_ssh_call(line, name):
    def runner(argv, **kw):
        raise AssertionError(f"must not touch hardware for a refused line, got: {argv}")
    t = lt.LinuxTarget("unit", runner=runner)
    with pytest.raises(BenchError, match=name):
        lt._sysfs_gpio_dir(t, "10410000.pinctrl", line)


def test_sysfs_gpio_dir_uses_the_already_named_export_without_writing_export():
    # matches the real V2N board: P75/PA6 are pre-exported by the pinctrl
    # driver under their DT name; gpio<N> never appears.
    t, fake = target([
        (r"^for d in /sys/class/gpio/gpiochip\*", "/sys/class/gpio/gpiochip416 10410000.pinctrl\n"),
        (r"^cat /sys/class/gpio/gpiochip416/base$", "416\n"),
        (r"^test -e /sys/class/gpio/gpio477/value$", (1, "")),
        (r"^test -e /sys/class/gpio/P75/value$", (0, "")),
        *_named_ownership_responses("/sys/class/gpio/P75"),
    ])
    assert lt._sysfs_gpio_dir(t, "10410000.pinctrl", 61) == "/sys/class/gpio/P75"
    assert not any("export" in c for c in fake.commands)


def test_sysfs_gpio_dir_rejects_a_named_dir_owned_by_a_different_chip():
    # same name, but its device symlink resolves under some OTHER chip --
    # must not be trusted, so the resolver falls through to export.
    t, fake = target([
        (r"^for d in /sys/class/gpio/gpiochip\*", "/sys/class/gpio/gpiochip416 10410000.pinctrl\n"),
        (r"^cat /sys/class/gpio/gpiochip416/base$", "416\n"),
        (r"^test -e /sys/class/gpio/gpio477/value$", (1, "")),
        (r"^test -e /sys/class/gpio/P75/value$", (0, "")),
        (r"^readlink -f /sys/class/gpio/gpiochip416/device$", _CHIP_DEV + "\n"),
        (r"^readlink -f /sys/class/gpio/P75/device$", "/sys/devices/platform/soc/other-chip\n"),
        (r"^echo 477 > /sys/class/gpio/export$", ""),
    ])
    with pytest.raises(BenchError, match="exported but neither"):
        # numeric never appears post-export either in this scripted case,
        # so it should raise rather than silently trust the foreign P75.
        lt._sysfs_gpio_dir(t, "10410000.pinctrl", 61)
    assert "echo 477 > /sys/class/gpio/export" in fake.commands


def test_sysfs_gpio_dir_exports_when_neither_form_exists_yet():
    t, fake = target([
        (r"^for d in /sys/class/gpio/gpiochip\*", "/sys/class/gpio/gpiochip416 10410000.pinctrl\n"),
        (r"^cat /sys/class/gpio/gpiochip416/base$", "416\n"),
        (r"^test -e /sys/class/gpio/gpio426/value$", [(1, ""), (0, "")]),
        (r"^test -e /sys/class/gpio/P12/value$", (1, "")),
        (r"^echo 426 > /sys/class/gpio/export$", ""),
    ])
    assert lt._sysfs_gpio_dir(t, "10410000.pinctrl", 10) == "/sys/class/gpio/gpio426"
    assert "echo 426 > /sys/class/gpio/export" in fake.commands


def test_sysfs_gpio_dir_finds_the_named_dir_after_an_ebusy_export():
    # export fails EBUSY (already owned by the pinctrl hog) but the named
    # dir now appears -- must be trusted once ownership checks out.
    t, fake = target([
        (r"^for d in /sys/class/gpio/gpiochip\*", "/sys/class/gpio/gpiochip416 10410000.pinctrl\n"),
        (r"^cat /sys/class/gpio/gpiochip416/base$", "416\n"),
        (r"^test -e /sys/class/gpio/gpio477/value$", (1, "")),
        (r"^test -e /sys/class/gpio/P75/value$", [(1, ""), (0, "")]),
        (r"^echo 477 > /sys/class/gpio/export$", (1, "", "sh: write error: Device or resource busy")),
        *_named_ownership_responses("/sys/class/gpio/P75"),
    ])
    assert lt._sysfs_gpio_dir(t, "10410000.pinctrl", 61) == "/sys/class/gpio/P75"
    assert "echo 477 > /sys/class/gpio/export" in fake.commands


def test_sysfs_gpio_dir_raises_when_ebusy_and_the_dir_never_appears():
    t, _ = target([
        (r"^for d in /sys/class/gpio/gpiochip\*", "/sys/class/gpio/gpiochip416 10410000.pinctrl\n"),
        (r"^cat /sys/class/gpio/gpiochip416/base$", "416\n"),
        (r"^test -e /sys/class/gpio/gpio477/value$", (1, "")),
        (r"^test -e /sys/class/gpio/P75/value$", (1, "")),
        (r"^echo 477 > /sys/class/gpio/export$", (1, "", "sh: write error: Device or resource busy")),
    ])
    with pytest.raises(BenchError, match="exported but neither"):
        lt._sysfs_gpio_dir(t, "10410000.pinctrl", 61)


def test_sysfs_gpio_dir_raises_if_export_fails_for_a_real_reason():
    t, _ = target([
        (r"^for d in /sys/class/gpio/gpiochip\*", "/sys/class/gpio/gpiochip416 10410000.pinctrl\n"),
        (r"^cat /sys/class/gpio/gpiochip416/base$", "416\n"),
        (r"^test -e /sys/class/gpio/gpio426/value$", (1, "")),
        (r"^test -e /sys/class/gpio/P12/value$", (1, "")),
        (r"^echo 426 > /sys/class/gpio/export$", (1, "")),
    ])
    with pytest.raises(BenchError, match="could not export"):
        lt._sysfs_gpio_dir(t, "10410000.pinctrl", 10)


def test_dxm1_reset_pulse_is_one_ssh_round_trip_chained_with_and():
    t, fake = target([
        (r"^for d in /sys/class/gpio/gpiochip\*", "/sys/class/gpio/gpiochip416 10410000.pinctrl\n"),
        (r"^cat /sys/class/gpio/gpiochip416/base$", "416\n"),
        (r"^test -e /sys/class/gpio/gpio502/value$", (1, "")),
        (r"^test -e /sys/class/gpio/PA6/value$", (0, "")),
        *_named_ownership_responses("/sys/class/gpio/PA6"),
        (r"^echo low > /sys/class/gpio/PA6/direction && sleep 0\.5 && echo high > /sys/class/gpio/PA6/direction$", ""),
    ])
    lt.dxm1_reset_pulse(t, "10410000.pinctrl", 86)
    assert fake.commands[-1] == ("echo low > /sys/class/gpio/PA6/direction && "
                                 "sleep 0.5 && echo high > /sys/class/gpio/PA6/direction")


def test_dxm1_drive_high_exports_and_sets_direction_high():
    t, fake = target([
        (r"^for d in /sys/class/gpio/gpiochip\*", "/sys/class/gpio/gpiochip416 10410000.pinctrl\n"),
        (r"^cat /sys/class/gpio/gpiochip416/base$", "416\n"),
        (r"^test -e /sys/class/gpio/gpio477/value$", (1, "")),
        (r"^test -e /sys/class/gpio/P75/value$", (0, "")),
        *_named_ownership_responses("/sys/class/gpio/P75"),
        (r"^echo high > /sys/class/gpio/P75/direction$", ""),
    ])
    assert lt.dxm1_drive_high(t, "10410000.pinctrl", 61) == "/sys/class/gpio/P75"
    assert fake.commands[-1] == "echo high > /sys/class/gpio/P75/direction"


def test_dxm1_drive_high_refuses_the_deepx_rail_lines_before_any_command():
    t, fake = target([])
    with pytest.raises(BenchError, match="DEEPX 0.75 V rail"):
        lt.dxm1_drive_high(t, "10410000.pinctrl", 52)
    assert fake.commands == []


def test_dxm1_pcie_device_reads_the_endpoint_id():
    t, _ = target([(r"^cat /sys/bus/pci/devices/0000:01:00\.0/device$", "0x0000\n")])
    assert lt.dxm1_pcie_device(t) == "0x0000"
    t, _ = target([(r"^cat /sys/bus/pci/devices/0000:01:00\.0/device$", "0x0001\n")])
    assert lt.dxm1_pcie_device(t) == "0x0001"
    t, _ = target([(r"^cat /sys/bus/pci/devices/0000:01:00\.0/device$", (1, ""))])
    assert lt.dxm1_pcie_device(t) is None


DXRT_CLI_S = Path(__file__).parent / "fixtures" / "provision" / "dxrt-cli-s.txt"     # real `dxrt-cli -s` capture


def test_parse_dxm1_fw_version_on_the_real_dxrt_cli_capture():
    # the capture also carries "DXRT v3.2.0", "RT Driver version : v1.8.0", "PCIe Driver version : v1.6.0"
    assert lt.parse_dxm1_fw_version(DXRT_CLI_S.read_text(encoding="utf-8")) == "2.4.0"


@pytest.mark.parametrize("text, want", [
    (" * FW version          : v2.5.1-rc1\n", "2.5.1-rc1"),
    ("DXRT v3.2.0\n * RT Driver version   : v1.8.0\n * PCIe Driver version : v1.6.0\n", None),
    ("Firmware version : v2.4.0\n", None),             # not the line dxrt-cli prints
    ("no version here\nrtos 7.8.9\n", None),
])
def test_parse_dxm1_fw_version_matches_only_the_fw_version_line(text, want):
    assert lt.parse_dxm1_fw_version(text) == want


def test_dxm1_fw_version_is_none_without_dxrt_cli():
    t, _ = target([(r"^dxrt-cli -s$", (127, "", "not found"))])
    assert lt.dxm1_fw_version(t) is None


# --- census --------------------------------------------------------------------------

CID = "d6" + "01" + "00" + "454d4d433031" + "10" + "12345678" + "9a" + "01"


def sfdp_image(density_word: int, table: int = 0x30) -> bytes:
    """Smallest useful SFDP image: header, one parameter header, and the basic table at `table`."""
    raw = bytearray(b"\xff" * (table + 8))
    raw[0:8] = b"SFDP" + bytes([6, 1, 0, 0xFF])
    raw[8:16] = bytes([0x00, 6, 1, 16]) + table.to_bytes(3, "little") + b"\xff"
    raw[table + 4:table + 8] = density_word.to_bytes(4, "little")
    return bytes(raw)


def _density_word(size_bytes: int) -> int:
    return size_bytes * 8 - 1


def od_b(raw: bytes) -> str:
    """`od -v -b` output for `raw`."""
    rows = [f"{i:07o} " + " ".join(f"{b:03o}" for b in raw[i:i + 16]) for i in range(0, len(raw), 16)]
    return "\n".join([*rows, f"{len(raw):07o}"]) + "\n"


# Recorded on an E1M-V2M103 (image kernel 6.1.141-cip43): the first 256 of the 528 bytes of the
# spi-nor `sfdp` file (they hold the whole basic flash parameter table), `jedec_id` and /proc/mtd.
V2M103_JEDEC_ID = "c8681bffc868"
V2M103_PROC_MTD = ('dev:    size   erasesize  name\n'
                   'mtd0: 00060000 00001000 "bl2"\n'
                   'mtd1: 01fa0000 00001000 "fip"\n')
V2M103_SFDP = bytes.fromhex(
    "534644500a0106ff000a0117500000ffc8000103b00000ff84010102d00000ff"
    "05000106000100ff8701011c300100ff88010106b00100ff0a000104000200ff"
    "ffffffffffffffffffffffffffffffffe5200affffffff3f00ff00ff00ff00ff"
    "eeffffffffff00ffffff00ff0c200f5210d800ffd731b1fe83d61458ec621633"
    "7a757a7504bdd55c00800800085000012fcb088b0000900100060800ffff7684"
    "0000000000ff00ff00ff00ffffffffff002050169df98156d9d8ffffffffffff"
    "ffffffffffffffffffffffffffffffff430ef0ff215cdcffffffffffffffffff"
    "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
)


def _census_responses(array: bytes = b"\xff" * 128):
    pmic_regs = {0x10: 0x88, 0x00: 0x03, 0x01: 0x00, 0x06: 0x00, 0x07: 0x03, 0x08: 0x00,
                 0x09: 0x00, 0x0A: 0x46, 0x0B: 0x46, 0x0C: 0x46, 0x0D: 0x46, 0x19: 0x92,
                 0x1A: 0x01, 0x1B: 0x02}

    def i2cget(cmd):
        _, _, _, bus, addr, reg = cmd.split()[:6]
        addr, reg = int(addr, 16), int(reg, 16)
        if addr == 0x52:
            return "0x10"
        if addr in lt.TPS628640_ADDRS:
            return "0x5a"
        return f"0x{pmic_regs[reg]:02x}"

    return [
        (r"\nr 0x10430300", "0x00003C06\n"), (r"\nr 0x10430304", "0x00000001\n"),
        (r"\nr 0x10430308", "0x00000002\n"),
        (r"cpuinfo_max_freq", "1800000\n"), (r"meminfo", "MemTotal:        3200000 kB\nMemFree: 1 kB\n"),
        (r"uname -r", "6.1.107-cip28\n"),
        (r"device-tree/compatible", "alp,e1m-v2m101-x-evk renesas,r9a09g056\n"),
        (r"device-tree/model", "ALP E1M-V2M on E1M-X-EVK\n"),
        (r"device/type", "mmcblk0 SD\nmmcblk1 MMC\nmmcblk1boot0 MMC\n"),
        (r"mmcblk1/device/cid", CID + "\n"), (r"mmcblk1/size", "30535680\n"),
        (r"extcsd read", EXTCSD.format(a=2, b=8)),
        (r"/ios", "actual clock:\t200000000 Hz\ntiming spec:\t9 (mmc HS200)\n"),
        (r"mmcblk1boot0 bs=1 skip=512 count=100 ", "11" * 16 + "  -\n"),
        (r"mmcblk1boot0 bs=1 skip=393216 count=200 ", "22" * 16 + "  -\n"),
        (r"spi-nor/jedec_id", "aabbcc\n"),
        (r"spi-nor/sfdp", od_b(sfdp_image(_density_word(32 << 20)))),
        (r"pci/devices/0000:01:00\.0/device", "0x0000\n"),
        (r"^dxrt-cli -s$", DXRT_CLI_S.read_text(encoding="utf-8")),
        (r"if=/dev/mtd0 ", "33" * 16 + "  -\n"), (r"if=/dev/mtd1 bs=\d+ skip=0 ", "44" * 16 + "  -\n"),
        (r"if=/dev/mtd1 bs=\d+ skip=(416|1703936) ", "55" * 16 + "  -\n"),
        (r"w2@0x58 0x02 0x00 r16", _hx(bytes.fromhex(UNIQUE_ID))),
        (r"w2@0x58 0x04 0x00 r1", "0xfd\n"), (r"w2@0x58 0x06 0x00 r1", "0x1d\n"),
        (r"w2@0x58 0x00 0x00 r64", _hx(b"\xff" * 64)),
        (r"w2@0x50 0x00 0x00 r128", _hx(array)),
        (r"i2cget", i2cget),
        (r"i2cdetect -y -r 8", _i2cdetect({0x1E, 0x25, 0x26, 0x44, 0x48, 0x4F, 0x52, 0x69, 0x70})),
        (r"^ls /sys/class/net", "end0\nend1\nlo\n"),
        (r"end0/address", "aa:bb:cc:00:00:01\nup\n"), (r"end1/address", (1, "")),
        (r"end0/carrier", "1\n"), (r"end0/speed", "1000\n"),
        (r"ethtool end0", "Settings for end0:\n\tLink partner advertised link modes:  1000baseT/Full\n"
                          "\t                                100baseT/Full\n"),
        # the DT forces ethernet-phy-id001c.c878; the silicon's MII registers 2/3 say c916
        (r"python3 /tmp/alp_mii_id\.py", "end0 0x001cc916\nend1 0x001cc916\n"),
        (r"cat /sys/class/net/end\d/phydev/phy_id", "0x001cc878\n"),
        (r"^rm -f /tmp/alp_mii_id\.py$", ""),
        (r"^dmesg \| grep", (1, "")),
    ]


def test_decode_lsi_mode_seeded_debug_value():
    spec = lt.sys_lsi_spec("renesas:rzv2n:n44")
    assert spec["registers"]["soc_sys_lsi_mode"] == "0x10430300"
    assert lt.decode_lsi_mode(0x3C06, spec) == {"soc_boot_debug_en": "0", "soc_md_boot": "0x6", "soc_boot_device": "xspi",
                                          "soc_boot_cpu": "ca55"}
    # the same unit with MD_BOOT3 strapped high (bit 9) and MD_BOOT[1:0] = eMMC
    assert lt.decode_lsi_mode(0x3E05, spec) == {"soc_boot_debug_en": "1", "soc_md_boot": "0x5", "soc_boot_device": "emmc", "soc_boot_cpu": "ca55"}
    assert lt.decode_lsi_mode(0x3806, spec)["soc_boot_cpu"] == "cm33"      # bit 10 cleared


def test_census_collects_ledger_keys_read_only():
    t, fake = target(_census_responses())
    facts, notes = lt.census(t, {"eeprom": 0, "pmic": 8, "brd": 8},
                             sizes={"bl2_mmc": 100, "fip": 200, "bl2": 300, "cm33": 400}, rtc_addr=0x52,
                             silicon="renesas:rzv2n:n44")
    assert facts["eeprom_unique_id"] == UNIQUE_ID
    assert facts["eeprom_lock_status"] == "0xfd"
    assert facts["eeprom_device_config"] == "0x1d"
    assert facts["secure_page_state"] == "blank"
    assert facts["secure_page_sha256"] == hashlib.sha256(b"\xff" * 64).hexdigest()
    assert "manifest_sha256" not in facts                      # blank array
    assert facts["soc_sys_lsi_mode"] == "0x3c06"
    assert (facts["soc_boot_debug_en"], facts["soc_md_boot"], facts["soc_boot_device"]) == ("0", "0x6", "xspi")
    assert facts["dtb_name"] == ("ALP E1M-V2M on E1M-X-EVK "
                                 "(compatible alp,e1m-v2m101-x-evk renesas,r9a09g056)")
    assert facts["cpu_khz"] == "1800000" and facts["linux_memtotal_kb"] == "3200000"
    assert facts["emmc_cid_pnm"] == "EMMC01" and facts["emmc_cid_psn"] == "0x12345678"
    assert facts["emmc_cid_mid"] == "0xd6" and facts["emmc_cid_mdt"] == "0x9a"
    assert facts["emmc_size_bytes"] == str(30535680 * 512)
    assert facts["emmc_mode"] == "mmc HS200 200000000 Hz"
    assert (facts["emmc_ext_csd_177"], facts["emmc_ext_csd_179"]) == ("0x02", "0x08")
    assert facts["emmc_boot1_bl2_md5"] == "11" * 16 and facts["emmc_boot1_fip_md5"] == "22" * 16
    assert (facts["dxm1_pcie_device"], facts["dxm1_fw_version"]) == ("0x0000", "2.4.0")
    assert facts["xspi_jedec_id"] == "0xaabbcc" and facts["xspi_size_bytes"] == str(32 << 20)
    assert facts["xspi_manufacturer"] == "unknown (0xaa)"
    assert (facts["xspi_bl2_md5"], facts["xspi_fip_md5"], facts["xspi_cm33_md5"]) == \
        ("33" * 16, "44" * 16, "55" * 16)
    assert facts["act88760_gpio_regs"] == "0x10=0x88"
    assert facts["da9292_ids"] == "0x19=0x92 0x1a=0x01 0x1b=0x02"
    assert facts["tps_present"] == "0x44 0x48 0x4f"
    assert facts["tps_vout"].startswith("0x44=0x5a")
    assert facts["rtc_rv3028_reg_0x37"] == "0x10"
    assert facts["clkgen_5l35023b_regs"] == "ack at 0x69"
    assert facts["eth0_mac"] == "aa:bb:cc:00:00:01"      # ledger keys are eth0_*; the unit calls it end0
    assert facts["eth0_link"] == "up (end0) carrier=1 speed=1000 anlpar=1000baseT/Full"
    assert not [k for k in facts if k.startswith("end")]
    assert notes == ["end1: address/operstate unreadable"]
    assert [facts[f"eth{i}_phy_id"] for i in (0, 1)] == ["0x001cc878"] * 2
    assert [facts[f"eth{i}_phy_id_raw"] for i in (0, 1)] == ["0x001cc916"] * 2
    assert facts["eth_phy_id_mismatch"] == "yes" and facts["eth_dma_reset_failed"] == "none"
    # read-only: no writes of any kind reached the unit
    assert not [c for c in fake.commands if re.search(r"i2cset|flash_erase|mtd_debug write|\bdd\b[^|]*\bof=|mmc boot", c)]
    assert not [c for c in fake.commands if re.search(r"w(?!2@)\d+@0x5[08]", c)]


def test_census_manifest_crc():
    body = bytes(range(0x7C))
    arr = body + zlib.crc32(body).to_bytes(4, "little")
    t, _ = target(_census_responses(arr))
    facts, notes = lt.census(t, {"eeprom": 0, "pmic": 8, "brd": 8})
    assert facts["manifest_sha256"] == hashlib.sha256(arr).hexdigest()
    assert facts["manifest_crc32"] == f"0x{zlib.crc32(body):08x}"
    assert not [n for n in notes if "crc" in n]
    assert "xspi_bl2_md5" not in facts            # no sizes -> no md5 keys


@pytest.mark.parametrize("size", [32 << 20, 64 << 20, 128 << 20])
@pytest.mark.parametrize("table", [0x30, 0x80, 0x100])
def test_sfdp_density_is_the_size_of_the_part(size, table):
    assert lt.sfdp_density_bytes(sfdp_image(_density_word(size), table)) == size


def test_sfdp_density_exponent_form():
    assert lt.sfdp_density_bytes(sfdp_image(0x80000000 | 32)) == 512 << 20      # 2**32 bits
    assert lt.sfdp_density_bytes(sfdp_image(0x80000000 | 64)) is None
    assert lt.sfdp_density_bytes(sfdp_image(0xFFFFFFFF)) is None                # erased word: no huge shift


@pytest.mark.parametrize("raw", [
    b"", b"SFDP", b"\xff" * 128, b"\x00" * 128,
    sfdp_image(_density_word(32 << 20))[:-1],                   # cut inside the density word
    b"XXXX" + sfdp_image(_density_word(32 << 20))[4:],
    sfdp_image(0), sfdp_image(_density_word(32 << 20) - 1),     # not a whole number of bytes
])
def test_sfdp_density_refuses_bad_data(raw):
    assert lt.sfdp_density_bytes(raw) is None


@pytest.mark.parametrize("jedec, name", [
    ("0xc22539", "Macronix"), ("0xc86819", "GigaDevice"), ("0xef6019", "Winbond"), ("0x9d7019", "ISSI"),
    ("0x2c5b1a", "Micron"), ("0x20bb19", "Micron (ST) or XMC"), ("0x123456", "unknown (0x12)"),
])
def test_jedec_manufacturer(jedec, name):
    assert lt.jedec_manufacturer(jedec) == name


def _xspi_census(*first):
    t, fake = target([*first, *_census_responses()])
    facts, notes = lt.census(t, {"eeprom": 0, "pmic": 8, "brd": 8})
    return facts, [n for n in notes if n.startswith("xspi_")], fake


def test_census_reads_the_size_and_vendor_of_the_recorded_part():
    facts, notes, fake = _xspi_census((r"spi-nor/jedec_id", V2M103_JEDEC_ID + "\n"),
                                      (r"spi-nor/sfdp", od_b(V2M103_SFDP).replace("\n", "\r\n")))
    assert facts["xspi_jedec_id"] == "0x" + V2M103_JEDEC_ID
    assert (facts["xspi_size_bytes"], facts["xspi_manufacturer"]) == (str(128 << 20), "GigaDevice")
    # the partitions of this unit cover only a quarter of the part
    mtd = re.findall(r"^mtd\d: ([0-9a-f]{8}) ", V2M103_PROC_MTD, re.M)
    assert sum(int(s, 16) for s in mtd) == 32 << 20
    assert notes == [] and not [c for c in fake.commands if "/sys/class/mtd/mtd*" in c]


@pytest.mark.parametrize("sfdp", [
    "", od_b(b"\xff" * 128), "od: invalid option -- 'A'\n", od_b(V2M103_SFDP[:64]),
])
def test_census_without_a_valid_sfdp_records_unread(sfdp):
    facts, notes, _ = _xspi_census((r"spi-nor/jedec_id", "c22539\n"), (r"spi-nor/sfdp", sfdp))
    assert facts["xspi_size_bytes"] == "unread (no valid SFDP table in sysfs)"
    assert facts["xspi_manufacturer"] == "Macronix"
    assert notes == ["xspi_size_bytes: no valid SFDP table in sysfs"]


def test_census_records_unread_when_the_sfdp_read_fails():
    # a complete dump with a non-zero exit status is not trusted either
    facts, notes, _ = _xspi_census((r"spi-nor/sfdp", (255, od_b(V2M103_SFDP))))
    assert facts["xspi_size_bytes"] == "unread (SFDP read failed, rc=255)"
    assert notes == ["xspi_size_bytes: SFDP read failed, rc=255"]


@pytest.mark.parametrize("row", [
    "",                                                         # lost
    "0000040 377 3x7 377",                                      # garbled byte
    "0000040" + " 377" * 15,                                    # one byte short
])
def test_od_dump_with_a_bad_middle_row_gives_no_bytes(row):
    lines = od_b(V2M103_SFDP).splitlines()
    assert lt.od_octal_bytes("\n".join(lines)) == V2M103_SFDP
    lines[2] = row                                              # offset 0o40
    assert lt.od_octal_bytes("\n".join(lines)) == b""


@pytest.mark.skipif(sys.platform == "win32", reason="a PATH-shadowed `od` needs a POSIX PATH")
@pytest.mark.skipif(not (shutil.which("sh") and shutil.which("od")), reason="needs sh and od")
@pytest.mark.parametrize("impl", ["od", "busybox od"])
def test_sfdp_read_command_with_the_options_of_the_board_od(tmp_path, impl):
    """A real shell with only ls, head and an od that takes the flags the board's busybox od
    lists (`od [-aBbcDdeFfHhIiLlOovXx] [FILE]`); no python3."""
    real = shutil.which(impl.split()[0])
    if not real:
        pytest.skip(f"no {impl.split()[0]}")
    bin_dir, sysfs = tmp_path / "bin", tmp_path / "sys"
    bin_dir.mkdir()
    sysfs.mkdir()
    for tool in ("ls", "head"):
        (bin_dir / tool).symlink_to(shutil.which(tool))
    (bin_dir / "od").write_text(
        "#!/bin/sh\n"
        'for a; do case $a in -*[!aBbcDdeFfHhIiLlOovXx-]*) echo "od: invalid option" >&2; exit 1;; esac; done\n'
        f'exec {real} {impl.partition(" ")[2]} "$@"\n', encoding="utf-8")
    (bin_dir / "od").chmod(0o755)

    def run(cmd):
        cmd = cmd.replace("/sys/bus/spi/devices", sysfs.as_posix())
        return subprocess.run([shutil.which("sh"), "-c", cmd], capture_output=True, text=True,
                              encoding="utf-8", env={"PATH": str(bin_dir)})

    p = run(lt.SFDP_READ_CMD)
    assert (p.returncode, p.stdout, p.stderr) == (0, "", "")        # no such file
    (sysfs / "spi3.0" / "spi-nor").mkdir(parents=True)
    (sysfs / "spi3.0" / "spi-nor" / "sfdp").write_bytes(V2M103_SFDP)
    p = run(lt.SFDP_READ_CMD)
    assert p.returncode == 0 and lt.od_octal_bytes(p.stdout) == V2M103_SFDP
    assert lt.sfdp_density_bytes(lt.od_octal_bytes(p.stdout)) == 128 << 20
    # the command this replaces
    old = run("od -An -v -tx1 -N 128 /sys/bus/spi/devices/spi3.0/spi-nor/sfdp")
    assert old.returncode == 1 and old.stdout == ""


def test_parse_emmc_cid_rejects_garbage():
    with pytest.raises(ValueError):
        lt.parse_emmc_cid("xyz")


def test_emmc_boot_write_refuses_an_image_past_the_partition_end(tmp_path):
    img = tmp_path / "fip.bin"
    img.write_bytes(b"\x03" * 1000)
    t, fake = target([("boot0/size", "768\n")])     # 768 sectors: ends exactly at 0x300
    with pytest.raises(BenchError, match="does not fit"):
        lt.emmc_boot_write_verify(t, "/dev/mmcblk1", img, 0x300)
    assert not any(c.startswith("dd ") and " of=" in c for c in fake.commands)



def test_gd32_bridge_version_frames_and_checks_crc():
    # bench bytes, E1M-V2M103 2026W38-0001 fw 0.2.16 (protocol 0.13.0)
    t, fake = target([("i2ctransfer -f", "0x00 0x00 0x0d 0x00 0x9c 0xf2\n")])
    assert lt.gd32_bridge_version(t, 8) == (0, 13, 0)
    assert fake.commands[-1] == "i2ctransfer -f -y 8 w4@0x70 0x00 0x01 0xd1 0xf1 r6"
    t, _ = target([("i2ctransfer -f", "0x00 0x00 0x0d 0x00 0x9c 0xf3\n")])
    with pytest.raises(BenchError, match="CRC mismatch"):
        lt.gd32_bridge_version(t, 8)


def test_emmc_boot1_write_refuses_an_image_that_reaches_the_uboot_env(tmp_path):
    img = tmp_path / "fip.bin"
    img.write_bytes(bytes([3]) * 1024)
    t, fake = target([("boot0/size", "16384\n")])  # 8 MiB: the partition is not the limit here
    with pytest.raises(BenchError, match="U-Boot environment"):
        lt.emmc_boot_write_verify(t, "/dev/mmcblk1", img, gates.BOOT_ENV_OFFSET // 512 - 1)
    assert not any(c.startswith("dd ") and " of=" in c for c in fake.commands)


def test_emmc_boot1_write_accepts_an_image_ending_exactly_at_the_uboot_env(tmp_path):
    img = tmp_path / "fip.bin"
    img.write_bytes(bytes([3]) * 1024)
    good = md5(img.read_bytes())
    t, fake = target([("boot0/size", "16384\n"), ("md5sum", f"{good}  -\n"),
                      ("force_ro|rm -f|^dd |drop_caches", "")])
    sector = gates.BOOT_ENV_OFFSET // 512 - 2           # 2 sectors * 512 B = the image, ends AT the env
    assert lt.emmc_boot_write_verify(t, "/dev/mmcblk1", img, sector) == good
    assert any(c.startswith("dd if=") and " of=" in c for c in fake.commands)


# --- i2c_get retry / census unread keys / PHY id / gbeth DMA (#2624) ---------------------

CENSUS_BUS = {"eeprom": 0, "pmic": 8, "brd": 8}


def test_i2c_get_retries_a_transient_read_failure():
    t, fake = target([("i2cget -y -f 8 0x25 0x10", [(2, "", "Error: Read failed"), (2, "", "Error: Read failed"),
                                                    "0x08"])])
    assert lt.i2c_get(t, 8, 0x25, 0x10) == 0x08
    assert len(fake.commands) == 3


def test_i2c_get_gives_up_after_three_attempts_and_says_so():
    t, fake = target([("i2cget", (2, "", "Error: Read failed"))])
    with pytest.raises(BenchError, match=r"Read failed.*after 3 attempts"):
        lt.i2c_get(t, 8, 0x25, 0x10)
    assert len(fake.commands) == 3


def test_census_records_a_persistently_failing_read_as_unread_and_keeps_the_other_keys():
    t, _ = target([(r"i2cget -y -f 8 0x25 0x10", (2, "", "Error: Read failed")),
                   (r"i2cget -y -f 8 0x52 0x37", (2, "", "Error: Read failed"))] + _census_responses())
    facts, notes = lt.census(t, CENSUS_BUS, rtc_addr=0x52)
    assert facts["act88760_gpio_regs"].startswith("unread (") and "Read failed" in facts["act88760_gpio_regs"]
    assert facts["rtc_rv3028_reg_0x37"].startswith("unread (")
    assert facts["da9292_ids"] == "0x19=0x92 0x1a=0x01 0x1b=0x02"       # the rest of the group is still read
    assert facts["tps_vout"].startswith("0x44=0x5a")
    assert any(n.startswith("act88760_gpio_regs:") for n in notes)
    assert any(n.startswith("rtc_rv3028_reg_0x37:") for n in notes)


def test_census_phy_id_matching_the_devicetree_is_no_mismatch():
    t, _ = target([(r"python3 /tmp/alp_mii_id\.py", "end0 0x001cc878\nend1 0x001cc878\n")] + _census_responses())
    facts, _ = lt.census(t, CENSUS_BUS)
    assert facts["eth0_phy_id_raw"] == "0x001cc878" and facts["eth_phy_id_mismatch"] == "no"


def test_census_phy_id_unreadable_is_not_a_silent_no():
    t, _ = target([(r"python3 /tmp/alp_mii_id\.py", (1, "", "ioctl: Operation not supported"))] + _census_responses())
    facts, notes = lt.census(t, CENSUS_BUS)
    assert facts["eth0_phy_id_raw"].startswith("unread (") and facts["eth_phy_id_mismatch"] == "unread"
    assert any("phy id not fully readable" in n for n in notes)


def test_census_phy_id_helper_is_pushed_then_removed():
    t, fake = target(_census_responses())
    lt.census(t, CENSUS_BUS)
    run = next(c for c in fake.commands if "alp_mii_id.py" in c)
    assert run == "python3 /tmp/alp_mii_id.py end0 end1" and fake.commands[-1] != run
    assert "rm -f /tmp/alp_mii_id.py" in fake.commands
    assert any(a[0] == "scp" and a[-1].endswith(":/tmp/alp_mii_id.py") for a in fake.argvs)


@pytest.mark.parametrize("dmesg, want", [
    ("renesas-gbeth 15c30000.ethernet end0: Failed to reset the dma\n", "end0"),
    ("renesas-gbeth 15c40000.ethernet end1: Failed to reset the dma\n", "end1"),
    ("end1: Failed to reset the dma\nend0: Failed to reset the dma\n", "end0,end1"),
    ("stmmac: Failed to reset the dma\n", "unknown"),
])
def test_census_records_the_gbeth_dma_reset_failure_ports(dmesg, want):
    t, _ = target([(r"^dmesg \| grep", dmesg)] + _census_responses())
    facts, _ = lt.census(t, CENSUS_BUS)
    assert facts["eth_dma_reset_failed"] == want


def test_census_phy_id_reads_a_port_that_answers_errno_as_unread_with_the_errno():
    """A port that is down may answer EINVAL: that port is the interesting one."""
    t, _ = target([(r"python3 /tmp/alp_mii_id\.py", (0, "end0 0x001cc916\n", "end1 errno 22\n"))]
                  + _census_responses())
    facts, _ = lt.census(t, CENSUS_BUS)
    assert facts["eth0_phy_id_raw"] == "0x001cc916"
    assert facts["eth1_phy_id_raw"] == "unread (end1 errno 22)"
    assert facts["eth_phy_id_mismatch"] == "yes"            # end0 differs; end1 is unread but not hidden


def test_the_mii_helper_reports_the_errno_on_stderr():
    compile(lt.MII_ID_PY, "mii", "exec")
    assert "e.errno" in lt.MII_ID_PY and "sys.stderr.write" in lt.MII_ID_PY and "pass" not in lt.MII_ID_PY


def test_census_removes_the_phy_helper_even_when_it_fails():
    t, fake = target([(r"python3 /tmp/alp_mii_id\.py", (1, "", "Traceback"))] + _census_responses())
    lt.census(t, CENSUS_BUS)
    assert fake.commands.index("rm -f /tmp/alp_mii_id.py") > \
        next(i for i, c in enumerate(fake.commands) if c.startswith("python3 /tmp/alp_mii_id.py"))


def test_unread_values_never_contain_a_newline_so_the_ledger_write_cannot_fail():
    assert lt.unread("rc=2: i2cget -y -f 8 0x25 0x10:\n  Error: Read failed\r\n\tagain ") == \
        "unread (rc=2: i2cget -y -f 8 0x25 0x10: Error: Read failed again)"
    t, _ = target([(r"i2cget -y -f 8 0x25 0x10", (2, "", "Error:\nRead\nfailed")),
                   (r"python3 /tmp/alp_mii_id\.py", (1, "", "Traceback:\n  File x\nOSError"))] + _census_responses())
    facts, _ = lt.census(t, CENSUS_BUS)
    bad = {k: v for k, v in facts.items() if v.startswith("unread")}
    assert "act88760_gpio_regs" in bad and "eth0_phy_id_raw" in bad
    assert not [k for k, v in facts.items() if "\n" in v or "\r" in v]


def test_mtd_write_at_offset_erases_writes_and_reads_back_there(tmp_path):
    img = tmp_path / "cm33.bin"
    img.write_bytes(b"\x5a" * 0x5000)
    good = md5(img.read_bytes())
    t, fake = target([("erasesize", "65536\n"), ("mtd1/size", "4194304\n"),
                      ("md5sum", f"{good}  -\n"), ("flash_erase|mtd_debug|rm -f", "")])
    assert lt.mtd_write_verify(t, 1, img, offset=lt.CM33_REGION_OFFSET) == good
    assert "flash_erase /dev/mtd1 1703936 1" in fake.commands
    assert "mtd_debug write /dev/mtd1 1703936 20480 /tmp/cm33.bin" in fake.commands


def test_mtd_write_refuses_an_unaligned_offset_and_one_past_the_end(tmp_path):
    img = tmp_path / "cm33.bin"
    img.write_bytes(b"\0" * 16)
    t, fake = target([("erasesize", "65536\n"), ("mtd1/size", "1703936\n")])
    with pytest.raises(ValueError, match="not aligned"):
        lt.mtd_write_verify(t, 1, img, offset=lt.CM33_REGION_OFFSET + 4096)
    with pytest.raises(ValueError, match="does not fit"):
        lt.mtd_write_verify(t, 1, img, offset=lt.CM33_REGION_OFFSET)
    assert not any("flash_erase" in c for c in fake.commands)


def test_runner_decodes_utf8_with_replacement(tmp_path):
    seen = {}

    def runner(argv, **kw):
        seen.update(kw)
        return subprocess.CompletedProcess(argv, 0, "", "")
    t = lt.LinuxTarget("unit", runner=runner)
    t.run("true")
    assert seen["encoding"] == "utf-8" and seen["errors"] == "replace"
    seen.clear()
    f = tmp_path / "in.bin"
    f.write_bytes(b"x")
    t.run("true", stdin_path=f)
    assert seen["encoding"] == "utf-8" and seen["errors"] == "replace"


def _mux_target(root_dev: str):
    return target([
        ("mountpoint -d /", "179:2\n"),
        ("readlink -f /sys/dev/block", f"/sys/x/block/{root_dev}/{root_dev}p2\n"),
        ("for d in /sys/class/gpio/gpiochip", "/sys/class/gpio/gpiochip394 gd32-bridge-gpio\n"),
        ("cat /sys/class/gpio/gpiochip394/base", "394\n"),
        ("test -e /sys/class/gpio/gpio406/value", (0, "")),
        ("echo (high|low) > ", (0, "")),
    ])


def test_sdio_mux_set_drives_only_never_reads():
    t, fake = _mux_target("mmcblk0")
    lt.sdio_mux_set(t, False)
    assert "echo high > /sys/class/gpio/gpio406/direction" in fake.commands
    lt.sdio_mux_set(t, True)
    assert "echo low > /sys/class/gpio/gpio406/direction" in fake.commands
    assert not any(re.search(r"cat \S*/value", c) for c in fake.commands)


def test_sdio_mux_refuses_to_pull_an_sd_root():
    t, fake = _mux_target("mmcblk1")
    with pytest.raises(BenchError, match="root is on it"):
        lt.sdio_mux_set(t, False)
    assert not any("direction" in c for c in fake.commands)


def _bc_reply(flags: int, status: int = 0, bad_crc: bool = False) -> str:
    body = bytes((status,)) + flags.to_bytes(4, "little")
    crc = lt._crc16_ccitt_false(body) ^ (1 if bad_crc else 0)
    return _hx(body + bytes((crc & 0xFF, crc >> 8)))


def test_gd32_boot_config_frames_are_the_documented_i2c_envelope():
    get = lt.gd32_boot_config_cmd(8)
    assert get.startswith("i2ctransfer -f -y 8 w9@0x70 0x00 0x42 0x00 0x00 0x00 0x00 0x00 ")
    assert get.endswith(" r7")
    crc = lt._crc16_ccitt_false(bytes((0x42, 0, 0, 0, 0, 0)))
    assert get.endswith(f"0x{crc & 0xFF:02x} 0x{crc >> 8:02x} r7")
    assert "0x42 0x01 0x01 0x00 0x00 0x00" in lt.gd32_boot_config_cmd(8, lt.GD32_BOOT_CONFIG_SDMUX_EN_HIGH)


def test_gd32_boot_config_reply_parsing():
    assert lt.gd32_parse_boot_config(_bc_reply(1)) == 1
    with pytest.raises(BenchError, match="CRC mismatch"):
        lt.gd32_parse_boot_config(_bc_reply(1, bad_crc=True))
    crc = lt._crc16_ccitt_false(bytes((6,)))    # the released v0.3.0 error frame: [status][crc over status] + padding
    nosupport = _hx(bytes((6, crc & 0xFF, crc >> 8, 0, 0, 0, 0)))
    with pytest.raises(BenchError, match="status 0x06"):
        lt.gd32_parse_boot_config(nosupport)
    with pytest.raises(BenchError, match=r"NOSUPPORT.*single-bank.*slot B.*slot A"):
        lt.gd32_parse_boot_config(nosupport)


def test_gd32_sd_out_flag_set_keeps_other_bits_and_waits_for_the_commit(monkeypatch):
    monkeypatch.setattr(lt.time, "sleep", lambda s: None)
    calls = []
    reads = iter([0x4, BenchError("link blackout"), 0x4, 0x5])    # GET, then polls: blackout, old, new

    def fake(t, bus, flags=None, addr=0x70):
        calls.append(flags)
        if flags is not None:
            return 0x4
        r = next(reads)
        if isinstance(r, Exception):
            raise r
        return r

    monkeypatch.setattr(lt, "gd32_boot_config", fake)
    assert lt.gd32_sd_out_flag_set(None, 8) == 0x5
    assert calls == [None, 0x5, None, None, None]
    calls.clear()
    monkeypatch.setattr(lt, "gd32_boot_config", lambda t, b, f=None, a=0x70: calls.append(f) or 0x1)
    assert lt.gd32_sd_out_flag_set(None, 8) == 0x1 and calls == [None]     # already set: no SET


def test_gd32_sd_out_flag_set_times_out_when_the_commit_never_lands(monkeypatch):
    monkeypatch.setattr(lt.time, "sleep", lambda s: None)
    monkeypatch.setattr(lt, "gd32_boot_config", lambda t, b, f=None, a=0x70: 0)
    with pytest.raises(BenchError, match="never read back"):
        lt.gd32_sd_out_flag_set(None, 8)
