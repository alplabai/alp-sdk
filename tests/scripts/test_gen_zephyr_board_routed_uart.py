# Copyright 2026 Alp Lab AB
# SPDX-License-Identifier: Apache-2.0
"""Routed E1M UARTs get pinctrl, a node enable and an `alp-uartN` alias (#3136).

E1M UART1 = Alif uart3.  RTS/CTS are not edge functions: board.yaml names the
spare E1M pads (`rts_pad` A19 = P7_3, `cts_pad` AB2 = P5_4) and the generator
resolves them through metadata/pinmux/aen.yaml + aen/uart-flow-control.yaml.
"""

from __future__ import annotations

import sys
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "scripts"))

from gen_zephyr_board import ZephyrBoardEmitError, emit_zephyr_board  # noqa: E402

META = REPO / "metadata"
CORE = "m55_hp"


def _emit(uart: dict, sku: str = "E1M-AEN801", core: str = CORE,
          extra: dict | None = None) -> tuple[str, str]:
    routes = {"buses": [{"e1m": "E1M_UART0", "macro": "X_CONSOLE"},
                        {"e1m": "E1M_UART1", "macro": "X_UART1", **uart}],
              **(extra or {})}
    files = emit_zephyr_board(sku, core, META, routes)
    pin = next(v for k, v in files.items() if k.endswith("-pinctrl.dtsi"))
    dts = next(v for k, v in files.items() if k.endswith(".dts"))
    return pin, dts


def test_uart3_flow_control_pinctrl_and_node() -> None:
    pin, dts = _emit({"rts_pad": "A19", "cts_pad": "AB2"})
    group = pin.split("pinctrl_uart3: pinctrl_uart3 {")[1].split("\n\t};")[0]
    for macro in ("PIN_P1_2__UART3_RX_A", "PIN_P1_3__UART3_TX_A",
                  "PIN_P7_3__UART3_RTS_B", "PIN_P5_4__UART3_CTS_A"):
        assert f"pinmux = <{macro}>;" in group
    # RX and CTS are inputs; TX and RTS are not.
    for macro, is_input in (("UART3_RX_A", True), ("UART3_TX_A", False),
                            ("UART3_RTS_B", False), ("UART3_CTS_A", True)):
        body = group.split(macro)[1].split("};")[0]
        assert ("input-enable;" in body) is is_input, macro
    node = dts.split("&uart3 {")[1].split("};")[0]
    assert 'status = "okay";' in node
    assert "pinctrl-0 = <&pinctrl_uart3>;" in node
    assert "hw-flow-control;" in node
    assert "alp-uart1 = &uart3;" in dts


def test_uart3_without_flow_control_has_no_rts_cts() -> None:
    pin, dts = _emit({})
    assert "UART3_RTS" not in pin and "UART3_CTS" not in pin
    assert "hw-flow-control" not in dts
    assert "alp-uart1 = &uart3;" in dts


@pytest.mark.parametrize("sku,core", [
    ("E1M-AEN801", "m55_he"), ("E1M-AEN803", "m55_hp"), ("E1M-AEN803", "m55_he")])
def test_other_skus_and_cores(sku: str, core: str) -> None:
    pin, dts = _emit({"rts_pad": "A19", "cts_pad": "AB2"}, sku, core)
    assert "pinmux = <PIN_P7_3__UART3_RTS_B>;" in pin
    assert "hw-flow-control;" in dts and "alp-uart1 = &uart3;" in dts


def test_console_only_routes_emit_no_uart3() -> None:
    files = emit_zephyr_board(
        "E1M-AEN801", CORE, META,
        {"buses": [{"e1m": "E1M_UART0", "macro": "X_CONSOLE"}]})
    for name, text in files.items():
        assert "pinctrl_uart3" not in text and "alp-uart1" not in text, name


def test_console_only_routes_leave_output_unchanged() -> None:
    plain = emit_zephyr_board("E1M-AEN801", CORE, META)
    routed = emit_zephyr_board(
        "E1M-AEN801", CORE, META,
        {"buses": [{"e1m": "E1M_UART0", "macro": "X_CONSOLE"}]})
    assert plain == routed


def test_pad_without_uart_alternate_is_refused() -> None:
    with pytest.raises(ZephyrBoardEmitError, match="uart-flow-control.yaml"):
        _emit({"rts_pad": "A3", "cts_pad": "AB2"})


@pytest.mark.parametrize("uart,extra,msg", [
    ({"rts_pad": "A19", "cts_pad": "AB2"},
     {"can": [{"e1m": "E1M_CAN0", "macro": "X_CAN"}]}, "already used by route E1M_CAN0"),
    ({"rts_pad": "A19", "cts_pad": "AB2"},
     {"i2s": [{"e1m": "E1M_PDM1", "macro": "X_PDM"}]}, "already used by route E1M_PDM1"),
    ({"rts_pad": "A19", "cts_pad": "AB2"},
     {"gpio": [{"e1m": "E1M_GPIO_PWM6", "macro": "X_G"}]}, None),
    ({"rts_pad": "A19", "cts_pad": "A19"}, None, "both 'A19'"),
    ({"rts_pad": "A19"}, None, "both rts_pad and cts_pad"),
    ({"cts_pad": "AB2"}, None, "both rts_pad and cts_pad"),
])
def test_bad_flow_control_routes_are_refused(uart, extra, msg) -> None:
    if msg is None:
        _emit(uart, extra=extra)       # unrelated pad: accepted
        return
    with pytest.raises(ZephyrBoardEmitError, match=msg):
        _emit(uart, extra=extra)


def test_gpio_on_the_rts_pad_is_refused() -> None:
    # A19 is CAN_STBY; AB2 is PDM_D1 -- a PDM1 or GPIO route on AB2 clashes.
    with pytest.raises(ZephyrBoardEmitError, match="AB2"):
        _emit({"rts_pad": "A19", "cts_pad": "AB2"},
              extra={"i2s": [{"e1m": "E1M_PDM1", "macro": "X"}]})


def test_e1m_x_uart_is_refused_on_aen() -> None:
    with pytest.raises(ZephyrBoardEmitError, match="E1M-X"):
        emit_zephyr_board("E1M-AEN801", CORE, META,
                          {"buses": [{"e1m": "E1M_X_UART1", "macro": "X"}]})
