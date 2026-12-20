# SPDX-License-Identifier: Apache-2.0
"""
Unit tests for scripts/alp_orchestrate/ -- security.psa: TF-M app-image
Kconfig emission (emit_tfm_conf(), #3217) + cross-field validation (v0.6).

Split out of the orchestrator test suite as part of issue #460 / #673
Phase 3 (module-size reduction).

Run locally:

    python -m pytest tests/scripts/test_orchestrate_security.py -v
"""

from __future__ import annotations

import shutil
import sys
import textwrap
from pathlib import Path

import pytest
import yaml

sys.path.insert(0, str(Path(__file__).resolve().parent))

from _orchestrate_support import REPO, V2N_HAPPY, _write_board  # noqa: E402

from alp_orchestrate import (                       # noqa: E402
    OrchestratorError,
    emit_tfm_conf,
    load_board_yaml,
)
from alp_orchestrate.buildplan import _shared_artefacts  # noqa: E402
from alp_orchestrate.kconfig import _slice_alp_conf  # noqa: E402
from alp_orchestrate.secure import (  # noqa: E402
    is_nonsecure_board_target,
    tfm_host_cores,
)
from alp_orchestrate.validate import _validate_consistency  # noqa: E402


# ---------------------------------------------------------------------
# security.psa: emit + cross-field validation (v0.6)
# ---------------------------------------------------------------------


_AEN301_SECURITY_HAPPY = """
name: test-aen301-security
som:
  sku: E1M-AEN301

cores:
  m55_hp:
    os: zephyr
    app: ./m55_hp
  m55_he:
    os: zephyr
    app: ./m55_he

storage:
  - name: psa_its
    size_kib: 64
    fs: raw
    flash_device: mram_main
  - name: psa_ps
    size_kib: 64
    fs: raw
    flash_device: mram_main

security:
  psa:
    persistent_slots: 32
    its_storage: psa_its
    ps_storage: psa_ps
    tfm: false
    attestation_root: tfm_internal
"""


def _tfm_on_ns(project, core: str = "m55_hp"):
    """Turn `tfm` on and move @p core to a `/ns` variant of its board
    target, in memory.  No E1M board target has a `/ns` variant (#3217),
    so this is the only way to reach the TF-M emit path."""
    project.security["psa"]["tfm"] = True
    project.cores[core].board = f"{project.cores[core].board}/ns"
    return project


# Every symbol emit_tfm_conf may write, each one defined by Zephyr v4.5.0's
# modules/trusted-firmware-m/Kconfig.tfm (BUILD_WITH_TFM + the
# TFM_CMAKE_BUILD_TYPE choice).
_TFM_DEFINED_SYMBOLS = {
    "CONFIG_BUILD_WITH_TFM",
    "CONFIG_TFM_CMAKE_BUILD_TYPE_RELEASE",
    "CONFIG_TFM_CMAKE_BUILD_TYPE_DEBUG",
    "CONFIG_TFM_CMAKE_BUILD_TYPE_MINSIZEREL",
}


def _assigned_symbols(text: str) -> set[str]:
    return {ln.split("=", 1)[0] for ln in text.splitlines()
            if ln and not ln.startswith("#")}


def test_emit_tfm_conf_happy_path(tmp_path: Path) -> None:
    """#3217: on a `/ns` target, `tfm: true` emits CONFIG_BUILD_WITH_TFM=y
    and nothing Zephyr v4.5.0 does not define -- no SB_CONFIG_TFM*, no
    CONFIG_PSA_CRYPTO_*, no CONFIG_ALP_SDK_PSA_ATTESTATION_*."""
    path = _write_board(tmp_path, _AEN301_SECURITY_HAPPY)
    project = _tfm_on_ns(load_board_yaml(path))
    out = emit_tfm_conf(project)

    assert "CONFIG_BUILD_WITH_TFM=y" in out
    assert _assigned_symbols(out) <= _TFM_DEFINED_SYMBOLS
    assert "SB_CONFIG" not in out
    # No boot.build_type -> Zephyr's choice default stays.
    assert "TFM_CMAKE_BUILD_TYPE" not in out


def test_emit_tfm_conf_absent_emits_nothing(tmp_path: Path) -> None:
    """No security.psa: block -> empty string."""
    path = _write_board(tmp_path, V2N_HAPPY)
    project = load_board_yaml(path)
    assert emit_tfm_conf(project) == ""


def test_emit_tfm_conf_tfm_false_emits_nothing(
    tmp_path: Path,
) -> None:
    """`security.psa:` block present but `tfm: false` -> empty.

    PSA Crypto runs non-secure-only (mbedTLS) -- no TF-M image.
    """
    body = """
        name: test-aen301-no-tfm
        som:
          sku: E1M-AEN301
        cores:
          m55_hp:
            os: zephyr
            app: ./m55_hp
        security:
          psa:
            persistent_slots: 8
            tfm: false
    """
    path = _write_board(tmp_path, body)
    project = load_board_yaml(path)
    assert emit_tfm_conf(project) == ""
    assert "BUILD_WITH_TFM" not in _slice_alp_conf(
        project, project.cores["m55_hp"])


@pytest.mark.parametrize("sku,core", [
    ("E1M-AEN301", "m55_hp"),
    ("E1M-AEN801", "m55_hp"),
    ("E1M-V2N101", "m33_sm"),
])
def test_security_psa_tfm_refused_without_ns_target(
    tmp_path: Path, sku: str, core: str,
) -> None:
    """#3217: no E1M board target has a `/ns` variant, and Zephyr v4.5.0
    builds TF-M only from a non-secure app image -- `tfm: true` must be
    refused at load time, naming the targets, instead of building
    firmware with no secure image."""
    path = _write_board(tmp_path, f"""
        name: test-tfm-refused
        som:
          sku: {sku}
        cores:
          {core}:
            os: zephyr
            app: ./{core}
        security:
          psa:
            tfm: true
    """)
    with pytest.raises(OrchestratorError) as excinfo:
        load_board_yaml(path)
    msg = str(excinfo.value)
    assert "security.psa.tfm: true" in msg
    assert "/ns" in msg
    assert sku in msg
    assert f"{core}: " in msg


def test_security_psa_tfm_accepted_on_ns_target(tmp_path: Path) -> None:
    """The validator passes once a Zephyr core sits on a `/ns` target, and
    only that core's alp.conf gains CONFIG_BUILD_WITH_TFM=y."""
    path = _write_board(tmp_path, _AEN301_SECURITY_HAPPY)
    project = _tfm_on_ns(load_board_yaml(path))
    _validate_consistency(project)
    assert tfm_host_cores(project) == ["m55_hp"]
    assert "CONFIG_BUILD_WITH_TFM=y" in _slice_alp_conf(
        project, project.cores["m55_hp"])
    assert "BUILD_WITH_TFM" not in _slice_alp_conf(
        project, project.cores["m55_he"])


@pytest.mark.parametrize("board,expected", [
    ("mps2/an521/cpu0/ns", True),
    ("alp_e1m_aen801_m55_hp/ae822fa0e5597ls0/rtss_hp", False),
    ("alp_e1m_aen801_m55_hp/ae822fa0e5597ls0/rtss_hp/ns", True),
    ("nsboard", False),
    (None, False),
])
def test_is_nonsecure_board_target(board, expected) -> None:
    assert is_nonsecure_board_target(board) is expected


def test_security_psa_schema_round_trip(tmp_path: Path) -> None:
    """Schema-level: every documented security.psa.* field survives
    the loader and lands in BoardProject.security."""
    path = _write_board(tmp_path, _AEN301_SECURITY_HAPPY)
    project = load_board_yaml(path)
    psa = project.security["psa"]
    assert psa["persistent_slots"] == 32
    assert psa["its_storage"] == "psa_its"
    assert psa["ps_storage"] == "psa_ps"
    assert psa["tfm"] is False
    assert psa["attestation_root"] == "tfm_internal"


def test_security_psa_its_storage_resolves_to_memory_map(
    tmp_path: Path,
) -> None:
    """ITS backing store may reference a SoM memory_map region directly,
    not just a storage[] partition."""
    body = """
        name: test-aen301-its-memmap
        som:
          sku: E1M-AEN301
        cores:
          m55_hp:
            os: zephyr
            app: ./m55_hp
        security:
          psa:
            its_storage: mram_main
            tfm: false
    """
    path = _write_board(tmp_path, body)
    project = load_board_yaml(path)
    assert project.security["psa"]["its_storage"] == "mram_main"


def test_security_psa_its_storage_unknown_reference_rejected(
    tmp_path: Path,
) -> None:
    """Unknown ITS backing-store ref -> OrchestratorError pointing at
    the offending YAML path."""
    body = """
        name: test-aen301-its-bad
        som:
          sku: E1M-AEN301
        cores:
          m55_hp:
            os: zephyr
            app: ./m55_hp
        security:
          psa:
            its_storage: nope_not_a_region
            tfm: true
    """
    path = _write_board(tmp_path, body)
    with pytest.raises(OrchestratorError) as excinfo:
        load_board_yaml(path)
    msg = str(excinfo.value)
    assert "security.psa.its_storage" in msg
    assert "nope_not_a_region" in msg


def test_security_psa_ps_storage_unknown_reference_rejected(
    tmp_path: Path,
) -> None:
    """Same rule for ps_storage when set."""
    body = """
        name: test-aen301-ps-bad
        som:
          sku: E1M-AEN301
        cores:
          m55_hp:
            os: zephyr
            app: ./m55_hp
        security:
          psa:
            its_storage: mram_main
            ps_storage: definitely_missing
            tfm: true
    """
    path = _write_board(tmp_path, body)
    with pytest.raises(OrchestratorError) as excinfo:
        load_board_yaml(path)
    assert "security.psa.ps_storage" in str(excinfo.value)


def _its_ospi0_board(sku: str, tfm: bool = True) -> str:
    return f"""
        name: test-{sku.lower()}-its-ospi0
        som:
          sku: {sku}
        cores:
          m55_hp:
            os: zephyr
            app: ./m55_hp
        security:
          psa:
            its_storage: ospi0
            tfm: {'true' if tfm else 'false'}
    """


def test_security_psa_its_storage_refused_on_unassembled_ospi(
    tmp_path: Path,
) -> None:
    """#2311: E1M-AEN801 declares `ospi0` `assembled: false` -- naming it
    as `security.psa.its_storage:` must be refused with the specific
    "not assembled" reason, not the generic "does not resolve" message,
    and not silently accepted into `CONFIG_PSA_CRYPTO_ITS_BACKING_STORE`."""
    path = _write_board(tmp_path, _its_ospi0_board("E1M-AEN801"))
    with pytest.raises(OrchestratorError) as excinfo:
        load_board_yaml(path)
    msg = str(excinfo.value)
    assert "security.psa.its_storage" in msg
    assert "ospi0" in msg
    assert "E1M-AEN801" in msg
    assert "assembled: false" in msg
    assert "metadata/e1m_modules/E1M-AEN801.yaml" in msg


def _ps_ospi0_board(sku: str) -> str:
    return f"""
        name: test-{sku.lower()}-ps-ospi0
        som:
          sku: {sku}
        cores:
          m55_hp:
            os: zephyr
            app: ./m55_hp
        security:
          psa:
            its_storage: mram_main
            ps_storage: ospi0
            tfm: true
    """


def test_security_psa_ps_storage_refused_on_unassembled_ospi(
    tmp_path: Path,
) -> None:
    """#2311: same guard, `ps_storage` side -- E1M-AEN801 declares
    `ospi0` `assembled: false`, so naming it as `security.psa.ps_storage:`
    must be refused with the specific "not assembled" reason."""
    path = _write_board(tmp_path, _ps_ospi0_board("E1M-AEN801"))
    with pytest.raises(OrchestratorError) as excinfo:
        load_board_yaml(path)
    msg = str(excinfo.value)
    assert "security.psa.ps_storage" in msg
    assert "ospi0" in msg
    assert "E1M-AEN801" in msg
    assert "assembled: false" in msg
    assert "metadata/e1m_modules/E1M-AEN801.yaml" in msg


def test_security_psa_its_storage_accepted_on_assembled_ospi(
    tmp_path: Path,
) -> None:
    """E1M-AEN803 fits `ospi0` (`assembled: true`) -- unaffected."""
    path = _write_board(tmp_path, _its_ospi0_board("E1M-AEN803", tfm=False))
    project = load_board_yaml(path)
    assert project.security["psa"]["its_storage"] == "ospi0"


def test_security_psa_its_storage_accepted_on_optional_ospi(
    tmp_path: Path,
) -> None:
    """E1M-AEN301 declares `ospi0` `assembled: optional` -- `optional`
    is not the literal `False` the guard keys on, so it stays legal."""
    path = _write_board(tmp_path, _its_ospi0_board("E1M-AEN301", tfm=False))
    project = load_board_yaml(path)
    assert project.security["psa"]["its_storage"] == "ospi0"


def test_security_psa_attestation_optiga_rejected_when_som_lacks_it(
    tmp_path: Path,
) -> None:
    """SoM without OPTIGA Trust M -> attestation_root: optiga_trust_m
    must reject with a helpful message.  Every shipping SKU carries
    OPTIGA, so this test stubs a synthetic E1M-AEN301 preset with the
    secure_element field DNI'd to exercise the rejection path."""
    import alp_orchestrate
    meta = tmp_path / "metadata"
    e1m = meta / "e1m_modules"
    socs_alif = meta / "socs" / "alif" / "ensemble"
    schemas = meta / "schemas"
    for d in (e1m, socs_alif, schemas):
        d.mkdir(parents=True)

    real_meta = REPO / "metadata"
    shutil.copy(real_meta / "schemas" / "board.schema.json",
                schemas / "board.schema.json")
    shutil.copy(real_meta / "schemas" / "som-preset-v2.schema.json",
                schemas / "som-preset-v2.schema.json")
    shutil.copy(real_meta / "schemas" / "soc-spec-v1.schema.json",
                schemas / "soc-spec-v1.schema.json")
    real_soc_dir = real_meta / "socs" / "alif" / "ensemble"
    for soc_f in real_soc_dir.iterdir():
        shutil.copy(soc_f, socs_alif / soc_f.name)

    # Synthetic AEN301 variant with OPTIGA explicitly DNI'd.
    preset = yaml.safe_load(
        (real_meta / "e1m_modules" / "E1M-AEN301.yaml").read_text(encoding="utf-8"))
    preset["on_module"].pop("secure_element", None)
    preset["capabilities"].pop("optiga_trust_m", None)
    (e1m / "E1M-AEN301.yaml").write_text(yaml.safe_dump(preset),
                                          encoding="utf-8")

    board_path = tmp_path / "board.yaml"
    board_path.write_text(textwrap.dedent("""
        name: test-no-optiga
        som:
          sku: E1M-AEN301
        cores:
          m55_hp:
            os: zephyr
            app: ./m55_hp
        security:
          psa:
            attestation_root: optiga_trust_m
            tfm: true
    """).lstrip("\n"), encoding="utf-8")

    with pytest.raises(OrchestratorError) as excinfo:
        alp_orchestrate.load_board_yaml(board_path, metadata_root=meta)
    msg = str(excinfo.value)
    assert "attestation_root" in msg
    assert "optiga_trust_m" in msg
    assert "E1M-AEN301" in msg


def test_security_psa_materialise_writes_no_sysbuild_tfm_conf(
    tmp_path: Path,
) -> None:
    """#3217: `_shared_artefacts()` (the single source both the build-plan
    emit and an external materialiser read from) never writes the old
    build/sysbuild/tfm/tfm.conf -- sysbuild never read it.  TF-M rides
    the `/ns` slice's alp.conf instead."""
    path = _write_board(tmp_path, _AEN301_SECURITY_HAPPY)
    project = _tfm_on_ns(load_board_yaml(path))
    build_root = tmp_path / "build"
    shared = dict(_shared_artefacts(project, build_root))

    assert (build_root / "sysbuild" / "tfm" / "tfm.conf") not in shared
    assert not any("tfm" in p.as_posix() for p in shared)


def test_security_psa_build_type_inherits_from_boot(tmp_path: Path) -> None:
    """TF-M build type follows boot.build_type when set."""
    body = """
        name: test-aen301-debug
        som:
          sku: E1M-AEN301
        cores:
          m55_hp:
            os: zephyr
            app: ./m55_hp
        boot:
          method: mcuboot
          build_type: Debug
          signing:
            algorithm: ecdsa_p256
            key_file: keys/dev.pem
        security:
          psa:
            tfm: false
            its_storage: mram_main
    """
    path = _write_board(tmp_path, body)
    project = _tfm_on_ns(load_board_yaml(path))
    out = emit_tfm_conf(project)
    assert "CONFIG_TFM_CMAKE_BUILD_TYPE_DEBUG=y" in out
    assert _assigned_symbols(out) <= _TFM_DEFINED_SYMBOLS



@pytest.mark.parametrize("sku", ["E1M-AEN301", "E1M-AEN401", "E1M-AEN801"])
def test_security_psa_attestation_optiga_follows_population(
    tmp_path: Path, sku: str
) -> None:
    """#2316 / #2958: every E1M-AEN SKU shares one SoM PCB on which the
    OPTIGA (IC1) is DNP, so each names it under `on_module:` but marks its
    i2c_devices entry `assembled: false` -- the loader must refuse an
    optiga_trust_m attestation root on all of them (same class as #2311's
    OSPI guard)."""
    import alp_orchestrate

    board_path = tmp_path / "board.yaml"
    board_path.write_text(textwrap.dedent(f"""
        name: test-optiga-population
        som:
          sku: {sku}
        cores:
          m55_hp:
            os: zephyr
            app: ./m55_hp
        security:
          psa:
            attestation_root: optiga_trust_m
            tfm: true
    """).lstrip("\n"), encoding="utf-8")

    with pytest.raises(OrchestratorError) as excinfo:
        alp_orchestrate.load_board_yaml(board_path, metadata_root=REPO / "metadata")
    msg = str(excinfo.value)
    assert "not assembled" in msg
    assert f"assembled: false in metadata/e1m_modules/{sku}.yaml" in msg


def test_security_psa_attestation_optiga_accepted_when_fitted(
    tmp_path: Path,
) -> None:
    """Accept path: E1M-V2N101 ships OPTIGA fitted (no `assembled: false`,
    `capabilities.optiga_trust_m: true`), so an `optiga_trust_m` attestation
    root loads.  The root has no Kconfig wiring yet (#3217), so the TF-M
    lines name no OPTIGA symbol."""
    path = _write_board(tmp_path, """
        name: test-v2n101-optiga
        som:
          sku: E1M-V2N101
        cores:
          m33_sm:
            os: zephyr
            app: ./m33_sm
        security:
          psa:
            attestation_root: optiga_trust_m
            tfm: false
    """)
    project = load_board_yaml(path)
    assert project.security["psa"]["attestation_root"] == "optiga_trust_m"
    out = emit_tfm_conf(_tfm_on_ns(project, core="m33_sm"))
    assert _assigned_symbols(out) <= _TFM_DEFINED_SYMBOLS
    assert "OPTIGA" not in out


def test_security_psa_surfaces_a_failing_memory_map_resolution(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch,
) -> None:
    """A resolve_memory_map failure is reported as itself, not swallowed
    into an empty map that makes the PSA ref fail as 'does not resolve'."""
    import alp_orchestrate.loader as loader

    def _boom(*_a, **_k):
        raise ValueError("memory_map.yaml is corrupt")

    monkeypatch.setattr(loader, "resolve_memory_map", _boom)
    body = """
        name: test-aen301-its-memmap-boom
        som:
          sku: E1M-AEN301
        cores:
          m55_hp:
            os: zephyr
            app: ./m55_hp
        security:
          psa:
            its_storage: mram_main
            tfm: true
    """
    with pytest.raises(OrchestratorError, match="memory map failed.*corrupt"):
        load_board_yaml(_write_board(tmp_path, body))
