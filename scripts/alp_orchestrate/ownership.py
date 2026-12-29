#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Per-product core ownership: the ONE resolver.

`metadata/e1m_modules/<family>/core-ownership.yaml` keeps FIXED facts under
`core_ownership:` and per-product choices under `assignable:` (keyed by E1M
instance, each with `candidates`, a `default`, and references to
metadata/pinmux rows).  A board.yaml `ownership: {<instance>: <core>}` block
overrides a default; `resolve_ownership` rejects an unknown instance or a core
outside `candidates`.  The resolved map is what `--emit system-manifest`
projects as `ownership:`.  Fixed rows are never touched by an override.
"""

from __future__ import annotations

from pathlib import Path
from typing import Any, Optional

import yaml

from .models import OrchestratorError

# Core-ownership tokens -> the SoC-JSON `cores[].type` they name.
CORE_TOKEN_TYPES = {"a55": "cortex-a55", "m33": "cortex-m33"}


def _ownership_doc_path(metadata_root: Path, family_dir: Optional[str]) -> Optional[tuple[Path, str]]:
    """(on-disk path under `metadata_root`, repo-relative spelling) of the
    family's core-ownership.yaml (the V2M family `v2n-m1` shares the V2N
    file), or None.  The repo-relative string is only for `src=` comments."""
    if not family_dir:
        return None
    for fam in (family_dir, "v2n" if family_dir.startswith("v2n") else None):
        p = metadata_root / "e1m_modules" / fam / "core-ownership.yaml" if fam else None
        if p and p.is_file():
            return p, f"metadata/e1m_modules/{fam}/core-ownership.yaml"
    return None


def ownership_doc_rel(metadata_root: Path, family_dir: Optional[str]) -> Optional[str]:
    """Repo-relative path of the family's core-ownership.yaml, or None."""
    found = _ownership_doc_path(metadata_root, family_dir)
    return found[1] if found else None


def load_ownership_doc(metadata_root: Path, family_dir: Optional[str]) -> Optional[dict]:
    """The family's core-ownership.yaml (read from `metadata_root`, whatever
    that directory is called), or None."""
    found = _ownership_doc_path(metadata_root, family_dir)
    return yaml.safe_load(found[0].read_text(encoding="utf-8")) if found else None


def resolve_ownership(doc: Optional[dict],
                      overrides: Optional[dict[str, str]] = None,
                      declared_core_types: Optional[set[str]] = None) -> dict[str, str]:
    """{instance: core} = assignable defaults + validated overrides.

    An override may differ from the SoM default only where both cores' trees
    can follow it (candidates include m33 and an `m33:` block exists; the
    Linux side is `--emit linux-ownership-dts`); handing a node to a55 also
    needs `linux_enable`.  `hw_blocked` instances reject with their reason.

    Fixed `core_ownership` rows are not in the result and cannot be
    overridden (they are not instances).  `declared_core_types` (SoC core
    types of the project's `cores:` keys; None = skip) rejects an override
    naming a core the project does not declare.  Raises OrchestratorError.
    """
    assignable = (doc or {}).get("assignable") or {}
    out = {inst: e["default"] for inst, e in assignable.items()}
    for inst, core in (overrides or {}).items():
        if inst not in assignable:
            raise OrchestratorError(
                f"board.yaml ownership: unknown instance {inst!r}; "
                f"assignable instances: {sorted(assignable) or 'none for this SoM'}")
        cands = assignable[inst]["candidates"]
        if core not in cands:
            raise OrchestratorError(
                f"board.yaml ownership: {inst} cannot be owned by {core!r}; "
                f"allowed cores: {cands}")
        blocked = assignable[inst].get("hw_blocked")
        if blocked and core != assignable[inst]["default"]:
            raise OrchestratorError(
                f"board.yaml ownership: {inst} is hardware-blocked on every core: "
                f"{blocked['reason']}")
        if (declared_core_types is not None
                and CORE_TOKEN_TYPES[core] not in declared_core_types):
            raise OrchestratorError(
                f"board.yaml ownership: {inst} is assigned to {core!r} but "
                f"board.yaml `cores:` does not declare a {CORE_TOKEN_TYPES[core]} core")
        e = assignable[inst]
        default = e["default"]
        if core != default:
            # A non-default owner needs BOTH sides to follow: the CM33 board
            # tree/Kconfig (an `m33:` block) and the per-project Linux
            # fragment (`--emit linux-ownership-dts`).  Handing a node TO
            # Linux additionally needs `linux_enable` (bench-evidenced).
            if "m33" not in cands or not e.get("m33"):
                raise OrchestratorError(
                    f"board.yaml ownership: {inst}: {core!r} differs from the SoM default "
                    f"{default!r} but metadata/e1m_modules/<family>/core-ownership.yaml "
                    f"carries no `m33:` devicetree block (and an m33 candidate) for it, so "
                    f"only one core's tree could follow")
            if core == "a55" and not e.get("linux_enable"):
                raise OrchestratorError(
                    f"board.yaml ownership: {inst}: Linux enablement is not bench-evidenced "
                    f"(`linux_enable` unset in core-ownership.yaml); it cannot be handed to "
                    f"'a55'")
        out[inst] = core
    return out


def pad_pfc(pad: str, func: int) -> tuple[str, int, int]:
    """("P50", 1) -> ("PORT_05", 0, 1): the RZ/V2N PFC (port, pin, func) of a
    `P<port><pin>` pad.  The function code is a silicon fact from the SoC
    JSON `linux_dt[soc_instance].pinmux`; only the pad spelling is parsed."""
    if len(pad) != 3 or pad[0] != "P" or not pad[1].isdigit() or not pad[2].isdigit():
        raise OrchestratorError(
            f"pad {pad!r} is not a P<digit port><pin> pad (letter ports are not mapped "
            "to a PORT_xx token: no source for it in this tree)")
    return f"PORT_0{pad[1]}", int(pad[2]), func


def instance_pfc(soc: dict, entry: dict) -> list[tuple[dict, Optional[tuple[str, int, int]]]]:
    """[(row, (port, pin, func) | None)] for an assignable entry; None where
    the SoC `linux_dt` carries no function code for the row (never guessed)."""
    pinmux = ((soc.get("linux_dt") or {}).get(entry.get("soc_instance")) or {}).get("pinmux") or {}
    return [(r, pad_pfc(r["pad"], pinmux[r["peripheral"]]) if r["peripheral"] in pinmux else None)
            for r in entry["rows"]]


def validate_assignable(doc: dict, pinmux_pairs: set[tuple[str, str]],
                        soc_core_types: set[str],
                        linux_dt: Optional[dict] = None) -> list[str]:
    """Metadata cross-checks: rows exist in pinmux, are not also FIXED rows,
    default is a candidate, candidates exist on the SoM, `soc_instance`
    resolves in the SoC `linux_dt` (when given), an `m33:` block has a PFC
    function for every row."""
    msgs: list[str] = []
    fixed = {(r["peripheral"], r["pad"]) for r in doc.get("core_ownership") or []}
    fixed_pads = {r["pad"] for r in doc.get("core_ownership") or []}
    seen: dict[tuple[str, str], str] = {}
    pad_owner: dict[str, str] = {}  # pad -> instance, over rows and linux_cs_gpios
    for inst, e in (doc.get("assignable") or {}).items():
        if e.get("hw_blocked") and e["default"] != "a55":
            msgs.append(f"assignable.{inst}: hw_blocked instance must default to a55 (Linux leaves it disabled)")
        if e["default"] not in e["candidates"]:
            msgs.append(f"assignable.{inst}: default {e['default']!r} not in candidates {e['candidates']}")
        for c in e["candidates"]:
            if CORE_TOKEN_TYPES.get(c) not in soc_core_types:
                msgs.append(f"assignable.{inst}: candidate {c!r} is not a core of this SoM")
        for r in e["rows"]:
            k = (r["peripheral"], r["pad"])
            if k not in pinmux_pairs:
                msgs.append(f"assignable.{inst}: row {k} matches no owner=renesas row in metadata/pinmux")
            if k in fixed:
                msgs.append(f"assignable.{inst}: row {k} is also a FIXED core_ownership row")
            if k in seen:
                msgs.append(f"assignable.{inst}: row {k} already assigned to {seen[k]}")
            seen[k] = inst
            if pad_owner.get(r["pad"], inst) != inst:
                msgs.append(f"assignable.{inst}: row pad {r['pad']} already used by {pad_owner[r['pad']]}")
            pad_owner[r["pad"]] = inst
        # Chip-select GPIO pads are not rows: check them against the fixed pads
        # and every other instance's row/CS pads (either order).
        for p in e.get("linux_cs_gpios") or []:
            if p in fixed_pads:
                msgs.append(f"assignable.{inst}: linux_cs_gpios pad {p} is also a FIXED core_ownership row")
            if pad_owner.get(p, inst) != inst:
                msgs.append(f"assignable.{inst}: linux_cs_gpios pad {p} already used by {pad_owner[p]}")
            pad_owner[p] = inst
        if linux_dt is not None:
            if e.get("soc_instance") not in linux_dt:
                msgs.append(f"assignable.{inst}: soc_instance {e.get('soc_instance')!r} is not a key of the SoC linux_dt")
            elif "m33" in e:
                missing = [r["peripheral"] for r, p in instance_pfc({"linux_dt": linux_dt}, e) if p is None]
                if missing:
                    msgs.append(f"assignable.{inst}: has an m33: block but linux_dt.{e['soc_instance']}.pinmux has no function for {missing}")
    return msgs


# CM33 numbers of the RZ/V2N SELECT slots SEL0..SEL126 (hal_renesas bsp_irq_id.h).
M33_IRQSEL_RANGE = range(353, 480)
# Slots Zephyr's r9a09g056.dtsi uses that the SoC JSON `peripheral_instances`
# does not carry: the 32 TINT nodes and the three ADC units.
_M33_IRQSEL_DTSI = {**{353 + n: f"tint{n}" for n in range(32)},
                    **{403 + n: f"adc{n}" for n in range(3)}}


def validate_m33_irqsel(doc: dict, soc: dict) -> list[str]:
    """`m33_irqsel` cross-checks: every instance is assignable; every slot is
    a CM33 SELECT slot, reserved once and not used by the SoC devicetree;
    every event is routed once."""
    taken = dict(_M33_IRQSEL_DTSI)
    for units in (soc.get("peripheral_instances") or {}).values():
        for u in units:
            for q in u.get("interrupts") or []:
                taken[q["irq"]] = u["label"]
    msgs: list[str] = []
    slots: dict[int, str] = {}
    events: dict[int, str] = {}
    for entry in doc.get("m33_irqsel") or []:
        for inst in entry["instances"]:
            if inst not in (doc.get("assignable") or {}):
                msgs.append(f"m33_irqsel: {inst!r} is not an assignable instance")
        for ev in entry["events"]:
            name, num, irq = ev["name"], ev["event"], ev["irq"]
            if irq not in M33_IRQSEL_RANGE:
                msgs.append(f"m33_irqsel.{name}: irq {irq} is outside the CM33 SELECT slots "
                            f"{M33_IRQSEL_RANGE.start}..{M33_IRQSEL_RANGE.stop - 1}")
            elif irq in taken:
                msgs.append(f"m33_irqsel.{name}: irq {irq} is already used by {taken[irq]} in the SoC devicetree")
            if irq in slots:
                msgs.append(f"m33_irqsel.{name}: irq {irq} is already reserved for {slots[irq]}")
            if num in events:
                msgs.append(f"m33_irqsel.{name}: event {num} is already routed as {events[num]}")
            slots.setdefault(irq, name)
            events.setdefault(num, name)
    return msgs


def m33_overlay(doc: Optional[dict], ownership: dict[str, str]) -> tuple[list[str], list[str]]:
    """(dts lines, Kconfig lines) enabling every assignable instance this
    project assigned to `m33`.  The board tree (gen_zephyr_board.py) carries
    those nodes `disabled`; only an owning project turns them on.  An
    m33-owned instance with no `m33:` devicetree block is an error, not a
    silent no-op."""
    assignable = (doc or {}).get("assignable") or {}
    dts: list[str] = []
    kconfig: list[str] = []
    for inst, core in sorted(ownership.items()):
        if core != "m33":
            continue
        blocked = assignable[inst].get("hw_blocked")
        if blocked:
            raise OrchestratorError(
                f"board.yaml ownership: {inst} is hardware-blocked on every core: {blocked['reason']}")
        b = assignable[inst].get("m33")
        if not b:
            raise OrchestratorError(
                f"board.yaml ownership: {inst} is assigned to 'm33' but core-ownership.yaml "
                f"carries no `m33:` devicetree block for it (the CM33 node, pinctrl and PFC "
                f"data are not in metadata yet)")
        dts += [f"&{b['dt_label']} {{", '	status = "okay";', "};",
                "/ {", "	aliases {", f"		{b['alias']} = &{b['dt_label']};", "	};", "};"]
        kconfig += b.get("kconfig") or []
    return dts, kconfig


def project_m33_overlay(project, core_id: Optional[str]) -> tuple[list[str], list[str]]:
    """`m33_overlay` for a loaded project, scoped to a Cortex-M33 core id
    (`core_id` None = any M33 core of the project)."""
    from .loader import _sku_family_dir
    if not project.ownership or not (core_id or "m33").startswith("m33"):
        return [], []
    doc = load_ownership_doc(project.effective_metadata_root(), _sku_family_dir(project.sku))
    return m33_overlay(doc, project.ownership)
