# ADC reads with a time limit on E1M-AEN -- bench steps

The program in `tests/zephyr/aen_adc_limit` checks the time limit and the two locks in the Alif ADC
driver on a real E1M-AEN module (alp-sdk#3247). The host tests in `tests/unit/adc_alif_limit` run
the same driver against a model of the converter.

**State: not run on a board yet.** The program was only built.

Target: E1M-AEN803 on an E1M-EVK, M55-HE. The program runs from RAM (code in ITCM, data in DTCM).
It does not write MRAM or SRAM0, uses no UART and no other bus, and has no watchdog. Nothing has to
be connected, and nothing should be plugged into Arduino A0 to A3 or the mikroBUS ANA pin: the
program reads ADC inputs that can lead there.

## How a read gets stuck without a wire

A read ends with the DONE1 interrupt of its ADC. The program switches this interrupt off for
`adc12_0` in the interrupt controller of the core. The converter finishes, but the driver does not
hear of it. Switching the interrupt on again lets a hanging read of the old driver finish, so the
program also runs to its end with that driver.

Each read that can hang runs in its own thread. The main thread prints `HANG` when a call takes
longer than 200 ms (3 s for the ADC24).

## Before the run

- **Halt Linux on the A32 cores.**
- **Nothing else may use an ADC, a DAC or an analog comparator.** The driver sets up the clocks, the
  reference voltage and the gain that these blocks share.

`uart5`, `i2c0`, `i2c2`, `ethosu85`, `som_power` and the GPIO ports are disabled in the overlay,
because the driver of an enabled node sets up pads and registers at boot. The ADC clocks and the
analog supply stay on after the run, until a power cycle.

## Cases

They run in this order.

| Case | Expected |
|---|---|
| 1. 100 reads of one input | all `ALP_OK`, each in less than 5 ms. The shortest and the longest time are printed |
| 2. inputs 0 and 6 of one ADC in turn | 5 good reads of each. After each read the start input in `ADC_SEQUENCER_CTRL` (`0x49020034`, bits 15-12) is the input that was read |
| 3. a single-ended and a differential input in turn | 5 good reads of each. After each read the differential bit of `adc12_0` (`0x49020038`, bit 1) fits the input that was read |
| 4. a read without its DONE1 interrupt | `-ETIMEDOUT` (-116) after 10 to 15 ms. When the interrupt is switched on again, nothing is written into the buffer or beside it, and the next read is good |
| 5. second reader and close during a stuck read | both reads end with `ALP_ERR_TIMEOUT` (-4), `alp_adc_close()` returns, and the input can be opened and read again |
| 6. one read of the ADC24 | no error. The calculated time is 256 ms and the limit 2048 ms; the real time was never measured, so this line is the first figure for it |
| 7. sequences of four samples | with no interval and with 20 ms between the samples, which is longer than the limit of one sample. No error, and nothing is written behind the buffer |

The measured values are printed but not judged. Input 6 is the temperature sensor inside the chip. Case 3 checks the mode bit, not that a voltage difference is measured.

Cases 6 and 7 come last because they rest on what nobody has measured: how long the ADC24 takes, and
whether the converter starts again while its start bit is still set. If a read hangs there and cannot
be ended, the program says so and goes on with the next case.

## Build

```sh
T=<alp-sdk>/tests/zephyr/aen_adc_limit
tan build --sdk-root <alp-sdk> --project "$T" \
  --board alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he
```

For the image with the old driver, put the old file into a separate checkout and build the same program
there:

```sh
git checkout 914da65b0 -- zephyr/drivers/adc/adc_alif.c
```

## Run

1. Hold the reservation for the bench place. Power-cycle the board and halt Linux. The mode bit of case 3
   keeps its value between two RAM runs, and the old driver never clears it.
2. Load and start the image with the **old** driver from RAM, and read the output:
   `tan flash --sdk-root <old checkout> --project <old checkout>/tests/zephyr/aen_adc_limit --ram --core m55_he --confirm --probe-usb-path <bus-port> --ram-console --wait 20`.
   Compare it with "Expected output with the old driver" below. If one of cases 2 to 5 passes, its pass in
   step 4 proves nothing.
3. Power-cycle the board and halt Linux again.
4. Do the same with the image with the new driver. The last line must be:

   ```text
   RESULT PASS: 7 passed, 0 failed
   ```

The program should take less than 2 seconds if all goes well, and at most about 10 seconds.

`FAIL` lines above the `RESULT` line name the check. The output can also end early:

- `stopping here, the cases below did not run` and then `RESULT FAIL`: a read in cases 1 to 5 hangs, and
  switching DONE1 on did not end it. The cases after it say nothing.
- No `RESULT` line: the program stopped in the case that was printed last.

Record in alp-sdk#3247: the SDK commit (`git rev-parse HEAD`), the module, the EVK revision and the
whole output.

### Expected output with the old driver

This list comes from the source of the old driver and is not measured. `<n>` is a time and `<v>` a value.
`HANG` appears twice, in cases 4 and 5. A read that was freed ends with status 0.

```text
CASE 100 reads of one input
  ok  : open
  <n> to <n> us, last value <v>, last status 0
  ok  : all ALP_OK
  ok  : well below the limit
PASS
CASE inputs 0 and 6 of one ADC in turn
  ok  : both open
```

The next four lines come five times. -5 is `ALP_ERR_IO`; the first value is left from the read before:

```text
  input 0: -5 after <n> us
    start input 6, differential 0, value <v>
  input 6: 0 after <n> us
    start input 6, differential 0, value <v>
```

```text
  input 0, of 5: ALP_OK 0, right start input 0, right mode 5
  input 6, of 5: ALP_OK 5, right start input 5, right mode 5
  FAIL: all ALP_OK
  FAIL: each read started at its own input
  ok  : each read ran in its own mode
FAIL
CASE a single-ended and a differential input in turn
  ok  : both open
```

Five times:

```text
  single-ended input 0: -5 after <n> us
    start input 1, differential 1, value <v>
  differential input 1: 0 after <n> us
    start input 1, differential 1, value <v>
```

```text
  single-ended input 0, of 5: ALP_OK 0, right start input 0, right mode 0
  differential input 1, of 5: ALP_OK 5, right start input 5, right mode 5
  FAIL: all ALP_OK
  FAIL: each read started at its own input
  FAIL: each read ran in its own mode
FAIL
CASE a read without its DONE1 interrupt
  ok  : channel setup
  HANG: stuck read did not return within 200 ms
  stuck read: 0 after <n> us (freed)
  FAIL: it returns
  FAIL: -ETIMEDOUT
  FAIL: after 10 to 15 ms
  FAIL: it stores nothing
  next read: 0 after <n> us
  ok  : the next read is good
  ok  : one sample stored
FAIL
CASE second reader and close during a stuck read
  ok  : open
  HANG: first read did not return within 200 ms
  first read: 0 after <n> us (freed)
  FAIL: the first read returns
  FAIL: ALP_ERR_TIMEOUT
  second read: 0 after <n> us
  ok  : the second read returns
  FAIL: ALP_ERR_TIMEOUT
  close: 0 after <n> us
  ok  : close returns
  ok  : open again
  read: 0 after <n> us
  ok  : ALP_OK
FAIL
```

Cases 6 and 7 should be the same as with the new driver:

```text
CASE one read of the ADC24
  ok  : channel setup
  adc24 read: 0 after <n> us
  ok  : it returns
  ok  : no error
  value 0x<v>; calculated time 256000 us
PASS
CASE sequences of four samples
  ok  : channel setup
  interval 0 us
  sequence: 0 after <n> us
  ok  : it returns
  values 0x<v> 0x<v> 0x<v> 0x<v>
  ok  : no error
  ok  : four samples
  ok  : nothing behind the buffer
  interval 20000 us
```

and the same six lines for the second interval, `PASS`, and `RESULT FAIL: 3 passed, 4 failed`.

Uncertain:

- **Cases 4 and 5:** a freed read ends with 0 only if the interrupt that waited in the core is delivered
  when DONE1 is switched on. If it is not, the program prints `HANG: ... cannot be ended` and stops there.
- **Case 6:** if the ADC24 needs more than 3 s or never finishes, it prints two `HANG` lines and fails.
  With the new driver a read of more than 2048 ms fails with -116.
- **Case 7:** if the converter does not start again while its start bit is set, the old driver hangs and
  the program does not start the second interval. The new driver then returns -116 for both. That would be
  a fault that the old driver has too, not a fault of the limit.
