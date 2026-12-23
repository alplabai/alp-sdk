# SPDX-License-Identifier: Apache-2.0
"""SCL rate of the E1M-AEN I2C buses, calculated from what the boards set (#3274).

i2c_dw derives its SCL counts from CONFIG_I2C_DW_CLOCK_SPEED (MHz), not from the
devicetree clock, and nothing fails when the two differ: the bus is just too
fast.  This repeats the driver's arithmetic (Zephyr 4.5 drivers/i2c/i2c_dw.h).
"""
import re
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
BOARDS = sorted((ROOT / "zephyr/boards/alp").glob("e1m_aen*"))
DTS = ROOT / "zephyr/dts"

# SYST_PCLK in upstream dts/arm/alif/ensemble/common/ensemble_common.dtsi; the
# console UARTs divide the same clock.
PCLK_MHZ = 100
SPIKE = 5  # fs-spike-len of every Ensemble I2C node

# requested rate -> (hcnt, lcnt) for a clock in MHz, UM10204 minimum SCL low time in ns
SPEEDS = {
    100_000: (lambda c: (c * 4, c * 5), 4700),
    400_000: (lambda c: (c * 6 // 8, c * 7 // 8), 1300),
    1_000_000: (lambda c: (c * 2 // 8, c * 2 // 8), 500),
}


def _dt_text(path: Path) -> str:
    """The file with its alp-sdk includes expanded, comments removed."""
    text = re.sub(r"/\*.*?\*/", "", path.read_text(encoding="utf-8"), flags=re.S)

    def expand(m: re.Match) -> str:
        inc = DTS / m.group(1)
        return _dt_text(inc) if inc.is_file() else ""

    return re.sub(r"#include <(alif/[^>]+)>", expand, text)


def _last_int(pattern: str, text: str, default: int) -> int:
    found = re.findall(pattern, text)
    return int(found[-1]) if found else default


def test_all_aen_boards_are_found():
    assert len(BOARDS) >= 6


@pytest.mark.parametrize("board", BOARDS, ids=lambda p: p.name)
@pytest.mark.parametrize("rate", SPEEDS)
@pytest.mark.parametrize("bus", ["i2c0", "i2c1", "i2c2", "i2c3"])
def test_scl_is_not_faster_than_requested(board, rate, bus):
    kconfig = (board / "Kconfig.defconfig").read_text(encoding="utf-8")
    clock = _last_int(r"configdefault I2C_DW_CLOCK_SPEED\n\tdefault (\d+)\n", kconfig, 32)

    dts = _dt_text(next(board.glob("*.dts")))
    node = "\n".join(re.findall(rf"&{bus} \{{(.*?)\n\}};", dts, flags=re.S))
    counts, min_low_ns = SPEEDS[rate]
    hcnt, lcnt = counts(clock)
    hcnt += _last_int(r"hcnt-offset = <(\d+)>", node, 0)
    lcnt += _last_int(r"lcnt-offset = <(\d+)>", node, 0)

    # CONFIG_I2C_DW_IC_CLK_FREQ_OPTIMIZATION=y on every Ensemble:
    # SCL high = HCNT + spike length + 3 cycles, SCL low = LCNT cycles.
    scl_hz = PCLK_MHZ * 1_000_000 / (hcnt + SPIKE + 3 + lcnt)
    assert scl_hz <= rate, f"{bus}: {scl_hz:.0f} Hz on the bus for {rate} Hz requested"
    assert lcnt * 1000 / PCLK_MHZ >= min_low_ns, f"{bus}: SCL low time too short at {rate} Hz"
    # Not needlessly slow either.
    assert scl_hz >= 0.6 * rate
