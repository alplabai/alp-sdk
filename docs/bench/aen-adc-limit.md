# ADC reads with a time limit on E1M-AEN -- bench steps

The program in `tests/zephyr/aen_adc_limit` checks the time limit and the two locks in the Alif ADC
driver on a real E1M-AEN module (alp-sdk#3247). The host tests in `tests/unit/adc_alif_limit` run
the same driver against a model of the converter.

**State: not run on a board yet.** The program was only built.

Target: E1M-AEN803 on an E1M-EVK, M55-HE. The program runs from RAM (code in ITCM, data in DTCM).
It does not write MRAM or SRAM0, uses no UART and no other bus, and has no watchdog. Nothing has to
be connected.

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

| Case | Expected |
|---|---|
| 100 reads of one input | all `ALP_OK`, each in less than 5 ms. The shortest and the longest time are printed |
| one read of the ADC24 | no error. The calculated time is 256 ms and the limit 512 ms; the real time was never measured, so this line is the first figure for it |
| sequences of four samples | with no interval and with 20 ms between the samples, which is longer than the limit of one sample. No error, and nothing is written behind the buffer |
| inputs 0 and 6 of one ADC in turn | 10 good reads of each |
| a read without its DONE1 interrupt | `-ETIMEDOUT` (-116) after 10 to 15 ms. When the interrupt is switched on again, nothing is written into the buffer or beside it, and the next read is good |
| second reader and close during a stuck read | both reads end with `ALP_ERR_TIMEOUT`, `alp_adc_close()` returns, and the input can be opened and read again |

The measured values are printed but not judged. Input 6 is the temperature sensor inside the chip;
input 0 is open.

## Build

```sh
T=<alp-sdk>/tests/zephyr/aen_adc_limit
tan build --sdk-root <alp-sdk> --project "$T" \
  --board alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he
```

## Run

1. Hold the reservation for the bench place.
2. Load and start the image from RAM, and read the output:
   `tan flash --sdk-root <alp-sdk> --project "$T" --ram --core m55_he --confirm --probe-usb-path <bus-port> --ram-console --wait 20`.
   The program should take less than 2 seconds if all goes well. With hanging reads it can take
   about 10 seconds.
3. The last line must be:

   ```text
   RESULT PASS: 6 passed, 0 failed
   ```

`FAIL` lines above it name the check. If the `RESULT` line is missing, the program stopped in the
case that was printed last.

With the driver from before alp-sdk#3247, the last three cases must fail: `HANG` for each stuck
call, and errors for input 0 when input 6 was opened after it.

Record in alp-sdk#3247: the SDK commit (`git rev-parse HEAD`), the module, the EVK revision and the
whole output.
