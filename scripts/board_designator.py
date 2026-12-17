#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""The one resolver for a module's board datecode and composed designator.

The physical board is `E1M-AEN-2626-R2`: `2626` is a YYWW datecode carried by
the Altium board number.  The identity written into a module's EEPROM
(`scripts/program_eeprom.py`, `scripts/program_eeprom_secure_page.py`) and the
build-side value the boot banner compares it against
(`CONFIG_ALP_SDK_SOM_HW_REV`, `ALP_HW_BUILD_SOM_HW_REV`) both carry the
composed `<board_datecode>-<rev key>` form.  Every one of those reads the
datecode through `board_datecode()` here, so the write side and the compare
side cannot pick different datecodes for the same revision.

Zero dependencies on purpose: the EEPROM programmers import it standalone
(they need nothing but PyYAML), and `alp_orchestrate.sdk_compat` re-exports
it, so it must not import either side (mirrors `sentinels.py`).
"""

from __future__ import annotations

from typing import Any, Optional


def board_datecode(table: Any, hw_rev: Optional[str]) -> Optional[str]:
    """The YYWW board-number datecode for `hw_rev`, or None.

    `table` is a parsed `metadata/e1m_modules/<family>/hw-revisions.yaml`.  A
    revision that is a different PCB (E1M-AEN R3 is board 2641-R3, R2 is
    2626-R2) declares its own `board_datecode:` on its `hw_revisions.<rN>`
    entry, and that wins.  Otherwise the family-level `board_datecode:`
    applies.  None when neither declares one.
    """
    if not isinstance(table, dict):
        return None
    revisions = table.get("hw_revisions")
    entry = revisions.get(hw_rev) if hw_rev and isinstance(revisions, dict) else None
    datecode = entry.get("board_datecode") if isinstance(entry, dict) else None
    if not datecode:
        datecode = table.get("board_datecode")
    return str(datecode) if datecode else None


def board_designator(table: Any, hw_rev: Optional[str]) -> Optional[str]:
    """Compose the full board designator for a revision, e.g. `2626-r2`.

    A module whose identity says only `r2` cannot be tied back to its board
    number, so the identity written into the EEPROM -- and the build-side value
    the boot banner compares it against -- both carry the composed form.

    IMPORTANT: this is NOT a replacement for the bare revision key.  `hw_rev`
    stays `r2` everywhere it is used as a LOOKUP KEY (board.yaml, the loader's
    `family_revision_known()` check, `pad_route_overrides`).  Composing there
    would break the lookup.  Only the identity/compare surfaces use this.

    Returns the bare `hw_rev` unchanged when neither the revision nor its family
    declares a datecode, so families that have not adopted one are untouched.

    The EEPROM manifest's hw_rev field holds 7 characters plus its NUL
    (`ALP_HW_INFO_HW_REV_LEN` = 8); `program_eeprom.py` refuses a composed
    string that does not fit.  `2626-r2` is exactly 7.
    """
    if not hw_rev:
        return hw_rev
    if not isinstance(table, dict):
        return hw_rev
    datecode = board_datecode(table, hw_rev)
    return f"{datecode}-{hw_rev}" if datecode else hw_rev
