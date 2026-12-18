"""Zephyr 4.5's `menuconfig MBEDTLS` depends on PSA_CRYPTO, so a conf fragment
that sets CONFIG_MBEDTLS=y without CONFIG_PSA_CRYPTO=y is silently dropped and the
app links with no crypto backend (alp-sdk#2995).  Pin the sources that set it."""
import re
import subprocess
from pathlib import Path

import yaml

REPO = Path(__file__).resolve().parents[2]
SET = re.compile(r"^CONFIG_MBEDTLS=y", re.M)
PSA = re.compile(r"^CONFIG_PSA_CRYPTO=y", re.M)


def test_conf_files_that_enable_mbedtls_also_enable_psa_crypto():
    files = subprocess.check_output(
        ["git", "ls-files", "*.conf"], cwd=REPO, encoding="utf-8").split()
    bad = []
    for f in files:
        if f.startswith("tests/fixtures/") or f.startswith("tests/parity/"):
            continue  # generated captures, checked by their own gates
        text = (REPO / f).read_text(encoding="utf-8", errors="replace")
        if SET.search(text) and not PSA.search(text):
            bad.append(f)
    assert not bad, f"CONFIG_MBEDTLS=y without CONFIG_PSA_CRYPTO=y: {bad}"


def test_mbedtls_manifest_emits_psa_crypto_before_mbedtls():
    doc = yaml.safe_load((REPO / "metadata/libraries/mbedtls.yaml").read_text(encoding="utf-8"))
    lines = doc["integration"]["zephyr"]["kconfig"]
    assert lines.index("CONFIG_PSA_CRYPTO=y") < lines.index("CONFIG_MBEDTLS=y")
