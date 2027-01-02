# aen-io-microbench: UART, SPI and I2C bulk transfers on the AEN803 M55-HE

How long do 4 KiB of UART, SPI and I2C traffic take, and how much CPU is left
for other work while they run? This is the I/O part of the benchmark suite in
[#3205](https://github.com/alplabai/alp-sdk/issues/3205). It gives a baseline:
`alp_uart_write()` sends one byte at a time with `uart_poll_out()`, and a later
asynchronous transmit path can be compared against these numbers.

It has passed one run on an E1M-AEN803 M55-HE. The figures are in
[`docs/bench/cpu-benchmarks.md`](../../../docs/bench/cpu-benchmarks.md).

| Line | Transfer | Path measured | Data check |
|---|---|---|---|
| `uart_tx_4k` | 4 KiB on uart3, 115200 8N1 | `alp_uart_write()` (`<alp/peripheral.h>`) | untimed pass, 8 bytes written and read back at a time |
| `spi_xfer_4k` | 4 KiB full duplex on spi0, 10 MHz requested | Zephyr `spi_transceive()`, Alif `spi_dw_alif` driver, polled | RX equals TX after every timed run |
| `i2c_read_4k` | 4 KiB read of the 24C128 EEPROM at `0x50` on i2c2, 100 kHz | `alp_i2c_write_read()` (`<alp/peripheral.h>`) | every timed read equals a first read |

SPI uses the Zephyr API because the portable API cannot ask for the
controller's internal loopback.

## Safety

- **The EEPROM is only read.** It holds the module manifest. The app sends it
  the two-byte read address and nothing else.
- **No wire, and this app muxes no pad.** uart3 and spi0 run in their internal
  loopback, and the overlay gives neither a `pinctrl-0`. On the E1M-EVK the SPI0
  pads also reach the audio amplifiers and two Arduino header pins. The app does
  not set those pads to a safe function, so power-cycle the board first if an
  earlier image used SPI0 or UART3.
- The app sends nothing on the carrier console (uart5). The image runs from ITCM with its
  data in DTCM; it does not use SRAM0 or write MRAM.

## Build and run

```sh
A=<alp-sdk>/examples/aen/aen-io-microbench
tan build --sdk-root <alp-sdk> --project "$A" \
  --board alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he
```

Run it as a Flow C RAM-run. Hold the labgrid reservation for the place first:

```sh
JLINK_RUN_PLACE=<place> tan flash --sdk-root <alp-sdk> --project "$A" \
  --ram --core m55_he --confirm --probe-usb-path <bus-port> \
  --ram-console --wait 10 --format json > io-run.json
```

The console text is the `ramConsole.text` field of the JSON envelope. Use a
capture only if it ends with a `RESULT PASS` line.

## Output

```
BENCH name=<id> n=<bytes> min=<cyc> med=<cyc> us=<us> Bps=<bytes/s> cpu_free_pm=<permille> sum=0x<hex> ok=<0|1> tok=<0|1>
```

- `min`, `med`: CPU cycles of the fastest and the median of 5 timed runs, on the
  kernel cycle counter. `us` and `Bps` come from `min`.
- `cpu_free_pm`: the share of the CPU that a lowest-priority counter thread got
  during the transfers, in permille. Its rate is calibrated while the main
  thread sleeps. It includes the cost of the transfer's interrupts and context
  switches. The `cpu_control` line applies the method to a plain sleep and must
  read 900 to 1100.
- `ok`: every call succeeded and the bytes match.
- `tok`: the time fits the stated bus clock.

The UART write returns when the last byte is in the controller, so up to about
two byte times are still on the wire. At 115200 8N1 the wire time of 4 KiB is
about 356 ms. The run on the board took 355368 us, against about 355556 us of
wire time, with no free CPU.

## Clocks

| Bus | Stated clock | Where it comes from |
|---|---|---|
| UART | 115200 baud | requested; `tok` needs the wall time within -5 % / +10 % of the wire time |
| SPI | `clk_assumed_hz` / `BAUDR` | `BAUDR` is read back from the controller. The 200 MHz input clock is the figure the CC3501E overlays record for the SSI clock (spi1); it has not been measured on spi0. `tok` fails if the throughput is above SCLK / 8, or below half of it |
| I2C | 100 kHz requested | not measured on a scope in this run. `zephyr/dts/alif/ensemble_i2c_timing.dtsi` records 97 kHz measured on i2c2 of an E1M-AEN803. `tok` checks the throughput against 100 kHz |

## Loopback without pads

Both loopbacks passed their data check with no pad muxed, in one run on an
E1M-AEN803. `aen-uart-ns16550-loopback` and `aen-spi-regcheck` use the same
internal loopback bits **with** pads muxed.
