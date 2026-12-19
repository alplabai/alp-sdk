# SPDX-License-Identifier: Apache-2.0
"""Which SoC pad a camera `enable` route drives -- the ONE rule.

A dependency-free leaf (like `camera_owner.py`): the build planner
(`cameras.py`) and the CLI validator (`alp_cli/validator.py`) both call it, so
`tan validate` reports exactly what the build would refuse.

`camera_connectors.<CAMn>.enable` names an `e1m_routes.gpio` macro.  On an Alif
(AEN) SoM the route's `E1M_GPIO_IO<n>` pad resolves, through the SoM netlist
table `aen/from-alif.tsv` (e1m_function `IO<n>` -> alif_pad `P<port>.<pin>`), to
a DesignWare GPIO port node and pin.  Port 15 is the LP island (`lpgpio`),
else `gpio<port>` -- the rule scripts/check_som_power_domains.py enforces for
the generated `alp,som-power` node.  The port must also exist as a DT label in
the SoM's silicon dtsi (the E4 dtsi carries fewer ports than the E8's).
"""

from __future__ import annotations

import re
from pathlib import Path

#: `enable` must be a plain GPIO IO route (E1M or E1M-X numbering).
ENABLE_ROUTE_RE = re.compile(r"^E1M(?:_X)?_GPIO_IO(\d+)$")

#: Silicon -> the repo dtsi files that declare its GPIO port labels.
_SILICON_DTSI = {
    "alif:ensemble:e8": ["ensemble_e8_peripherals.dtsi"],
    "alif:ensemble:e4": ["ensemble_e4_camera.dtsi", "ensemble_e4_e6_power.dtsi",
                         "ensemble_e4_peripherals.dtsi"],
}
_SILICON_DTSI["alif:ensemble:e6"] = _SILICON_DTSI["alif:ensemble:e4"]


class EnablePadError(ValueError):
    """The enable route cannot be turned into a SoC GPIO for this SoM."""


def alif_enable_pad(io: int, silicon: str | None, sku: str,
                    metadata_root: Path, dts_dir: Path) -> tuple[str, int, int]:
    """(DT gpio node label, pin, port) behind E1M_GPIO_IO<io> on an AEN SoM."""
    where = f"E1M_GPIO_IO{io}"
    if not str(sku).startswith("E1M-AEN"):
        raise EnablePadError(
            f"{where}: no SoC GPIO mapping for SoM {sku} (Alif AEN only)")
    tsv = metadata_root / "e1m_modules" / "aen" / "from-alif.tsv"
    pad = None
    for line in tsv.read_text(encoding="utf-8").splitlines()[1:]:
        c = line.split("\t")
        if len(c) >= 4 and c[1] == f"IO{io}":
            m = re.fullmatch(r"P(\d+)\.(\d)", c[3])
            if m:
                pad = (int(m.group(1)), int(m.group(2)))
            break
    if pad is None:
        raise EnablePadError(
            f"{where} is not an Alif-owned pad in aen/from-alif.tsv (it terminates "
            f"on the CC3501E or is unrouted); pick an Alif GPIO for the enable")
    port, pin = pad
    node = "lpgpio" if port == 15 else f"gpio{port}"
    files = _SILICON_DTSI.get(str(silicon))
    if files is None:
        raise EnablePadError(f"{where}: no known GPIO labels for silicon {silicon}")
    label = re.compile(rf"^\s*{node}\s*:", re.MULTILINE)
    if not any(label.search((dts_dir / f).read_text(encoding="utf-8")) for f in files):
        raise EnablePadError(
            f"{where} is Alif pad P{port}_{pin} = `{node}`, which the {silicon} "
            f"devicetree does not define; pick another Alif GPIO for the enable")
    return node, pin, port
