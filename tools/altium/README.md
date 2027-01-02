# Altium extraction tools

Scripts that pull **ground-truth** hardware data out of the Altium board
projects so the SDK's board/SoM metadata stays derived from the real
schematics rather than hand-transcribed. Re-run whenever a board revision
changes — this is the data source behind the "one machine-readable source
of truth" principle.

## `export_e1m_pinmap.pas`

A single reusable procedure — **`ExportAll`** — that works on any board
project (E1M-EVK, E1M-X-EVK, a SoM project, …). One run writes three CSVs:

| File | Columns |
|------|---------|
| `<base>_pinmap.csv` | `Net, Designator, PinNumber, PinName` |
| `<base>_components.csv` | `Designator, Comment, DNP, Parameters, UniqueId` |
| `<base>_variants.csv` | `Variant, Designator, Kind, UniqueId` (every variation, for tracing DNP) |

The **pin map** is the key one: a normal netlist export gives
`net ↔ pin number` but drops the **pin name**, and for an E1M / E1M-X
module connector (e.g. designator `E2`) the pin *name* is the E1M-X pad
(`IO4`, `PWM3`, `ADC0`, `ENC0_X`, …). So it yields, in one file:

```
E1M-X pad  ↔  board net  ↔  on-board chip pin
```

The **components** dump captures every component parameter, so MPN /
Manufacturer values come straight from the schematic. The **`DNP`** column
reflects the **assembly variant** you pick at run time: `1` = the component
is *Not Fitted* (do-not-populate) in that variant, `0` = populated. Pick the
base design (no variant) and every component reads `0`.

A variant entry is matched to its part by **unique id**, never by designator,
so an entry left behind by a part that was replaced does not mark the new part
as DNP. The closing message counts the Not Fitted entries that match no part
(usually such leftovers) and those that match several; find them in
`<base>_variants.csv`, where `Kind` `1` is Not Fitted. Several matches mean
that Altium gave no sheet path for a part on a repeated sheet: every instance
is then marked DNP, so check those by hand.

### Run it
1. Open the board project in Altium so it's the **focused** project.
2. **File → Run Script…** (older Altium: **DXP → Run Script…**).
3. Pick **`ExportAll`**, Run.
4. At the prompt, set the output base path — **rename per board**
   (e.g. `…\xevk`, `…\e1m_evk`, `…\v2n`). Default base:
   `board` in the project folder.
5. At the next prompt, pick the **assembly variant** to read for DNP
   (the prompt lists the project's variants; default is the current
   variant, else the first; blank = base design / all fitted; an unknown
   name aborts the run).
6. Send all three CSVs over.

Uses the Document-Manager API on the flattened document; builds output in
memory and writes with `SaveToFile` (no lingering file handle — the cause
of the earlier "I/O error 32"). The pin-map is written first, so even if
the component pass hits a differently-spelled `DM_*` member, the pin-map
CSV is already on disk.

### Output → SDK metadata
- `E2` rows of `_pinmap.csv` → the E1M-X **pad → net** map → fills
  `metadata/boards/e1m-x-evk.yaml` `e1m_routes:` and validates
  `include/alp/e1m_x_pinout.h`.
- `_components.csv` → the `populated:` chip list + MPNs; the `DNP` column
  filters out per-variant unpopulated parts (e.g. an unpopulated DEEPX).
- Run on the **E1M-EVK** and each **SoM** project the same way for their
  metadata / per-SoM `pad_routes:`.

### Notes
- Raw CSVs are **working data — not committed**. Only the sanitised,
  customer-buildable subset lands in `metadata/`.
- DM member names vary slightly by Altium build; if one is "Undeclared
  identifier", paste it — each is a one-line swap.
- `tests/scripts/test_altium_export.py` compiles the script with Free Pascal
  (`fpc`) against a small stand-in for the Altium API and checks the CSVs. It
  is skipped when `fpc` is not installed; in CI, `pr-metadata-validate`
  installs it (Debian/Ubuntu package `fp-compiler`). It does not replace a run
  in Altium: the real `DM_*` names and unique-id format are only proven there.
- In `_pinmap.csv`, `Designator` and `PinNumber` are quoted only when the value
  needs it (such as `"1,10"`), so `grep ',U46,'` finds every pin of `U46`.
