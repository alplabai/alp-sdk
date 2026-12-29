# UART write with a time limit on E1M-AEN -- bench steps

The program in `tests/zephyr/aen_uart_write_timeout` checks `alp_uart_write_timeout()` on a real
E1M-AEN module (alp-sdk#3247). The host tests in `tests/zephyr/uart_write_timeout` run the same
wait loop against a model of the UART registers.

**State: passed in 3 of 3 runs on an E1M-AEN803, M55-HE (2026-12-29).** The results and what they do
not show are at the end.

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

## Before the run

- **Halt Linux on the A32 cores.** The program was only run this way.
- **Nothing else may use UART3**, Linux included. The program sets its registers.
- **The PDM clock `PDM_C1` must be off.** On the E1M-EVK, `PDM_D1` is the data line of two
  microphones (U25 and U26), and they can drive the CTS pad while they are clocked. Connect nothing else
  to AB2.

The program also writes registers that it shares with other users:

- `UART_CTRL` in CLKCTL_PER_SLV holds the clock bits of all UARTs. Each open of UART3 reads and
  writes it once and changes only the bits of UART3. If Linux changed it at the same moment, one of
  the two changes could be lost.
- Bit 0 of the VBAT `GPIO_CTRL` register (flex-IO pads at 1.8 V). Every image for this board sets it
  at boot.
- The interrupt bits of the two Secure Enclave mailboxes of the M55-HE, at boot.

The clock of UART3 stays on after the run, until a power cycle.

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
   `tan flash --sdk-root <alp-sdk> --project "$T" --ram --core m55_he --confirm --probe-usb-path <bus-port> --ram-console --wait 20`.
   The program takes about 3 seconds if all goes well. With failing checks it can take about
   12 seconds, so do not read the output earlier than 20 seconds after the start.
3. The last line must be:

   ```text
   RESULT PASS: 5 passed, 0 failed, 0 not tested
   ```

`FAIL` lines above it name the check. `RESULT NOT TESTED` means that at least one case could not
run; the `NOT TESTED:` line says why. If the `RESULT` line is missing, the program stopped in the
case that was printed last.

Record in alp-sdk#3247: the SDK commit (`git rev-parse HEAD`), the module, the EVK revision and the
whole output.

## Result

2026-12-29, E1M-AEN803 (2626-r2), M55-HE, program in RAM, commit `ddf9e4bc4`. Linux had booted and
was halted. There was no power cycle between the runs. The image was built with Twister, not with the `tan build` command above. It was
loaded with `tan flash --ram` (tan 0.9.0-rc6.dev0). The EVK revision was not recorded.

All three runs printed the same text, down to every number, and ended with:

```text
RESULT PASS: 5 passed, 0 failed, 0 not tested
```

| Measured | Result |
|---|---|
| Stuck line, 256 bytes, limit 100 ms | `ALP_ERR_TIMEOUT` after 100201 us, 32 bytes accepted, `TFL` 32; the 1 ms timer ran 100 times |
| Full FIFO, limit 0 | 0 bytes, 2 us |
| The other 224 bytes after the release | `ALP_OK`, 16588 us |
| Loopback, 40 bytes, limit 20 ms | `ALP_ERR_TIMEOUT` after 20200 us, 32 bytes accepted; then the other 8. All 40 came back once and in order |
| Close during an endless write | `alp_uart_close()` took 182 us; the write ended with `ALP_ERR_NOT_READY` and 32 bytes; the port opened again and sent 64 bytes |
| 4 KiB at 115200 baud | 352600 us (wire time 355555 us), 94.4 % of the CPU free |
| 4 KiB at 921600 baud, not judged | 48804 us (wire time 44444 us, so 9.8 % longer), 91.9 % of the CPU free. The cause was not examined |

At 115200 baud the call returns before the last bytes are on the wire, so its time is a little
shorter than the wire time.

The whole MRAM was read before the runs and again after them and a power cycle. It is identical.

What these runs do not show:

- **No electrical signal was measured.** TX, RX and RTS have no pad. That bytes were sent is seen from
  the FIFO level, and the data was compared in the internal loopback only.
- Only UART3, on the M55-HE of one module. Not the M55-HP.
- Not beside a running Linux.
- No run started directly after a power cycle, and runs 2 and 3 started with the clock of UART3 on.
- `alp_uart_write()` itself was not tested.
- An open with another line format while the UART is still busy (`ALP_ERR_BUSY`) is tested on the
  host only.
