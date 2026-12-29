### Fixed — an ADC read on the Alif Ensemble can no longer hang for ever (#3247)

**A read of an Alif ADC now ends with `ALP_ERR_TIMEOUT` when the converter does not finish.** Before, the caller waited for ever, and so did every later reader of that ADC and `alp_adc_close()`. The handle stays usable after a timeout.

- **The limit is for one round over the inputs of a read, not for a whole sequence.** At the devicetree defaults it is 10 ms for an ADC12 input and 512 ms for an ADC24 input, whose normal time is 256 ms by calculation. It follows the averaging, the clock divisor and the output rate. Sequences with intervals or repeating callbacks may take as long as they need.
- A read directly after a timeout first waits the time of one conversion, so that it does not get the sample of the old one.
- Zephyr's `adc_read()` on these ADCs returns `-ETIMEDOUT`.
- The generic Zephyr backend also reports `-ETIMEDOUT` from a driver as `ALP_ERR_TIMEOUT` now. All other read errors stay `ALP_ERR_IO`.

**Two inputs of one Alif ADC can now be open and read in turn.** Before, every read of the input that was opened first failed with `ALP_ERR_IO`.

**Opening an input no longer disturbs a running read.** `alp_adc_open()` waits until a read of the same ADC is over, and registers that all ADC blocks share are changed under a lock.

Tested on the host with the real driver and a model of the converter. **Not tested on a board yet.** The board program is `tests/zephyr/aen_adc_limit`; the steps are in `docs/bench/aen-adc-limit.md`.
