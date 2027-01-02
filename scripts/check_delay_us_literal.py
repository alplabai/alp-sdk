#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Reject an `alp_delay_us()` wait of 1 ms or more under chips/, given as a literal or a named constant.

`alp_delay_us()` is documented (`include/alp/peripheral.h`) as a
non-yielding busy-wait -- Zephyr's backend (`src/zephyr/delay_zephyr.c`)
routes it straight to `k_busy_wait()`, which never releases the CPU to
other threads. It is scoped to sub-millisecond hardware-timing sequences
only; `alp_delay_ms()` (-> `k_msleep()`, which yields) is the contract for
anything a millisecond or longer.

Issue #1621: 34 chip-driver call sites passed a fixed literal >= 1000 (up
to `alp_delay_us(1500000)`, a 1.5 s spin in
`chips/ublox_sara_r5/ublox_sara_r5.c`) through the non-yielding primitive,
stalling every equal-or-lower-priority thread on that core for the whole
window -- long enough to starve a watchdog-feed thread. Issue #3252: a
50 ms wait went unnoticed because it was a parameter, not a literal.

For every call in a `.c` or `.h` file under chips/, the script works out the
largest value the argument can have. It understands integer literals,
`+ - * / % << >>`, integer casts, `c ? a : b` (the larger branch), `x % N`
(at most N - 1, for any plain x), and names defined by an object-like
`#define` or a `const` integer in the same file, in a header of the same
chip directory, or in `include/alp/chips/*.h`. If one name has several
definitions, the largest counts.

  - 1000 or more fails.
  - An argument it cannot evaluate (a parameter, a struct field, an array
    element, a function call) fails unless REVIEWED lists it with a reason.
    REVIEWED is the list of what this check cannot judge. An entry that no
    longer matches a call fails too.

It cannot see:

  - many short waits in a loop, which can add up to far more than 1 ms;
  - the value of a REVIEWED argument, or a change to it after the review;
  - a constant that the build overrides with -D;
  - a busy-wait that does not go through a call spelled `alp_delay_us(...)`
    (a macro, a function pointer, `k_busy_wait()`);
  - code outside chips/.

Run locally:

    python3 scripts/check_delay_us_literal.py
"""
from __future__ import annotations

import ast
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

_THRESHOLD_US = 1000

# (file, argument with all whitespace runs as one space) -> why the wait may
# stay on alp_delay_us(). Say what bounds the value, or that nothing does.
REVIEWED: dict[tuple[str, str], str] = {
    (
        "chips/cc3501e/cc3501e_core.c",
        "(ctx->last_xfer_end_us == 0u) ? fallback_us : (uint32_t)(fallback_us - since)",
    ): "Reply gate of a live SPI exchange, at most CC3501E_REPLY_GATE_LARGE_US "
    "(2000 us); a sleep rounded up to a system tick would slow every large frame.",
    (
        "chips/gd32g553/gd32g553.c",
        "reply_staging_gap_us(cmd, req_payload, req_payload_len, reply_max)",
    ): "Gap before the first reply read: 35 us plus 8 us per ADC sample or 45 ns "
    "per frame byte, tuned on the bench.",
    (
        "chips/gd32g553/gd32g553.c",
        "gd32g553_reply_retry_us[attempt]",
    ): "Reply re-read ladder, last step 1600 us; a sleep rounded up to a system "
    "tick would exceed its 3.2 ms total bound (#1621).",
    (
        "chips/gd32g553/gd32g553.c",
        "ctx->power_wake_latency_us",
    ): "Bridge wake wait set by the caller, 2000 us by default. Nothing keeps it "
    "below 1 ms: this one is a known busy-wait, not a proven-short one.",
}

_NOT_CODE_RE = re.compile(
    r"/\*.*?\*/|//[^\n]*|\"(?:\\.|[^\"\\\n])*\"|'(?:\\.|[^'\\\n])'", re.DOTALL
)
_CALL_RE = re.compile(r"\balp_delay_us\s*\(")
_DEFINE_RE = re.compile(r"^[ \t]*#[ \t]*define[ \t]+(\w+)[ \t]+(\S.*)$", re.MULTILINE)
_CONST_RE = re.compile(
    r"\bconst\s+(?:u?int(?:8|16|32|64)_t|size_t|unsigned(?:\s+int)?|int)\s+"
    r"(\w+)\s*=\s*([^;{]+);"
)
_CAST_RE = re.compile(r"\(\s*(?:u?int(?:8|16|32|64)_t|size_t|unsigned(?:\s+int)?|int)\s*\)")
_NUMBER_RE = re.compile(r"\b(0[xX][0-9a-fA-F']+|\d[\d']*)[uUlL]*\b")
_MODULO_RE = re.compile(r"[A-Za-z_][\w.]*(?:->\w+)*\s*%\s*(\w+)")

Constants = dict[str, set[str]]


def _strip_non_code(text: str) -> str:
    """Blank out comments and strings, keeping every line number."""
    return _NOT_CODE_RE.sub(lambda m: " " + "\n" * m.group().count("\n"), text)


def _collect_constants(code: str, into: Constants) -> None:
    joined = code.replace("\\\n", " ")
    for regex in (_DEFINE_RE, _CONST_RE):
        for name, value in regex.findall(joined):
            into.setdefault(name, set()).add(value.strip())


def _split_ternary(expr: str) -> tuple[str, str] | None:
    """The two branches of a top-level `c ? a : b`, or None."""
    depth = nested = 0
    question = -1
    for i, ch in enumerate(expr):
        if ch in "([":
            depth += 1
        elif ch in ")]":
            depth -= 1
        elif depth == 0 and ch == "?":
            if question < 0:
                question = i
            else:
                nested += 1
        elif depth == 0 and ch == ":" and question >= 0:
            if nested == 0:
                return expr[question + 1 : i], expr[i + 1 :]
            nested -= 1
    return None


def _strip_parens(expr: str) -> str:
    """Drop parentheses that enclose the whole expression."""
    expr = expr.strip()
    while expr.startswith("("):
        depth = 0
        for i, ch in enumerate(expr):
            depth += (ch == "(") - (ch == ")")
            if depth == 0:
                break
        if i != len(expr) - 1:
            break
        expr = expr[1:-1].strip()
    return expr


def _c_int(match: re.Match[str]) -> str:
    digits = match.group(1).replace("'", "")
    octal = len(digits) > 1 and digits.isdigit() and digits.startswith("0")
    return str(int(digits, 8 if octal else 0))


def _evaluate(node: ast.AST, constants: Constants, seen: frozenset[str]) -> int | None:
    if isinstance(node, ast.Expression):
        return _evaluate(node.body, constants, seen)
    if isinstance(node, ast.Constant) and isinstance(node.value, int):
        return node.value
    if isinstance(node, ast.Name):
        if node.id in seen or node.id not in constants:
            return None
        values = [_upper_bound(v, constants, seen | {node.id}) for v in constants[node.id]]
        known = [v for v in values if v is not None]
        return max(known) if len(known) == len(values) else None
    if isinstance(node, ast.BinOp):
        left = _evaluate(node.left, constants, seen)
        right = _evaluate(node.right, constants, seen)
        if left is None or right is None:
            return None
        if isinstance(node.op, ast.Add):
            return left + right
        if isinstance(node.op, ast.Sub):
            return left - right
        if isinstance(node.op, ast.Mult):
            return left * right
        if isinstance(node.op, ast.Div) and right > 0:
            return left // right
        if isinstance(node.op, ast.Mod) and right > 0:
            return left % right
        if isinstance(node.op, ast.LShift) and 0 <= right < 64:
            return left << right
        if isinstance(node.op, ast.RShift) and 0 <= right < 64:
            return left >> right
    return None


def _upper_bound(
    expr: str, constants: Constants, seen: frozenset[str] = frozenset()
) -> int | None:
    """Largest value `expr` can have, or None if the script cannot tell."""
    expr = _strip_parens(_CAST_RE.sub(" ", expr))
    branches = _split_ternary(expr)
    if branches is not None:
        bounds = [_upper_bound(b, constants, seen) for b in branches]
        return None if None in bounds else max(b for b in bounds if b is not None)
    try:
        python_expr = _NUMBER_RE.sub(_c_int, expr)
        value = _evaluate(ast.parse(python_expr, mode="eval"), constants, seen)
    except (SyntaxError, ValueError):
        value = None
    if value is None:
        modulo = _MODULO_RE.fullmatch(expr)
        if modulo is not None:
            divisor = _upper_bound(modulo.group(1), constants, seen)
            if divisor is not None and divisor > 0:
                return divisor - 1
    return value


def _calls(code: str) -> list[tuple[int, str]]:
    """(line, argument) of every alp_delay_us() call."""
    found: list[tuple[int, str]] = []
    for m in _CALL_RE.finditer(code):
        depth = 1
        end = m.end()
        while end < len(code) and depth:
            depth += (code[end] == "(") - (code[end] == ")")
            end += 1
        argument = " ".join(code[m.end() : end - 1].split())
        found.append((code.count("\n", 0, m.start()) + 1, argument))
    return found


def find_problems(
    root: Path, reviewed: dict[tuple[str, str], str] | None = None
) -> list[str]:
    reviewed = reviewed or {}
    problems: list[str] = []
    chips_dir = root / "chips"
    if not chips_dir.is_dir():
        return problems

    public: Constants = {}
    for header in sorted((root / "include" / "alp" / "chips").glob("*.h")):
        _collect_constants(_strip_non_code(header.read_text(encoding="utf-8")), public)

    unused = set(reviewed)
    for path in sorted(p for p in chips_dir.rglob("*") if p.suffix in (".c", ".h")):
        code = _strip_non_code(path.read_text(encoding="utf-8"))
        calls = _calls(code)
        if not calls:
            continue
        constants = {name: set(values) for name, values in public.items()}
        for header in sorted(path.parent.glob("*.h")):
            _collect_constants(
                _strip_non_code(header.read_text(encoding="utf-8")), constants
            )
        _collect_constants(code, constants)

        rel = path.relative_to(root).as_posix()
        for lineno, argument in calls:
            value = _upper_bound(argument, constants)
            if value is not None:
                if value >= _THRESHOLD_US:
                    shown = "" if _NUMBER_RE.fullmatch(argument) else f" ({value} us)"
                    problems.append(
                        f"{rel}:{lineno}: alp_delay_us({argument}){shown} is a "
                        f"non-yielding >= 1ms spin (#1621) -- use "
                        f"alp_delay_ms({-(-value // 1000)}) instead so the "
                        f"calling thread yields the CPU"
                    )
            elif (rel, argument) in reviewed:
                unused.discard((rel, argument))
            else:
                problems.append(
                    f"{rel}:{lineno}: cannot tell how long alp_delay_us({argument}) "
                    f"busy-waits (#3252) -- sleep the whole milliseconds with "
                    f"alp_delay_ms(x / 1000u) and spin only alp_delay_us(x % 1000u), "
                    f"or add the call to REVIEWED in this script with the reason"
                )
    for rel, argument in sorted(unused):
        problems.append(
            f"{rel}: REVIEWED lists alp_delay_us({argument}), but there is no such "
            f"call that needs it -- remove the entry"
        )
    return problems


def main() -> int:
    problems = find_problems(ROOT, REVIEWED)
    if problems:
        for p in problems:
            print(f"delay-us-literal: {p}", file=sys.stderr)
        return 1
    print(
        "OK: no alp_delay_us() call under chips/ is known to wait 1 ms or more; "
        f"{len(REVIEWED)} reviewed argument(s) cannot be evaluated."
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
