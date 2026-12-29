# UART write with a time limit on E1M-AEN -- bench steps

The program in `tests/zephyr/aen_uart_write_timeout` checks `alp_uart_write_timeout()` on a real
E1M-AEN module (alp-sdk#3247). The host tests in `tests/zephyr/uart_write_timeout` run the same
wait loop against a model of the UART registers.

**State: not run on a board yet.**

Target: E1M-AEN803 on an E1M-EVK, M55-HE. The program runs from RAM (code in ITCM, data in DTCM).
It does not write MRAM or SRAM0.

It leaves UART5, the console of the board, alone. The overlay disables `uart5`, because an enabled
node alone is enough for its driver to set the pads, the baud rate and the interrupt mask at boot.
A build check fails if UART5 is enabled or if UART3 is not the only enabled UART. `i2c0`, `i2c2`,
`ethosu85`, `som_power` and the GPIO ports are disabled for the same reason.

## How the transmitter gets stuck without a wire

The program opens UART3 (E1M UART1) with RTS/CTS and gives it one pad: CTS on P5_4 (E1M AB2,
`PDM_D1`), as an input. The pad's own pull-up makes CTS high, so the UART must not send. The
pull-down makes it low, so it may.

The pads for TX, RX and RTS are not set up. **Do not add RTS:** its pad P7_3 (E1M A19) is also
`CAN_STBY`.

The program first checks that P5_4 is a free input and that `MSR.CTS` follows the pull. If not, it
prints `NOT TESTED` and stops. It writes the old pad setting back at the end. It never calls the
plain `alp_uart_write()`, which would hang on the stuck line with interrupts locked.

Leave AB2 unconnected, and stop anything that uses the PDM microphone input `PDM_D1`.

## Cases

| Case | Expected |
|---|---|
| timeout on a stuck line, then resume | `ALP_ERR_TIMEOUT` after 100 ms with 32 bytes accepted and `TFL` 32; a 1 ms timer keeps running during the wait; a limit of 0 returns at once; after the release `TFL` goes to 0 and the rest is accepted |
| data across a timeout | in internal loopback, 40 bytes come back once and in order, although the call timed out after 32. If the loopback does not hold the transmitter, only this case is `NOT TESTED` |
| close during an endless write, then reopen | a write with `UINT32_MAX` ends with `ALP_ERR_NOT_READY` and the count 32, `alp_uart_close()` returns within 10 ms, and the port opens and sends again |
| 4 KiB on a free line | at line rate for 115200 baud, with at least half of the CPU free. The figures at 921600 baud are printed only |

## Build

```sh
T=<alp-sdk>/tests/zephyr/aen_uart_write_timeout
tan build --sdk-root <alp-sdk> --project "$T" \
  --board alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he
```

## Run

1. Hold the reservation for the bench place.
2. Load and start the image from RAM, and read the output:
   `tan flash --sdk-root <alp-sdk> --project "$T" --ram --core m55_he --confirm --probe-usb-path <bus-port> --ram-console --wait 10`.
   The program itself should take about 3 seconds.
3. The last line must be:

   ```text
   RESULT PASS: 5 passed, 0 failed, 0 not tested
   ```

`FAIL` lines above it name the check. `RESULT NOT TESTED` means that at least one case could not
run; the `NOT TESTED:` line says why. If the `RESULT` line is missing, the program stopped in the
case that was printed last.

Record in alp-sdk#3247: the SDK commit (`git rev-parse HEAD`), the module, the EVK revision and the
whole output.
