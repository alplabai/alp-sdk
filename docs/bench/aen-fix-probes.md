# E1M-AEN probes for three earlier fixes -- bench steps

The program in `tests/zephyr/aen_fix_probes` checks three fixes on a real E1M-AEN module
(alp-sdk#3254). Their unit tests use fake devices.

**State: passed on a board, 2 of 2 runs (2026-12-29).** The result is at the end of this page.

| Issue | What the program does | Expected |
|---|---|---|
| #1637 | opens the watchdog with `flags` 0, then with each pause option, then with 0 again | `flags` 0 works each time; `ALP_WDT_PAUSE_IN_SLEEP` and `ALP_WDT_PAUSE_HALTED_BY_DEBUG` give `ALP_ERR_NOSUPPORT` and leave no watchdog running |
| #1618 | enables the interrupt on two Alif pads through the CC3501E GPIO proxy and makes one falling edge on each | the callback of that pad runs, with its own handle and user pointer; the other one does not |
| #1619 | opens I2S for TX and writes three blocks at once, then exactly one | `ALP_ERR_OUT_OF_RANGE`, then `ALP_OK`; the memory after the block pool is unchanged |

Target: E1M-AEN803 on an E1M-EVK, M55-HE. The program runs from RAM (code in ITCM, data in DTCM).
It does not write MRAM or SRAM0, and it does not use the UART. It is made so that Linux can stay
on, but that is not tested: Linux was halted for the runs.

**What it does not show.**

- #1637: the watchdog of E1M-AEN has no pause, so the test is about the refusal. It does not
  measure a pause.
- #1618: a pin that the CC3501E itself controls refuses `alp_gpio_irq_enable()` with
  `ALP_ERR_NOSUPPORT` by design. The fix is about the pins that the proxy passes on to the Alif
  GPIO driver, so nothing is attached and the CC3501E is not used.
- #1619: no sound and no clock. The stream is never started. The block pool holds two blocks, so
  the write has three: without the fix, the third one lands in the memory that the program checks.
- #1620 (Bluetooth GATT) is not here. On E1M-AEN the CC3501E Bluetooth backend is used in the
  normal build, and that fix is in the Zephyr Bluetooth backend.

## Why it is safe for the pads

The program drives no pad.

- **I2S.** On a stock E1M-EVK 2626-R2 the mux U46 holds P9_3, P9_4 and P9_5 low, and I2S3 must not
  drive them. The `i2s3` node of this program has no `pinctrl-0`, so the driver leaves the pads as
  they are. The program does not build if the property is there. If an earlier program has left
  one of these pads on I2S3, it prints `SKIP` and does not start the block. **Do not add
  `i2s3-enable-post-u46-rework.overlay` from the I2S example.**
- **GPIO.** The two pads are P13_5 (E1M `I2S1_SDO`, Arduino `CK_DIO1`) and P13_4 (E1M `I2S1_SDI`,
  mikroBUS `INT`). They stay inputs. The edge comes from changing the pad's own pull from up to
  down. The program prints `SKIP` if a pad is an output or has another function, if somebody uses
  interrupts of port 13, or if a pad does not follow its pull. It writes the old pad settings back
  at the end. The program cannot detect that Linux reads these pads as plain inputs, so check that
  no Linux driver uses them before a run with Linux on.

- **Start-up.** The SDK's SoM power layer (it sets pads at boot), boot banner, hardware-info reader
  and console are off, and the UART driver is not built. Port 13 and I2S3 start from the program,
  after its checks. The start-up code still sets the 1.8 V mode of the flex pads, as every program
  for this board does.

Take shields and click boards off the Arduino and mikroBUS headers, and leave P13_4 and P13_5
unconnected. Both pads followed their pull in the runs below. That shows that nothing held them
strongly. It does not show that nothing is connected.

## Build

```sh
T=<alp-sdk>/tests/zephyr/aen_fix_probes
tan build --sdk-root <alp-sdk> --project "$T" \
  --board alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he
```

Before the first run, check the built devicetree. In
`$T/build/m55_he-zephyr/build/zephyr/zephyr.dts` the node `i2s3` must have no `pinctrl-0`:

```sh
sed -n '/i2s3: /,/};/p' "$T/build/m55_he-zephyr/build/zephyr/zephyr.dts"
```

## Run

1. Hold the reservation for the bench place.
2. Load and start the image from RAM, and read the output:
   `tan flash --sdk-root <alp-sdk> --project "$T" --ram --core m55_he --confirm --probe-usb-path <bus-port> --ram-console --wait 5`.
   The text is in `ram_console_buf`. The program itself should take less than a second.
3. The last line must be:

   ```text
   RESULT #1637 PASS, #1618 PASS, #1619 PASS
   ```

`FAIL` lines above it name the check. `SKIP` means that nothing was tested; the line before says
why. After an I2S or GPIO `SKIP`, power-cycle the board and run again before any other program.
If the `RESULT` line is missing, the program stopped in the part that was printed last.

Record in alp-sdk#3254: the SDK commit (`git rev-parse HEAD`), the module, the EVK revision and
the whole output.

After the run gpio13 has all its interrupts masked and the clock of I2S3 is on. A power cycle
restores both.

## Result

2026-12-29, E1M-AEN803, M55-HE, program in RAM, commit `70ac8a697`. Linux had booted and was
halted. The image was built with Twister, not with the `tan build` command above, with
`CONFIG_ALP_SDK_ALIF_SE_SYS_REBOOT=n`. It was loaded with `tan flash --ram`.

Both runs, with a power cycle between them, ended with:

```text
RESULT #1637 PASS, #1618 PASS, #1619 PASS
```

No line was `FAIL` or `SKIP`.

- **#1637.** `flags` 0 opened three times. Each time the watchdog counted and was fed. Each time
  it was off after disable and close (CTRL bits 0 and 1 clear, value standing still). After the
  run CTRL read 00000000. Both pause options gave `ALP_ERR_NOSUPPORT` and left no watchdog
  running. No deadline was missed.
- **#1618.** P13_5 and P13_4 read 1 with pull-up and 0 with pull-down. Each gave exactly 1 call,
  with its own handle and user pointer.
- **#1619.** 3 blocks gave `ALP_ERR_OUT_OF_RANGE`, exactly 1 block gave `ALP_OK`, and the memory
  after the pool was intact. No I2S clock or sound.

Not tested: M55-HP, a run with Linux on.
