# SPDX-License-Identifier: Apache-2.0
"""Linux devicetree fragment for per-product core ownership (RZ/V2N family).

ONE renderer for two callers: `scripts/gen_linux_ownership_dt.py` (the
committed SoM-default fragment) and `--emit linux-ownership-dts` (the
per-project fragment from the project's resolved `ownership:`).  Inputs are
read, never restated: the family core-ownership.yaml, its
supervisor-links.yaml and the SoC JSON `linux_dt` block (`project.soc_spec`).
"""

from __future__ import annotations

import re
from pathlib import Path
from typing import Optional

import yaml

from .models import OrchestratorError
from .ownership import instance_pfc, load_ownership_doc, ownership_doc_rel, resolve_ownership

# The V2N SoM-default source; a project passes its own family's via render(src=).
SRC = "metadata/e1m_modules/v2n/core-ownership.yaml"


class GenError(OrchestratorError):
    pass


def load_supervisor_links(metadata_root: Path, family_dir: Optional[str]) -> dict:
    """The family's enabled/disabled supervisor links (V2M shares V2N's)."""
    for fam in (family_dir, "v2n" if (family_dir or "").startswith("v2n") else None):
        if fam:
            p = metadata_root / "e1m_modules" / fam / "supervisor-links.yaml"
            if p.is_file():
                return yaml.safe_load(p.read_text(encoding="utf-8"))["supervisor_links"]
    return {}


def emit_linux_ownership_dts(project) -> str:
    """The Linux ownership fragment for this project's resolved ownership,
    or a comment-only stub when the SoM family has no `assignable:` block."""
    from .loader import _sku_family_dir
    root, fam = project.effective_metadata_root(), _sku_family_dir(project.sku)
    doc = load_ownership_doc(root, fam)
    if not doc or not doc.get("assignable"):
        return "/* No assignable core ownership for this SoM family; nothing to emit. */\n"
    return render(doc, project.soc_spec, load_supervisor_links(root, fam), project.ownership,
                  src=ownership_doc_rel(root, fam))[0]


def cm33_clocks(doc: dict, soc: dict, links: dict, own: dict[str, str]) -> list[str]:
    """CPG clock names to keep on for the CM33: enabled supervisor links +
    CM33-owned assignable instances (a hw_blocked instance is never enabled)."""
    linux_dt = soc.get("linux_dt") or {}
    by_label = {v["label"]: v for v in linux_dt.values() if v.get("cpg_clocks")}
    clocks: list[str] = []

    def add(names: list[str]) -> None:
        clocks.extend(n for n in names if n not in clocks)

    for name, link in sorted(links.items()):
        if link.get("status") != "enabled":
            continue
        ent = by_label.get(link["dt_label"])
        if ent is None:
            raise GenError(f"supervisor link {name}: no cpg_clocks for &{link['dt_label']} in "
                           f"soc linux_dt")
        add(ent["cpg_clocks"])
    for inst, e in sorted(doc["assignable"].items()):
        if own[inst] == "m33" and not e.get("hw_blocked"):
            ent = linux_dt.get(e.get("soc_instance")) or {}
            if not ent.get("cpg_clocks"):
                raise GenError(f"assignable.{inst}: owned by m33 but linux_dt.{e.get('soc_instance')} "
                               "has no cpg_clocks")
            add(ent["cpg_clocks"])
    return clocks


def _can_channels(doc: dict, soc: dict, own: dict[str, str]) -> tuple[dict[int, int], set[int], str]:
    """({E1M CAN bus id: SoC channel} for every a55-owned, non-hw_blocked bus,
    {bus ids Linux ENABLES (`linux_enable`)}, shared controller label)."""
    linux_dt = soc.get("linux_dt") or {}
    cans: dict[int, int] = {}
    enabled: set[int] = set()
    label = ""
    for inst, e in doc["assignable"].items():
        m = re.fullmatch(r"e1m_can(\d+)", inst)
        ld = linux_dt.get(e.get("soc_instance")) or {}
        if m and ld.get("channel") is not None and own[inst] == "a55" and not e.get("hw_blocked"):
            bus = int(m.group(1))
            cans[bus], label = ld["channel"], ld["label"]
            # `render` only sets the node okay when linux_enable AND every pad has
            # a PFC code (a GAP leaves the node at the vendor status).
            if e.get("linux_enable") and all(p is not None for _, p in instance_pfc(soc, e)):
                enabled.add(bus)
    return cans, enabled, label


def can_netdev_map(doc: dict, soc: dict, own: dict[str, str]) -> list[str]:
    """Linux netdev per E1M CAN bus id (index = N of `e1m_canN`), "" = none.

    rcar_canfd names netdevs `can0..` in probe order of the ENABLED channels
    (ascending channel), and exposes no channel id at runtime (#2352), so the
    name is the rank of the instance's SoC channel among the channels Linux
    enables -- i.e. the `linux_enable` ones, the only nodes `render` sets to
    "okay" (same rule as every other peripheral here).  `render` forces every
    OTHER channel node disabled, so rank == enabled order by construction.
    Buses that are not enabled map to "": alp_can_open fails closed."""
    cans, enabled, _ = _can_channels(doc, soc, own)
    if not cans:
        return []
    ranked = sorted(cans[b] for b in enabled)
    return [f"can{ranked.index(cans[b])}" if b in enabled else "" for b in range(max(cans) + 1)]


def _group(inst: str) -> tuple[str, str]:
    return f"{inst}_pins", inst.replace("_", "-")


def render(doc: dict, soc: dict, links: dict,
           ownership: Optional[dict[str, str]] = None,
           src: str = SRC) -> tuple[str, set[str]]:
    """(dtsi text, node labels it references).  `src` = the family's
    core-ownership.yaml path, quoted in the output."""
    own = ownership or resolve_ownership(doc)
    linux_dt = soc.get("linux_dt") or {}
    pins: list[str] = []
    nodes: list[str] = []
    labels: set[str] = set()
    # Channels of one controller share ONE node (a second `&canfd {}` override
    # would replace the first one's pinctrl-0): label -> (index in `nodes`,
    # [(comment, pin group, channel)]).
    shared: dict[str, tuple[int, list[tuple[str, str, int]]]] = {}
    for inst, e in sorted(doc["assignable"].items()):
        ld = linux_dt.get(e.get("soc_instance"))
        if ld is None:
            raise GenError(f"assignable.{inst}: soc_instance {e.get('soc_instance')!r} "
                           f"is not a key of soc linux_dt")
        label = ld["label"]
        head = f"/* {inst} ({e['soc_instance']}, &{label}): "
        if e.get("hw_blocked"):
            nodes.append(f"{head}left disabled -- hardware-blocked on every core:\n"
                         f" * {e['hw_blocked']['reason']} */")
            continue
        if own[inst] != "a55":
            labels.add(label)
            nodes.append(f"{head}owned by {own[inst]}; Linux must not claim it. */\n"
                         f"&{label} {{\n\tstatus = \"disabled\";\n}};")
            continue
        if e.get("linux_enable") and not e.get("linux_evidence"):
            raise GenError(f"assignable.{inst}: linux_enable needs linux_evidence")
        if not e.get("linux_enable"):
            nodes.append(f"{head}owned by a55; left at the vendor status (no `linux_enable` in\n"
                         f" * {src}). */")
            continue
        rows = instance_pfc(soc, e)
        gaps = [r["peripheral"] for r, p in rows if p is None]
        if gaps:
            nodes.append(f"{head}GAP -- no PFC function code in the SoC JSON\n"
                         f" * linux_dt.{e['soc_instance']}.pinmux for {gaps}; node left as the vendor\n"
                         " * dtsi has it (disabled).  Not guessed. */")
            continue
        grp_label, grp_node = _group(inst)
        body = "".join(
            ("\t\tpinmux = " if i == 0 else "\t\t\t ")
            + f"<RZV2N_PORT_PINMUX({port[-1]}, {pin}, {func})>{';' if i == len(rows) - 1 else ','}"
            f" /* {r['pad']} = {r['peripheral']} */\n"
            for i, (r, (port, pin, func)) in enumerate(rows))
        pins.append(f"\t{grp_label}: {grp_node} {{\n{body}\t}};\n")
        labels.add(label)
        chan = ld.get("channel")
        # `pinctrl_state`: the pinctrl-names entry the node's driver looks up
        # (spi-rsci selects "master"; everything else uses "default").
        node = (f"{head}owned by a55. */\n&{label} {{\n"
                f"\tpinctrl-0 = <&{grp_label}>;\n"
                f"\tpinctrl-names = \"{ld.get('pinctrl_state', 'default')}\";\n"
                f"\tstatus = \"okay\";\n")
        # SCI-B SPI masters have no hardware slave-select: chip selects are GPIOs.
        if e.get("linux_cs_gpios"):
            bad = [p for p in e["linux_cs_gpios"] if not re.fullmatch(r"P[0-9][0-9]", p)]
            if bad:
                raise GenError(f"assignable.{inst}: linux_cs_gpios {bad} are not P<digit port><pin> pads")
            gp = [f"{p[1]}, {p[2]}" for p in e["linux_cs_gpios"]]
            node += ("\tcs-gpios = "
                     + ",\n\t\t   ".join(f"<&pinctrl RZV2N_GPIO({g}) GPIO_ACTIVE_LOW>" for g in gp)
                     + ";\n\tnum-cs = <%d>;\n" % len(gp))
        if chan is not None:
            labels.add(f"{label}/channel{chan}")
            if label not in shared:
                shared[label] = (len(nodes), [])
                nodes.append("")
            shared[label][1].append((f"{head}owned by a55. */\n", grp_label, chan))
            continue
        nodes.append(node + "};")
    for label, (at, insts) in shared.items():
        # `&label { status = "disabled"; }` for the other core's channel would
        # switch the whole controller off, Linux's channels included.
        other = [i for i, e in sorted(doc["assignable"].items())
                 if own[i] != "a55" and not e.get("hw_blocked")
                 and linux_dt[e["soc_instance"]]["label"] == label]
        if other:
            raise GenError(f"assignable.{other[0]}: owned by {own[other[0]]}, but Linux enables other "
                           f"channels of the same controller (&{label}); one core must own them all")
        nodes[at] = ("".join(h for h, _, _ in insts)
                     + f"&{label} {{\n\tpinctrl-0 = "
                     + ", ".join(f"<&{grp}>" for _, grp, _ in insts)
                     + ";\n\tpinctrl-names = \"default\";\n\tstatus = \"okay\";\n"
                     + "".join(f"\n\tchannel{c} {{\n\t\tstatus = \"okay\";\n\t}};\n" for _, _, c in insts)
                     + "};")
    out = (
        "/*\n"
        " * GENERATED (scripts/gen_linux_ownership_dt.py, or `--emit linux-ownership-dts`\n"
        f" * for a project) from {src}\n"
        " * and the SoC JSON linux_dt block -- DO NOT EDIT BY HAND.\n"
        " *\n"
        " * Per-product core ownership on the A55 side: each assignable resource\n"
        " * the SoM default gives to Linux is enabled here with pinctrl built from\n"
        " * the metadata; resources owned by the Cortex-M33 or hardware-blocked\n"
        " * are explicitly disabled.  Regenerate after editing either source.\n"
        " */\n\n")
    if pins:
        out += "&pinctrl {\n" + "\n".join(pins) + "};\n\n"
    out += "\n\n".join(nodes) + "\n"
    names = ", ".join(f'"{c}"' for c in cm33_clocks(doc, soc, links, own))
    out += ("\n/*\n * Module clocks the Cortex-M33 uses (enabled supervisor links + CM33-owned\n"
            " * assignable instances): the CPG driver keeps them, and their bus-stop gates,\n"
            " * on through clk_disable_unused (0001-clk-renesas-rzv2h-cpg-cm33-owned-clocks).\n"
            " */\n"
            f"&cpg {{\n\trenesas,cm33-owned-clocks = {names};\n}};\n")
    labels.add("cpg")
    nd = can_netdev_map(doc, soc, own)
    if nd:
        cans, enabled, clabel = _can_channels(doc, soc, own)
        on = {cans[b] for b in enabled}
        off = [c for c in range(int((soc.get("peripherals") or {}).get("can_fd", 0)))
               if c not in on]
        if off:
            body = "\n".join(f'\tchannel{c} {{\n\t\tstatus = "disabled";\n\t}};\n' for c in off)
            out += ("\n/*\n * Every CAN-FD channel Linux does not enable is disabled explicitly: rcar_canfd\n"
                    " * numbers netdevs by probe order of the ENABLED channels, so the netdev map\n"
                    " * below holds only if no other channel is enabled; an empty entry =\n"
                    " * no netdev for that bus (#2352).\n */\n"
                    f"&{clabel} {{\n{body}}};\n")
            labels.update(f"{clabel}/channel{c}" for c in off)
        names = ", ".join(f'"{n}"' for n in nd)
        out += ("\n/*\n * Linux netdev per E1M CAN bus id (index = N of E1M_X_CANN): rcar_canfd numbers\n"
                " * netdevs by probe order, not by channel, so the SDK's SocketCAN backend reads\n"
                " * this instead of assuming can<N> (#2352).\n */\n"
                f"/ {{\n\talp,e1m-can-netdev = {names};\n}};\n")
    return out, labels
