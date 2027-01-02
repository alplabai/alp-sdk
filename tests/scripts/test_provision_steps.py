"""provision.steps: the V2N step machine against fakes (no hardware).

Board states replayed here:
  * blank board   -- nothing answers yet; the plan walks every step as WOULD.
  * board #1      -- Linux up, xSPI holds the release BL2 but an older FIP
                     without the DEEPX rail string, EEPROM blank: the plan
                     must refuse eeprom_manifest on the written xSPI bytes.
"""

from __future__ import annotations

import binascii
import gzip
import hashlib
import json
import re
from pathlib import Path

import pytest
import yaml
from provision import gates, ledger_out, steps
from provision import linux_target as lt
from provision.bench import Bench

from .provision_fakes import FakeConsole, FakeLinux, FakeOperator, FakePower, FakeProbe
from .test_provision_gates import _ext4, _wic

REPO = Path(__file__).resolve().parents[2]
SKU = "E1M-V2M103"
SERIAL = "2026W38-0001"
DTB = "e1m-test-evk.dtb"
# synthetic tier markers (the real table is private)
MARKERS = {
    "markers": [{"label": "T8", "hex": "a1a2a3a4a5a6a7a8", "dram_mbit": 32768},
                {"label": "T16", "hex": "b1b2b3b4b5b6b7b8", "dram_mbit": None}],
    "sku_tier": {SKU: {"label": "T8", "dram_mbit": 32768},
                 "E1M-V2N101": {"label": "T16", "dram_mbit": 32768}},
}
CATALOGUE = {
    "schema": 1, "family": "v2n",
    "keys": {
        "eeprom_unique_id": {"group": "identity", "source": "0x58", "mode": "auto", "ship_required": True},
        # act88760_gpio4_defect: legacy, no longer written by the tool; kept here only
        # so an existing unit.yaml carrying it still round-trips as informational.
        "act88760_gpio4_defect": {"group": "power", "source": "0x25", "mode": "auto", "ship_required": False},
        "act88760_gpio4_otp": {"group": "power", "source": "0x25", "mode": "auto", "ship_required": False},
        "act88760_gpio4_workaround": {"group": "power", "source": "", "mode": "auto", "ship_required": False},
        "act88760_gpio4_after_boot": {"group": "power", "source": "0x25", "mode": "auto", "ship_required": False},
        "gd32_dp_id": {"group": "gd32", "source": "", "mode": "auto", "ship_required": False},
        "disposition": {"group": "disposition", "source": "operator", "mode": "manual", "ship_required": True},
        "notes": {"group": "disposition", "source": "operator", "mode": "manual", "ship_required": False},
    },
}
BL2 = b"\x00" * 64 + bytes.fromhex(MARKERS["markers"][0]["hex"]) + b"\x11" * 64
FIP = b"\x00" * 64 + f"ext4load mmc 0:2 0x48000000 boot/{DTB}\0".encode() + gates.RAIL_PG.encode() + b"\x22" * 64
OLD_FIP = b"\x00" * 64 + f"boot/{DTB}\0".encode() + b"\x33" * 96


def _hx(data: bytes) -> str:
    return " ".join(f"0x{b:02x}" for b in data)


def _bundle(tmp_path, bl2=BL2, fip=FIP, sku=SKU, family="v2n-m1"):
    d = tmp_path / "bundle"
    (d / "artifacts").mkdir(parents=True)
    files = {"bl2": ("bl2_bp_spi.bin", bl2, "xspi:mtd0"), "bl2_mmc": ("bl2_bp_mmc.bin", bl2, "emmc:boot1"),
             "fip": ("fip.bin", fip, "xspi:mtd1"),
             "system_image": ("img.wic.gz", gzip.compress(_wic(_ext4(["Image", DTB])), mtime=0), "emmc")}
    comps = []
    for role, (name, data, target) in files.items():
        (d / "artifacts" / name).write_bytes(data)
        comps.append({"role": role, "file": f"artifacts/{name}", "sha256": hashlib.sha256(data).hexdigest(),
                      "size_bytes": len(data), "flash_target": target})
    bundle = {"schema_version": 1, "sku": sku, "family": family, "hw_rev": "r1",
              "release_version": "som-9.9.9", "created": "2026-09-24", "status": "complete",
              "memory_tier": {"dram_mbit": 32768, "label": "T8"}, "components": comps,
              "provenance": {"toolchain": "gcc", "u_boot_srcrev": "0", "tf_a_srcrev": "0",
                             "uboot_defconfig": "rzv2n-dev_defconfig", "patches": [], "equivalence": "n/a"}}
    (d / "bundle.json").write_text(json.dumps(bundle), encoding="utf-8")
    return d, bundle


def _ledger(tmp_path):
    root = tmp_path / "ledger"
    (root / "schema").mkdir(parents=True)
    (root / "schema" / "v2n.keys.yaml").write_text(yaml.safe_dump(CATALOGUE), encoding="utf-8")
    return root


def _bench(console=None, probe=None, operator=None):
    return Bench(console=console or FakeConsole([]), power=FakePower(), probe=probe or FakeProbe(),
                 operator=operator or FakeOperator(), linux_user="root", linux_host=None,
                 i2c_bus={"eeprom": 0, "pmic": 8, "brd": 8},
                 scif={"flash_writer": Path("writer.mot"), "baud": 115200,
                       "program_start": {"bl2_mmc": 0x1000, "fip": 0x2000}}, raw={})


def _failed(res):
    return next(r for r in res if r.status == "failed")


def _gd32_fw(tmp_path):
    d = tmp_path / "gd32"
    d.mkdir()
    for i, (name, _a, _k) in enumerate(steps.GD32_IMAGES):
        (d / name).write_bytes(bytes([i + 1]) * 32)
    # a release image embeds its build-id (cmake/gen_build_id.cmake); Board answers the same one
    (d / "slot-a.bin").write_bytes(b"\x03" * 16 + b"0.3.1+d53e3d90a19973" + b"\x00" * 8)
    return d


def _ctx(tmp_path, bundle=None, **kw):
    bdir, b = bundle or _bundle(tmp_path)
    preset = yaml.safe_load((REPO / "metadata" / "e1m_modules" / f"{kw.pop('preset_sku', SKU)}.yaml")
                            .read_text(encoding="utf-8"))
    kw.setdefault("tier_markers", MARKERS)
    kw.setdefault("expected_registers", {"devices": {}})
    return steps.Ctx(sku=kw.pop("sku", SKU), serial=SERIAL, bundle_dir=bdir, bundle=b, preset=preset,
                     ledger_root=kw.pop("ledger_root", _ledger(tmp_path)), **kw)


# Pinned reply bytes (i2ctransfer read of the bridge, CRC-16/CCITT-FALSE little-endian over
# status+payload). OTA_GET_STATE: bench bytes from 2026W38-0009 (status 0, state 0, active 0,
# pending 0xff, boot_count 1, err 0). GET_BUILD_ID: status 0 + "0.3.1+d53e3d90a19973", CRC
# 0x43ba hand-derived with binascii.crc_hqx (poly 0x1021, init 0xFFFF), independent of
# lt._crc16_ccitt_false; test_pinned_bridge_vectors_agree_with_an_independent_crc re-derives both.
OTA_STATE_REPLY = bytes.fromhex("000000ff0100005d8d")
BUILD_ID_REPLY = bytes.fromhex("00302e332e312b6435336533643930613139393733ba43")


def _hex(b: bytes) -> str:
    return " ".join(f"0x{x:02x}" for x in b) + "\n"


def _bridge_reply(payload: bytes) -> str:
    """Reply for a Board whose active slot / build-id a test changed: the pinned vector when it
    is the one pinned, else the same frame with the CRC from the independent implementation."""
    body = b"\x00" + payload
    crc = binascii.crc_hqx(body, 0xFFFF)
    return _hex(body + bytes((crc & 0xFF, crc >> 8)))


class Board(FakeLinux):
    """A stateful Linux target: block devices are byte strings (md5 via files),
    I2C registers live in `regs`, EEPROM array and identity header are modelled,
    and every write command mutates the model so re-probes see the result."""

    gd32_active = 0                              # OTA_GET_STATE `active`: 0 = slot A
    gd32_build_id = "0.3.1+d53e3d90a19973"       # GET_BUILD_ID (the bench's good build)

    def __init__(self, xspi_bl2=b"", xspi_fip=b"", boot0=b"", emmc=b"", act_0x10=0x08,
                 lock=0xFD, rail_on_xspi=None, root="mmcblk1p2"):
        super().__init__()
        self.files = {"/dev/mtd0": xspi_bl2 + b"\xff" * 64, "/dev/mtd1": xspi_fip + b"\xff" * 64,
                      "/dev/mmcblk0boot0": boot0 or b"\x00" * (0x300 * 512 + 1024),
                      # boot partition 2 is never booted: a probe or write aimed here must fail a test
                      "/dev/mmcblk0boot1": b"\x00" * (0x300 * 512 + 1024),
                      "/dev/mmcblk0": emmc or b"\x00" * 1024}
        self.regs = {(8, 0x25, 0x10): act_0x10}
        self.array = bytearray(b"\xff" * 128)
        self.page = bytearray(b"\xff" * 64)
        self.lock = lock
        self.ext = {177: 0x00, 179: 0x00}
        self.root = root
        self.rail = rail_on_xspi

    def run(self, cmd, timeout=60.0, check=True, stdin_path=None, long_running=False):
        self.commands.append(cmd)
        rc, out = self._answer(cmd)
        res = lt.CmdResult(rc, out, "" if rc == 0 else "fake: unscripted")
        if check and rc != 0:
            raise lt.BenchError(f"{cmd!r} failed ({rc})")
        return res

    def _answer(self, cmd):
        if cmd == "true":
            return 0, ""
        if cmd.startswith("for d in /sys/block/mmcblk*"):
            return 0, "mmcblk0 MMC\nmmcblk1 SD\n"
        if cmd == "mountpoint -d /":
            return 0, "179:98\n"
        if cmd.startswith("readlink -f /sys/dev/block/"):
            return 0, f"/sys/devices/platform/soc/mmc/block/mmcblk1/{self.root}\n"
        if re.match(r"cat /sys/class/mtd/mtd\d/erasesize", cmd):
            return 0, "65536\n"
        if re.match(r"cat /sys/class/mtd/mtd\d/size", cmd):
            return 0, f"{0x800000}\n"
        if m := re.match(r"dd if=/dev/mtd1 bs=4096 count=(\d+) 2>/dev/null \| grep", cmd):
            has = gates.RAIL_PG.encode() in self.files["/dev/mtd1"][: int(m[1]) * 4096]
            return (0 if (has if self.rail is None else self.rail) else 1), ""
        if cmd.startswith("mmc extcsd read"):
            return 0, f"[BOOT_BUS_CONDITIONS: 0x{self.ext[177]:02x}]\n[PARTITION_CONFIG: 0x{self.ext[179]:02x}]\n"
        if m := re.match(r"i2cget -y -f (\d+) (0x\w+) (0x\w+)", cmd):
            key = (int(m[1]), int(m[2], 16), int(m[3], 16))
            return (0, f"0x{self.regs[key]:02x}\n") if key in self.regs else (1, "")
        if m := re.match(r"i2cset -y (\d+) (0x\w+) (0x\w+) (0x\w+)", cmd):
            self.regs[(int(m[1]), int(m[2], 16), int(m[3], 16))] = int(m[4], 16)
            return 0, ""
        if cmd.startswith("i2cdetect -y -r"):
            return 0, "70: 70 -- -- -- -- -- -- --\n"
        if cmd.startswith("i2ctransfer -f -y 8 w4@0x70 0x00 0x01 "):
            return 0, "0x00 0x00 0x0d 0x00 0x9c 0xf2\n"   # GET_VERSION: OK, protocol 0.13.0 (bench bytes)
        if cmd.startswith("i2ctransfer -f -y 8 w4@0x70 0x00 0x02 "):
            if self.gd32_build_id == "0.3.1+d53e3d90a19973":
                return 0, _hex(BUILD_ID_REPLY)                                # GET_BUILD_ID
            return 0, _bridge_reply(self.gd32_build_id.encode())
        if cmd.startswith("i2ctransfer -f -y 8 w4@0x70 0x00 0xf5 "):
            if self.gd32_active == 0:
                return 0, _hex(OTA_STATE_REPLY)                               # OTA_GET_STATE
            return 0, _bridge_reply(bytes((0, self.gd32_active, 0xFF, 7, 0, 0)))
        if cmd.startswith("sleep"):
            return 0, ""
        if m := re.match(r"i2ctransfer -y 0 (.*)$", cmd):
            return self._i2c(m[1])
        return 1, ""   # census and anything else unscripted: a failed read, never a write

    def _i2c(self, msgs):
        if msgs == "w2@0x58 0x04 0x00 r1":
            return 0, f"0x{self.lock:02x}"
        if msgs == "w2@0x58 0x02 0x00 r16":
            return 0, _hx(bytes(range(16)))
        if msgs == "w2@0x58 0x06 0x00 r1":
            return 0, "0x1d"
        if msgs == "w2@0x58 0x00 0x00 r64":
            return 0, _hx(self.page)
        if msgs.startswith("w66@0x58 0x00 0x00 "):
            self.page[:] = bytes(int(x, 16) for x in msgs.split()[3:])
            return 0, ""
        if msgs == "w3@0x58 0x04 0x00 0xff":
            self.lock |= 0x02
            return 0, ""
        if m := re.match(r"w\d+@0x50 (0x\w+) (0x\w+) (.*?) \|\| exit 2", msgs):   # page write + ACK poll
            off = int(m[1], 16) << 8 | int(m[2], 16)
            data = bytes(int(x, 16) for x in m[3].split())
            self.array[off:off + len(data)] = data
            return 0, ""
        if m := re.match(r"w2@0x50 (0x\w+) (0x\w+) r(\d+)$", msgs):
            off = int(m[1], 16) << 8 | int(m[2], 16)
            return 0, _hx(self.array[off:off + int(m[3])])
        return 1, ""


def _statuses(results):
    return {r.name: r.status for r in results}


# --- plans -------------------------------------------------------------------------

def test_blank_board_full_plan(tmp_path):
    ctx = _ctx(tmp_path, bench=_bench(), gd32_fw=_gd32_fw(tmp_path),
               expected_registers={"devices": {}})
    res = steps.run_steps(ctx)
    st = _statuses(res)
    assert [r.name for r in res] == steps.STEP_NAMES
    assert "failed" not in st.values(), [(r.name, r.detail) for r in res if r.status == "failed"]
    assert st["preflight"] == "done" and st["hil_smoke"] == "skipped"
    for name in ("dsw1_scif", "bootstrap", "boot_sd_linux", "write_xspi", "eeprom_manifest",
                 "gd32_flash", "secure_page", "cold_boot_test", "record"):
        assert st[name] == "planned", name
    log = "\n".join(ctx.plan_log)
    assert "WOULD: EM_W area 1 sector 0x1: bl2_mmc" in log
    assert "WOULD: EM_W area 1 sector 0x300: fip" in log
    assert "WOULD: EM_SECSD EXT_CSD[177] = 0x02" in log and "EXT_CSD[179] = 0x08" in log
    assert "UNCHECKED" in log                      # eeprom preconditions without Linux
    assert not ctx.state_path.exists()             # dry run writes no state
    assert not (ctx.unit_dir / f"{SERIAL}.manifest.staged.bin").exists()
    assert ctx.bench.power.events == []
    # no loadbin in a plan; the readback halts the core, so even a plan resumes it afterwards
    assert {c[0] for c in ctx.bench.probe.calls} == {"savebin", "dp_id", "reset_run"}
    assert ctx.bench.probe.calls[-1] == ("reset_run",)


def test_offline_plan_without_bench(tmp_path):
    res = steps.run_steps(_ctx(tmp_path))
    st = _statuses(res)
    assert st["preflight"] == "done" and st["bootstrap"] == "planned"
    assert "failed" not in st.values()


def test_board1_plan_refuses_eeprom_manifest(tmp_path):
    board = Board(xspi_bl2=BL2, xspi_fip=OLD_FIP)
    ctx = _ctx(tmp_path, bench=_bench(), linux=board, gd32_fw=_gd32_fw(tmp_path))
    res = steps.run_steps(ctx)
    st = _statuses(res)
    for name in ("dsw1_scif", "bootstrap", "dsw1_emmc_insert_sd", "boot_sd_linux"):
        assert st[name] == "skipped", name        # Linux already answers
    assert st["write_xspi"] == "planned"          # mtd1 holds the old FIP
    assert st["census"] == "done"
    bad = _failed(res)
    assert bad.name == "eeprom_manifest"
    assert "lacks 'ALP: DEEPX rail 0.75V up (PG)'" in bad.detail
    assert res[-1].name == "record"                # Record still runs after the refusal
    # nothing was written: no erase, no dd, no 0x50 page write, no staging
    assert not any(re.search(r"flash_erase|mtd_debug write|\bdd\b[^|]*\bof=|w\d+@0x50 .* 0x\w+ 0x\w+ 0x", c)
                   for c in board.commands)
    assert not (ctx.unit_dir / f"{SERIAL}.manifest.staged.bin").exists()


def test_no_command_ever_writes_selector_0x06(tmp_path):
    board = Board(xspi_bl2=BL2, xspi_fip=FIP)
    ctx = _ctx(tmp_path, bench=_bench(), linux=board, gd32_fw=_gd32_fw(tmp_path),
               expected_registers={"devices": {}})
    steps.run_steps(ctx)
    ident = [c for c in board.commands if "@0x58" in c]
    assert "i2ctransfer -y 0 w2@0x58 0x06 0x00 r1" in ident
    for c in ident:
        assert not re.search(r"w\d+@0x58 0x06(?! 0x00 r1$)", c), c


# --- idempotence / done semantics ------------------------------------------------------

def test_provisioned_unit_skips_writes(tmp_path):
    boot0 = bytearray(b"\x00" * (0x300 * 512 + len(FIP)))
    boot0[512:512 + len(BL2)] = BL2
    boot0[0x300 * 512:] = FIP
    bdir, b = _bundle(tmp_path)
    wic = gzip.decompress((bdir / "artifacts" / "img.wic.gz").read_bytes())
    board = Board(xspi_bl2=BL2, xspi_fip=FIP, boot0=bytes(boot0), emmc=wic)
    board.ext = {177: 0x02, 179: 0x08}
    ctx = _ctx(tmp_path, bundle=(bdir, b), bench=_bench(), linux=board, execute=True)
    res = steps.run_steps(ctx, only=["write_xspi", "write_emmc_boot", "write_rootfs"])
    assert _statuses(res) == {"preflight": "done", "write_xspi": "skipped",
                              "write_emmc_boot": "skipped", "write_rootfs": "skipped"}
    assert not any(re.search(r"flash_erase|mtd_debug|\bdd\b|mmc boot", c) for c in board.commands)
    state = json.loads(ctx.state_path.read_text(encoding="utf-8"))
    assert state["steps"]["write_xspi"]["status"] == "skipped"
    assert state["serial"] == SERIAL and state["schema"] == 1


def test_write_emmc_boot_probe_reads_boot_partition_1_never_boot1(tmp_path):
    """Boot partition 1 is Linux boot0 (EXT_CSD[179]=0x08 boots it); boot1 is never booted."""
    img = bytearray(bytes(0x300 * 512 + len(FIP)))
    img[512:512 + len(BL2)] = BL2
    img[0x300 * 512:] = FIP
    bdir, b = _bundle(tmp_path)

    def probe(board, n):
        board.ext = {177: 0x02, 179: 0x08}
        ctx = _ctx(tmp_path / n, bundle=(bdir, b), bench=_bench(), linux=board, execute=True)
        return steps.WriteEmmcBoot().probe(ctx)

    assert isinstance(probe(Board(boot0=bytes(img)), "a"), steps.Satisfied)
    stale = Board(boot0=bytes(0x300 * 512 + 1024))
    stale.files["/dev/mmcblk0boot1"] = bytes(img)      # right bytes in the never-booted partition
    assert isinstance(probe(stale, "b"), steps.Unsatisfied)


class WritableBoard(Board):
    def put(self, local, remote):
        self.files[remote] = Path(local).read_bytes()

    def _answer(self, cmd):
        if m := re.match(r"mtd_debug write (/dev/mtd\d) (\d+) (\d+) (\S+)", cmd):
            data, off, dev = self.files[m[4]], int(m[2]), self.files[m[1]]
            self.files[m[1]] = dev[:off] + data + dev[off + len(data):]
            return 0, ""
        if re.match(r"flash_erase|rm -f", cmd):
            return 0, ""
        if cmd.startswith("tail -c"):
            return 0, ""   # md5 is served by FakeLinux.md5 from files
        return super()._answer(cmd)

    def md5(self, path, offset=0, size=None):
        return super().md5(path, offset, size)


def test_write_xspi_done_only_after_reprobe(tmp_path):
    board = WritableBoard(xspi_bl2=b"\x00" * 16, xspi_fip=OLD_FIP)
    lt_md5 = lt.LinuxTarget.md5
    ctx = _ctx(tmp_path, bench=_bench(), linux=board, execute=True)
    res = steps.run_steps(ctx, only=["write_xspi"])
    assert lt_md5 is lt.LinuxTarget.md5
    wx = res[-1]
    assert wx.status == "done", wx.detail
    assert wx.evidence["xspi_fip_md5"] == hashlib.md5(FIP).hexdigest()
    assert any(c.startswith("flash_erase /dev/mtd1 0 1") for c in board.commands)


def _pinned_bench(board, monkeypatch):
    """A bench whose bench.yaml pins linux.host, with LinuxTarget(host) answering as `board`."""
    bench = _bench()
    bench.linux_host = "192.0.2.10"
    monkeypatch.setattr(lt, "LinuxTarget", lambda host, user="root", **kw: board)
    return bench


def test_write_xspi_probe_attaches_the_pinned_host_like_census(tmp_path, monkeypatch):
    """Regression: `--only write_xspi` (no step before it attaches ctx.linux) probed with
    ctx.linux None -> Unknown("no Linux target") -> PLANNED although mtd0/mtd1 already held the
    bundle's bytes (som-0.2.0 reuses som-0.1.0's bl2/fip). Census attached the pinned host via
    need_linux() and read the matching md5s, which is why the two disagreed."""
    board = Board(xspi_bl2=BL2, xspi_fip=FIP)           # padded mtds, bytes identical to the bundle
    ctx = _ctx(tmp_path, bench=_pinned_bench(board, monkeypatch))
    assert ctx.linux is None
    res = steps.run_steps(ctx, only=["write_xspi"])
    assert res[-1].status == "skipped", res[-1].detail
    assert res[-1].evidence == {"xspi_bl2_md5": hashlib.md5(BL2).hexdigest(),
                                "xspi_fip_md5": hashlib.md5(FIP).hexdigest()}


@pytest.mark.parametrize("bl2, fip", [(BL2, OLD_FIP), (BL2[:-1] + b"\x00", FIP)])
def test_write_xspi_probe_still_plans_the_flash_when_contents_differ(tmp_path, monkeypatch, bl2, fip):
    board = Board(xspi_bl2=bl2, xspi_fip=fip)
    ctx = _ctx(tmp_path, bench=_pinned_bench(board, monkeypatch))
    res = steps.run_steps(ctx, only=["write_xspi"])
    assert res[-1].status == "planned", res[-1].detail


def test_probe_without_any_host_stays_unknown_and_plans(tmp_path):
    ctx = _ctx(tmp_path, bench=_bench())               # no pinned host, no ctx.linux
    assert steps.WriteXspi().probe(ctx).reason == "no Linux target"


def test_state_done_with_unsatisfied_probe_reruns(tmp_path):
    board = WritableBoard(xspi_bl2=BL2, xspi_fip=OLD_FIP)
    ctx = _ctx(tmp_path, bench=_bench(), linux=board, execute=True)
    ctx.state = {"steps": {"write_xspi": {"status": "done"}}}
    res = steps.run_steps(ctx, only=["write_xspi"])
    assert res[-1].status == "done"
    assert any("recorded done but probe says" in line for line in ctx.plan_log)


# --- refusals ------------------------------------------------------------------------------

def test_refuses_sku_mismatch(tmp_path):
    ctx = _ctx(tmp_path, sku="E1M-V2M101", preset_sku="E1M-V2M101")
    res = steps.run_steps(ctx)
    assert _failed(res).name == "preflight" and "SKU mismatch" in _failed(res).detail


def test_refuses_tier_and_override_is_recorded(tmp_path):
    d16 = b"\x00" * 64 + bytes.fromhex(MARKERS["markers"][1]["hex"])
    res = steps.run_steps(_ctx(tmp_path / "a", bundle=_bundle(tmp_path / "a", bl2=d16)))
    assert "DDR tier mismatch" in _failed(res).detail
    ctx = _ctx(tmp_path / "b", bundle=_bundle(tmp_path / "b", bl2=d16), allow_tier_mismatch="bench fix")
    res = steps.run_steps(ctx, only=["preflight"])
    assert res[0].status == "done"
    assert ctx.state["overrides"][0]["gate"] == "tier_triangle"
    assert ctx.facts["dram_tier_check"].startswith("overridden")


def test_preflight_tags_a_bundle_without_a_signature_unsigned(tmp_path):
    ctx = _ctx(tmp_path)
    ctx.bundle.pop("signature", None)
    ev = steps.Preflight().run(ctx).evidence
    assert ev["rootfs_bundle_version"].startswith("unsigned:")
    ctx.bundle["signature"] = {"key_id": "test"}
    ev = steps.Preflight().run(ctx).evidence
    assert not ev["rootfs_bundle_version"].startswith("unsigned:")


def test_eeprom_manifest_refuses_before_writing_when_a_manifest_is_committed(tmp_path):
    board = Board(xspi_bl2=BL2, xspi_fip=FIP)
    ctx = _ctx(tmp_path, bench=_bench(), linux=board, execute=True)
    ctx.unit_dir.mkdir(parents=True, exist_ok=True)
    (ctx.unit_dir / f"{SERIAL}.manifest.bin").write_bytes(b"\x11" * 128)
    before = bytes(board.array)
    res = steps.run_steps(ctx, only=["eeprom_manifest"])
    assert res[-1].status == "failed" and "--replace-identity" in res[-1].detail
    assert bytes(board.array) == before                       # the EEPROM was never touched
    assert not any("@0x50" in c and "|| exit 2" in c for c in board.commands)
    assert (ctx.unit_dir / f"{SERIAL}.manifest.bin").read_bytes() == b"\x11" * 128


def test_uboot_dram_banner_is_bucketed(tmp_path):
    ctx = _ctx(tmp_path)
    ok, _ = steps.tier_gate(ctx, 3994)            # "DRAM:  3.9 GiB" on a 4 GiB unit
    assert ok.ok, ok.detail
    bad, _ = steps.tier_gate(ctx, 1946)            # "1.9 GiB"
    assert not bad.ok


def test_refuses_fip_without_rail_string(tmp_path):
    res = steps.run_steps(_ctx(tmp_path, bundle=_bundle(tmp_path, fip=OLD_FIP)))
    assert "fip_rail" in _failed(res).detail


def test_refuses_gd32_wrong_debug_port(tmp_path):
    ctx = _ctx(tmp_path, bench=_bench(probe=FakeProbe(dp_id_value=0x6BA02477)),
               linux=Board(), execute=True, gd32_fw=_gd32_fw(tmp_path))
    res = steps.run_steps(ctx, only=["gd32_flash"])
    assert res[-1].status == "failed" and "wrong target" in res[-1].detail


def _lock_ready(tmp_path, board, disposition="ship", done=True):
    ctx = _ctx(tmp_path, bench=_bench(operator=FakeOperator([SERIAL])), linux=board, execute=True)
    ctx.unit_dir.mkdir(parents=True, exist_ok=True)
    (ctx.unit_dir / f"{SERIAL}.manifest.bin").write_bytes(bytes(board.array))
    (ctx.unit_dir / f"{SERIAL}.secure-page.staged.bin").write_bytes(bytes(board.page))
    (ctx.unit_dir / f"{SERIAL}.unit.yaml").write_text(
        f"eeprom_unique_id: 00 11\ndisposition: {disposition}\ntest_functional: pass\nxspi_size_bytes: 134217728\n"
        "dxm1_fw_version: v\ndxm1_fw_md5: m\ndxm1_fw_uart_boot_md5: u\n", encoding="utf-8")
    if done:
        ctx.state = {"steps": {s: {"status": "done"} for s in ("secure_page", "cold_boot_test")}}
        ctx.state["steps"]["cold_boot_test"]["evidence"] = {"cold_boots_passed": "3/3"}
    return ctx


def test_lock_preconditions(tmp_path):
    ctx = _lock_ready(tmp_path / "a", Board(), disposition="bench-only", done=False)
    r = steps.run_steps(ctx, steps=[steps.SecurePageLock])[0]
    assert r.status == "failed"
    for why in ("secure_page not done", "cold_boot_test not done", "disposition is bench-only"):
        assert why in r.detail
    board = Board()
    ctx = _lock_ready(tmp_path / "b", board)
    ctx.bench.operator.answers = ["2026W38-0002"]
    r = steps.run_steps(ctx, steps=[steps.SecurePageLock])[0]
    assert r.status == "failed" and "not '2026W38-0001'" in r.detail
    assert not any("0xff" in c and "@0x58 0x04" in c for c in board.commands)


def test_lock_success_and_dry_run_plan_only(tmp_path):
    board = Board()
    ctx = _lock_ready(tmp_path / "dry", board)
    ctx.execute = False
    r = steps.run_steps(ctx, steps=[steps.SecurePageLock])[0]
    assert r.status == "planned" and board.lock == 0xFD
    ctx = _lock_ready(tmp_path / "x", board)
    r = steps.run_steps(ctx, steps=[steps.SecurePageLock])[0]
    assert r.status == "done", r.detail
    assert board.lock & 0x02 and r.evidence["secure_page_state"] == "locked"


# --- ACT88760 GPIO4 early-OTP workaround ----------------------------------------------------------

def test_gd32_flash_applies_the_early_otp_workaround(tmp_path):
    """An 0x88-OTP unit: gd32_flash applies the volatile release and records
    how; this is no longer, by itself, a ship-blocking or bench-only fact."""
    fw = _gd32_fw(tmp_path)
    board = Board(act_0x10=0x88)
    ctx = _ctx(tmp_path, bench=_bench(), linux=board, gd32_fw=fw, execute=True)
    unit = ctx.unit_dir / f"{SERIAL}.unit.yaml"
    unit.parent.mkdir(parents=True)
    unit.write_text("# hand-opened\nnotes: see repo#1234\n", encoding="utf-8")
    res = steps.run_steps(ctx, only=["gd32_flash", "record"])
    st = _statuses(res)
    assert st["gd32_flash"] == "done", res[1].detail
    assert board.regs[(8, 0x25, 0x10)] == 0x08                     # volatile workaround applied
    assert "i2cset -y 8 0x25 0x10 0x08" in board.commands
    text = unit.read_text(encoding="utf-8")
    assert "act88760_gpio4_otp: 0x88" in text
    assert "act88760_gpio4_workaround: provision (volatile 0x08)" in text
    assert "disposition: bench-only" not in text                     # no longer auto-defaulted for this
    assert "notes: see repo#1234" in text                            # manual key, inline '#', untouched
    # still blocked (disposition unset, eeprom_unique_id missing), just not because of GPIO4
    assert "blocked" in res[-1].detail
    assert "gpio4" not in res[-1].detail.lower()
    # verify used fresh probe sessions (savebin after the loadbins)
    kinds = [c[0] for c in ctx.bench.probe.calls]
    last_load = max(i for i, k in enumerate(kinds) if k == "loadbin")
    assert kinds[last_load + 1:kinds.index("reset_run", last_load)].count("savebin") == len(steps.GD32_IMAGES)


def test_gd32_flash_workaround_does_not_touch_an_operator_disposition(tmp_path):
    ctx = _ctx(tmp_path, bench=_bench(), linux=Board(act_0x10=0x88), gd32_fw=_gd32_fw(tmp_path), execute=True)
    unit = ctx.unit_dir / f"{SERIAL}.unit.yaml"
    unit.parent.mkdir(parents=True)
    unit.write_text("disposition: hold\n", encoding="utf-8")
    res = steps.run_steps(ctx, only=["gd32_flash", "record"])
    assert "disposition: hold" in unit.read_text(encoding="utf-8")
    assert "blocked" in res[-1].detail


def test_select_steps_rules():
    names = [s.name for s in steps.select_steps(only=["census"])]
    assert names == ["preflight", "census"]
    names = [s.name for s in steps.select_steps(start="secure_page", skip=["hil_smoke"])]
    assert names == ["preflight", "secure_page", "sd_out_emmc_boot", "cold_boot_test",
                     "census_final", "clkgen_verify", "rtc_set", "functional_test", "record"]
    with pytest.raises(ValueError):
        steps.select_steps(only=["nope"])


def test_mfg_date_is_monday_of_serial_week(tmp_path):
    ctx = _ctx(tmp_path)
    assert ctx.mfg_date.isoformat() == "2026-09-14"


def _login_console():
    """Console for one cold cycle to a login, then console_login + discover_host."""
    return FakeConsole([(r"^\r$", "\nroot@e1m:~# "),
                        (r"^export TERM=dumb", "export TERM=dumb\r\nroot@e1m:~# "),
                        (r"^systemctl is-system-running", "systemctl is-system-running\r\nrunning\r\nroot@e1m:~# "),
                        (r"^ip -4 -o addr", "ip -4 -o addr show scope global\r\n2: eth0    inet 10.0.0.2/24 brd 10.0.0.255 scope global eth0\n")])


def test_eeprom_manifest_and_secure_page_execute(tmp_path):
    board = Board(xspi_bl2=BL2, xspi_fip=FIP)
    board.host = "10.0.0.2"
    console = _login_console()
    bench = _bench(console=console)
    bench.power.on_hook = lambda: console.feed("NOTICE:  BL2: v2.10\nDRAM:  3.9 GiB\n\ne1m login: ")
    ctx = _ctx(tmp_path, bench=bench, linux=board, execute=True)
    res = steps.run_steps(ctx, only=["eeprom_manifest", "secure_page"])
    st = _statuses(res)
    assert st == {"preflight": "done", "eeprom_manifest": "done", "secure_page": "done"}, \
        [(r.name, r.detail) for r in res]
    assert bench.power.events == ["off", "on"]                       # the cold cycle before re-read
    written = ctx.unit_dir / f"{SERIAL}.manifest.bin"
    assert written.read_bytes() == bytes(board.array)
    assert not (ctx.unit_dir / f"{SERIAL}.manifest.staged.bin").exists()
    assert written.read_bytes()[24:34] == SKU.encode()
    assert ctx.facts["manifest_crc32"] == ctx.facts["manifest_staged_crc32"]
    assert ctx.facts["secure_page_state"] == "written-verified"
    assert (ctx.unit_dir / f"{SERIAL}.secure-page.staged.bin").read_bytes() == bytes(board.page)
    assert board.lock == 0xFD                                        # secure_page never locks
    page_writes = [c for c in board.commands if "w66@0x58" in c]
    assert len(page_writes) == 1 and page_writes[0].startswith("i2ctransfer -y 0 w66@0x58 0x00 0x00 ")


def test_eeprom_manifest_rediscovers_a_pinned_host_after_the_mac_change(tmp_path, monkeypatch):
    board = Board(xspi_bl2=BL2, xspi_fip=FIP)
    board.host = "10.0.0.9"                       # the pre-manifest (CID-MAC) address
    console = _login_console()                    # DHCP now answers 10.0.0.2
    bench = _bench(console=console)
    bench.linux_host = "10.0.0.9"
    bench.power.on_hook = lambda: console.feed("NOTICE:  BL2: v2.10\n\ne1m login: ")
    ctx = _ctx(tmp_path, bench=bench, linux=board, execute=True)
    attached = []
    monkeypatch.setattr(ctx, "attach_linux", lambda h: (attached.append(h), setattr(board, "host", h)))
    res = steps.run_steps(ctx, only=["eeprom_manifest"])
    assert _statuses(res)["eeprom_manifest"] == "done", [(r.name, r.detail) for r in res]
    assert attached == ["10.0.0.2"]


def test_gd32_probe_discovers_the_host_when_only_starts_at_gd32_flash(tmp_path, monkeypatch):
    fw = _gd32_fw(tmp_path)
    probe = FakeProbe(memory={a: (fw / n).read_bytes() for n, a, _k in steps.GD32_IMAGES})
    probe.env = {}
    monkeypatch.setattr(lt, "gd32_bridge_version", lambda t, bus, addr=0x70: (0, 14, 0))   # no real ssh
    monkeypatch.setattr(lt, "gd32_ota_state", lambda t, bus, addr=0x70: {"active": 0})
    monkeypatch.setattr(lt, "gd32_build_id", lambda t, bus, addr=0x70: "0.3.1+d53e3d90a19973")
    ctx = _ctx(tmp_path, bench=_bench(console=_login_console(), probe=probe), gd32_fw=fw, execute=True)
    assert isinstance(steps.Gd32Flash().probe(ctx), steps.Satisfied)
    assert probe.env == {"ALP_PROVISION_HOST": "10.0.0.2"}


def test_eeprom_manifest_refuses_locked_or_foreign_array(tmp_path):
    board = Board(xspi_bl2=BL2, xspi_fip=FIP, lock=0xFF)
    board.array[:] = b"\x00" * 128
    ctx = _ctx(tmp_path, bench=_bench(), linux=board, execute=True)
    r = steps.run_steps(ctx, only=["eeprom_manifest"])[-1]
    assert r.status == "failed"
    assert "locked" in r.detail and "not blank" in r.detail
    assert not any("@0x50" in c and "|| exit 2" in c for c in board.commands)


# --- review fixes: guards, sticky facts, state invalidation -----------------------------

def test_write_rootfs_refuses_the_running_emmc_root(tmp_path):
    board = Board(root="mmcblk0p2")
    ctx = _ctx(tmp_path, bench=_bench(), linux=board, execute=True)
    r = steps.run_steps(ctx, only=["write_rootfs"])
    bad = _failed(r)
    assert bad.name == "write_rootfs" and "running root" in bad.detail
    assert not any(re.search(r"\bdd\b", c) for c in board.commands)


def test_new_bundle_supersedes_recorded_steps(tmp_path):
    ctx = _ctx(tmp_path)
    ctx.state = {"bundle_sha256": "old", "tool_rev": steps.tool_rev(),
                 "steps": {"cold_boot_test": {"status": "done"}}}
    steps.init_state(ctx, "new")
    assert not ctx.state_done("cold_boot_test")
    assert ctx.state["superseded"][0]["bundle_sha256"] == "old"
    steps.init_state(ctx, "new")                   # same bundle + tool: nothing superseded again
    assert len(ctx.state["superseded"]) == 1


def test_legacy_defect_key_is_informational_not_sticky_and_not_blocking(tmp_path):
    """A unit.yaml carrying the pre-decision `act88760_gpio4_defect: yes` key
    (e.g. E1M-V2M103 2026W38-0001) is never overwritten -- the tool no longer
    writes that key -- but it also no longer forces bench-only or blocks the
    ship check by itself (see test_ship_check in test_provision_ledger_out.py
    for the ship-check side)."""
    ctx = _ctx(tmp_path, bench=_bench(), linux=Board(act_0x10=0x08), execute=True)
    unit = ctx.unit_dir / f"{SERIAL}.unit.yaml"
    unit.parent.mkdir(parents=True)
    unit.write_text("act88760_gpio4_defect: yes\n", encoding="utf-8")
    steps.run_steps(ctx, only=["record"])
    text = unit.read_text(encoding="utf-8")
    assert "act88760_gpio4_defect: yes" in text          # left alone, not in the auto set any more
    assert "disposition: bench-only" not in text          # no longer auto-defaulted from the legacy key


def test_census_records_otp_and_workaround_none_when_already_released(tmp_path):
    ctx = _ctx(tmp_path / "c", bench=_bench(), linux=Board(act_0x10=0x08))
    res = steps.run_steps(ctx, only=["census"])
    assert res[-1].evidence["act88760_gpio4_otp"] == "0x08"
    assert res[-1].evidence["act88760_gpio4_workaround"] == "none"
    assert "act88760_gpio4_defect" not in res[-1].evidence


def test_census_records_otp_default_without_a_workaround_verdict(tmp_path):
    ctx = _ctx(tmp_path / "c", bench=_bench(), linux=Board(act_0x10=0x88))
    res = steps.run_steps(ctx, only=["census"])
    assert res[-1].evidence["act88760_gpio4_otp"] == "0x88"
    assert "act88760_gpio4_workaround" not in res[-1].evidence   # decided later, by cold_boot_test


def test_cold_boot_early_otp_unit_not_released_exempts_the_gd32(tmp_path):
    board = Board(act_0x10=0x88)
    board.host = "10.0.0.2"
    board._answer_orig = board._answer
    every_but_gd32 = "".join(f"{r:x}0: " + " ".join("--" if r * 16 + c == 0x70 else f"{r * 16 + c:02x}"
                                                    for c in range(16)) + "\n" for r in range(8))
    board._answer = lambda cmd: (0, every_but_gd32) if cmd.startswith("i2cdetect") else board._answer_orig(cmd)
    console = _login_console()
    bench = _bench(console=console)
    bench.power.on_hook = lambda: console.feed(
        "NOTICE:  BL2: v2.10\nNOTICE:  BL2: SYS_LSI_MODE: 0X3c06\nDRAM:  3.9 GiB\n"
        f"{gates.RAIL_PG}\n\ne1m login: ")
    ctx = _ctx(tmp_path, bench=bench, linux=board, execute=True, cold_cycles=1)
    res = steps.run_steps(ctx, only=["cold_boot_test"], force=["cold_boot_test"])
    cb = res[-1]
    assert cb.name == "cold_boot_test" and "0x70" not in cb.detail, cb.detail
    assert "0x70 not required" in cb.evidence.get("cold_boot_note", ""), cb.evidence
    assert cb.evidence.get("act88760_gpio4_after_boot") == "0x88"
    # the DRAM banner is recorded here too, for units that never run boot_sd_linux
    assert cb.evidence.get("dram_size_mib"), cb.evidence
    assert cb.evidence.get("uboot_dram_banner", "").startswith("DRAM:"), cb.evidence


def _everyone_acks():
    """i2cdetect output where every address 0x00..0x7f answers, including
    0x70 (the GD32): used to test the "GD32 required" path without an
    unrelated on-module device (e.g. the RTC, the PMIC) reporting missing."""
    return "".join(f"{r:x}0: " + " ".join(f"{r * 16 + c:02x}" for c in range(16)) + "\n" for r in range(8))


def test_cold_boot_released_unit_requires_the_gd32_and_records_after_boot(tmp_path):
    """reg 0x10 == 0x08 after a plain cold boot: the GD32 is required like
    any other on-module device (no exemption note), and the release is
    attributed to U-Boot for an early-OTP unit (act88760_gpio4_otp was seen
    at 0x88 earlier in this run)."""
    board = Board(act_0x10=0x08)
    board.host = "10.0.0.2"
    board._answer_orig = board._answer
    board._answer = lambda cmd: (0, _everyone_acks()) if cmd.startswith("i2cdetect") else board._answer_orig(cmd)
    console = _login_console()
    bench = _bench(console=console)
    bench.power.on_hook = lambda: console.feed(
        "NOTICE:  BL2: v2.10\nNOTICE:  BL2: SYS_LSI_MODE: 0X3c06\nDRAM:  3.9 GiB\n"
        f"{gates.RAIL_PG}\n\ne1m login: ")
    ctx = _ctx(tmp_path, bench=bench, linux=board, execute=True, cold_cycles=1)
    ctx.facts["act88760_gpio4_otp"] = "0x88"    # this run's census/gd32_flash saw the early-OTP default
    res = steps.run_steps(ctx, only=["cold_boot_test"], force=["cold_boot_test"])
    cb = res[-1]
    assert cb.status == "done", cb.detail
    assert "0x70" not in cb.detail, cb.detail                       # no exemption note; GD32 was required
    assert cb.evidence.get("act88760_gpio4_after_boot") == "0x08"
    assert cb.evidence.get("act88760_gpio4_workaround") == "u-boot"


def test_cold_boot_fixed_otp_unit_records_workaround_none(tmp_path):
    board = Board(act_0x10=0x08)
    board.host = "10.0.0.2"
    board._answer_orig = board._answer
    board._answer = lambda cmd: (0, _everyone_acks()) if cmd.startswith("i2cdetect") else board._answer_orig(cmd)
    console = _login_console()
    bench = _bench(console=console)
    bench.power.on_hook = lambda: console.feed(
        "NOTICE:  BL2: v2.10\nNOTICE:  BL2: SYS_LSI_MODE: 0X3c06\nDRAM:  3.9 GiB\n"
        f"{gates.RAIL_PG}\n\ne1m login: ")
    ctx = _ctx(tmp_path, bench=bench, linux=board, execute=True, cold_cycles=1)
    res = steps.run_steps(ctx, only=["cold_boot_test"], force=["cold_boot_test"])
    cb = res[-1]
    assert cb.status == "done", cb.detail
    assert cb.evidence.get("act88760_gpio4_after_boot") == "0x08"
    assert cb.evidence.get("act88760_gpio4_workaround") == "none"


def test_cold_boot_reads_the_uboot_gd32_nrst_line(tmp_path):
    """U-Boot 0011 prints what it did to reg 0x10; that line, not a guess,
    decides between an early-OTP unit (u-boot) and a fixed one (none)."""
    for line, otp, how in (
            ("ALP: ACT88760 GD32_NRST released (0x10: 0x88 -> 0x08)", "0x88", "u-boot"),
            ("ALP: ACT88760 GD32_NRST already released (0x10=0x08)", "0x08", "none")):
        board = Board(act_0x10=0x08)
        board.host = "10.0.0.2"
        board._answer_orig = board._answer
        board._answer = lambda cmd, b=board: (0, _everyone_acks()) if cmd.startswith("i2cdetect") else b._answer_orig(cmd)
        console = _login_console()
        bench = _bench(console=console)
        bench.power.on_hook = lambda c=console, ln=line: c.feed(
            "NOTICE:  BL2: v2.10\nNOTICE:  BL2: SYS_LSI_MODE: 0X3c06\nDRAM:  3.9 GiB\n"
            f"{ln}\n{gates.RAIL_PG}\n\ne1m login: ")
        ctx = _ctx(tmp_path / how, bench=bench, linux=board, execute=True, cold_cycles=1)
        res = steps.run_steps(ctx, only=["cold_boot_test"], force=["cold_boot_test"])
        cb = res[-1]
        assert cb.status == "done", cb.detail
        assert cb.evidence.get("act88760_gpio4_otp") == otp, cb.evidence
        assert cb.evidence.get("act88760_gpio4_workaround") == how, cb.evidence


def test_build_dir_unit_defaults_to_bench_only(tmp_path):
    ctx = _ctx(tmp_path, execute=True)
    ctx.bundle["release_version"] = "build-dir:deploy"
    cat = dict(CATALOGUE["keys"], rootfs_bundle_version={"group": "firmware", "source": "", "mode": "auto",
                                                        "ship_required": False})
    (ctx.ledger_root / "schema" / "v2n.keys.yaml").write_text(
        yaml.safe_dump({"schema": 1, "family": "v2n", "keys": cat}), encoding="utf-8")
    ctx.state = {"steps": {n: {"status": "done"} for n in steps.FLASH_STEPS}}
    res = steps.run_steps(ctx, only=["record"])
    text = (ctx.unit_dir / f"{SERIAL}.unit.yaml").read_text(encoding="utf-8")
    assert "disposition: bench-only" in text and "--build-dir" in res[-1].detail


def test_record_keeps_clkgen_and_dxm1_keys_when_the_catalogue_lists_them(tmp_path):
    """Record only merges a fact whose key is in the catalogue; the clkgen
    raw-image/i2c-addr and dxm1 md5/version keys must be present there (the
    private v2n.keys.yaml catalogue -- see docs/provisioning-v2n.md)."""
    ctx = _ctx(tmp_path, execute=True)
    new_keys = {
        "clkgen_otp_raw": {"group": "clocks_rtc", "source": "", "mode": "auto", "ship_required": False},
        "clkgen_i2c_addr": {"group": "clocks_rtc", "source": "", "mode": "auto", "ship_required": False},
        "clkgen_uboot_fixup": {"group": "clocks_rtc", "source": "", "mode": "auto", "ship_required": False},
        "dxm1_fw_uart_boot_md5": {"group": "firmware", "source": "", "mode": "auto", "ship_required": False},
        "dxm1_fw_md5": {"group": "firmware", "source": "", "mode": "auto", "ship_required": False},
        "dxm1_fw_version": {"group": "firmware", "source": "", "mode": "auto", "ship_required": False},
    }
    cat = dict(CATALOGUE["keys"], **new_keys)
    (ctx.ledger_root / "schema" / "v2n.keys.yaml").write_text(
        yaml.safe_dump({"schema": 1, "family": "v2n", "keys": cat}), encoding="utf-8")
    ctx.facts.update(clkgen_otp_raw="aa bb cc", clkgen_i2c_addr="0x69",
                     clkgen_uboot_fixup="seen: ALP: 5L35023B clock: success",
                     dxm1_fw_uart_boot_md5="b" * 32, dxm1_fw_md5="f" * 32, dxm1_fw_version="2.4.0")
    steps.run_steps(ctx, only=["record"])
    text = (ctx.unit_dir / f"{SERIAL}.unit.yaml").read_text(encoding="utf-8")
    for key in new_keys:
        assert f"{key}:" in text, text


def test_override_reaches_the_ledger_fact(tmp_path):
    ctx = _ctx(tmp_path)
    steps._record_override(ctx, "tier_triangle", "bench fix")
    assert ctx.facts["provision_overrides"] == "tier_triangle: bench fix"


def test_lock_refused_when_secure_page_differs_from_staged(tmp_path):
    board = Board()
    ctx = _lock_ready(tmp_path, board)
    (ctx.unit_dir / f"{SERIAL}.secure-page.staged.bin").write_bytes(b"\x00" * 64)
    r = steps.run_steps(ctx, steps=[steps.SecurePageLock])[0]
    assert r.status == "failed" and "secure page differs" in r.detail
    assert board.lock == 0xFD


def test_gd32_probe_reads_nothing_from_a_wrong_debug_port(tmp_path):
    probe = FakeProbe(dp_id_value=0x6BA02477)
    ctx = _ctx(tmp_path, bench=_bench(probe=probe), gd32_fw=_gd32_fw(tmp_path))
    assert isinstance(steps.Gd32Flash().probe(ctx), steps.Unknown)
    assert [c[0] for c in probe.calls] == ["dp_id"]


# --- clkgen_verify ---------------------------------------------------------------------

def test_clkgen_verify_pass(tmp_path):
    board = Board()
    image = bytearray(lt.CLKGEN_OTP_IMAGE)
    image[0x1F], image[0x21], image[0x24] = 0xC7, 0xC0, 0x8F
    for reg, val in enumerate(image):
        board.regs[(8, 0x69, reg)] = val
    ctx = _ctx(tmp_path, bench=_bench(), linux=board, execute=True)
    ctx.boot_text = "NOTICE:  BL2: v2.10\nALP: 5L35023B clock: success\n\ne1m login: "
    res = steps.run_steps(ctx, only=["clkgen_verify"])
    r = res[-1]
    assert r.name == "clkgen_verify" and r.status == "done", r.detail
    assert r.evidence["clkgen_i2c_addr"] == "0x69"
    assert "0x1f=0xc7, 0x24=0x8f" in r.detail
    assert r.evidence["clkgen_otp_raw"] == " ".join(f"{b:02x}" for b in image)


def test_clkgen_verify_fails_on_mismatch_and_missing_boot_line(tmp_path):
    board = Board()
    for reg, val in enumerate(lt.CLKGEN_OTP_IMAGE):   # factory OTP: fixup not applied
        board.regs[(8, 0x69, reg)] = val
    ctx = _ctx(tmp_path, bench=_bench(), linux=board, execute=True)
    ctx.boot_text = "no clkgen line here\n"
    res = steps.run_steps(ctx, only=["clkgen_verify"])
    r = res[-1]
    assert r.status == "failed"
    assert "reg 0x1f" in r.detail and "reg 0x21" in r.detail and "5L35023B clock" in r.detail
    assert "#2293" in r.detail and "patch 0007" in r.detail


class _AckBoard(Board):
    """A Board whose I2C buses ACK exactly `acks` (bus -> set of addresses)."""

    def __init__(self, acks, **kw):
        super().__init__(**kw)
        self.acks = acks

    def _answer(self, cmd):
        if m := re.match(r"i2cdetect -y -r (\d+)", cmd):
            got = self.acks.get(int(m[1]), set())
            rows = []
            for base in range(0, 0x80, 0x10):
                cells = [f"{a:02x}" if a in got else "--" for a in range(base, base + 16)]
                rows.append(f"{base:02x}: " + " ".join(cells))
            return 0, "\n".join(rows) + "\n"
        return super()._answer(cmd)


def _preset_acks(ctx):
    return {bus: set(a) for bus, a in lt.expected_i2c(ctx.preset, ctx.bench.i2c_bus).items()}


def test_som_presence_passes_when_every_preset_device_acks(tmp_path):
    ctx = _ctx(tmp_path, bench=_bench())
    ctx.linux = _AckBoard(_preset_acks(ctx))
    assert steps.som_presence_problems(ctx) == []


def test_som_presence_ignores_a_gd32_held_in_reset(tmp_path):
    ctx = _ctx(tmp_path, bench=_bench())
    acks = _preset_acks(ctx)
    for a in acks.values():
        a.discard(steps.GD32_BRIDGE_ADDR)
    ctx.linux = _AckBoard(acks)
    assert steps.som_presence_problems(ctx) == []


def test_som_presence_flags_a_different_som(tmp_path):
    """A V2M preset on a bench whose module has no DA9292 (0x1E): refuse
    before any destructive write."""
    ctx = _ctx(tmp_path, bench=_bench())
    acks = _preset_acks(ctx)
    for a in acks.values():
        a.discard(0x1E)
    ctx.linux = _AckBoard(acks)
    probs = steps.som_presence_problems(ctx)
    assert probs and "0x1e" in probs[0]


def test_boot_sd_linux_probe_refuses_an_emmc_root_on_resume(tmp_path, monkeypatch):
    ctx = _ctx(tmp_path, bench=_bench(), transfer="sd")
    ctx.linux = Board()
    monkeypatch.setattr(ctx, "linux_up", lambda: True)
    monkeypatch.setattr(lt, "root_device", lambda t: "mmcblk0p2")
    monkeypatch.setattr(lt, "resolve_emmc", lambda t: "mmcblk0")
    assert isinstance(steps.BootSdLinux().probe(ctx), steps.Unsatisfied)


def test_linux_up_attaches_the_configured_host_when_detect_was_skipped(tmp_path, monkeypatch):
    # --only boot_sd_linux,write_rootfs on a board already up: ctx.linux is
    # still None (detect never ran), so the probe used to report Unknown and
    # cold-cycle the board. A configured linux.host must be attached instead.
    b = _bench()
    b.linux_host = "192.0.2.7"
    ctx = _ctx(tmp_path, bench=b)
    seen = []
    monkeypatch.setattr(lt.LinuxTarget, "run",
                        lambda self, cmd, **kw: seen.append(self.host) or lt.CmdResult(0, "", ""))
    assert ctx.linux is None and ctx.linux_up()
    assert seen == ["192.0.2.7"]
    assert not steps.Ctx.linux_up(_ctx(tmp_path / "b", bench=_bench()))


def test_need_linux_attaches_the_configured_host_on_a_forced_step(tmp_path, monkeypatch):
    def no_login(*a, **k):
        raise steps.BenchError("no console login in this test")
    monkeypatch.setattr(steps, "console_login_ctx", no_login)
    # --only gd32_flash --force-step gd32_flash on a board already up: the
    # step calls need_linux() without any probe having attached ctx.linux,
    # which refused with "boot_sd_linux has not run" (E1M-V2M103, 2026-09-29).
    b = _bench()
    b.linux_host = "192.0.2.7"
    ctx = _ctx(tmp_path, bench=b, execute=True)
    assert ctx.linux is None
    assert ctx.need_linux().host == "192.0.2.7"
    with pytest.raises(steps.Refused):
        _ctx(tmp_path / "b", bench=_bench(), execute=True).need_linux()


def test_preflight_refuses_execute_without_pmic_expect(tmp_path):
    ctx = _ctx(tmp_path, execute=True, expected_registers=None)
    res = steps.Preflight().run(ctx)
    assert res.status == "failed" and "pmic_expect" in res.detail
    ctx = _ctx(tmp_path / "b", execute=False, expected_registers=None)
    assert "pmic_expect" not in steps.Preflight().run(ctx).detail


def test_detect_drops_a_stale_bootstrap_record_when_the_unit_is_silent(tmp_path):
    ctx = _ctx(tmp_path, bench=_bench(console=FakeConsole([])))
    ctx.state = {"steps": {"bootstrap": {"status": "done"}}}
    res = steps.Detect().run(ctx)
    assert "silent" in res.detail and "bootstrap dropped" in res.detail
    assert not ctx.state_done("bootstrap")


def test_detect_keeps_the_bootstrap_record_when_bl2_prints(tmp_path):
    ctx = _ctx(tmp_path, bench=_bench(console=FakeConsole([(None, "NOTICE:  BL2: v2.10.5(release):alp\n")])))
    ctx.state = {"steps": {"bootstrap": {"status": "done"}}}
    steps.Detect().run(ctx)
    assert ctx.state_done("bootstrap")


# --- fail-closed cold boots / record only after flashing (#2464, #2465) -------------------------

@pytest.mark.parametrize("n", [0, -1])
def test_cold_boot_test_with_no_cycles_fails_not_passes(tmp_path, n):
    ctx = _ctx(tmp_path, bench=_bench(), linux=Board(), execute=True, cold_cycles=n)
    res = steps.run_steps(ctx, only=["cold_boot_test"], force=["cold_boot_test"])
    assert res[-1].status == "failed" and ">= 1" in res[-1].detail, res[-1]
    assert not ctx.state_done("cold_boot_test")


@pytest.mark.parametrize("evidence", [{}, {"cold_boots_passed": "0/0"}, {"cold_boots_passed": "1/3"}])
def test_lock_refused_without_recorded_clean_cold_boots(tmp_path, evidence):
    board = Board()
    ctx = _lock_ready(tmp_path, board)
    ctx.state["steps"]["cold_boot_test"]["evidence"] = evidence     # state says done, evidence says no boots
    r = steps.run_steps(ctx, steps=[steps.SecurePageLock])[0]
    assert r.status == "failed" and "no clean cold boots" in r.detail, r.detail
    assert board.lock == 0xFD


def test_lock_refused_when_any_step_failed_in_the_state(tmp_path):
    board = Board()
    ctx = _lock_ready(tmp_path, board)
    ctx.state["steps"]["write_rootfs"] = {"status": "failed"}
    r = steps.run_steps(ctx, steps=[steps.SecurePageLock])[0]
    assert r.status == "failed" and "write_rootfs failed" in r.detail, r.detail


def _record_with_bundle_facts(tmp_path, flash_status):
    ctx = _ctx(tmp_path, execute=True)
    ctx.bundle["signature"] = {"key_id": "test"}      # a release-signed bundle: no `unsigned:` tag
    cat = dict(CATALOGUE["keys"], **{k: {"group": "firmware", "source": "", "mode": "auto",
                                        "ship_required": False}
                                    for k in ("bl2_sha256", "rootfs_bundle_version")})
    (ctx.ledger_root / "schema" / "v2n.keys.yaml").write_text(
        yaml.safe_dump({"schema": 1, "family": "v2n", "keys": cat}), encoding="utf-8")
    ctx.state = {"steps": {n: {"status": flash_status} for n in steps.FLASH_STEPS}}
    ctx.facts.update(bl2_sha256="ab" * 32, rootfs_bundle_version="som-9.9.9", gd32_dp_id="0x1")
    steps.run_steps(ctx, only=["record"])
    return (ctx.unit_dir / f"{SERIAL}.unit.yaml").read_text(encoding="utf-8")


def test_record_omits_bundle_facts_when_flashing_did_not_succeed(tmp_path):
    text = _record_with_bundle_facts(tmp_path, "failed")
    assert "bl2_sha256" not in text and "rootfs_bundle_version" not in text, text
    assert "gd32_dp_id" in text          # facts observed on the unit still land


def test_record_writes_bundle_facts_after_successful_flashing(tmp_path):
    text = _record_with_bundle_facts(tmp_path, "done")
    assert "bl2_sha256" in text and "rootfs_bundle_version: som-9.9.9" in text, text


def _record_after_supersession(tmp_path, old_sha, version="som-9.9.9", groups=None, cur_steps=None):
    ctx = _ctx(tmp_path, execute=True)
    cat = dict(CATALOGUE["keys"], **{k: {"group": "firmware", "source": "", "mode": "auto",
                                        "ship_required": False}
                                    for k in ("bl2_sha256", "rootfs_bundle_version")})
    (ctx.ledger_root / "schema" / "v2n.keys.yaml").write_text(
        yaml.safe_dump({"schema": 1, "family": "v2n", "keys": cat}), encoding="utf-8")
    ev = {"bl2_sha256": "ab" * 32, "rootfs_bundle_version": version}
    def grp(sha, status="done"):
        return {"bundle_sha256": sha, "tool_rev": "oldrev",
                "steps": {n: {"status": status, "at": "2026-09-30T20:42:45Z", "evidence": ev}
                          for n in steps.FLASH_STEPS}}
    ctx.state = {"bundle_sha256": "cur", "steps": cur_steps or {},
                 "superseded": groups(grp) if groups else [grp(old_sha)]}
    ctx.bundle["release_version"] = version
    ctx.bundle["signature"] = {"key_id": "test"}      # a release-signed bundle: no `unsigned:` tag
    steps.run_steps(ctx, only=["record"])
    u = ctx.unit_dir / f"{SERIAL}.unit.yaml"
    return u.read_text(encoding="utf-8") if u.exists() else ""


def test_record_takes_bundle_facts_from_a_tool_rev_only_supersession(tmp_path):
    text = _record_after_supersession(tmp_path, "cur")
    assert "rootfs_bundle_version: som-9.9.9" in text and "bl2_sha256" in text, text


def _no_bundle_facts(text):
    assert "rootfs_bundle_version" not in text and "bl2_sha256" not in text, text


def test_record_ignores_flash_steps_superseded_by_a_different_bundle(tmp_path):
    _no_bundle_facts(_record_after_supersession(tmp_path, "other"))


def test_record_newer_different_bundle_hides_an_older_same_bundle_flash(tmp_path):
    # Y (other bundle) was written AFTER X (current bundle): X's bytes are gone.
    _no_bundle_facts(_record_after_supersession(
        tmp_path, None, groups=lambda g: [g("cur"), g("other")]))


def test_record_current_failed_flash_blocks_the_superseded_fallback(tmp_path):
    _no_bundle_facts(_record_after_supersession(
        tmp_path, "cur", cur_steps={"write_xspi": {"status": "failed"}}))


def test_record_newest_superseded_same_bundle_failed_write_blocks_fallback(tmp_path):
    _no_bundle_facts(_record_after_supersession(
        tmp_path, None, groups=lambda g: [g("cur"), g("cur", "failed")]))


def _record_multi_revision(tmp_path, old_sha):
    ctx = _ctx(tmp_path, execute=True)
    ctx.state = {
        "bundle_sha256": "cur",
        "steps": {"cold_boot_test": {"status": "done", "evidence": {"act88760_gpio4_after_boot": "0x08"}}},
        "superseded": [{"bundle_sha256": old_sha, "tool_rev": "oldrev", "steps": {
            "eeprom_manifest": {"status": "done", "at": "2026-09-30T20:42:45Z",
                                "evidence": {"eeprom_unique_id": "ab12"}},
            "secure_page": {"status": "done", "evidence": {"act88760_gpio4_otp": "0x88"}},
            "gd32_flash": {"status": "skipped", "evidence": {"gd32_dp_id": "0x0be12477"}}}}]}
    steps.run_steps(ctx, only=["record"])
    u = ctx.unit_dir / f"{SERIAL}.unit.yaml"
    return ctx, u.read_text(encoding="utf-8") if u.exists() else ""


def test_record_takes_every_steps_facts_from_a_same_bundle_older_revision(tmp_path):
    ctx, text = _record_multi_revision(tmp_path, "cur")
    for want in ("eeprom_unique_id", "act88760_gpio4_otp", "gd32_dp_id", "act88760_gpio4_after_boot"):
        assert f"{want}:" in text, text
    assert "step eeprom_manifest from superseded run, tool_rev oldrev" in (
        ctx.unit_dir / f"{SERIAL}.md").read_text(encoding="utf-8")
    f = tmp_path / "w.unit.yaml"
    f.write_text(text, encoding="utf-8")
    # only the operator-set disposition may still block; no recorded fact is missing
    assert [r for r in ledger_out.ship_check(ledger_out.read_unit_yaml(f), CATALOGUE["keys"])
            if r.startswith("missing") and "disposition" not in r and "test_functional" not in r] == []


def test_record_ignores_other_bundle_older_revision_for_non_flash_steps(tmp_path):
    _, text = _record_multi_revision(tmp_path, "other")
    assert "eeprom_unique_id" not in text and "act88760_gpio4_otp" not in text, text


def test_probe_satisfied_gd32_flash_records_dp_id(tmp_path):
    fw = _gd32_fw(tmp_path)
    mem = {a: (fw / n).read_bytes() for n, a, _k in steps.GD32_IMAGES}
    ctx = _ctx(tmp_path, bench=_bench(probe=FakeProbe(memory=mem)), gd32_fw=fw)
    r = steps.Gd32Flash().probe(ctx)
    assert isinstance(r, steps.Satisfied) and r.evidence["gd32_dp_id"] == "0x0be12477", r


def test_record_superseded_build_dir_provenance_still_blocks_ship(tmp_path):
    text = _record_after_supersession(tmp_path, "cur", version="build-dir:/x")
    assert "rootfs_bundle_version: build-dir:/x" in text
    f = tmp_path / "written.unit.yaml"
    f.write_text(text, encoding="utf-8")
    unit = ledger_out.read_unit_yaml(f)
    assert unit["disposition"] == "bench-only"       # record's build-dir default
    assert any("unsigned bundle" in r for r in ledger_out.ship_check({**unit, "disposition": "ship"}, {}))



def test_record_merges_evidence_of_steps_done_in_earlier_runs(tmp_path):
    """--only/--from runs: a step finished earlier left its facts as state-file
    evidence; Record folds them in, and this run's facts win on a clash."""
    ctx = _ctx(tmp_path, execute=True)
    ctx.state["steps"] = {
        "gd32_flash": {"status": "done", "evidence": {"gd32_dp_id": "earlier", "act88760_gpio4_otp": "0x08"}},
        "eeprom": {"status": "failed", "evidence": {"act88760_gpio4_workaround": "from-failed"}},
    }
    ctx.facts["act88760_gpio4_otp"] = "0x88"
    steps.run_steps(ctx, only=["record"])
    text = (ctx.unit_dir / f"{SERIAL}.unit.yaml").read_text(encoding="utf-8")
    assert "gd32_dp_id: earlier" in text
    assert "act88760_gpio4_otp: 0x88" in text and "0x08" not in text
    assert "from-failed" not in text


def test_gd32_fw_version_reads_the_version_file(tmp_path):
    fw = _gd32_fw(tmp_path)
    ctx = _ctx(tmp_path, gd32_fw=fw)
    assert steps.Gd32Flash._fw_version(ctx) == {}
    (fw / "VERSION").write_text("0.2.9\n", encoding="utf-8")
    assert steps.Gd32Flash._fw_version(ctx) == {"gd32_fw_version": "0.2.9"}


# --- unit identity: the eMMC CID behind the address must be this serial's --------------------------

CID = "150100464e4d4e414d1234567890ab4f"


def _cid_ctx(tmp_path, monkeypatch, seen, recorded):
    b = _bench()
    b.linux_host = "192.0.2.7"
    ctx = _ctx(tmp_path, bench=b, execute=True)
    if recorded:
        ctx.state = {"steps": {"bootstrap": {"status": "done", "evidence": {"emmc_cid_raw": recorded}}}}
    reads = []
    monkeypatch.setattr(lt, "read_emmc_cid", lambda t: reads.append(t.host) or seen)
    return ctx, reads


def test_need_linux_refuses_a_different_unit_behind_the_address(tmp_path, monkeypatch):
    ctx, _ = _cid_ctx(tmp_path, monkeypatch, "aa" + CID[2:], CID)
    with pytest.raises(steps.Refused) as e:
        ctx.need_linux()
    msg = str(e.value)
    assert "192.0.2.7" in msg and "aa" + CID[2:] in msg and CID in msg and SERIAL in msg


def test_need_linux_proceeds_on_a_matching_cid_and_reads_fresh_every_time(tmp_path, monkeypatch):
    # sysfs form: real last byte; bootstrap form: synthesised end byte, upper case
    ctx, reads = _cid_ctx(tmp_path, monkeypatch, CID, CID[:30].upper() + "01")
    assert ctx.need_linux().host == "192.0.2.7"
    ctx.need_linux()
    assert reads == ["192.0.2.7", "192.0.2.7"]       # no cache: two calls, two reads


def test_need_linux_proceeds_on_first_contact_without_reading_the_cid(tmp_path, monkeypatch):
    ctx, reads = _cid_ctx(tmp_path, monkeypatch, "00" * 16, None)
    assert ctx.need_linux().host == "192.0.2.7" and reads == []


def test_identity_of_the_parse_cid_output_matches_sysfs(tmp_path, monkeypatch):
    from provision import scif_writer as sw
    from tests.scripts.test_provision_scif_writer import CID_OUT

    rec = sw.parse_cid(CID_OUT)["emmc_cid_raw"]
    sysfs = rec[:30] + "00"                          # a host driver that drops CRC7 + end bit
    ctx, _ = _cid_ctx(tmp_path, monkeypatch, sysfs, rec)
    assert ctx.need_linux() is not None


def test_recorded_cid_survives_a_superseded_state_and_the_unit_yaml(tmp_path, monkeypatch):
    ctx, _ = _cid_ctx(tmp_path, monkeypatch, "aa" + CID[2:], None)
    ctx.state = {"steps": {}, "superseded": [
        {"steps": {"bootstrap": {"status": "done", "evidence": {"emmc_cid_raw": CID}}}}]}
    with pytest.raises(steps.Refused):
        ctx.need_linux()
    ctx.state = {"steps": {}}
    assert ctx.recorded_cid() == ""
    ctx.unit_dir.mkdir(parents=True, exist_ok=True)
    (ctx.unit_dir / f"{SERIAL}.unit.yaml").write_text(f"emmc_cid_raw: {CID}\n", encoding="utf-8")
    assert ctx.recorded_cid() == CID
    with pytest.raises(steps.Refused):
        ctx.need_linux()


def test_secure_page_lock_rechecks_identity_right_before_the_write(tmp_path, monkeypatch):
    board = Board()
    ctx = _lock_ready(tmp_path / "x", board)
    calls = []
    monkeypatch.setattr(type(ctx), "need_linux", lambda self: calls.append(board.lock) or self.linux)
    assert steps.run_steps(ctx, steps=[steps.SecurePageLock])[0].status == "done"
    assert calls == [0xFD]                            # checked while still unlocked, before the lock


def test_secure_page_lock_refused_when_the_unit_changed(tmp_path, monkeypatch):
    board = Board()
    ctx = _lock_ready(tmp_path / "x", board)
    monkeypatch.setattr(type(ctx), "need_linux",
                        lambda self: (_ for _ in ()).throw(steps.Refused("another unit")))
    assert steps.run_steps(ctx, steps=[steps.SecurePageLock])[0].status != "done"
    assert board.lock == 0xFD


def test_accept_cid_change_overrides_only_a_differing_recorded_cid(tmp_path, monkeypatch):
    other = "aa" + CID[2:]
    ctx, _ = _cid_ctx(tmp_path, monkeypatch, other, CID)
    ctx.accept_cid_change = "eMMC replaced"
    ctx.need_linux()
    assert [o["gate"] for o in ctx.state["overrides"]] == ["emmc_cid_change"]
    assert ctx.recorded_cid() == other
    ctx.need_linux()                                  # anchor adopted: now matches, no new override
    assert len(ctx.state["overrides"]) == 1
    first, _ = _cid_ctx(tmp_path / "f", monkeypatch, other, None)
    first.accept_cid_change = "first"
    first.need_linux()
    assert not first.state.get("overrides") and first.recorded_cid() == other


def test_detect_in_uboot_then_bootstrap_is_not_refused(tmp_path, monkeypatch):
    b = _bench(console=FakeConsole([]))
    b.linux_host = "192.0.2.7"
    ctx = _ctx(tmp_path, bench=b, execute=True)
    monkeypatch.setattr(lt.LinuxTarget, "run", lambda self, cmd, **kw: lt.CmdResult(255, "", "no route"))
    assert "silent" in steps.Detect().run(ctx).detail
    assert ctx.mutate("anything", lambda: "ran") == "ran"
    dry = _ctx(tmp_path / "d", bench=_bench(console=FakeConsole([])))
    assert steps.Bootstrap().run(dry).status != "failed"


def test_detect_then_bootstrap_cycles_power_exactly_once(tmp_path, monkeypatch):
    from provision import scif_writer as sw
    banner = "SCI Download mode (Normal SCI boot)\r\n-- Load Program to SRAM ---------------\r\n\r\n>"
    b = _bench(console=FakeConsole([(None, banner)]))
    (tmp_path / "w.mot").write_bytes(b"S0030000FC")
    b.scif["flash_writer"] = tmp_path / "w.mot"
    ctx = _ctx(tmp_path, bench=b, execute=True)
    for fn in ("_stream", "em_w", "em_secsd", "em_dcid"):
        monkeypatch.setattr(sw, fn, lambda *a, **k: None)
    monkeypatch.setattr(steps.Ctx, "artefact_bytes", lambda self, k: b"x")
    assert steps.Detect().run(ctx).status == "done" and ctx.boot_class == "scif-rom"
    assert steps.Bootstrap().run(ctx).status == "done"
    assert b.power.events == ["off", "on"]


def test_detect_refuses_the_parameter_error_fallback_banner(tmp_path):
    b = _bench(console=FakeConsole([(None, "SCI Download mode (Due to parameter error)\r\n")]))
    ctx = _ctx(tmp_path, bench=b, execute=True)
    res = steps.run_one(steps.Detect(), ctx)
    assert res.status == "failed" and "no valid image" in res.detail


def test_accept_cid_change_adopts_once_then_refuses_another_swap(tmp_path, monkeypatch):
    other = "aa" + CID[2:]
    ctx, _ = _cid_ctx(tmp_path, monkeypatch, other, CID)
    ctx.accept_cid_change = "eMMC replaced"
    ctx.need_linux()                                  # adopts `other`
    third = "bb" + CID[2:]
    monkeypatch.setattr(lt, "read_emmc_cid", lambda t: third)
    with pytest.raises(steps.Refused):                # a second swap in the same run is not adopted
        ctx.need_linux()


def test_census_after_gd32_flash_keeps_the_early_otp_evidence(tmp_path):
    """gd32_flash runs before census: its volatile 0x08 write must not make census
    record OTP 0x08 / workaround none over the 0x88 / provision (volatile) it recorded."""
    board = Board(act_0x10=0x88)
    ctx = _ctx(tmp_path, bench=_bench(), linux=board, gd32_fw=_gd32_fw(tmp_path), execute=True)
    res = steps.run_steps(ctx, only=["gd32_flash", "census"])
    assert board.regs[(8, 0x25, 0x10)] == 0x08                  # census would read the released value
    assert ctx.facts["act88760_gpio4_otp"] == "0x88"
    assert ctx.facts["act88760_gpio4_workaround"] == "provision (volatile 0x08)"
    census = next(r for r in res if r.name == "census")
    assert "act88760_gpio4_otp" not in census.evidence


# --- review round: identity on every attach, running entries, precedence, family ---------------

def _ip_console():
    return FakeConsole([(r"^ip -4 -o addr", "ip -4 -o addr show scope global\r\n"
                         "2: eth0    inet 10.0.0.2/24 brd x scope global eth0\n")])


def test_connect_linux_refuses_a_different_unit_behind_the_rediscovered_host(tmp_path, monkeypatch):
    ctx, _ = _cid_ctx(tmp_path, monkeypatch, "aa" + CID[2:], CID)
    ctx.bench.console = _ip_console()
    with pytest.raises(steps.Refused, match="eMMC CID"):
        steps.connect_linux(ctx, force=True, rediscover=True)


def test_mac_change_flag_makes_every_later_attach_discover_instead_of_using_the_pin(tmp_path, monkeypatch):
    ctx, reads = _cid_ctx(tmp_path, monkeypatch, CID, CID)
    ctx.bench.console = _ip_console()           # DHCP answers 10.0.0.2; bench.yaml pins 192.0.2.7
    ctx.rediscover_host = True
    assert ctx.pinned_host is None
    steps.connect_linux(ctx, force=True)           # no explicit rediscover: the flag decides
    assert ctx.linux.host == "10.0.0.2" and reads == ["10.0.0.2"]


def test_eeprom_manifest_sets_the_rediscover_flag(tmp_path, monkeypatch):
    board = Board(xspi_bl2=BL2, xspi_fip=FIP)
    board.host = "10.0.0.2"
    console = _login_console()
    bench = _bench(console=console)
    bench.power.on_hook = lambda: console.feed("NOTICE:  BL2: v2.10\n\ne1m login: ")
    ctx = _ctx(tmp_path, bench=bench, linux=board, execute=True)
    steps.run_steps(ctx, only=["eeprom_manifest"])
    assert ctx.rediscover_host is True


def test_a_running_entry_is_saved_before_the_step_runs_and_blocks_the_superseded_fallback(tmp_path):
    class Boom(steps.Step):
        name = "census"
        always_run = True

        def run(self, ctx):
            assert ctx.state["steps"]["census"]["status"] == "running"
            assert json.loads(ctx.state_path.read_text(encoding="utf-8"))["steps"]["census"]["status"] == "running"
            raise KeyboardInterrupt            # killed mid-step: nothing after run_one executes
    ctx = _ctx(tmp_path, execute=True)
    ctx.state = {"bundle_sha256": "cur", "steps": {}, "superseded": [{
        "bundle_sha256": "cur", "tool_rev": "old",
        "steps": {"census": {"status": "done", "evidence": {"eeprom_unique_id": "ab12"}}}}]}
    with pytest.raises(KeyboardInterrupt):
        steps.run_steps(ctx, steps=[Boom])
    steps.run_steps(ctx, only=["record"])
    u = ctx.unit_dir / f"{SERIAL}.unit.yaml"
    assert "eeprom_unique_id" not in (u.read_text(encoding="utf-8") if u.exists() else "")


def test_record_newest_group_wins_on_a_shared_key(tmp_path):
    ctx = _ctx(tmp_path, execute=True)
    ctx.state = {"bundle_sha256": "cur",
                 "steps": {"cold_boot_test": {"status": "done", "evidence": {"act88760_gpio4_otp": "0x08"}}},
                 "superseded": [{"bundle_sha256": "cur", "tool_rev": "old", "steps": {
                     "secure_page": {"status": "done", "evidence": {"act88760_gpio4_otp": "0x88"}}}}]}
    steps.run_steps(ctx, only=["record"])
    assert "act88760_gpio4_otp: 0x08" in (ctx.unit_dir / f"{SERIAL}.unit.yaml").read_text(encoding="utf-8")


def test_record_ship_check_uses_the_preset_family_not_the_bundle_field(tmp_path):
    ctx = _ctx(tmp_path, execute=True)             # preset is a DEEPX (v2n-m1) SKU
    cat = {**CATALOGUE["keys"], "dxm1_fw_version": {
        "group": "dxm1", "source": "", "mode": "auto", "ship_required": False,
        "ship_required_for": ["v2n-m1"]}}
    (ctx.ledger_root / "schema" / "v2n.keys.yaml").write_text(
        yaml.safe_dump({"schema": 1, "family": "v2n", "keys": cat}), encoding="utf-8")
    ctx.bundle["family"] = "v2n"                   # a wrong/stale bundle field must not hide DX-M1
    res = steps.run_steps(ctx, only=["record"])
    assert "dxm1_fw_version" in res[-1].detail


# --- write_cm33 -----------------------------------------------------------------------------

CM33 = b"\0" * 0x3000 + (0x08100000).to_bytes(4, "little") + (0x08003101).to_bytes(4, "little") + b"\x44" * 5000


def _cm33_ctx(tmp_path, board, **kw):
    bdir, b = _bundle(tmp_path)
    (bdir / "artifacts" / "cm33.bin").write_bytes(CM33)
    b["components"].append({"role": "cm33", "file": "artifacts/cm33.bin", "sha256": hashlib.sha256(CM33).hexdigest(),
                            "size_bytes": len(CM33), "flash_target": "xspi:mtd1"})
    return _ctx(tmp_path, bundle=(bdir, b), bench=_bench(), linux=board, **kw)


def test_write_cm33_is_skipped_without_a_cm33_component(tmp_path):
    board = WritableBoard(xspi_bl2=BL2, xspi_fip=FIP)
    res = steps.run_steps(_ctx(tmp_path, bench=_bench(), linux=board, execute=True), only=["write_cm33"])
    assert res[-1].status == "skipped" and res[-1].detail == "bundle has no cm33 component"
    assert not any("flash_erase" in c for c in board.commands)
    assert steps.STEP_NAMES.index("write_cm33") == steps.STEP_NAMES.index("write_xspi") + 1
    assert "write_cm33" in steps.FLASH_STEPS


def test_write_cm33_writes_at_the_region_and_is_satisfied_afterwards(tmp_path):
    board = WritableBoard(xspi_bl2=BL2, xspi_fip=FIP)
    board.files["/dev/mtd1"] = board.files["/dev/mtd1"].ljust(0x200000, b"\xff")
    ctx = _cm33_ctx(tmp_path, board, execute=True)
    res = steps.run_steps(ctx, only=["write_cm33"])
    assert res[-1].status == "done", res[-1].detail
    assert res[-1].evidence["xspi_cm33_md5"] == hashlib.md5(CM33).hexdigest()
    assert res[-1].evidence["xspi_cm33_size"] == str(len(CM33))
    assert f"flash_erase /dev/mtd1 {gates.CM33_REGION_OFFSET} 1" in board.commands
    assert board.files["/dev/mtd1"][gates.CM33_REGION_OFFSET:][:len(CM33)] == CM33
    assert board.files["/dev/mtd1"][:len(FIP)] == FIP                      # the FIP is untouched
    board.commands.clear()
    again = steps.run_steps(ctx, only=["write_cm33"])
    assert again[-1].status == "skipped" and not any("flash_erase" in c for c in board.commands)


def test_fip_write_leaves_the_cm33_region_untouched(tmp_path):
    board = WritableBoard(xspi_bl2=BL2, xspi_fip=OLD_FIP)
    mark = b"\xc3" * 0x1000
    board.files["/dev/mtd1"] = OLD_FIP.ljust(gates.CM33_REGION_OFFSET, b"\xff") + mark
    ctx = _ctx(tmp_path, bench=_bench(), linux=board, execute=True)
    res = steps.run_steps(ctx, only=["write_xspi"])
    assert res[-1].status == "done", res[-1].detail
    assert board.files["/dev/mtd1"][:len(FIP)] == FIP
    assert board.files["/dev/mtd1"][gates.CM33_REGION_OFFSET:] == mark
    blocks = int(next(c for c in board.commands if c.startswith("flash_erase /dev/mtd1 ")).split()[-1])
    assert blocks * 65536 <= gates.CM33_REGION_OFFSET                       # the erase stops below the region


@pytest.mark.parametrize("word,why", [("0X3e06", "debug mode"), ("0X3c05", "emmc"), ("0X3806", "boot_cpu=cm33")])
def test_cold_boot_refuses_a_wrong_boot_strap_word(tmp_path, word, why):
    board = Board(act_0x10=0x08)
    board.host = "10.0.0.2"
    board._answer_orig = board._answer
    board._answer = lambda cmd: (0, _everyone_acks()) if cmd.startswith("i2cdetect") else board._answer_orig(cmd)
    console = _login_console()
    bench = _bench(console=console)
    bench.power.on_hook = lambda: console.feed(
        f"NOTICE:  BL2: v2.10\nNOTICE:  BL2: SYS_LSI_MODE: {word}\nDRAM:  3.9 GiB\n"
        f"{gates.RAIL_PG}\n\ne1m login: ")
    ctx = _ctx(tmp_path, bench=bench, linux=board, execute=True, cold_cycles=1)
    cb = steps.run_steps(ctx, only=["cold_boot_test"], force=["cold_boot_test"])[-1]
    assert cb.status != "done" and "not the expected boot mode" in cb.detail, cb.detail
    assert (ledger_out.DEBUG_MODE_REASON in cb.detail) == (why == "debug mode")
    if why == "boot_cpu=cm33":
        assert why in cb.detail


def test_cold_boot_without_a_boot_strap_description_is_a_problem_not_a_crash(tmp_path):
    board = Board(act_0x10=0x08)
    board.host = "10.0.0.2"
    board._answer_orig = board._answer
    board._answer = lambda cmd: (0, _everyone_acks()) if cmd.startswith("i2cdetect") else board._answer_orig(cmd)
    console = _login_console()
    bench = _bench(console=console)
    bench.power.on_hook = lambda: console.feed(
        f"NOTICE:  BL2: v2.10\nNOTICE:  BL2: SYS_LSI_MODE: 0X3c06\nDRAM:  3.9 GiB\n"
        f"{gates.RAIL_PG}\n\ne1m login: ")
    ctx = _ctx(tmp_path, bench=bench, linux=board, execute=True, cold_cycles=1)
    ctx.preset = {**ctx.preset, "silicon": "renesas:rzv2n:nonexistent"}
    cb = steps.run_steps(ctx, only=["cold_boot_test"], force=["cold_boot_test"])[-1]
    assert cb.status != "done" and "not judged" in cb.detail, cb.detail

def test_clkgen_verify_without_a_boot_capture_is_not_verified_rather_than_failed(tmp_path):
    board = Board()
    image = bytearray(lt.CLKGEN_OTP_IMAGE)
    for reg, val in lt.CLKGEN_FIXUP_REGS.items():         # the U-Boot-fixed values (#2293, #2686)
        image[reg] = val
    for reg, val in enumerate(image):
        board.regs[(8, 0x69, reg)] = val
    ctx = _ctx(tmp_path, bench=_bench(), linux=board, execute=True)
    ctx.boot_text = ""                                    # --only run: no cold boot in this process
    r = steps.run_steps(ctx, only=["clkgen_verify"])[-1]
    assert r.status == "skipped" and "not verified: no boot console captured in this run" in r.detail
    ctx.boot_text = "NOTICE:  BL2: v2.10\nALP: 5L35023B clock: success\n"
    assert steps.run_steps(ctx, only=["clkgen_verify"])[-1].status == "done"


def test_need_linux_discovers_the_host_over_the_console_when_none_is_pinned(tmp_path, monkeypatch):
    monkeypatch.setattr(steps, "PROBE_UNKNOWN_CONSOLE", True)
    ctx = _ctx(tmp_path, bench=_bench(FakeConsole([(r"", "")])), execute=True)    # no bench.yaml linux.host
    calls = []
    monkeypatch.setattr(steps, "console_login_ctx", lambda c, **k: calls.append("login"))
    monkeypatch.setattr(steps, "connect_linux",
                        lambda c, force=False, **k: calls.append("connect") or setattr(c, "linux", FakeLinux()))
    assert ctx.need_linux() is not None and calls == ["login", "connect"]


# --- sd_out_emmc_boot (#2697) ---------------------------------------------------------------

def _sd_out(tmp_path, monkeypatch, roots, execute=True):
    log: list[str] = []
    it = iter(roots)
    monkeypatch.setattr(steps.lt, "root_device", lambda t: next(it))
    monkeypatch.setattr(steps.lt, "gd32_sd_out_flag_set", lambda t, bus, addr: log.append("flag") or 1)
    monkeypatch.setattr(steps.lt, "gd32_boot_config", lambda t, bus, f=None, addr=0x70: log.append("get") or 1)
    monkeypatch.setattr(steps.lt, "sdio_mux_set", lambda t, connected: log.append(f"mux {connected}"))
    monkeypatch.setattr(steps, "cold_boot_phy_retry", lambda ctx, ev: log.append("cold") or "")
    ctx = _ctx(tmp_path, bench=_bench(), linux=Board(), execute=execute)
    return ctx, log


def test_sd_out_flags_cold_boots_into_emmc_then_drives_the_mux(tmp_path, monkeypatch):
    ctx, log = _sd_out(tmp_path, monkeypatch, ["/dev/mmcblk1p2", "/dev/mmcblk0p2"])
    res = steps.SdOutEmmcBoot().run(ctx)
    assert res.status == "done"
    assert log == ["flag", "cold", "mux False", "get"]              # flag before the cut, mux after


def test_sd_out_refuses_when_the_sd_is_still_the_root_after_the_cold_cycle(tmp_path, monkeypatch):
    ctx, log = _sd_out(tmp_path, monkeypatch, ["/dev/mmcblk1p2", "/dev/mmcblk1p2"])
    with pytest.raises(steps.Refused, match="still the microSD"):
        steps.SdOutEmmcBoot().run(ctx)
    assert "mux False" not in log


def test_sd_out_on_an_emmc_root_still_sets_the_flag_but_skips_the_cold_cycle(tmp_path, monkeypatch):
    ctx, log = _sd_out(tmp_path, monkeypatch, ["/dev/mmcblk0p2"])
    steps.SdOutEmmcBoot().run(ctx)
    assert log == ["flag", "mux False", "get"]


def test_sd_out_dry_run_touches_nothing(tmp_path, monkeypatch):
    ctx, log = _sd_out(tmp_path, monkeypatch, [], execute=False)
    steps.SdOutEmmcBoot().run(ctx)
    assert log == [] and any("WOULD" in x for x in ctx.plan_log)


@pytest.mark.parametrize("size,blocked", [(16 << 20, "too small"), (32 << 20, None), (128 << 20, None),
                                          ("unread (no valid SFDP table in sysfs)", "size not read")],
                         ids=["16MiB", "32MiB", "128MiB", "unread"])
def test_record_ship_check_holds_the_preset_xspi_minimum(tmp_path, size, blocked):
    """The catalogue does not list the key: record still writes it and judges it."""
    ctx = _ctx(tmp_path, execute=True)
    ctx.state["steps"] = {"census": {"status": "done", "evidence": {"xspi_size_bytes": str(size)}}}
    detail = steps.run_steps(ctx, only=["record"])[-1].detail
    assert f"xspi_size_bytes: {size}" in (ctx.unit_dir / f"{SERIAL}.unit.yaml").read_text(encoding="utf-8")
    reason = [r for r in detail.split("; ") if r.startswith("xspi_size_bytes:")]
    assert (blocked in reason[0]) if blocked else not reason, detail
