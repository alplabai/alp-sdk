#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Judge the captures of the Cortex-A55 benchmark and print the README tables.

Usage: judge.py CAPTURE_DIR

CAPTURE_DIR holds <binary>.<run>.txt files, e.g. a55-dsp-neon-O2.1.txt, each
the whole stdout of one run.  A table cell is the best min_ns over the runs of
a binary; "spread" notes a binary whose runs disagree by more than 5 %.

Exit status 0: every expected binary has RUNS captures, each ends in
"RESULT PASS" with every BENCH line ok=1.  Anything else is 1, and no table is
to be trusted until the reason is understood.
"""

from __future__ import annotations

import re
import sys
from pathlib import Path

RUNS = 3
DSP = ["scalar-O2", "neon-O2", "scalar-O3a55", "neon-O3a55"]
SDK = ["O2", "O2a55", "O3", "O3a55"]
BINARIES = [f"a55-dsp-{v}" for v in DSP] + [f"a55-sdk-{v}" for v in SDK]
BENCH = re.compile(r"^BENCH name=(\S+) .*?min_ns=([\d.]+) med_ns=([\d.]+) .*?ok=([01])$", re.M)


def judge(capture_dir: Path) -> tuple[dict, list[str], list[str]]:
    """Return ({binary: {name: [min_ns per run]}}, failures, notes)."""
    best: dict[str, dict[str, list[float]]] = {}
    fails: list[str] = []
    notes: list[str] = []
    for binary in BINARIES:
        names_by_run = []
        for run in range(1, RUNS + 1):
            path = capture_dir / f"{binary}.{run}.txt"
            if not path.is_file():
                fails.append(f"{path.name}: missing")
                continue
            text = path.read_text(errors="replace")
            lines = text.split()
            if lines[-2:] != ["RESULT", "PASS"]:
                fails.append(f"{path.name}: does not end in RESULT PASS")
            rows = BENCH.findall(text)
            names_by_run.append([r[0] for r in rows])
            for name, lo, _med, ok in rows:
                if ok != "1":
                    fails.append(f"{path.name}: {name} ok=0")
                best.setdefault(binary, {}).setdefault(name, []).append(float(lo))
            hw = re.findall(r"^BENCH-HW when=.*$", text, re.M)
            freqs = {h.split("cur_freq_khz=")[-1] for h in hw}
            if len(hw) != 2:
                fails.append(f"{path.name}: needs a start and an end BENCH-HW line")
            elif len(freqs) != 1:
                notes.append(f"{path.name}: clock moved during the run: {sorted(freqs)}")
        if any(n != names_by_run[0] for n in names_by_run):
            fails.append(f"{binary}: the runs did not print the same workloads")
        for name, values in best.get(binary, {}).items():
            if min(values) > 0 and max(values) / min(values) > 1.05:
                notes.append(f"{binary} {name}: spread {max(values) / min(values):.2f}x between runs")
    return best, fails, notes


def table(best: dict, prefix: str, variants: list[str], pairs: list[tuple[str, str]]) -> str:
    head = ["workload (ns per run)", *variants, *(f"{a} / {b}" for a, b in pairs)]
    out = ["| " + " | ".join(head) + " |", "|" + "---|" * len(head)]
    names = list(best.get(f"{prefix}{variants[0]}", {}))
    for name in names:
        val = {v: min(best.get(prefix + v, {}).get(name, [float("nan")])) for v in variants}
        cells = [f"{val[v]:.0f}" for v in variants]
        cells += [f"{val[a] / val[b]:.2f}" for a, b in pairs]
        out.append("| " + " | ".join([name, *cells]) + " |")
    return "\n".join(out)


def main(argv: list[str]) -> int:
    if len(argv) != 2:
        print(__doc__, file=sys.stderr)
        return 2
    best, fails, notes = judge(Path(argv[1]))
    print("Table 1: CMSIS-DSP, scalar against Neon (ratio above 1: Neon is faster)\n")
    print(table(best, "a55-dsp-", DSP,
                [("scalar-O2", "neon-O2"), ("scalar-O3a55", "neon-O3a55")]))
    print("\nTable 2: alp-sdk portable C (ratio above 1: the second build is faster)\n")
    print(table(best, "a55-sdk-", SDK, [("O2a55", "O3a55"), ("O2", "O2a55")]))
    for line in notes:
        print(f"NOTE {line}")
    for line in fails:
        print(f"FAIL {line}")
    print("VERDICT " + ("FAIL" if fails else "PASS"))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
