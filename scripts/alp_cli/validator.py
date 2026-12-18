"""board.yaml validator with rich diagnostics.

Runs three passes:
  1. schema_pass     - JSON Schema violations (codes ALP-B001..B004).
  2. xref_pass       - cross-references to SoM / preset / pad / chip
                       metadata (codes ALP-B005..B009).
  3. compat_pass     - peripherals vs. SoC capability table
                       (codes ALP-B010+).

This module is also the ONE shared board.schema.json implementation:
`load_board_schema()` / `iter_schema_errors()` are consumed by
`scripts/validate_board_yaml.py` (the customer-side pre-flight validation
CLI) and `scripts/alp_orchestrate/` (the plan/emit loader), so the schema
file, draft dialect, and error ordering are decided in exactly one place.
"""

from __future__ import annotations

import json
from pathlib import Path
from typing import Any

import jsonschema
import yaml

from alp_cli.diagnostic import Diagnostic, DiagnosticCollector
from alp_cli.yaml_pos import load_with_positions, node_position
from alp_project_loader import split_silicon_ref
from strict_loaders import fast_safe_load

REPO = Path(__file__).resolve().parents[2]
SCHEMA_PATH = REPO / "metadata" / "schemas" / "board.schema.json"

METADATA = REPO / "metadata"
SOM_DIR = METADATA / "e1m_modules"
PRESET_DIR = METADATA / "boards"
SOC_DIR = METADATA / "socs"
CHIP_DIR = METADATA / "chips"
CAMERA_MODULE_DIR = METADATA / "camera_modules"
ZEPHYR_SHIELD_DIR = REPO / "zephyr" / "boards" / "shields"


def load_board_schema(schema_path: Path | None = None) -> dict[str, Any]:
    """Load board.schema.json (the SDK's copy unless *schema_path* overrides).

    The one place the schema file is resolved + parsed; every validator
    (this module, validate_board_yaml.py, alp_orchestrate) goes through it.
    """
    return json.loads((schema_path or SCHEMA_PATH).read_text(encoding="utf-8"))


def iter_schema_errors(
    data: dict[str, Any], schema_path: Path | None = None
) -> list[jsonschema.ValidationError]:
    """Validate *data* against board.schema.json; errors sorted by path.

    The shared JSON-Schema pass: one schema file, one draft dialect
    (2020-12, matching the schema's own `$schema` declaration), one error
    ordering -- so every consumer reports identical violations.
    """
    validator = jsonschema.Draft202012Validator(load_board_schema(schema_path))
    # Stringify path parts: absolute_path mixes ints (array indices) and
    # strs (keys); a raw list comparison would TypeError across siblings.
    return sorted(validator.iter_errors(data),
                  key=lambda e: [str(p) for p in e.absolute_path])


def validate_board_yaml(
    path: Path, *, metadata_root: Path | None = None
) -> DiagnosticCollector:
    """Validate a board.yaml file. Returns a DiagnosticCollector.

    *metadata_root* overrides the SoM / board-preset / SoC / schema search
    root (default: the repo's own ``metadata/``) -- the same override every
    other validation/build entry point (`alp_orchestrate.load_board_yaml`,
    `alp_project.py --metadata-root`) honours, so a customer's out-of-tree
    metadata copy validates identically everywhere.
    """
    collector = DiagnosticCollector()
    text = path.read_text(encoding="utf-8")
    try:
        data = load_with_positions(text, source=path)
    except Exception as exc:  # YAML parse error
        collector.add(
            Diagnostic(
                severity="error",
                path=path,
                line=1,
                col=1,
                span=1,
                code="ALP-B000",
                message=f"YAML parse error: {exc}",
                hint=None,
            )
        )
        return collector

    root = metadata_root or METADATA
    som_dir = root / "e1m_modules"
    preset_dir = root / "boards"
    soc_dir = root / "socs"
    chip_dir = root / "chips"
    camera_module_dir = root / "camera_modules"
    schema_path = root / "schemas" / "board.schema.json"
    if not schema_path.is_file():
        # Synthetic/partial metadata roots (e.g. test fixtures) may not
        # carry their own schema copy; fall back to the repo's.
        schema_path = SCHEMA_PATH

    _schema_pass(data, path, collector, schema_path=schema_path)
    _xref_pass(data, path, collector, som_dir=som_dir, preset_dir=preset_dir,
               chip_dir=chip_dir, camera_module_dir=camera_module_dir)
    _compat_pass(data, path, collector, som_dir=som_dir, soc_dir=soc_dir)
    return collector


def _xref_pass(
    data: dict[str, Any],
    path: Path,
    collector: DiagnosticCollector,
    *,
    som_dir: Path = SOM_DIR,
    preset_dir: Path = PRESET_DIR,
    chip_dir: Path = CHIP_DIR,
    camera_module_dir: Path = CAMERA_MODULE_DIR,
) -> None:
    som = data.get("som")
    # #602: a schema-invalid `som:` (wrong type, e.g. a string/list instead
    # of a mapping) is already reported by _schema_pass as ALP-B004 -- don't
    # let this semantic pass crash on it, just skip SoM/preset xref work.
    som = som if isinstance(som, dict) else {}
    sku = som.get("sku")
    som_doc: dict[str, Any] | None = None
    if isinstance(sku, str):
        sku_path = _sku_path(sku, som_dir=som_dir)
        if sku_path is None:
            line, col = node_position(som, "sku", target="value")
            collector.add(
                Diagnostic(
                    severity="error",
                    path=path,
                    line=line,
                    col=col,
                    span=len(sku),
                    code="ALP-B005",
                    message=f"SoM SKU '{sku}' does not resolve to a known module",
                    hint=_sku_suggestion(sku, som_dir=som_dir),
                )
            )
        else:
            som_doc = _load_metadata_yaml(sku_path)

    preset = data.get("preset")
    board_doc: dict[str, Any] | None = None
    if isinstance(preset, str):
        preset_path = preset_dir / f"{preset}.yaml"
        if not preset_path.is_file():
            line, col = node_position(data, "preset", target="value")
            collector.add(
                Diagnostic(
                    severity="error",
                    path=path,
                    line=line,
                    col=col,
                    span=len(preset),
                    code="ALP-B006",
                    message=f"board preset '{preset}' does not exist",
                    hint=_preset_suggestion(preset, preset_dir=preset_dir),
                )
            )
        else:
            board_doc = _load_metadata_yaml(preset_path)

    if isinstance(preset, str) and isinstance(sku, str) and som_doc and board_doc:
        _check_board_hosts_som_family(
            data, path, collector, sku, som_doc, preset, board_doc,
            preset_dir=preset_dir)

    _check_chips_known(data, path, collector, chip_dir=chip_dir)
    # With a `preset:` the connectors come from that preset; if the preset is
    # missing (ALP-B006 already reported) there is nothing to check against.
    if not isinstance(preset, str):
        _check_cameras(data, path, collector, data.get("camera_connectors"),
                       camera_module_dir=camera_module_dir, inline=True,
                       som_doc=som_doc, routes=data.get("e1m_routes"))
    elif board_doc is not None:
        # The carrier revision's routes, as the build resolves them (#3163).
        from gen_board_header import board_rev_routes
        routes = board_rev_routes(
            board_doc, data.get("hw_rev") or board_doc.get("default_hw_rev"))
        _check_cameras(data, path, collector, board_doc.get("camera_connectors"),
                       camera_module_dir=camera_module_dir, som_doc=som_doc,
                       routes=routes)


def camera_connector_problems(connectors: Any, e1m_routes: Any, *,
                              shield_dir: Path = ZEPHYR_SHIELD_DIR,
                              families: Any = None) -> list[str]:
    """Cross-checks of `camera_connectors:` that the schema cannot express,
    shared by this validator (inline project boards) and
    scripts/validate_metadata.py (board presets):

    * every macro a connector names (`i2c`, `enable`, `reset`, `select[].gpio`)
      must be declared in the same board's `e1m_routes:` (`buses` for `i2c`,
      `gpio` for the rest) -- connectors reference routes, never restate pads;
    * `lane_polarity` carries one flag per clock + data lane: `lanes + 1`;
    * every `zephyr_shields` entry is a directory under zephyr/boards/shields/;
    * `linux: true` only on CAM0 of a board for a `renesas-rzv2n*` SoM family
      (`families`: the preset's `hosts_som_families`, or the project SoM's
      family for an inline board; None skips the family half) -- the only
      place a Linux camera path exists.
      Follow-up: tighten to "scripts/gen_camera_dt.py (#2736) emits a
      <board>-cam<n>-<module>.dtsi for this connector"; that needs the board
      name, which an inline project board does not have.
    """
    if not isinstance(connectors, dict):
        return []
    routes = e1m_routes if isinstance(e1m_routes, dict) else {}

    def macros(section: str) -> set[Any]:
        return {e.get("macro") for e in (routes.get(section) or [])
                if isinstance(e, dict)}

    from alp_orchestrate.camera_enable import ENABLE_ROUTE_RE  # lazy: import cycle

    gpio, buses = macros("gpio"), macros("buses")
    msgs: list[str] = []
    for name, c in connectors.items():
        if not isinstance(c, dict):
            continue
        refs = [("i2c", c.get("i2c"), buses, "buses"),
                ("enable", c.get("enable"), gpio, "gpio"),
                ("reset", c.get("reset"), gpio, "gpio")]
        refs += [("select.gpio", sel.get("gpio"), gpio, "gpio")
                 for sel in (c.get("select") or []) if isinstance(sel, dict)]
        for field, macro, known, section in refs:
            if macro is not None and macro not in known:
                msgs.append(f"camera_connectors.{name}.{field}: `{macro}` is not a "
                            f"macro in e1m_routes.{section}")
        enable = c.get("enable")
        if isinstance(enable, str):
            sels = {sel.get("gpio") for sel in (c.get("select") or [])
                    if isinstance(sel, dict)}
            if enable in sels:
                msgs.append(f"camera_connectors.{name}.enable: `{enable}` is also a "
                            f"`select` gpio of this connector (one pad cannot be both "
                            f"the mux select and the supply enable)")
            route = next((e for e in (routes.get("gpio") or [])
                          if isinstance(e, dict) and e.get("macro") == enable), None)
            if route is not None and not ENABLE_ROUTE_RE.match(str(route.get("e1m"))):
                msgs.append(f"camera_connectors.{name}.enable: `{enable}` is "
                            f"{route.get('e1m')}, not an E1M_GPIO_IO<n> route")
        if "enable_delay_ms" in c and c.get("enable") is None:
            msgs.append(f"camera_connectors.{name}.enable_delay_ms: needs `enable` "
                        f"(the delay follows the enable GPIO)")
        if c.get("linux"):
            if name != "CAM0":
                msgs.append(f"camera_connectors.{name}.linux: only CAM0 has a Linux "
                            f"camera path (the sensor DT is generated for CAM0)")
            if families is not None and not any(
                    str(f).startswith("renesas-rzv2n") for f in families):
                msgs.append(f"camera_connectors.{name}.linux: no Linux camera path "
                            f"for SoM family {', '.join(map(str, families)) or 'none'} "
                            f"(only renesas-rzv2n*)")
        for sh in c.get("zephyr_shields") or []:
            if not (shield_dir / str(sh)).is_dir():
                msgs.append(f"camera_connectors.{name}.zephyr_shields: `{sh}` is not "
                            f"a shield under zephyr/boards/shields/")
        pol, lanes = c.get("lane_polarity"), c.get("lanes")
        if isinstance(pol, list) and isinstance(lanes, int) and len(pol) != lanes + 1:
            msgs.append(f"camera_connectors.{name}.lane_polarity: {len(pol)} entries "
                        f"for {lanes} data lane(s); expected {lanes + 1} "
                        f"(clock lane + data lanes)")
    return msgs


def camera_enable_pad_problems(connectors: Any, e1m_routes: Any, som_doc: Any,
                               data: dict[str, Any], cameras: list) -> list[str]:
    """ALP-B003 text for a `cameras:`-selected connector whose `enable` cannot
    become a SoC GPIO on this project's SoM -- exactly what the build refuses
    (alp_orchestrate/camera_enable.py).  Only AEN SoMs have a Zephyr camera
    path; a Linux camera (V2N/V2M) drives its enable from the generated DT."""
    if not isinstance(connectors, dict) or not isinstance(som_doc, dict):
        return []
    som = data.get("som") if isinstance(data.get("som"), dict) else {}
    sku = som.get("sku")
    if not isinstance(sku, str) or not sku.startswith("E1M-AEN"):
        return []
    from alp_orchestrate.camera_enable import (ENABLE_ROUTE_RE, EnablePadError,
                                               alif_enable_pad)
    gpio = {e.get("macro"): e for e in ((e1m_routes or {}).get("gpio") or [])
            if isinstance(e, dict)}
    msgs: list[str] = []
    for entry in cameras:
        name = entry.get("connector") if isinstance(entry, dict) else None
        macro = (connectors.get(name) or {}).get("enable") if name in connectors else None
        route = gpio.get(macro)
        m = ENABLE_ROUTE_RE.match(str((route or {}).get("e1m", "")))
        if macro is None or m is None:
            continue  # absent, or not an IO route (reported by camera_connector_problems)
        try:
            alif_enable_pad(int(m.group(1)), som_doc.get("silicon"), sku, METADATA,
                            REPO / "zephyr" / "dts" / "alif")
        except EnablePadError as exc:
            msgs.append(f"camera_connectors.{name}.enable: `{macro}`: {exc}")
    return msgs


def _check_cameras(
    data: dict[str, Any],
    path: Path,
    collector: DiagnosticCollector,
    connectors: Any,
    *,
    camera_module_dir: Path = CAMERA_MODULE_DIR,
    inline: bool = False,
    som_doc: Any = None,
    routes: Any = None,
) -> None:
    """ALP-B003 for camera declarations the schema cannot judge:

    * a `cameras:` entry naming a connector the resolved board does not
      expose, a module with no `metadata/camera_modules/<module>.yaml`, or a
      connector listed twice (both valid identifiers to the schema, so a typo
      would only surface when a generator looks the name up);
    * a module with no `zephyr_shield:` while a Zephyr core is in use (it
      could never be selected: the Zephyr build takes `-DSHIELD` from it);
    * for an INLINE board, a `camera_connectors:` block whose macros do not
      resolve in the project's own `e1m_routes:` or whose `lane_polarity` has
      the wrong length (presets get the same check from validate_metadata.py).

    Anchored on the `cameras` (or `camera_connectors`) key because the
    position loader does not track individual list items.
    """
    def report(key: str, message: str) -> None:
        line, col = node_position(data, key, target="key")
        collector.add(
            Diagnostic(severity="error", path=path, line=line, col=col,
                       span=len(key), code="ALP-B003", message=message))

    if inline:
        fam = som_doc.get("family") if isinstance(som_doc, dict) else None
        for message in camera_connector_problems(
                connectors, data.get("e1m_routes"),
                families=[fam] if fam else None):
            report("camera_connectors", message)

    cameras = data.get("cameras")
    if not isinstance(cameras, list):
        return
    for message in camera_enable_pad_problems(connectors, routes, som_doc, data, cameras):
        report("camera_connectors" if inline else "cameras", message)
    known_connectors = sorted(connectors) if isinstance(connectors, dict) else []
    seen: set[str] = set()
    for entry in cameras:
        if not isinstance(entry, dict):
            continue  # schema pass reports the wrong type
        connector = entry.get("connector")
        module = entry.get("module")
        if isinstance(connector, str):
            if connector not in known_connectors:
                report("cameras",
                       f"cameras: connector '{connector}' is not a camera connector of "
                       f"this board (known: {', '.join(known_connectors) or 'none'})")
            if connector in seen:
                report("cameras",
                       f"cameras: connector '{connector}' is listed more than once "
                       f"(one module per connector)")
            seen.add(connector)
        if isinstance(module, str) and not (camera_module_dir / f"{module}.yaml").is_file():
            report("cameras",
                   f"cameras: unknown camera module '{module}' "
                   f"(no metadata/camera_modules/{module}.yaml)")
    _check_camera_owners(data, cameras, connectors, som_doc, report,
                         camera_module_dir=camera_module_dir)


def _check_camera_owners(data, cameras, connectors, som_doc, report, *,
                         camera_module_dir: Path) -> None:
    """Ownership + static build checks via the shared leaf
    `alp_orchestrate/camera_owner.py` (the same rule the planner applies):
    an explicit/implied owner core, a module `zephyr_shield`, connector
    `zephyr_shields`, and a shield overlay for the owner's board target.

    Lazy import for the cycle reason `_known_chip_slugs` documents."""
    if not isinstance(som_doc, dict):
        return
    try:
        from alp_orchestrate.camera_owner import plan_cameras, resolve_cores
    except ImportError:
        return
    modules = {}
    for entry in cameras:
        mod = entry.get("module") if isinstance(entry, dict) else None
        if isinstance(mod, str) and (camera_module_dir / f"{mod}.yaml").is_file():
            modules[mod] = _load_metadata_yaml(camera_module_dir / f"{mod}.yaml") or {}
    cores = resolve_cores(data.get("cores"), som_doc.get("topology"))
    for plan in plan_cameras(cameras, connectors, cores, modules, REPO):
        for message in plan.errors:
            report("cameras", message)


def _known_chip_slugs(*, chip_dir: Path = CHIP_DIR) -> set[str]:
    """Every valid `chips:` token: real chip manifests plus the small set
    of non-chip SDK 'block' helpers `chips:` may also legitimately name
    (`button_led`, `pdm_mic`) -- see `_BLOCK_SLUGS` in
    `alp_orchestrate/slugs.py`, the dependency-free leaf that is the single
    source of truth for that distinction (kconfig.py's emitter and
    check_example_portability.py both consult the same set; e.g.
    `examples/connectivity/iot-connected-camera/board.yaml`'s
    `chips: [ssd1306, button_led]`).

    A manifest with `driver_status: planned` OR `driver_status: none`
    (issue #1224 review; #1270 widened this from `planned`-only after
    `metadata/chips/dp83825.yaml` shipped the tree's first `none`) ships no
    `chips/<id>/` driver and declares no `ALP_SDK_CHIP_<NAME>` Kconfig
    symbol -- naming either in `chips:` would emit the same
    undeclared-symbol Kconfig line ALP-B008 exists to catch, so both
    statuses are excluded from "known" the same way an unknown chip is.
    `partial`/`complete`/`stub` all ship a real `chips/<id>/` driver (even
    a stub has a `.c` file and a declared Kconfig symbol -- see
    `chips/ar0234/`) so only these two "no driver at all" tiers apply.

    Lazy import: `alp_orchestrate/loader.py` imports `alp_cli.validator` at
    module load time, so a top-level import of `alp_orchestrate.*` here
    would cycle.  Safe once this function actually runs -- by then this
    module is already fully imported (whatever caller reached this point
    already finished importing `alp_cli.validator`).
    """
    known = {
        p.stem for p in chip_dir.glob("*.yaml")
        if (_load_metadata_yaml(p) or {}).get("driver_status") not in (
            "planned", "none")
    }
    try:
        from alp_orchestrate.slugs import _BLOCK_SLUGS
    except ImportError:
        # A synthetic/partial test tree may not carry alp_orchestrate on
        # sys.path at all; fall back to chip manifests only rather than
        # crashing validation over an unrelated import.
        return known
    return known | _BLOCK_SLUGS


def _check_chips_known(
    data: dict[str, Any],
    path: Path,
    collector: DiagnosticCollector,
    *,
    chip_dir: Path = CHIP_DIR,
) -> None:
    """Reject a `chips:` entry that names no real chip manifest or SDK
    block helper (issue #1224).

    `chips:` is schema-validated only against a permissive identifier
    regex (`metadata/schemas/board.schema.json`), so a typo (e.g.
    `no_such_chip_xyz`) passes schema validation clean and is emitted
    verbatim into the generated `alp.conf` as
    `CONFIG_ALP_SDK_CHIP_<TYPO>=y` -- a Kconfig symbol nothing declares,
    so the driver is silently not built and the app fails at runtime
    instead of at validation time.  Cross-check every token against the
    real chip registry (`metadata/chips/*.yaml`, `chip_id:` == filename
    stem for every manifest) the same way `som.sku` (ALP-B005) and
    `preset:` (ALP-B006) are already cross-checked.
    """
    chips = data.get("chips")
    if not isinstance(chips, list):
        return

    known = _known_chip_slugs(chip_dir=chip_dir)
    # Point at the `chips` KEY, not the list's VALUE node: for a
    # multi-entry list target="value" gives every offending entry the
    # position of the FIRST list item, so a caret sized to a LATER
    # unknown entry (`span=len(chip)`) would underline an unrelated,
    # valid entry instead (review round 3).  The YAML position loader
    # (alp_cli/yaml_pos.py) doesn't track individual list-item
    # positions, so the precise fix -- a caret on the offending token
    # itself -- needs a loader change; anchoring on the unambiguous
    # `chips` key is the correct diagnostic today.
    line, col = node_position(data, "chips", target="key")
    seen: set[str] = set()
    for chip in chips:
        # Non-string / pattern-invalid entries are already reported by
        # the schema pass (ALP-B003/ALP-B004); nothing new to say here.
        if not isinstance(chip, str) or chip in known or chip in seen:
            continue
        seen.add(chip)
        # A manifest with `driver_status: planned` or `driver_status: none`
        # IS a real, committed metadata/chips/<chip>.yaml -- `_known_chip_slugs`
        # excludes it because it declares no ALP_SDK_CHIP_<NAME> Kconfig
        # symbol, not because the manifest is missing.  Say that, not "no
        # metadata/chips/<chip>.yaml" (false -- the file is right there)
        # and don't offer a "did you mean" against an unrelated chip for
        # an entry that was spelled correctly (review round 3 major).
        chip_path = chip_dir / f"{chip}.yaml"
        if chip_path.is_file():
            status = (_load_metadata_yaml(chip_path) or {}).get("driver_status")
            message = (
                f"chips: '{chip}' has driver_status: {status} "
                f"-- no Alp SDK driver or ALP_SDK_CHIP_{chip.upper()} "
                f"symbol yet"
            )
            hint = None
        else:
            message = (
                f"chips: unknown chip '{chip}' "
                f"(no metadata/chips/{chip}.yaml)"
            )
            hint = _chip_suggestion(chip, chip_dir=chip_dir)
        collector.add(
            Diagnostic(
                severity="error",
                path=path,
                line=line,
                col=col,
                span=len("chips"),
                code="ALP-B008",
                message=message,
                hint=hint,
            )
        )


def _chip_suggestion(chip: str, *, chip_dir: Path = CHIP_DIR) -> str | None:
    from difflib import get_close_matches

    known = sorted(_known_chip_slugs(chip_dir=chip_dir))
    match = get_close_matches(chip, known, n=1)
    return f"did you mean '{match[0]}'?" if match else None


def _load_metadata_yaml(path: Path) -> dict[str, Any] | None:
    try:
        # libyaml-backed yaml.safe_load: the hottest metadata read in the
        # validator (#2328).
        doc = fast_safe_load(path.read_text(encoding="utf-8")) or {}
    except yaml.YAMLError:
        return None
    return doc if isinstance(doc, dict) else None


def _sku_path(sku: str, *, som_dir: Path = SOM_DIR) -> Path | None:
    for candidate in som_dir.rglob(f"{sku}.yaml"):
        return candidate
    return None


def _check_board_hosts_som_family(
    data: dict[str, Any],
    path: Path,
    collector: DiagnosticCollector,
    sku: str,
    som_doc: dict[str, Any],
    preset: str,
    board_doc: dict[str, Any],
    *,
    preset_dir: Path = PRESET_DIR,
) -> None:
    family = som_doc.get("family")
    allowed = board_doc.get("hosts_som_families") or []
    if not isinstance(family, str) or not isinstance(allowed, list):
        return
    allowed = [str(item) for item in allowed]
    if family in allowed:
        return

    line, col = node_position(data, "preset", target="value")
    compatible = _compatible_presets(family, preset_dir=preset_dir)
    hint = (
        f"use a board preset whose hosts_som_families includes '{family}'"
    )
    if compatible:
        hint += f" (for example: {', '.join(compatible)})"
    hint += ", or define a compatible board inline"
    collector.add(
        Diagnostic(
            severity="error",
            path=path,
            line=line,
            col=col,
            span=len(preset),
            code="ALP-B007",
            message=(
                f"board preset '{preset}' hosts SoM families {allowed}, "
                f"but {sku} is family '{family}'"
            ),
            hint=hint,
        )
    )


def _compatible_presets(family: str, *, preset_dir: Path = PRESET_DIR) -> list[str]:
    out: list[str] = []
    for board_path in sorted(preset_dir.glob("*.yaml")):
        doc = _load_metadata_yaml(board_path) or {}
        families = doc.get("hosts_som_families") or []
        if isinstance(families, list) and family in [str(item) for item in families]:
            out.append(board_path.stem)
    return out


def _all_skus(*, som_dir: Path = SOM_DIR) -> list[str]:
    return sorted(p.stem for p in som_dir.rglob("*.yaml") if p.stem.startswith("E1M-"))


def _all_presets(*, preset_dir: Path = PRESET_DIR) -> list[str]:
    return sorted(p.stem for p in preset_dir.glob("*.yaml"))


def _sku_suggestion(sku: str, *, som_dir: Path = SOM_DIR) -> str | None:
    from difflib import get_close_matches

    match = get_close_matches(sku, _all_skus(som_dir=som_dir), n=1)
    return f"did you mean '{match[0]}'?" if match else None


def _preset_suggestion(preset: str, *, preset_dir: Path = PRESET_DIR) -> str | None:
    from difflib import get_close_matches

    match = get_close_matches(preset, _all_presets(preset_dir=preset_dir), n=1)
    return f"did you mean '{match[0]}'?" if match else None


# ---------------------------------------------------------------------------
# compat_pass helpers (ALP-B010)
# ---------------------------------------------------------------------------


def _compat_pass(
    data: dict[str, Any],
    path: Path,
    collector: DiagnosticCollector,
    *,
    som_dir: Path = SOM_DIR,
    soc_dir: Path = SOC_DIR,
) -> None:
    som = data.get("som")
    sku = som.get("sku") if isinstance(som, dict) else None
    silicon_ref = _silicon_ref_for_sku(sku, som_dir=som_dir)
    if silicon_ref is None:
        return
    soc_caps = _load_soc_caps(silicon_ref, soc_dir=soc_dir)
    if soc_caps is None:
        return

    # #602: `cores:` failing schema validation (wrong type, e.g. a string
    # or list instead of a mapping) is already reported as ALP-B004 --
    # guard here too instead of crashing on `.items()`.
    cores = data.get("cores")
    cores = cores if isinstance(cores, dict) else {}
    for core_name, core in cores.items():
        if not isinstance(core, dict):
            continue
        peripherals = core.get("peripherals") or []
        if not isinstance(peripherals, list):
            continue
        for idx, periph in enumerate(peripherals):
            # The board.yaml schema defines peripherals as an array of
            # strings (e.g. ["can", "i2c"]).  The schema pass already
            # rejects non-string entries, so skip anything unexpected.
            if not isinstance(periph, str):
                continue
            kind = periph
            if _soc_has_kind(soc_caps, kind):
                continue
            # Best-effort line: the sequence loader only attaches position
            # metadata to dict items; strings carry no __line__.  Fall back
            # to the core block's opening position.
            line = core.get("__line__", 1)
            col = core.get("__column__", 1)
            collector.add(
                Diagnostic(
                    # warning, not error: SoC peripherals JSON ingestion is
                    # incomplete for some parts, and some peripheral
                    # categories surface board-side rather than directly on
                    # the SoC (emmc / flash / ethernet via I/O controllers).
                    # A false-positive ALP-B010 must not block the build —
                    # surface the discrepancy and let the customer decide.
                    severity="warning",
                    path=path,
                    line=line,
                    col=col,
                    span=len(kind),
                    code="ALP-B010",
                    message=(
                        f"core '{core_name}': peripheral kind '{kind}' is not "
                        f"listed on silicon '{silicon_ref}' (SoC JSON may be "
                        f"incomplete or the peripheral is board-side)"
                    ),
                    hint=(
                        f"verify the SoC truly lacks {kind} before removing "
                        f"this entry; if the SoC has it but the metadata is "
                        f"stale, update metadata/socs/.../*.json"
                    ),
                )
            )


def _silicon_ref_for_sku(sku: str | None, *, som_dir: Path = SOM_DIR) -> str | None:
    if not sku:
        return None
    for som_path in som_dir.rglob(f"{sku}.yaml"):
        import yaml as _yaml

        text = som_path.read_text(encoding="utf-8")
        doc = _yaml.safe_load(text) or {}
        ref = doc.get("silicon")
        if isinstance(ref, str):
            return ref
    return None


def _load_soc_caps(silicon_ref: str, *, soc_dir: Path = SOC_DIR) -> dict[str, int] | None:
    # split_silicon_ref(), not resolve_soc_path(): this site roots at the
    # caller-injected `soc_dir`, not at a metadata root. Rebuilding it as
    # `resolve_soc_path(ref, soc_dir.parent)` happens to be exact today only
    # because every caller passes `<root>/socs` -- it would silently resolve
    # somewhere else the first time one didn't (#1096).
    parts = split_silicon_ref(silicon_ref)
    if parts is None:
        return None
    vendor, family, part = parts
    fp = soc_dir / vendor / family / f"{part}.json"
    if not fp.is_file():
        return None
    doc = json.loads(fp.read_text(encoding="utf-8"))
    peripherals = doc.get("peripherals", {}) if isinstance(doc, dict) else {}
    return peripherals if isinstance(peripherals, dict) else {}


# Map user-facing board.yaml peripheral kind names to the SoC JSON key
# prefixes that represent the underlying silicon capability.  Entries
# here are only needed when the user-facing name differs from the SoC
# JSON key (e.g. 'counter' is a Zephyr driver-model class that maps to
# the SoC's timer_* counters; 'sensor' is a driver-model class with no
# silicon peripheral equivalent so it is always considered present).
_PERIPHERAL_KIND_ALIASES: dict[str, tuple[str, ...]] = {
    # Zephyr COUNTER driver class backed by hardware timers.
    "counter": ("timer",),
    # Zephyr PWM driver class backed by hardware timers / PWM units.
    "pwm": ("timer", "pwm"),
    # Zephyr SENSOR driver class: software abstraction over various
    # I2C/SPI sensors; no dedicated silicon peripheral block required.
    # Always allow it -- the I2C/SPI bus is the actual constraint.
    "sensor": (),  # empty tuple = unconditionally present
}


def _soc_has_kind(caps: dict[str, int], kind: str) -> bool:
    """Map a peripheral 'kind' onto SoC capability keys.

    'kind' is the user-facing peripheral category (i2c, spi, can, ...).
    The SoC JSON uses the same names plus _lp suffixes for low-power
    variants; presence in EITHER counts.  Some peripherals also have
    variant suffixes (e.g. can_fd) -- if the base name matches a key
    whose value > 0 that also counts.

    High-level Zephyr driver classes (counter, pwm, sensor) that do not
    map 1-to-1 to SoC JSON keys are resolved via ``_PERIPHERAL_KIND_ALIASES``.
    """
    # Alias table: if the kind has a (possibly empty) alias list, check
    # those SoC key prefixes instead.  An empty alias list means the kind
    # is always considered present (software-only abstraction).
    if kind in _PERIPHERAL_KIND_ALIASES:
        aliases = _PERIPHERAL_KIND_ALIASES[kind]
        if not aliases:
            return True  # unconditionally present (e.g. 'sensor')
        for alias_prefix in aliases:
            direct_keys = (alias_prefix, f"{alias_prefix}_lp")
            if any((caps.get(k, 0) or 0) > 0 for k in direct_keys):
                return True
            for key, count in caps.items():
                if key == alias_prefix or key.startswith(f"{alias_prefix}_"):
                    if (count or 0) > 0:
                        return True
        return False

    # Direct and LP-suffixed match.
    direct_keys = (kind, f"{kind}_lp")
    if any((caps.get(k, 0) or 0) > 0 for k in direct_keys):
        return True
    # Variant-suffixed match: e.g. user writes 'can', SoC JSON has 'can_fd'.
    for key, count in caps.items():
        if key == kind or key.startswith(f"{kind}_"):
            if (count or 0) > 0:
                return True
    return False


def _schema_pass(
    data: dict[str, Any],
    path: Path,
    collector: DiagnosticCollector,
    *,
    schema_path: Path | None = None,
) -> None:
    # Strip __pos__ keys before handing to jsonschema (they're not in the schema).
    clean = _strip_pos(data)
    for err in iter_schema_errors(clean, schema_path):
        diag = _schema_error_to_diagnostic(err, data, path)
        if diag is not None:
            collector.add(diag)


def _strip_pos(value: Any) -> Any:
    if isinstance(value, dict):
        return {
            k: _strip_pos(v)
            for k, v in value.items()
            if not (isinstance(k, str) and k.startswith("__"))
        }
    if isinstance(value, list):
        return [_strip_pos(v) for v in value]
    return value


def _walk(data: dict[str, Any], path_seq: list[Any]) -> dict[str, Any] | None:
    """Walk a path through the position-augmented document."""
    cursor: Any = data
    for step in path_seq:
        if isinstance(cursor, dict) and step in cursor:
            cursor = cursor[step]
        elif isinstance(cursor, list) and isinstance(step, int) and step < len(cursor):
            cursor = cursor[step]
        else:
            return None
    return cursor if isinstance(cursor, dict) else None


def _schema_error_to_diagnostic(
    err: jsonschema.ValidationError, data: dict[str, Any], path: Path
) -> Diagnostic | None:
    abs_path = list(err.absolute_path)
    parent = _walk(data, abs_path[:-1]) if abs_path else data
    line = parent.get("__line__", 1) if parent else 1
    col = parent.get("__column__", 1) if parent else 1
    span = 1

    if err.validator == "required":
        missing = err.message.split("'")[1] if "'" in err.message else "?"
        return Diagnostic(
            severity="error",
            path=path,
            line=line,
            col=col,
            span=span,
            code="ALP-B001",
            message=f"required key '{missing}' is missing",
            hint=f"add a '{missing}:' entry to this block",
        )

    if err.validator == "additionalProperties":
        # jsonschema reports additionalProperties errors AT the object that
        # rejected the extra key: `abs_path` is that object's OWN path, not
        # the offending key's -- so the offending key is only ever
        # recoverable from the message text, never from `abs_path[-1]`.
        # (Nested case: a `server:` block with `additionalProperties:
        # false` rejecting `tls_ca_bundle` reports `abs_path ==
        # ["ota", "server"]`; `abs_path[-1]` is `"server"`, the block
        # itself, not the unknown key -- which used to surface as the
        # misleading "unknown key 'server'".)
        import re as _re
        _m = _re.search(r"'([^']+)'", err.message)
        bad_key = _m.group(1) if _m else "?"
        offending = _walk(data, abs_path) if abs_path else data
        if offending and "__keys__" in offending and bad_key in offending["__keys__"]:
            parent = offending
            line, col = node_position(parent, bad_key, target="key")
            span = len(str(bad_key))
        allowed = list(err.schema.get("properties", {}).keys())
        from difflib import get_close_matches

        suggestion = get_close_matches(str(bad_key), allowed, n=1)
        hint = f"did you mean '{suggestion[0]}'?" if suggestion else None
        return Diagnostic(
            severity="error",
            path=path,
            line=line,
            col=col,
            span=span,
            code="ALP-B002",
            message=f"unknown key '{bad_key}'",
            hint=hint,
        )

    if err.validator in {"enum", "pattern"}:
        if abs_path and parent and "__keys__" in parent:
            key = abs_path[-1]
            if key in parent["__keys__"]:
                line, col = node_position(parent, key, target="value")
                span = max(1, len(str(parent.get(key, ""))))
        if err.validator == "enum":
            allowed = err.schema.get("enum", [])
            hint = f"expected one of: {', '.join(map(repr, allowed))}"
        else:
            hint = f"value must match pattern: {err.schema.get('pattern')}"
        return Diagnostic(
            severity="error",
            path=path,
            line=line,
            col=col,
            span=span,
            code="ALP-B003",
            message=err.message,
            hint=hint,
        )

    if err.validator == "type":
        if abs_path and parent and "__keys__" in parent:
            key = abs_path[-1]
            if key in parent["__keys__"]:
                line, col = node_position(parent, key, target="value")
        return Diagnostic(
            severity="error",
            path=path,
            line=line,
            col=col,
            span=1,
            code="ALP-B004",
            message=err.message,
            hint=f"expected type: {err.schema.get('type')}",
        )

    # Fallback for any validator we haven't mapped yet.
    return Diagnostic(
        severity="error",
        path=path,
        line=line,
        col=col,
        span=1,
        code="ALP-B099",
        message=err.message,
        hint=None,
    )
