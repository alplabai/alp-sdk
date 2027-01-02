# Empty I2C transfers and shared SPI on E1M-AEN -- bench steps

The program in `tests/zephyr/aen_i2c_spi_safety` checks two fixes on a real E1M-AEN module
(alp-sdk#3247):

- An empty I2C transfer puts nothing on the bus and writes nothing behind the caller's buffer.
- Two threads can use one SPI controller at the same time.

The host tests are `tests/unit/i2c_zero_length` and `tests/unit/spi_dw_alif_lock`.

**State: both images ran on an E1M-AEN803 (2026-12-30).** Without the fixes, in one run, the four I2C cases
failed as expected, and the SPI case crashed the program. With the fixes, all five cases passed in three of
three runs. In each of them, 500 short SPI transfers began during a long one.

Target: E1M-AEN803 of revision r2 on an E1M-EVK, M55-HE. The program runs from RAM (code in ITCM,
data in DTCM). It has no flash driver and no watchdog, and it does not write MRAM or SRAM0.

It leaves UART5, the console of the board, alone. The overlay disables `uart5`, `i2c2`, `ethosu85`,
`som_power` and the GPIO ports, because an enabled node alone is enough for a driver to set pads and
registers at boot. Build checks fail if I2C0 is not the only enabled I2C controller, if SPI0 is not
the only enabled SPI controller, or if SPI0 gets pads.

## What it uses

**I2C0 (BRD_I2C, P7_0 and P7_1)** is the bus on the module with the temperature sensor TMP112 at 0x40.
The program takes the address from the devicetree node `tmp112` of the board, prints it, talks to no other
address and writes no register of the sensor. It sends the pointer byte that selects the register to read.
The manifest EEPROM is on I2C2, which is disabled.

The pointer byte shows whether a stray byte arrived. The program sets the pointer to the configuration
and calls a write with length 0; the byte behind that empty buffer is 0x00. Then it reads two bytes
without a pointer. If they are still the configuration, nothing was sent. If 0x00 was sent, the
temperature comes back.

**SPI0** runs in internal loopback without pads, so no signal leaves the chip. A thread with low
priority sends 500 transfers of 512 bytes. A thread with high priority sends 32 bytes every 0.3 to
0.9 ms, and so starts in the middle of the long ones. Both compare the data that comes back.

## Before the run

**Halt Linux on the A32 cores.** Nothing else may use I2C0 or SPI0.

The program also writes registers that it shares with other users:

- The board setup of I2C0 sets the pads P7_0 and P7_1, and P15_0 (RTC alarm) as an input.
- `SSI_CTRL` (0x4902F028) and `EXPMST0_CTRL` (0x4902F000) in CLKCTL_PER_SLV. The SPI driver sets the
  bits of SPI0 and the bit `IPCLK_FORCE` at boot and does not clear them.
- Bit 0 of the VBAT `GPIO_CTRL` register (flex-IO pads at 1.8 V). Every image for this board sets it
  at boot.
- The interrupt bits of the two Secure Enclave mailboxes of the M55-HE, at boot.

A power cycle after the run puts all of them back.

## Cases

| Case | With the fixes (seen in three runs) | Without them (seen in one run) |
|---|---|---|
| I2C read with length 0 | `ALP_ERR_NOSUPPORT` in less than 50 us, guard bytes stay 0xA5 | `ALP_OK`, the middle guard byte is overwritten |
| I2C write with length 0 | `ALP_ERR_NOSUPPORT`, the pointer has not moved | `ALP_OK`, the read returns the temperature |
| I2C write_read with one empty half | the other half works alone, guard bytes stay | the guard byte is overwritten, and a stray pointer byte is sent |
| I2C calls with NULL and length 0 | `ALP_ERR_NOSUPPORT` at once, the bus still works | `ALP_ERR_TIMEOUT` after about 500 ms for each of the three calls, the bus still works |
| two threads on SPI0 | no failed transfer, no wrong data, at least 100 short transfers began during a long one | crash with `BUS FAULT`; from the source, a stall of some seconds and rc -116 (`-ETIMEDOUT`) are also possible |

If the loopback does not work with one thread, or the threads did not meet often enough, the SPI case is
`NOT TESTED`.

## Build

```sh
T=<alp-sdk>/tests/zephyr/aen_i2c_spi_safety
tan build --sdk-root <alp-sdk> --project "$T" \
  --board alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he
```

For the image without the fixes, put the two old source files into a separate checkout and build the same
program there:

```sh
git checkout a911e7095 -- src/backends/i2c/zephyr_drv.c zephyr/drivers/spi/spi_dw_alif.c
```

## Run

1. Hold the reservation for the bench place.
2. Load and start the image **without** the fixes from RAM, and read the output:
   `tan flash --sdk-root <old checkout> --project <old checkout>/tests/zephyr/aen_i2c_spi_safety --ram --core m55_he --confirm --probe-usb-path <bus-port> --ram-console --wait 90`.
   The wait is long because a stalled transfer only ends after a loop counter runs out. Compare the
   output with "Expected output without the fixes" below:
   - Each of the four I2C cases must fail with the lines listed there.
   - The SPI case must either crash after the line `CASE two threads on SPI0` or fail with the listed
     `FAIL` line. After a crash there is no `RESULT` line, and that is fine.
   - No line may say `NOT TESTED`.

   If a case passes or was not tested, its pass in step 4 proves nothing.
3. Power-cycle the board and halt Linux again.
4. Do the same with the image **with** the fixes, with `--wait 20`. Compare the output with "Expected
   output with the fixes" below.
5. Repeat step 4 twice, then power-cycle the board.

`FAIL` lines above the `RESULT` line name the check. `RESULT NOT TESTED` means that at least one case could
not run; the `NOT TESTED:` line says why. If the I2C part was not tested, look at the line `TMP112 at 0x40`:
it shows the address that was tried and the status of both reads. If the `RESULT` line is missing, the
program stopped in the case that was printed last. With the fixes, that is a failed run.

In the listings below, `<n>` is any number, `<t>` the temperature register and `<c>` the configuration
register, `60a0` after a power cycle. The program prints four digits for both. The line `TMP112 at 0x40`
must show `ALP_OK` twice and two different values, in both images.

### Expected output without the fixes

Seen in one run on an E1M-AEN803:

```text
TMP112 at 0x40: temperature ALP_OK 0x<t>, configuration ALP_OK 0x<c>
CASE I2C read with length 0
  read(buf, 0): ALP_OK, <n> us
  FAIL: ALP_ERR_NOSUPPORT
  FAIL: too fast for a transfer
  guard bytes 0xa5 0x60 0xa5
  FAIL: guard bytes untouched
FAIL
CASE I2C write with length 0
  ok  : pointer on the configuration
  write(buf, 0): ALP_OK, <n> us
  FAIL: ALP_ERR_NOSUPPORT
  FAIL: too fast for a transfer
  read without a pointer: ALP_OK, 0x<t>
  FAIL: no byte reached the TMP112
FAIL
CASE I2C write_read with one empty half
  ok  : pointer on the temperature
  ok  : write half only
  FAIL: guard byte untouched
  read without a pointer: ALP_OK, 0x<c>
  ok  : the pointer byte arrived
  ok  : read half only
  FAIL: the read came without a pointer byte
  ok  : guard byte untouched
FAIL
CASE I2C calls with NULL and length 0
  read(NULL, 0): ALP_ERR_TIMEOUT, 500109 us
  FAIL: ALP_ERR_NOSUPPORT
  FAIL: too fast for a transfer
  write(NULL, 0): ALP_ERR_TIMEOUT, 500061 us
  FAIL: ALP_ERR_NOSUPPORT
  FAIL: too fast for a transfer
  write_read(NULL, 0, NULL, 0): ALP_ERR_TIMEOUT, 500061 us
  FAIL: ALP_ERR_NOSUPPORT
  FAIL: too fast for a transfer
  ok  : the bus still works, the configuration is unchanged
FAIL
SPI0 loopback, one thread:
  long : 10 transfers, 0 with wrong data, last rc 0, longest <n> us
  short: 10 transfers, 0 with wrong data, last rc 0, longest <n> us
CASE two threads on SPI0
***** BUS FAULT *****
  Imprecise data bus error
r0/a1:  0x00000020  r1/a2:  0x0000000f  r2/a3:  0x00000024
r3/a4:  0x0001132c r12/ip:  0x00000200 r14/lr:  0x000055d3
 xpsr:  0x21000000
Faulting instruction address (r15/pc): 0x0000552e
>>> ZEPHYR FATAL ERROR 26: Unknown error on CPU 0
Current thread: 0x20000150 (unknown)
Halting system
```

- `0x60` between the guard bytes is the first byte of the configuration.
- In the NULL case, each of the three calls waits for the timeout of the I2C driver, 500 ms. The bus works
  afterwards.
- The register values and addresses of the crash belong to that one build. In it, `0x20000150` is the
  thread with the long transfers, and the program counter is in the loop that fills the TX FIFO. The bus
  error is imprecise, so the access that caused it came shortly before that address.
- The explanation of the crash: the second thread clears SSIENR before it has the lock, and the first
  thread then writes the data register of a controller that is off. That the controller answers this with
  a bus error was seen here; we have no document that says so.
- From the source, the SPI case can also end without a crash. Then these lines must be there, and at least
  1 short transfer must have begun during a long one:

  ```text
  CASE two threads on SPI0
    long : <n> transfers, 0 with wrong data, last rc -116, longest <n> us
    FAIL: no transfer failed
  FAIL
  RESULT FAIL: 0 passed, 5 failed, 0 not tested
  ```

If the old image shows another status or rc, but the named checks fail, record it: the fault is shown, and
this list needs a correction.

### Expected output with the fixes

There is no `FAIL` line and no `NOT TESTED` line:

```text
TMP112 at 0x40: temperature ALP_OK 0x<t>, configuration ALP_OK 0x<c>
CASE I2C read with length 0
  read(buf, 0): ALP_ERR_NOSUPPORT, <n> us
  ok  : ALP_ERR_NOSUPPORT
  ok  : too fast for a transfer
  guard bytes 0xa5 0xa5 0xa5
  ok  : guard bytes untouched
PASS
CASE I2C write with length 0
  ok  : pointer on the configuration
  write(buf, 0): ALP_ERR_NOSUPPORT, <n> us
  ok  : ALP_ERR_NOSUPPORT
  ok  : too fast for a transfer
  read without a pointer: ALP_OK, 0x<c>
  ok  : no byte reached the TMP112
PASS
CASE I2C write_read with one empty half
  ok  : pointer on the temperature
  ok  : write half only
  ok  : guard byte untouched
  read without a pointer: ALP_OK, 0x<c>
  ok  : the pointer byte arrived
  ok  : read half only
  ok  : the read came without a pointer byte
  ok  : guard byte untouched
PASS
CASE I2C calls with NULL and length 0
  read(NULL, 0): ALP_ERR_NOSUPPORT, <n> us
  ok  : ALP_ERR_NOSUPPORT
  ok  : too fast for a transfer
  write(NULL, 0): ALP_ERR_NOSUPPORT, <n> us
  ok  : ALP_ERR_NOSUPPORT
  ok  : too fast for a transfer
  write_read(NULL, 0, NULL, 0): ALP_ERR_NOSUPPORT, <n> us
  ok  : ALP_ERR_NOSUPPORT
  ok  : too fast for a transfer
  ok  : the bus still works, the configuration is unchanged
PASS
SPI0 loopback, one thread:
  long : 10 transfers, 0 with wrong data, last rc 0, longest <n> us
  short: 10 transfers, 0 with wrong data, last rc 0, longest <n> us
CASE two threads on SPI0
  long : 500 transfers, 0 with wrong data, last rc 0, longest <n> us
  short: <n> transfers, 0 with wrong data, last rc 0, longest <n> us
  <n> short transfers began during a long one
  ok  : both threads ended
  ok  : no transfer failed
  ok  : no wrong data
PASS
RESULT PASS: 5 passed, 0 failed, 0 not tested
```

The number of short transfers that began during a long one must be at least 100. The program checks this.

Record in alp-sdk#3247: the SDK commit of each image, the module and its revision, the EVK revision and the
whole output of every run.
