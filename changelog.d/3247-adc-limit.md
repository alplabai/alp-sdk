### Fixed — an ADC read on the Alif Ensemble can no longer hang for ever (#3247)

**A read of an Alif ADC now ends with `ALP_ERR_TIMEOUT` when the converter does not finish.** Before, the caller waited for ever, and so did every later reader of that ADC and `alp_adc_close()`. The handle stays usable after a timeout.

- **The limit is for one round over the inputs of a read, not for a whole sequence.** At the devicetree defaults it is 10 ms for an ADC12 input and about 2 s for an ADC24 input, whose normal time is 256 ms by calculation and was 210 ms on a board. It is eight times the calculated time, at least 10 ms, and follows the averaging, the clock divisor and the output rate. Sequences with intervals or repeating callbacks may take as long as they need.
- A read directly after a timeout first waits the time of one conversion, so that it does not get the sample of the old one.
- Zephyr's `adc_read()` on these ADCs returns `-ETIMEDOUT`.
- The generic Zephyr backend also reports `-ETIMEDOUT` from a driver as `ALP_ERR_TIMEOUT` now. All other read errors stay `ALP_ERR_IO`.

**Two inputs of one Alif ADC can now be open and read in turn, also when one is differential and the other single-ended.** Before, every read of the input that was opened first failed with `ALP_ERR_IO`. The differential mode is one setting for a whole ADC and was never switched off again; each read now sets the mode of its own input. Values after a change between single-ended and differential inputs are not verified on a board; discard the first sample if accuracy matters.

**Zephyr's `adc_read()` on these ADCs is stricter with several inputs.** The samples always come with the lowest input first; the order used to depend on the read before. A read that mixes single-ended and differential inputs or names an input that does not exist fails with `-EINVAL`, and a read of several inputs on a `SINGLE_CHANNEL_SCAN` node with `-ENOTSUP`. That node type is the default and could never do it.

**Opening an input no longer disturbs a running read.** `alp_adc_open()` waits until a read of the same ADC is over, on the ADC24 for up to about 2 s if that read does not finish. A Zephyr `adc_read()` with intervals or a repeating callback keeps the ADC until its whole sequence ends. Registers that all ADC blocks share are changed under a lock.

The header now also names the time limit of the I2C calls on the Alif modules, 500 ms for one message, and the two settings that change it.

Tested on the host with the real driver and a model of the converter. On an E1M-AEN803, M55-HE, the board program `tests/zephyr/aen_adc_limit` passed 3 of 3 runs, and the old driver failed the four cases it was expected to fail. Steps and results are in `docs/bench/aen-adc-limit.md`.
