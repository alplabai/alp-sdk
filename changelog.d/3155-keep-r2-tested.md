### Added — CI pins the E1M-AEN R2 pad routing so adding R3 cannot change it by accident (#3155)

**`scripts/check_emit_snapshots.py` now carries one `--emit composed-route-table` golden per AEN SKU (E1M-AEN301, 401, 501, 601, 701, 801, 803), each from a fixture board.yaml that names `som.hw_rev: r2` itself, plus an E1M-AEN801 `r1` golden that must differ from r2 at exactly the r1 `pad_route_overrides` pads.** A change to R2 routing, or a `default_hw_rev` move, now fails the gate.
