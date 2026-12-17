"""dxm1-fw-update: the boot-time DX-M1 firmware updater (#3141).

Runs the shell script against a fake ``dxrt-cli`` and checks when it writes
the firmware, when it leaves it alone, and that a failed write is not
retried on every boot.
"""

import os
import subprocess
import textwrap
from pathlib import Path

import pytest

# The updater runs on the Linux target image; it needs a POSIX sh and coreutils.
pytestmark = pytest.mark.skipif(os.name == "nt", reason="target-side POSIX shell script")

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = (ROOT / "meta-alp-sdk/dynamic-layers/meta-deepx-m1/recipes-firmware/"
          "dx-m1-fw/files/dxm1-fw-update")

FAKE_CLI = textwrap.dedent("""\
    #!/bin/sh
    # Fake dxrt-cli: the running version lives in $FAKE_DIR/running.
    d=$FAKE_DIR
    case "$1" in
    -s) [ -f "$d/running" ] || exit 1
        echo " * FW version          : v$(cat "$d/running") (build: 2.e869969)";;
    -g) echo "Firmware Ver: $(cat "$d/image")-2.e869969";;
    -u) echo u >> "$d/writes"
        [ -f "$d/fail" ] && exit 1
        cp "$d/image" "$d/running";;
    esac
    """)


def run(tmp_path, running, image="2.8.1", fail=False):
    """Run the updater once; return (rc, output, number of -u writes)."""
    fake = tmp_path / "dxrt-cli"
    if not fake.exists():
        fake.write_text(FAKE_CLI, encoding="utf-8")
        fake.chmod(0o755)
        (tmp_path / "fw.bin").write_bytes(b"firmware " + image.encode())
    (tmp_path / "image").write_text(image, encoding="utf-8")
    if running is None:
        (tmp_path / "running").unlink(missing_ok=True)
    elif not (tmp_path / "running").exists() or running != "keep":
        (tmp_path / "running").write_text(running, encoding="utf-8")
    (tmp_path / "fail").unlink(missing_ok=True)
    if fail:
        (tmp_path / "fail").write_text("1", encoding="utf-8")
    (tmp_path / "dxrt0").touch()
    env = dict(os.environ, FAKE_DIR=str(tmp_path), DXM1_FW_CLI=str(fake),
               DXM1_FW_DEV=str(tmp_path / "dxrt0"), DXM1_FW_WAIT_S="1",
               DXM1_FW_IMAGE=str(tmp_path / "fw.bin"),
               DXM1_FW_STATE=str(tmp_path / "state" / "dxm1-fw-update"))
    p = subprocess.run(["sh", str(SCRIPT)], env=env, capture_output=True, text=True, encoding="utf-8")
    writes = tmp_path / "writes"
    n = len(writes.read_text(encoding="utf-8").split()) if writes.exists() else 0
    return p.returncode, p.stdout + p.stderr, n


@pytest.mark.parametrize("running", ["2.8.1", "2.9.0", "3.0.0", "2.10.0"])
def test_current_or_newer_firmware_is_left_alone(tmp_path, running):
    rc, out, writes = run(tmp_path, running)
    assert (rc, writes) == (0, 0), out


@pytest.mark.parametrize("running", ["2.4.0", "2.7.6", "2.8.0", "1.9.9"])
def test_older_firmware_is_updated(tmp_path, running):
    rc, out, writes = run(tmp_path, running)
    assert (rc, writes) == (0, 1), out
    assert (tmp_path / "running").read_text(encoding="utf-8") == "2.8.1"


def test_unreadable_running_version_is_not_written(tmp_path):
    rc, out, writes = run(tmp_path, None)
    assert rc == 1 and writes == 0, out
    assert "cannot read the running" in out


def test_failed_write_is_not_retried_for_the_same_image(tmp_path):
    rc, out, writes = run(tmp_path, "2.4.0", fail=True)
    assert (rc, writes) == (1, 1), out
    rc, out, writes = run(tmp_path, "keep", fail=True)
    assert (rc, writes) == (1, 1), out
    assert "not retrying" in out


def test_new_image_after_a_failure_is_tried_again(tmp_path):
    run(tmp_path, "2.4.0", fail=True)
    (tmp_path / "fw.bin").write_bytes(b"a newer firmware image")
    rc, out, writes = run(tmp_path, "keep", image="2.9.0")
    assert (rc, writes) == (0, 2), out


def test_missing_device_node_fails_instead_of_skipping(tmp_path):
    run(tmp_path, "2.8.1")
    (tmp_path / "dxrt0").unlink()
    env = dict(os.environ, FAKE_DIR=str(tmp_path), DXM1_FW_CLI=str(tmp_path / "dxrt-cli"),
               DXM1_FW_IMAGE=str(tmp_path / "fw.bin"), DXM1_FW_DEV=str(tmp_path / "dxrt0"),
               DXM1_FW_WAIT_S="1", DXM1_FW_STATE=str(tmp_path / "state" / "x"))
    p = subprocess.run(["sh", str(SCRIPT)], env=env, capture_output=True, text=True, encoding="utf-8")
    assert p.returncode == 1 and "not updating" in p.stdout


def test_current_firmware_clears_a_stale_failure_marker(tmp_path):
    run(tmp_path, "2.4.0", fail=True)
    marker = tmp_path / "state" / "dxm1-fw-update.failed"
    assert marker.exists()
    (tmp_path / "running").write_text("2.8.1", encoding="utf-8")
    rc, out, _ = run(tmp_path, "keep")
    assert rc == 0 and not marker.exists(), out
