#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Judge the captures of the Cortex-A55 benchmark and print the README tables.

Usage: judge.py CAPTURE_DIR

CAPTURE_DIR holds <binary>.<run>.txt files, e.g. a55-dsp-neon-O2.1.txt, each
the whole stdout of one run.  A table cell is the best min_ns over the runs of
a binary; "spread" notes a binary whose runs disagree by more than 5 %.

Exit status 0 ("VERDICT PASS") only when every expected binary has all its
captures; each capture names, in BENCH-CFG, the suite and build of its file
name; prints exactly the workloads of that suite, each once, all ok=1; ends in
"RESULT PASS"; and all captures together agree on compiler, kernel, core,
timing clock, cpufreq governor and core frequency.  A capture file of an
unknown name fails too.  Anything else is exit 1, and no table is to be
trusted until the reason is understood.
"""

from __future__ import annotations

import re
import sys
from pathlib import Path

RUNS = 3
DSP = ["novec-O2", "compiler-O2", "neon-O2", "novec-O3a55", "compiler-O3a55", "neon-O3a55"]
SDK = ["O2", "O2a55", "O3", "O3a55", "O3a55novec"]
SDKDSP = ["plain-O2", "neon-O2", "plain-O3a55", "neon-O3a55"]
SDK_WORK = [
    "fft1024_mag_f32", "fir64_f32", "biquad4_f32", "stats_f32", "scale_q15", "decim3_q15",
    "pid_1000steps", "ahrs_1000steps", "crc16_4k",
    "fir64_call1", "fir64_call4", "fir64_call8", "fir64_call16",
    "fir8_call1", "fir8_call4", "fir8_call8", "fir8_call16",
]
# file name prefix -> (suite in BENCH-CFG, build names, workloads in order)
SUITES = {
    "a55-dsp-": ("cmsis-dsp", DSP, [
        "fft1024_mag_f32", "fir64_f32", "biquad4_f32", "stats_f32", "dot_f32", "dot_q15",
        "scale_q15", "cmplx_mag_f32", "mat32_f32", "mat32_q31", "mat32_q15", "mat32_q7",
    ]),
    "a55-sdk-": ("alp-sdk", SDK, SDK_WORK),
    # The SDK built with CMSIS-DSP (ALP_HAS_CMSIS_DSP=ON).
    "a55-sdkdsp-": ("alp-sdk", SDKDSP, SDK_WORK),
}
# Printed in a table of their own: the FIR in short calls.
CALLS = re.compile(r"^fir\d+_call\d+$")
TITLES = {
    "novec-O2": "no vectors -O2",
    "compiler-O2": "compiler -O2",
    "neon-O2": "Neon paths -O2",
    "novec-O3a55": "no vectors -O3 a55",
    "compiler-O3a55": "compiler -O3 a55",
    "neon-O3a55": "Neon paths -O3 a55",
    "O2": "-O2",
    "O2a55": "-O2 a55",
    "O3": "-O3",
    "O3a55": "-O3 a55",
    "O3a55novec": "-O3 a55, no vectors",
    "plain-O2": "library without Neon -O2",
    "plain-O3a55": "library without Neon -O3 a55",
}
BENCH = re.compile(r"^BENCH name=(\S+) .*?min_ns=([\d.]+) med_ns=([\d.]+) .*?ok=([01])$", re.M)
CFG = re.compile(
    r'^BENCH-CFG suite=(\S+) build=(\S+) compiler="([^"]*)" samples=(\d+) clock=(\S+)$', re.M
)
KERNEL = re.compile(r"^BENCH-HW kernel=(\S+) machine=(\S+)$", re.M)
FREQ = re.compile(r"^BENCH-HW when=(start|end) cpu=(\d+) governor=(\S+) cur_freq_khz=(\S+)$", re.M)


def judge(capture_dir: Path) -> tuple[dict, list[str], list[str]]:
    """Return ({binary: {name: [min_ns per run]}}, failures, notes)."""
    best: dict[str, dict[str, list[float]]] = {}
    fails: list[str] = []
    notes: list[str] = []
    # property -> {value: first file that had it}; more than one value = mixed
    seen: dict[str, dict[str, str]] = {}
    expected: set[str] = set()

    def same(key: str, value: str, where: str) -> None:
        seen.setdefault(key, {}).setdefault(value, where)

    for prefix, (suite, builds, workloads) in SUITES.items():
        for build in builds:
            binary = prefix + build
            for run in range(1, RUNS + 1):
                path = capture_dir / f"{binary}.{run}.txt"
                expected.add(path.name)
                if not path.is_file():
                    fails.append(f"{path.name}: missing")
                    continue
                text = path.read_text(encoding="utf-8", errors="replace")
                if text.rstrip("\n").split("\n")[-1] != "RESULT PASS":
                    fails.append(f"{path.name}: does not end in RESULT PASS")
                cfg = CFG.findall(text)
                if len(cfg) != 1:
                    fails.append(f"{path.name}: needs exactly one BENCH-CFG line")
                else:
                    got_suite, got_build, compiler, samples, clock = cfg[0]
                    if (got_suite, got_build) != (suite, build):
                        fails.append(f"{path.name}: is a capture of {got_suite} {got_build}")
                    same("compiler", compiler, path.name)
                    same("samples", samples, path.name)
                    same("timing clock", clock, path.name)
                    if clock != "CLOCK_MONOTONIC_RAW":
                        fails.append(f"{path.name}: timed on {clock}")
                kernel = KERNEL.findall(text)
                if len(kernel) != 1:
                    fails.append(f"{path.name}: needs exactly one kernel line")
                else:
                    same("kernel", " ".join(kernel[0]), path.name)
                freq = FREQ.findall(text)
                if [f[0] for f in freq] != ["start", "end"]:
                    fails.append(f"{path.name}: needs a start and an end cpufreq line")
                for _when, cpu, governor, khz in freq:
                    same("core", cpu, path.name)
                    same("governor", governor, path.name)
                    same("cur_freq_khz", khz, path.name)
                rows = BENCH.findall(text)
                names = [r[0] for r in rows]
                if names != workloads:
                    fails.append(f"{path.name}: not exactly the workload set of {suite}")
                for name, lo, _med, ok in rows:
                    if ok != "1":
                        fails.append(f"{path.name}: {name} ok=0")
                    best.setdefault(binary, {}).setdefault(name, []).append(float(lo))
            for name, values in best.get(binary, {}).items():
                if min(values) > 0 and max(values) / min(values) > 1.05:
                    spread = max(values) / min(values)
                    notes.append(f"{binary} {name}: spread {spread:.2f}x between runs")
    for path in sorted(capture_dir.glob("a55-*")):
        if path.name not in expected:
            fails.append(f"{path.name}: not an expected capture name")
    for key, values in seen.items():
        if len(values) > 1:
            where = ", ".join(f"{v!r} ({f})" for v, f in values.items())
            fails.append(f"mixed {key} across captures: {where}")
    if "n/a" in seen.get("cur_freq_khz", {}):
        notes.append("no cpufreq in sysfs: the core frequency is not known")
    return best, fails, notes


def table(best: dict, prefix: str, pairs: list[tuple[str, str]], calls: bool = False) -> str:
    _suite, builds, workloads = SUITES[prefix]
    workloads = [w for w in workloads if bool(CALLS.match(w)) == calls]
    head = ["workload (ns per run)", *(TITLES[b] for b in builds)]
    head += [f"{TITLES[a]} / {TITLES[b]}" for a, b in pairs]
    out = ["| " + " | ".join(head) + " |", "|" + "---|" * len(head)]
    for name in workloads:
        val = {v: min(best.get(prefix + v, {}).get(name, [float("nan")])) for v in builds}
        cells = [f"{val[v]:.0f}" for v in builds]
        cells += [f"{val[a] / val[b]:.2f}" for a, b in pairs]
        out.append("| " + " | ".join([name, *cells]) + " |")
    return "\n".join(out)


def main(argv: list[str]) -> int:
    if len(argv) != 2:
        print(__doc__, file=sys.stderr)
        return 2
    best, fails, notes = judge(Path(argv[1]))
    print("Table 1: CMSIS-DSP (ratio above 1: the second build is faster)\n")
    print(table(best, "a55-dsp-", [
        ("compiler-O2", "neon-O2"),
        ("compiler-O3a55", "neon-O3a55"),
        ("novec-O3a55", "neon-O3a55"),
    ]))
    print("\nTable 2: alp-sdk portable C (ratio above 1: the second build is faster)\n")
    print(table(best, "a55-sdk-", [("O2a55", "O3a55"), ("O2", "O2a55"), ("O3a55novec", "O3a55")]))
    print("\nTable 3: alp-sdk FIR in short calls, 1024 samples per run\n")
    print(table(best, "a55-sdk-", [("O2a55", "O3a55")], calls=True))
    print("\nTable 4: alp-sdk with CMSIS-DSP (ratio above 1: the second build is faster)\n")
    pairs = [("plain-O2", "neon-O2"), ("plain-O3a55", "neon-O3a55")]
    print(table(best, "a55-sdkdsp-", pairs))
    print()
    print(table(best, "a55-sdkdsp-", pairs, calls=True))
    for line in notes:
        print(f"NOTE {line}")
    for line in fails:
        print(f"FAIL {line}")
    print("VERDICT " + ("FAIL" if fails else "PASS"))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
