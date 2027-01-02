#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Reject two declared I2C devices claiming the same 7-bit address on the
same bus (issue #1675).

Two devices programmed to answer the same 7-bit address on the same bus are
electrically indistinguishable to a bus master: a targeted write hits both,
a read gets whichever one drives SDA first, and firmware written against
one of them silently talks to the wrong part on real hardware. That is a
strap/schematic fact -- not something CI can fix by picking an address for
the author -- so this gate's whole job is making the collision loud instead
of letting it sit in the tree unnoticed, which is exactly how #1163 (TMP112
and TPS628640 both claiming ``0x48`` on ``brd_i2c``) went unremediated
across two SoM presets.

This is the same defect class #1585 / #1487 / #1528 / #1621 already named
for other trees: a real invariant existed in metadata long before anything
enforced it in CI.

**What it scans.**  Three BUS-CLAIM shapes under ``metadata/`` declare a
device on a named bus, and this gate reads all three rather than assuming
the newest one is the only one:

  * ``metadata/e1m_modules/*.yaml``'s ``on_module.i2c_devices.<bus>.devices[]``
    -- a dict keyed by bus name, each device a ``{chip, role, address_7bit,
    assembled?}`` mapping. This is where both #1163 collisions live.
  * ``metadata/boards/*.yaml``'s top-level ``i2c_devices:`` -- a FLAT list
    (``{macro, part, address, assembled?}``), not bus-keyed. The file's
    top-level ``i2c_devices_bus:`` names the one E1M bus the whole block
    sits on (``E1M_X_I2C0`` on the E1M-X EVK); without it the block is
    checked within one synthetic bus per file.
  * ``metadata/boards/*.yaml``'s ``audio.codecs[]`` -- a list using
    ``i2c_bus`` / ``i2c_address`` instead of ``address_7bit``/``address``
    (the TAS2563 stereo pair). Grouped by its own ``i2c_bus`` value.

When a board declares ``i2c_devices_bus:`` and an ``audio.codecs`` entry
names the same ``i2c_bus``, both blocks are checked as ONE bus (#2348): a
codec strapped onto a monitor's address is the same collision as two
monitors on one address. The bus identity comes only from that declared
key, never from a comment.

**Broadcast addresses.**  A chip whose manifest
(``metadata/chips/<chip>.yaml`` ``i2c.addresses[]``) lists an address with
a ``scope`` mentioning "broadcast" also claims that address on its bus.
Every fitted TAS2563 answers the global-call ``0x48``, so a device
strapped to ``0x48`` beside one is written by every broadcast -- the
TAS2563 page-select write to reg ``0x00`` lands in an INA236's CONFIG
register (#2348). Broadcast claims only collide with a strap-addressed
device; several parts sharing one broadcast address is the design.

**assembled handling.**  ``assembled: false`` devices are excluded --
an unpopulated footprint cannot ACK.  ``assembled: optional`` is NOT
excluded: a part fitted only on some board variants still occupies its
address the moment it IS fitted, so an optional part sharing an address
with an always-fitted part is a real collision, not a hypothetical one.

Allowlisted collisions are real, open hardware questions -- not gate bugs
worked around by adjusting the list. Widening ALLOWLIST to make the gate
green without linking an open issue is the exact failure mode this gate
exists to prevent; see check_slot_claim_atomic.py's ALLOWLIST for the same
convention.

An allowlisted collision is not silent: each run prints it as a ``NOTE:``
line with its reason. An entry that matches no collision any more (the strap
was fixed, the file was renamed, the key has a typo) fails the check, so the
entry cannot stay behind and excuse a later collision (#3246).

Run locally:

    python3 scripts/check_i2c_address_uniqueness.py
**What it deliberately does NOT scan, and why.**

  * ``metadata/chips/*.yaml`` instance tables (e.g.
    ``metadata/chips/tps628640.yaml``'s rows, ``metadata/chips/tmp112.yaml``)
    carry an ``addr_7bit`` alongside a free-text ``scope:`` string rather
    than a machine-readable bus key, so a claim there cannot be attributed
    to a bus without parsing prose. Excluded for the same reason #1659 is:
    the gate refuses to guess which bus a claim belongs to.
  * ``examples/**/board.yaml``'s ``hw_info.eeprom.{bus,addr_7bit}`` is a
    further address-declaring shape, outside the ``metadata/`` tree this
    gate walks.
  * A carrier's ``audio.codecs[]`` entries are not joined against a SoM
    (only the flat ``i2c_devices:`` block is; see below).

**SoM <-> carrier join (#2990).**  A carrier's flat ``i2c_devices:`` and a
mounted SoM preset's ``e1m_i2c*`` bus are the SAME physical bus
(``XEVK_I2C_BUS_SENSORS`` is ``ALP_E1M_X_I2C0`` --
``include/alp/boards/alp_e1m_x_evk_routes.h``; ``aen/on-module-links.yaml``
says the same for ``e1m_i2c0``), so a carrier part strapped onto the module
EEPROM's ``0x50`` / ``0x58`` is a real collision even though the two live in
different files.  The join is declared, not guessed: a board's
``hosts_som_families:`` selects the SoM presets whose ``family:`` matches,
and its ``i2c_devices_bus:`` (``E1M_I2C0`` / ``E1M_X_I2C0``) maps to the SoM
bus key ``e1m_i2c0`` by lower-casing and dropping the ``_X``.  A carrier row
whose ``part`` is the same chip at the same address as a SoM device on that
bus is the carrier MIRRORING the module part (the X-EVK
``XEVK_I2C_ADDR_EEPROM`` row), not a second device, and is not a collision.
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path
from typing import Any

import yaml

# (repo-relative file, bus id, "0xNN" 7-bit address) -> (sorted claimant
# labels, why this collision is real hardware ambiguity and not a bug in the
# gate). The reason must name the tracking issue -- see the module docstring.
ALLOWLIST: dict[tuple[str, str, str], tuple[tuple[str, ...], str]] = {}

# Synthetic bus id for metadata/boards/*.yaml's top-level i2c_devices: block
# -- see the module docstring's "What it scans" section on why this list has
# no per-entry bus key to group by instead.
_BOARD_FLAT_BUS = "i2c_devices"


def _addr_int(raw: Any) -> int | None:
    """Parse a declared 7-bit address ("0x48", "0X48", 72, ...) to an int,
    or None if it isn't parseable -- an unparseable address is a different
    validator's problem (schema validation), not this gate's."""
    try:
        addr = int(str(raw), 0)
    except (TypeError, ValueError):
        return None
    # A 7-bit address cannot exceed 0x77. The schema's pattern allows up to
    # 0xFF, so a device entered in 8-bit write-address form (0xD0 for the
    # 5L35023B, the form its own chip YAML quotes) would compare unequal to
    # the real 0x68 claimant and silently never collide. Treat it as
    # unparseable rather than as a distinct address.
    if addr < 0 or addr > 0x77:
        return None
    return addr


def _addr_label(addr: int) -> str:
    """Canonical two-hex-digit uppercase form, independent of how the
    source YAML happened to capitalise it -- keeps messages and ALLOWLIST
    keys consistent regardless of "0x48" vs "0X48" spelling in the tree."""
    return f"0x{addr:02X}"


class _Claim:
    __slots__ = ("addr", "label", "broadcast")

    def __init__(self, addr: int, label: str, broadcast: bool = False) -> None:
        self.addr = addr
        self.label = label
        self.broadcast = broadcast


def _load_yaml(path: Path) -> dict[str, Any]:
    with path.open(encoding="utf-8") as f:
        return yaml.safe_load(f) or {}


def _broadcast_addrs(root: Path, chip: str,
                     cache: dict[str, list[int]]) -> list[int]:
    """7-bit addresses metadata/chips/<chip>.yaml marks as broadcast."""
    if chip not in cache:
        addrs: list[int] = []
        path = root / "metadata" / "chips" / f"{chip}.yaml"
        if path.is_file():
            data = _load_yaml(path)
            for entry in ((data.get("i2c") or {}).get("addresses")) or []:
                if "broadcast" in str(entry.get("scope", "")).lower():
                    addr = _addr_int(entry.get("addr_7bit"))
                    if addr is not None:
                        addrs.append(addr)
        cache[chip] = addrs
    return cache[chip]


def _chips_by_bus(data: dict[str, Any], kind: str) -> dict[str, set[str]]:
    """Fitted chip keys per bus, for the broadcast-address lookup."""
    out: dict[str, set[str]] = {}
    if kind == "module":
        buses = ((data.get("on_module") or {}).get("i2c_devices")) or {}
        for bus_key, bus in (buses or {}).items():
            for dev in (bus or {}).get("devices", []) or []:
                if dev.get("assembled") is not False and dev.get("chip"):
                    out.setdefault(bus_key, set()).add(str(dev["chip"]))
        return out
    flat_bus = data.get("i2c_devices_bus") or _BOARD_FLAT_BUS
    for dev in data.get("i2c_devices") or []:
        if dev.get("assembled") is not False and dev.get("part"):
            out.setdefault(flat_bus, set()).add(str(dev["part"]))
    for dev in ((data.get("audio") or {}).get("codecs")) or []:
        if (dev.get("assembled") is not False and dev.get("chip")
                and dev.get("i2c_bus")):
            out.setdefault(dev["i2c_bus"], set()).add(str(dev["chip"]))
    return out


def _with_broadcasts(root: Path, claims: dict[str, list[_Claim]],
                     chips: dict[str, set[str]],
                     cache: dict[str, list[int]]) -> dict[str, list[_Claim]]:
    """Add one broadcast claim per (bus, chip, address) for every chip on
    each bus whose manifest declares a broadcast address."""
    for bus, names in chips.items():
        for chip in sorted(names):
            for addr in _broadcast_addrs(root, chip, cache):
                claims.setdefault(bus, []).append(
                    _Claim(addr, f"chip={chip} broadcast", broadcast=True))
    return claims


def _module_claims(data: dict[str, Any]) -> dict[str, list[_Claim]]:
    """on_module.i2c_devices.<bus>.devices[] -- metadata/e1m_modules/*.yaml."""
    claims: dict[str, list[_Claim]] = {}
    buses = ((data.get("on_module") or {}).get("i2c_devices")) or {}
    for bus_key, bus in (buses or {}).items():
        for dev in (bus or {}).get("devices", []) or []:
            if dev.get("assembled") is False:
                continue
            addr = _addr_int(dev.get("address_7bit"))
            if addr is None:
                continue
            label = f"chip={dev.get('chip', '?')} role={dev.get('role', '?')}"
            claims.setdefault(bus_key, []).append(_Claim(addr, label))
    return claims


def _board_flat_claims(data: dict[str, Any]) -> dict[str, list[_Claim]]:
    """Top-level i2c_devices: flat list -- metadata/boards/*.yaml, grouped
    under the file's declared i2c_devices_bus when it has one."""
    claims: dict[str, list[_Claim]] = {}
    bus = data.get("i2c_devices_bus") or _BOARD_FLAT_BUS
    for dev in data.get("i2c_devices") or []:
        if dev.get("assembled") is False:
            continue
        addr = _addr_int(dev.get("address"))
        if addr is None:
            continue
        label = f"part={dev.get('part', '?')} macro={dev.get('macro', '?')}"
        claims.setdefault(bus, []).append(_Claim(addr, label))
    return claims


def _board_audio_claims(data: dict[str, Any], rel: str,
                        malformed: list[str]) -> dict[str, list[_Claim]]:
    """audio.codecs[] -- metadata/boards/*.yaml, i2c_bus/i2c_address keys.

    Appends to @p malformed for a partially-declared codec (see below)."""
    claims: dict[str, list[_Claim]] = {}
    for dev in ((data.get("audio") or {}).get("codecs")) or []:
        if dev.get("assembled") is False:
            continue
        bus = dev.get("i2c_bus")
        addr = _addr_int(dev.get("i2c_address"))
        # `audio:` is a wholly open object in board-preset.schema.json
        # (additionalProperties: true, no inner shape) and this gate is its
        # only reader in scripts/, so a renamed key drifts unnoticed in both
        # directions. A codec that declares an address but no bus -- or a bus
        # but no parseable address -- is therefore reported, not skipped:
        # silently dropping it is how a real claimant disappears from the
        # comparison and the gate goes green on a collision it never saw.
        if bus is None and addr is None:
            continue
        if bus is None or addr is None:
            malformed.append(
                f"{rel}: audio.codecs entry {dev!r} declares "
                f"{'an address but no i2c_bus' if bus is None else 'a bus but no parseable i2c_address'}"
                f" -- it is NOT compared for collisions. Give it both keys, or "
                f"drop the partial one."
            )
            continue
        label = f"chip={dev.get('chip', '?')} designator={dev.get('designator', '?')}"
        claims.setdefault(bus, []).append(_Claim(addr, label))
    return claims


def _merge(*groups: dict[str, list[_Claim]]) -> dict[str, list[_Claim]]:
    merged: dict[str, list[_Claim]] = {}
    for group in groups:
        for bus, claims in group.items():
            merged.setdefault(bus, []).extend(claims)
    return merged


def find_problems(root: Path, notes: list[str] | None = None,
                  collisions: set[tuple[str, str, str]] | None = None,
                  ) -> list[str]:
    """Return one message per address claimed more than once on the same
    declared bus, across every metadata/e1m_modules and metadata/boards
    YAML -- empty when every declared address is unique on its bus.

    Appends one line per allowlisted collision to @p notes, and adds the
    ALLOWLIST key of every collision found, excused or not, to
    @p collisions (the input of find_stale_waivers())."""
    problems: list[str] = []
    malformed: list[str] = []

    files: list[tuple[Path, dict[str, list[_Claim]]]] = []
    cache: dict[str, list[int]] = {}
    modules_dir = root / "metadata" / "e1m_modules"
    if modules_dir.is_dir():
        for path in sorted(modules_dir.glob("*.yaml")):
            data = _load_yaml(path)
            files.append((path, _with_broadcasts(
                root, _module_claims(data), _chips_by_bus(data, "module"),
                cache)))

    boards_dir = root / "metadata" / "boards"
    if boards_dir.is_dir():
        for path in sorted(boards_dir.glob("*.yaml")):
            data = _load_yaml(path)
            files.append(
                (path, _with_broadcasts(
                    root,
                    _merge(_board_flat_claims(data),
                           _board_audio_claims(
                               data, path.relative_to(root).as_posix(),
                               malformed)),
                    _chips_by_bus(data, "board"), cache))
            )

    problems.extend(malformed)

    for path, by_bus in files:
        rel = path.relative_to(root).as_posix()
        for bus, claims in sorted(by_bus.items()):
            by_addr: dict[int, list[_Claim]] = {}
            for claim in claims:
                by_addr.setdefault(claim.addr, []).append(claim)
            for addr, group in sorted(by_addr.items()):
                strapped = [c.label for c in group if not c.broadcast]
                broadcast = [c.label for c in group if c.broadcast]
                # A broadcast claim collides only with a strap-addressed
                # device: parts sharing a global-call address is the design.
                labels = strapped + (broadcast if strapped else [])
                if len(labels) < 2:
                    continue
                addr_label = _addr_label(addr)
                if collisions is not None:
                    collisions.add((rel, bus, addr_label))
                excused = ALLOWLIST.get((rel, bus, addr_label))
                # An ALLOWLIST entry excuses ONE known set of claimants, not
                # the address forever: it pins exactly who is colliding. A
                # device added later at the same address is a NEW collision
                # and must still fail, or the entry silently widens into a
                # blanket exemption for the very defect this gate catches.
                # Compare a MULTISET, not a set: two devices can legitimately
                # carry the same chip= / role= label (a schema-legal duplicate
                # row -- `devices` has no uniqueItems), and a set collapses
                # them, so a THIRD claimant whose label matches one already
                # excused slipped through silently. That is the same hole the
                # per-address allowlist exists to avoid, one level down.
                if excused and excused[0] == tuple(sorted(labels)):
                    if notes is not None:
                        notes.append(
                            f"NOTE: {rel}: bus '{bus}' address {addr_label} "
                            f"is claimed by {len(labels)} devices "
                            f"({', '.join(labels)}) -- allowlisted: "
                            f"{excused[1]}"
                        )
                    continue
                problems.append(
                    f"{rel}: bus '{bus}' address {addr_label} is claimed by "
                    f"{len(labels)} devices ({', '.join(labels)}) -- two "
                    f"devices answering the same 7-bit address on the same "
                    f"bus are electrically indistinguishable (issue #1675). "
                    f"Fix the strap/schematic assignment, or if this is a "
                    f"real, currently-unresolved hardware question, add "
                    f"('{rel}', '{bus}', '{addr_label}') to ALLOWLIST in "
                    f"{Path(__file__).name} naming the tracking issue."
                )
    return problems


def find_stale_waivers(collisions: set[tuple[str, str, str]]) -> list[str]:
    """One message per ALLOWLIST entry that matches none of the
    @p collisions find_problems() collected. An entry whose collision still
    exists with other claimants is not stale: find_problems() reports it."""
    return [
        f"{rel}: ALLOWLIST entry for bus '{bus}' address {addr_label} is "
        f"stale -- no such collision exists ({ALLOWLIST[rel, bus, addr_label][1]}). "
        f"Remove the entry from ALLOWLIST in {Path(__file__).name}, or "
        f"correct its key."
        for rel, bus, addr_label in sorted(ALLOWLIST.keys() - collisions)
    ]


def _som_bus_key(carrier_bus: str) -> str:
    """Carrier ``E1M_I2C0`` / ``E1M_X_I2C0`` -> SoM preset bus key
    ``e1m_i2c0``."""
    return carrier_bus.lower().replace("_x_", "_")


def find_carrier_som_problems(root: Path) -> list[str]:
    """One message per carrier ``i2c_devices`` row whose address is also
    claimed by a fitted SoM device on the same physical bus, for every SoM
    family the carrier hosts."""
    problems: list[str] = []
    modules_dir = root / "metadata" / "e1m_modules"
    boards_dir = root / "metadata" / "boards"
    if not (modules_dir.is_dir() and boards_dir.is_dir()):
        return problems
    modules = [(p, _load_yaml(p)) for p in sorted(modules_dir.glob("*.yaml"))]
    for bpath in sorted(boards_dir.glob("*.yaml")):
        board = _load_yaml(bpath)
        carrier_bus = board.get("i2c_devices_bus")
        hosts = board.get("hosts_som_families") or []
        if not carrier_bus or not hosts:
            continue
        som_bus = _som_bus_key(str(carrier_bus))
        brel = bpath.relative_to(root).as_posix()
        for mpath, mod in modules:
            if mod.get("family") not in hosts:
                continue
            buses = ((mod.get("on_module") or {}).get("i2c_devices")) or {}
            devices = ((buses.get(som_bus) or {}).get("devices")) or []
            som_by_addr: dict[int, list[dict[str, Any]]] = {}
            for dev in devices:
                addr = _addr_int(dev.get("address_7bit"))
                if addr is not None and dev.get("assembled") is not False:
                    som_by_addr.setdefault(addr, []).append(dev)
            for cdev in board.get("i2c_devices") or []:
                if cdev.get("assembled") is False:
                    continue
                addr = _addr_int(cdev.get("address"))
                if addr is None:
                    continue
                for sdev in som_by_addr.get(addr, []):
                    if sdev.get("chip") == cdev.get("part"):
                        continue  # carrier row mirrors the module part
                    problems.append(
                        f"{brel}: bus '{carrier_bus}' address "
                        f"{_addr_label(addr)} (part={cdev.get('part', '?')} "
                        f"macro={cdev.get('macro', '?')}) is also claimed on "
                        f"the same physical bus by SoM {mpath.stem} "
                        f"'{som_bus}' (chip={sdev.get('chip', '?')} "
                        f"role={sdev.get('role', '?')}) -- two devices "
                        f"answering the same 7-bit address on the same bus "
                        f"are electrically indistinguishable (issue #1675)."
                    )
    return problems


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(
        description="Check I2C 7-bit address uniqueness per declared bus."
    )
    ap.add_argument("--root", default=".", help="repository root to scan")
    args = ap.parse_args(argv)
    notes: list[str] = []
    collisions: set[tuple[str, str, str]] = set()
    problems = find_problems(Path(args.root), notes, collisions)
    problems.extend(find_stale_waivers(collisions))
    problems.extend(find_carrier_som_problems(Path(args.root)))
    for note in notes:
        print(note)
    for p in problems:
        print(p, file=sys.stderr)
    if problems:
        # "problem" covers three classes: an address claimed twice, a
        # partially-declared entry that could not be compared at all, and a
        # stale ALLOWLIST entry. Calling all of them "collisions" would
        # misreport the last two.
        print(f"\n{len(problems)} I2C address problem(s) found (collisions, "
              f"uncomparable entries and/or stale ALLOWLIST entries).",
              file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
