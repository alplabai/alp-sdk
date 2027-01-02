#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""provision_som.py -- provision one E1M SoM from a Piece-5 release bundle.

Sequence (stop on first failure): validate bundle -> resolve and validate the
HiL spec dir -> flash bl2/fip (xSPI) + system image (eMMC) -> alloc serial +
build the EEPROM manifest -> power-on test -> record to the ledger.

The HiL spec dir is validated before anything is flashed and before a serial is
allocated, so a wrong --carrier cannot consume a manufacturing serial or leave a
written part with no ledger row against it.

Dry-run by DEFAULT; pass --execute to perform real flashing. The ledger steps
are optional (enabled by --ledger-root). See docs/provisioning.md.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
from dataclasses import dataclass, field
from datetime import date
from pathlib import Path

SCRIPTS = Path(__file__).resolve().parent
REPO = SCRIPTS.parent
# scripts/ is NOT a package (no __init__.py); the repo convention is to put
# scripts/ on sys.path and import flash_backends as a top-level package.
sys.path.insert(0, str(SCRIPTS))
import flash_backends as fb
from alp_eth_mac import AlpEthMacError, parse_serial  # noqa: E402

# bundle.json flash_target -> (backend method, xspi partition or None)
_TARGET_BACKEND = {
    "xspi:mtd0": ("renesas_flashwriter_scif", "mtd0"),
    "xspi:mtd1": ("renesas_flashwriter_scif", "mtd1"),
    "emmc": ("yocto_wic_to_sd_or_emmc", None),
}
_FLASH_ORDER = {"bl2": 0, "fip": 1, "system_image": 2}


@dataclass
class Cfg:
    bundle_dir: Path
    execute: bool = False
    serial: str | None = None
    mfg_date: str = ""
    carrier: str = ""
    hil_spec: Path | None = None
    ledger_root: Path | None = None
    som_ledger: Path | None = None
    by: str = "provision_som"
    station: str | None = None
    port: str | None = None
    flash_writer: str | None = None
    emmc_device: str | None = None
    alp_sdk_root: Path | None = None


@dataclass
class Step:
    name: str
    ok: bool
    message: str
    command: list = field(default_factory=list)


def _sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def _component_problems(bundle_dir: Path, doc: dict) -> list[str]:
    """Every component file lies inside the bundle dir and matches the
    declared size_bytes and sha256 (the same checks the V2N flow's
    gates.artefacts makes)."""
    problems: list[str] = []
    root = bundle_dir.resolve()
    for c in doc.get("components", []):
        role, rel = c.get("role"), c.get("file", "")
        path = (bundle_dir / rel).resolve()
        if not path.is_relative_to(root):
            problems.append(f"{role}: {rel} escapes the bundle directory")
        elif not path.is_file():
            problems.append(f"{role}: {rel} missing")
        else:
            size = path.stat().st_size
            if size != c.get("size_bytes"):
                problems.append(f"{role}: size {size} != bundle.json {c.get('size_bytes')}")
            digest = _sha256(path)
            if digest != c.get("sha256"):
                problems.append(f"{role}: sha256 {digest} != bundle.json {c.get('sha256')}")
    return problems


def _validate_bundle(cfg: Cfg):
    bj = cfg.bundle_dir / "bundle.json"
    if not bj.is_file():
        return None, Step("validate", False, f"no bundle.json in {cfg.bundle_dir}")
    proc = subprocess.run(
        [sys.executable, str(SCRIPTS / "check_som_bundle.py"), "--bundle", str(bj)],
        capture_output=True, text=True, encoding="utf-8",
        env={**os.environ, "PYTHONIOENCODING": "utf-8"})
    if proc.returncode != 0:
        return None, Step("validate", False,
                          f"bundle failed schema validation:\n{proc.stdout.strip()}")
    doc = json.loads(bj.read_text(encoding="utf-8"))
    # check_som_bundle.py validates the schema only; it never hashes the
    # component files. Verify each one before anything is flashed, so a
    # truncated, swapped or ../-escaping image cannot reach a flash backend.
    problems = _component_problems(cfg.bundle_dir, doc)
    if problems:
        return None, Step("validate", False,
                          "bundle components failed verification:\n" + "\n".join(problems))
    return doc, Step("validate", True,
                     f"bundle {doc['release_version']} ({doc['status']}) valid")


def _flash(cfg: Cfg, comp: dict) -> Step:
    target = comp["flash_target"]
    spec = _TARGET_BACKEND.get(target)
    if target == "emmc:boot1":
        return Step(f"flash:{comp['role']}", True,
                    "skipped (emmc:boot1 is written by the V2N flow: provision_som.py plan|run)")
    if spec is None:
        return Step(f"flash:{comp['role']}", False, f"no backend for {target}")
    method, partition = spec
    backend = fb.lookup(method)
    if backend is None:
        return Step(f"flash:{comp['role']}", False, f"backend {method} not registered")
    flash_args: dict = {}
    if partition is not None:
        flash_args["flash_partition"] = partition
        if cfg.port:
            flash_args["port"] = cfg.port
        if cfg.flash_writer:
            flash_args["flash_writer"] = cfg.flash_writer
        if cfg.execute:
            flash_args["confirm"] = True
    else:  # emmc / yocto_wic
        flash_args["target"] = cfg.emmc_device or "/dev/<emmc>"
        if cfg.execute:
            flash_args["confirm"] = True
    ctx = fb.FlashContext(
        artefact_path=cfg.bundle_dir / comp["file"], flash_args=flash_args,
        core_id=comp["role"], sku="", sdk_root=cfg.alp_sdk_root, dry_run=not cfg.execute)
    r = backend.flash(ctx)
    return Step(f"flash:{comp['role']}", r.ok, r.message, r.command)


def _alloc_serial(cfg: Cfg, bundle: dict):
    if cfg.serial:
        return cfg.serial, Step("serial", True, f"using provided serial {cfg.serial}")
    if not (cfg.ledger_root and cfg.som_ledger):
        return None, Step("serial", False,
                          "no --serial and no --ledger-root/--som-ledger to alloc from")
    cmd = [sys.executable, str(cfg.som_ledger), "--ledger-root", str(cfg.ledger_root),
           "alloc", "--sku", bundle["sku"]]
    if cfg.mfg_date:
        cmd += ["--date", cfg.mfg_date]
    proc = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8",
                          env={**os.environ, "PYTHONIOENCODING": "utf-8"})
    if proc.returncode != 0:
        return None, Step("serial", False, f"alloc failed: {proc.stderr.strip()}")
    serial = proc.stdout.strip()
    if not serial:
        return None, Step("serial", False, "alloc returned an empty serial")
    return serial, Step("serial", True, f"allocated serial {serial}", cmd)


def _eeprom(cfg: Cfg, bundle: dict):
    """Build the 128-byte manifest (real, host-side). The i2c write+verify is
    HW-gated -- this step only plans it; --execute does not perform it (no
    backend exists to), so the step's message must never vary with
    cfg.execute in a way that implies otherwise."""
    tmp = Path(tempfile.mkdtemp(prefix="provision_"))
    # write-text-newline-exempt: tempdir board.yaml, never in the repo tree
    (tmp / "board.yaml").write_text(
        f"som:\n  sku: {bundle['sku']}\n  hw_rev: {bundle['hw_rev']}\n", encoding="utf-8")
    manifest = tmp / "eeprom-manifest.bin"
    proc = subprocess.run(
        [sys.executable, str(SCRIPTS / "program_eeprom.py"),
         "--board-yaml", str(tmp / "board.yaml"), "--serial", cfg.serial,
         "--mfg-date", cfg.mfg_date, "--output", str(manifest)],
        capture_output=True, text=True, encoding="utf-8",
        env={**os.environ, "PYTHONIOENCODING": "utf-8"})
    if proc.returncode != 0:
        return None, Step("eeprom", False,
                          f"program_eeprom failed: {(proc.stderr or proc.stdout).strip()}")
    plan = ["i2c-write", "bus=RIIC0", "addr=0x50", "offset=0x0",
            f"bytes={manifest.stat().st_size}", "read-back-verify"]
    return manifest, Step(
        "eeprom", True,
        f"built 128-byte manifest for serial {cfg.serial}; RIIC0 @0x50 write + "
        f"read-back-verify is HW-gated -- this script only plans it, in "
        f"dry-run and --execute alike", plan)


def _power_on_test(cfg: Cfg) -> tuple[bool, Step]:
    """Returns (test_ran, step). A skipped test (no --hil-spec/--carrier) is
    not a failure of this *step* -- it's an intentional no-op when nobody
    asked for one -- but the caller must never fold that into "passed": see
    _record's `test_ran`/`test_ok` gate. provision() already validated and
    resolved cfg.hil_spec to an existing absolute directory (before
    flashing or allocating a serial), so by the time this runs it's either
    None (no test wanted) or known-good."""
    if not cfg.hil_spec:
        ledger_note = (" -- ledger records pending-hw, not pass"
                       if cfg.ledger_root and cfg.som_ledger else "")
        return False, Step("test", True,
                          f"no HiL spec configured; power-on test skipped{ledger_note}")
    root = cfg.alp_sdk_root or REPO
    runner = root / "tests" / "hil" / "run_smoke.py"
    mode = [] if cfg.execute else ["--validate"]
    cmd = [sys.executable, str(runner), *mode, str(cfg.hil_spec)]
    proc = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8",
                          env={**os.environ, "PYTHONIOENCODING": "utf-8"})
    ok = proc.returncode == 0
    verb = "ran HiL smoke" if cfg.execute else "validated HiL spec (would run smoke)"
    return True, Step("test", ok, f"{verb} {cfg.hil_spec} rc={proc.returncode}", cmd)


def _record(cfg: Cfg, bundle: dict, manifest: Path, test_ran: bool, test_ok: bool) -> Step:
    """Record the unit in the ledger. This flow emits only `fail` and
    `pending-hw` (#1305); `som_ledger.py` accepts three values:

      * `pass`        -- never from this flow (the EEPROM write is HW-gated).
      * `fail`        -- --execute, a test was configured, it ran, it FAILED.
      * `pending-hw`  -- everything else: dry-run, no test configured, a
                         test skipped under --execute, or a test that
                         passed (the EEPROM write is HW-gated).

    `test_ran` must mean the power-on test was actually configured and
    invoked -- a skipped test is not a passed test (#1276) -- so `test_ok`
    is only consulted for `fail` when `test_ran` is also True.

    This flow never programs the EEPROM (`_eeprom` only builds and plans the
    manifest), so a unit it provisions is never verified end to end: even a
    passing power-on test records `pending-hw`, not `pass`. Only `fail` is
    recorded as such -- a failed test is bad regardless of the EEPROM.

    `cfg.execute` gates `fail`, and that is load-bearing: `_power_on_test` returns `test_ran=True` in a
    dry run too, because it still invokes the runner with `--validate` to
    check the spec. A spec that fails validation on a workstation with no
    board attached is not a unit that failed its power-on test, and must not
    be recorded as one.

    Until #1305 this collapsed `fail` into `pending-hw`, so a unit whose
    power-on test executed and failed was indistinguishable in the ledger
    from a unit never tested -- "not yet verified" and "verified bad" read
    the same. `som_ledger.py` lives in alp-sdk-internal and accepts
    `choices=["pass", "fail", "pending-hw"]`, so the private side takes the
    third value; that was the ordering constraint #1305 named, and it is
    met."""
    if not (cfg.ledger_root and cfg.som_ledger):
        return Step("record", True, "no --ledger-root/--som-ledger; ledger record skipped")
    if cfg.execute and test_ran and not test_ok:
        result = "fail"
    else:
        result = "pending-hw"
    cmd = [sys.executable, str(cfg.som_ledger), "--ledger-root", str(cfg.ledger_root),
           "record", "--sku", bundle["sku"], "--serial", cfg.serial,
           "--family", bundle["family"], "--hw-rev", bundle["hw_rev"],
           "--bundle-version", bundle["release_version"],
           "--bundle-sha256", _sha256(cfg.bundle_dir / "bundle.json"),
           "--mfg-date", cfg.mfg_date, "--eeprom-bin", str(manifest),
           "--test-result", result, "--by", cfg.by]
    if cfg.station:
        cmd += ["--station", cfg.station]
    proc = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8",
                          env={**os.environ, "PYTHONIOENCODING": "utf-8"})
    ok = proc.returncode == 0
    detail = "ok" if ok else (proc.stderr or proc.stdout).strip()
    return Step("record", ok, f"ledger record {cfg.serial} ({result}): {detail}", cmd)


def provision(cfg: Cfg) -> int:
    steps: list[Step] = []

    def done():
        _print(steps, cfg.execute)
        return 0 if all(s.ok for s in steps) else 1

    bundle, sv = _validate_bundle(cfg)
    steps.append(sv)
    if not sv.ok:
        return done()

    # --carrier selects the per-SoM HiL smoke set when --hil-spec isn't given.
    # tests/hil/<dir> is NOT "e1m-"-prefixed (e.g. tests/hil/v2n101-x-evk), even
    # though bundle['sku'] is (e.g. "E1M-V2N101") -- strip it before deriving.
    root = cfg.alp_sdk_root or REPO
    if cfg.hil_spec is None and cfg.carrier:
        sku_dir = bundle["sku"].lower().removeprefix("e1m-")
        cfg.hil_spec = root / "tests" / "hil" / f"{sku_dir}-{cfg.carrier}"

    # Validate the HiL spec dir (derived or given) here, before anything
    # irreversible happens below -- xSPI flashing, allocating a manufacturing
    # serial. Checking this later (inside the test step, after flash+alloc)
    # let a mis-derived --carrier burn an allocated serial with no ledger row
    # ever recorded against it.
    if cfg.hil_spec is not None:
        cfg.hil_spec = cfg.hil_spec if cfg.hil_spec.is_absolute() else root / cfg.hil_spec
        if not cfg.hil_spec.is_dir():
            steps.append(Step("test", False,
                              f"HiL spec dir is not a directory: {cfg.hil_spec}"))
            return done()

    # An explicit --serial must be MAC-derivable (program_eeprom.py refuses
    # anything else) -- check it here, before the xSPI/eMMC flash steps,
    # not at the eeprom step after they have already run.
    if cfg.serial:
        try:
            parse_serial(cfg.serial)
        except AlpEthMacError as e:
            steps.append(Step("serial", False, f"--serial {cfg.serial!r}: {e}"))
            return done()

    bootloader_only = bundle["status"].startswith("bootloader-only")
    image_skipped = False
    for comp in sorted(bundle["components"], key=lambda c: _FLASH_ORDER.get(c["role"], 9)):
        if comp["role"] == "system_image_bmap":       # companion of system_image, never flashed itself
            continue
        if comp["role"] == "system_image" and bootloader_only:
            steps.append(Step("flash:system_image", True, "skipped (bundle is bootloader-only)"))
            image_skipped = True
            continue
        steps.append(_flash(cfg, comp))
        if not steps[-1].ok:
            return done()
    if bootloader_only and not image_skipped:
        steps.append(Step("flash:system_image", True, "skipped (bundle is bootloader-only)"))

    serial, ss = _alloc_serial(cfg, bundle)
    steps.append(ss)
    if not ss.ok:
        return done()
    cfg.serial = serial

    manifest, es = _eeprom(cfg, bundle)
    steps.append(es)
    if not es.ok:
        return done()

    test_ran, ts = _power_on_test(cfg)
    steps.append(ts)
    steps.append(_record(cfg, bundle, manifest, test_ran, ts.ok))
    # _eeprom created a temp dir that held the manifest through _record; clean it.
    if manifest is not None:
        shutil.rmtree(manifest.parent, ignore_errors=True)
    return done()


def _print(steps: list[Step], execute: bool) -> None:
    mode = "EXECUTE" if execute else "DRY-RUN"
    print(f"=== provision_som [{mode}] ===")
    for s in steps:
        mark = "OK  " if s.ok else "FAIL"
        print(f"[{mark}] {s.name}: {s.message}")
        if s.command:
            print(f"        cmd: {' '.join(str(x) for x in s.command)}")
    bad = [s.name for s in steps if not s.ok]
    print(f"--- {'all steps ok' if not bad else 'FAILED at: ' + ', '.join(bad)} ---")


def main() -> int:
    ap = argparse.ArgumentParser(description="Provision one E1M SoM from a Piece-5 bundle.")
    ap.add_argument("--bundle", type=Path, required=True, help="bundle dir (bundle.json + artifacts/)")
    ap.add_argument("--execute", action="store_true", help="actually flash/program (default: dry-run)")
    ap.add_argument("--serial", help="explicit serial; else alloc via --ledger-root")
    ap.add_argument("--mfg-date", default=date.today().isoformat())
    ap.add_argument("--carrier", default="",
                    help="derives --hil-spec as tests/hil/<sku-without-'e1m-'>-<carrier> "
                         "(e.g. sku E1M-V2N101 + --carrier x-evk -> tests/hil/v2n101-x-evk); "
                         "ignored if --hil-spec is given")
    ap.add_argument("--hil-spec", type=Path,
                    help="tests/hil/<board> dir for the power-on test; a relative path "
                         "resolves against --alp-sdk-root (or the repo root), not the "
                         "working directory; a dir that doesn't exist FAILS the step "
                         "(it's not treated as 'no test wanted' -- only omitting both "
                         "--hil-spec and --carrier does that)")
    ap.add_argument("--ledger-root", type=Path, help="enable ledger alloc+record (private)")
    ap.add_argument("--som-ledger", type=Path, help="path to som_ledger.py (private)")
    ap.add_argument("--by", default="provision_som")
    ap.add_argument("--station")
    ap.add_argument("--port", help="serial port for the xSPI Flash Writer")
    ap.add_argument("--flash-writer", help="path to Flash_Writer_SCIF_*.mot")
    ap.add_argument("--emmc-device", help="host block device for the eMMC image (/dev/...)")
    ap.add_argument("--alp-sdk-root", type=Path)
    a = ap.parse_args()
    cfg = Cfg(bundle_dir=a.bundle, execute=a.execute, serial=a.serial, mfg_date=a.mfg_date,
              carrier=a.carrier, hil_spec=a.hil_spec, ledger_root=a.ledger_root,
              som_ledger=a.som_ledger, by=a.by, station=a.station, port=a.port,
              flash_writer=a.flash_writer, emmc_device=a.emmc_device, alp_sdk_root=a.alp_sdk_root)
    return provision(cfg)


# --------------------------------------------------------------------------
# V2N / V2N-M1 flow: plan | run | status (docs/provisioning-v2n.md)
# --------------------------------------------------------------------------

V2N_SUBCOMMANDS = ("plan", "run", "status")


def _v2n_parser() -> argparse.ArgumentParser:
    ap = argparse.ArgumentParser(prog="provision_som.py",
                                 description="V2N / V2N-M1 SoM provisioning (step machine).")
    sub = ap.add_subparsers(dest="cmd", required=True)
    common = argparse.ArgumentParser(add_help=False)
    common.add_argument("--sku", required=True)
    common.add_argument("--ledger-root", type=Path, required=True,
                        help="PRIVATE ledger/ dir (unit.yaml, state.json, schema/)")
    common.add_argument("--serial")
    work = argparse.ArgumentParser(add_help=False)
    src = work.add_mutually_exclusive_group(required=True)
    src.add_argument("--bundle", type=Path, help="release bundle dir (bundle.json + artifacts/)")
    src.add_argument("--build-dir", type=Path,
                     help="unsigned bundle from a deploy dir: bl2_bp_spi*.bin, bl2_bp_mmc*.bin, "
                          "fip*.bin, *.wic.gz (bench use; no bundle.json, no signature)")
    work.add_argument("--bench", type=Path, help="PRIVATE bench.yaml")
    work.add_argument("--tier-markers", type=Path, help="PRIVATE DDR tier markers JSON")
    work.add_argument("--pmic-expect", type=Path,
                      help="PRIVATE expected PMIC registers (YAML or JSON)")
    work.add_argument("--functest-expect", type=Path,
                      help="PRIVATE expected values of functional_test (YAML), merged over "
                           "scripts/provision/functest-expect-v2n.yaml")
    work.add_argument("--flash-writer", type=Path, help="Flash Writer .mot (overrides bench.yaml)")
    work.add_argument("--gd32-fw", type=Path,
                      help="dir with bootloader.bin, ota-meta.bin, slot-a.bin")
    work.add_argument("--no-payload-store", action="store_true",
                      help="do not cache payloads in /var/lib/alp-payload on the provisioning SD's "
                           "root filesystem; push everything over SSH / the console")
    work.add_argument("--hw-rev", metavar="rN",
                      help="this unit's hardware revision key (e.g. r2) when it differs from "
                           "the bundle/preset default; a batch can mix revisions")
    work.add_argument("--mfg-date", type=date.fromisoformat,
                      help="default: Monday of the serial's ISO week (a different date is "
                           "recorded as an override)")
    work.add_argument("--allow-tier-mismatch", metavar="REASON")
    work.add_argument("--sd-removed-by-operator", action="store_true",
                      help="sd_out_emmc_boot: the GD32 cannot hold the SD out (released v0.3.0 answers "
                           "BOOT_CONFIG NOSUPPORT); the operator removed the microSD and the unit already "
                           "booted from the eMMC. Verified (no SD enumerated) and recorded as "
                           "sd_out_method=operator-removed. Without it the tool prompts interactively.")
    work.add_argument("--accept-cid-change", metavar="REASON",
                      help="the unit's eMMC was legitimately replaced: adopt the CID now behind the "
                           "address as this serial's identity (recorded as an override; blocks shipping)")
    work.add_argument("--reprovision-from", type=Path, metavar="MANIFEST")
    work.add_argument("--replace-identity", action="store_true",
                      help="replace an already-committed identity (needs --reprovision-from): the old "
                           "manifest and secure-page blobs are archived as <serial>.manifest.<old-hwrev>-<date>.bin "
                           "/ <serial>.secure-page.<old-hwrev>-<date>.bin and the new ones are promoted")
    work.add_argument("--cold-cycles", type=_positive_int, default=3)
    work.add_argument("--transfer", choices=("sd", "xmodem"), default="sd")
    work.add_argument("--carrier", default="")
    work.add_argument("--hil-spec", type=Path)
    work.add_argument("--station")
    work.add_argument("--by", default="provision_som")
    work.add_argument("--ledger-xlsx", type=Path,
                      help="PRIVATE ledger_xlsx.py (default: <ledger-root>/../scripts/ledger_xlsx.py)")
    work.add_argument("--only", help="STEP[,STEP] (preflight always runs)")
    work.add_argument("--from", dest="start", metavar="STEP")
    work.add_argument("--skip", help="STEP[,STEP]")
    work.add_argument("--linux-host", metavar="HOST",
                      help="sets the target host for this run (overrides bench.yaml linux.host; an EEPROM MAC "
                           "change still forces rediscovery)")
    work.add_argument("--force-step", help="STEP[,STEP]: run even if its probe is satisfied")
    sub.add_parser("plan", parents=[common, work], help="dry run; read-only probes with --bench")
    r = sub.add_parser("run", parents=[common, work], help="dry run unless --execute")
    r.add_argument("--som-ledger", type=Path, help="PRIVATE som_ledger.py (serial alloc)")
    r.add_argument("--execute", action="store_true")
    r.add_argument("--lock", action="store_true",
                   help="ONLY lock the secure page (separate invocation; preconditions + serial retype)")
    st = sub.add_parser("status", parents=[common])
    st.add_argument("--catalogue", type=Path)
    st.add_argument("--bundle", dest="status_bundle", type=Path,
                    help="bundle dir to compare the recorded state against")
    st.add_argument("--require-shippable", action="store_true",
                    help="exit 1 unless the unit is shippable and its state is current")
    return ap


def _bundle_from_build_dir(d: Path) -> dict:
    comps = []
    for role, pat, target in (("bl2", "bl2_bp_spi*.bin", "xspi:mtd0"),
                              ("bl2_mmc", "bl2_bp_mmc*.bin", "emmc:boot1"),
                              ("fip", "fip*.bin", "xspi:mtd1"),
                              ("system_image", "*.wic.gz", "emmc")):
        hits = sorted(d.glob(pat))
        if len(hits) != 1:
            raise ValueError(f"--build-dir: want exactly one {pat}, found {[h.name for h in hits]}")
        comps.append({"role": role, "file": hits[0].name, "sha256": _sha256(hits[0]),
                      "size_bytes": hits[0].stat().st_size, "flash_target": target})
    if len(bm := sorted(d.glob("*.wic.bmap"))) == 1:
        comps.append({"role": "system_image_bmap", "file": bm[0].name, "sha256": _sha256(bm[0]),
                      "size_bytes": bm[0].stat().st_size, "flash_target": "emmc"})
    return {"status": "complete", "release_version": f"build-dir:{d.name}", "components": comps}


def _positive_int(v: str) -> int:
    n = int(v)
    if n < 1:
        raise argparse.ArgumentTypeError(f"must be >= 1 (got {n})")
    return n


def _csv(v: str | None) -> list[str] | None:
    return [x.strip() for x in v.split(",") if x.strip()] if v else None


def _print_results(results, execute: bool) -> None:
    print(f"=== provision_som v2n [{'EXECUTE' if execute else 'DRY-RUN'}] ===")
    for r in results:
        print(f"[{r.status.upper():7}] {r.name}: {r.detail}")
        for c in r.commands:
            print(f"          {c}")
    bad = [r.name for r in results if r.status == "failed"]
    print(f"--- {'FAILED at: ' + ', '.join(bad) if bad else 'no failures'} ---")


def _status(a) -> int:
    from provision import ledger_out, steps
    if not a.serial:
        print("provision_som: status needs --serial", file=sys.stderr)
        return 2
    d = a.ledger_root / a.sku
    state = steps.load_state(d / f"{a.serial}.state.json")
    print(f"=== {a.sku} {a.serial} ===")
    # `run` supersedes a state recorded against another bundle or tool
    # revision and redoes every step (steps.init_state); say so here rather
    # than reporting those steps as done.
    stale = []
    if state.get("steps") and state.get("tool_rev") != steps.tool_rev():
        stale.append(f"tool_rev {state.get('tool_rev')} != current {steps.tool_rev()}")
    if a.status_bundle is not None and state.get("steps"):
        want = _sha256(a.status_bundle / "bundle.json")
        if state.get("bundle_sha256") != want:
            stale.append(f"bundle_sha256 {str(state.get('bundle_sha256'))[:12]} != {want[:12]}")
    if stale:
        print("  STALE (run would redo every step): " + "; ".join(stale))
    for name in steps.STEP_NAMES:
        s = state.get("steps", {}).get(name)
        print(f"  {name:22} {s['status'] + ' ' + s['at'] if s else '-'}")
    for o in state.get("overrides", []):
        print(f"  override {o['gate']}: {o['reason']} ({o['at']})")
    cat = ledger_out.load_catalogue(a.catalogue or a.ledger_root / "schema" / "v2n.keys.yaml")
    import yaml
    preset = yaml.safe_load((REPO / "metadata" / "e1m_modules" / f"{a.sku}.yaml").read_text(encoding="utf-8"))
    blockers = ledger_out.ship_check(ledger_out.read_unit_yaml(d / f"{a.serial}.unit.yaml"), cat,
                                     steps.expected_family(preset), ledger_out.xspi_min_size(preset))
    failed = [n for n, v in state.get("steps", {}).items() if v.get("status") == "failed"]
    print("ship check: " + ("SHIPPABLE" if not blockers and not failed else "blocked"))
    for b in blockers:
        print(f"  - {b}")
    # A blocked ship check is the normal state right after provisioning (the
    # disposition is set later), so it is not an error unless asked for.
    for n in failed:
        print(f"  - step {n} failed in the latest run")
    if a.require_shippable and (blockers or stale or failed):
        return 1
    return 0


def _check_hw_rev(family: str, key: str) -> None:
    """--hw-rev must be a `production` key of the family's hw-revisions.yaml (exact case)."""
    import yaml
    path = REPO / "metadata" / "e1m_modules" / family / "hw-revisions.yaml"
    if not path.is_file():
        raise ValueError(f"no {path.relative_to(REPO).as_posix()} to validate --hw-rev against")
    revs = (yaml.safe_load(path.read_text(encoding="utf-8")) or {}).get("hw_revisions") or {}
    status = (revs.get(key) or {}).get("status")
    if status != "production":
        ok = ", ".join(k for k, v in revs.items() if (v or {}).get("status") == "production")
        raise ValueError(f"--hw-rev {key!r} is {'not a known key' if key not in revs else 'status ' + repr(status)} "
                         f"for family {family}; production keys: {ok}")


def v2n_main(argv: list[str]) -> int:
    import yaml
    from provision import bench as bench_mod
    from provision import functest, gates, steps

    try:
        a = _v2n_parser().parse_args(argv)
    except SystemExit as e:
        return 2 if e.code else 0
    if a.cmd == "status":
        return _status(a)
    execute = a.cmd == "run" and a.execute
    try:
        preset_path = REPO / "metadata" / "e1m_modules" / f"{a.sku}.yaml"
        if not preset_path.is_file():
            raise ValueError(f"no preset {preset_path.name}")
        preset = yaml.safe_load(preset_path.read_text(encoding="utf-8"))
        if a.bundle:
            bundle_dir = a.bundle
            bj = bundle_dir / "bundle.json"
            bundle = json.loads(bj.read_text(encoding="utf-8"))
            bundle_sha = _sha256(bj)
        else:
            bundle_dir = a.build_dir
            bundle = _bundle_from_build_dir(bundle_dir)
            bundle.update(sku=a.sku, family=steps.expected_family(preset),
                          hw_rev=preset.get("default_hw_rev", "r1"))
            bundle_sha = hashlib.sha256(json.dumps(bundle, sort_keys=True).encode()).hexdigest()
        if a.hw_rev:
            _check_hw_rev(steps.expected_family(preset), a.hw_rev)
            bundle = {**bundle, "hw_rev": a.hw_rev}
        markers = json.loads(a.tier_markers.read_text(encoding="utf-8")) if a.tier_markers else None
        regs = yaml.safe_load(a.pmic_expect.read_text(encoding="utf-8")) if a.pmic_expect else None
        expect = functest.load_expect(a.functest_expect)
        if a.cmd == "run" and not a.bench:
            raise ValueError("run needs --bench")
        if a.replace_identity and a.reprovision_from is None:
            raise ValueError("--replace-identity needs --reprovision-from the manifest the EEPROM holds")
        bench = bench_mod.load_bench(a.bench) if a.bench else None
        if bench is not None and a.linux_host:
            bench.linux_host = a.linux_host
        names = (_csv(a.only) or []) + (_csv(a.skip) or []) + (_csv(a.force_step) or [])
        for n in names + ([a.start] if a.start else []):
            if n not in steps.STEP_NAMES:
                raise ValueError(f"unknown step {n!r}; steps: {', '.join(steps.STEP_NAMES)}")
    except (ValueError, OSError, json.JSONDecodeError, yaml.YAMLError) as e:
        print(f"provision_som: {e}", file=sys.stderr)
        return 2

    hil = a.hil_spec
    if hil is None and a.carrier:
        hil = REPO / "tests" / "hil" / f"{a.sku.lower().removeprefix('e1m-')}-{a.carrier}"
    if hil is not None:
        hil = hil if hil.is_absolute() else REPO / hil
        if not hil.is_dir():
            print(f"provision_som: HiL spec dir is not a directory: {hil}", file=sys.stderr)
            return 2

    serial = a.serial
    if not serial:
        som_ledger = getattr(a, "som_ledger", None)
        if not som_ledger:
            if a.cmd == "run":
                print("provision_som: run needs --serial or --som-ledger", file=sys.stderr)
                return 2
            iso = date.today().isocalendar()
            serial = f"{iso.year}W{iso.week:02d}-0001"
            print(f"plan: no --serial; planning as {serial}")
        else:
            proc = subprocess.run([sys.executable, str(som_ledger), "--ledger-root", str(a.ledger_root),
                                   "alloc", "--sku", a.sku], capture_output=True, text=True,
                                  encoding="utf-8", env={**os.environ, "PYTHONIOENCODING": "utf-8"})
            serial = proc.stdout.strip()
            if proc.returncode != 0 or not serial:
                print(f"provision_som: serial alloc failed: {proc.stderr.strip()}", file=sys.stderr)
                return 1
            print(f"{'allocated' if execute else 'would allocate'} serial {serial}")
    try:
        derived = gates.mfg_date_for_serial(serial)
    except ValueError as e:
        print(f"provision_som: {e}", file=sys.stderr)
        return 2

    ctx = steps.Ctx(sku=a.sku, serial=serial, bundle_dir=bundle_dir, bundle=bundle, preset=preset,
                    ledger_root=a.ledger_root, execute=execute, lock=getattr(a, "lock", False),
                    bench=bench, tier_markers=markers, expected_registers=regs, functest_expect=expect,
                    allow_tier_mismatch=a.allow_tier_mismatch,
                    accept_cid_change=a.accept_cid_change,
                    sd_removed_by_operator=a.sd_removed_by_operator, reprovision_from=a.reprovision_from,
                    replace_identity=a.replace_identity,
                    cold_cycles=a.cold_cycles, hil_spec=hil, flash_writer=a.flash_writer,
                    gd32_fw=a.gd32_fw,
                    transfer=a.transfer, station=a.station, by=a.by,
                    payload_store_on=not a.no_payload_store,
                    ledger_xlsx=a.ledger_xlsx,
                    mfg_date_override=a.mfg_date if a.mfg_date and a.mfg_date != derived else None)
    ctx.state = steps.load_state(ctx.state_path)
    steps.init_state(ctx, bundle_sha)
    if ctx.mfg_date_override:
        steps._record_override(ctx, "mfg_date", f"{a.mfg_date} instead of {derived}")
    if execute:
        steps.save_state(ctx.state_path, ctx.state)   # reserves the serial immediately

    if ctx.lock:
        try:
            if bench is not None:
                steps.connect_linux(ctx)
        except bench_mod.BenchError as e:
            print(f"provision_som: {e}", file=sys.stderr)
            return 1
        results = steps.run_steps(ctx, steps=[steps.SecurePageLock])
    else:
        results = steps.run_steps(ctx, only=_csv(a.only), start=a.start, skip=_csv(a.skip),
                                  force=_csv(a.force_step))
    _print_results(results, execute)
    return 1 if any(r.status == "failed" for r in results) else 0


def _robust_output() -> None:
    """Serial text can carry U+FFFD; a cp1252 Windows console must not crash printing it."""
    for stream in (sys.stdout, sys.stderr):
        if reconf := getattr(stream, "reconfigure", None):
            reconf(errors="replace")


def _dispatch() -> int:
    _robust_output()
    if len(sys.argv) > 1 and sys.argv[1] in V2N_SUBCOMMANDS:
        return v2n_main(sys.argv[1:])
    return main()


if __name__ == "__main__":
    sys.exit(_dispatch())
