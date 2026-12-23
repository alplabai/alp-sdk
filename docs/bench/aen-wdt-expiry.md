# E1M-AEN watchdog expiry -- bench steps (NOT RUN YET)

Everything below is a plan, not a result. It tests what `<alp/wdt.h>` does on E1M-AEN
when a deadline is missed (alp-sdk#3273), with the program in
`tests/zephyr/wdt_aen_expiry`. So far that program only builds.

Target: E1M-AEN803, M55-HE. The M55-HP board builds too. The program runs from RAM (code
in ITCM, data in DTCM). It does not write MRAM or SRAM0.

**What it looks for.** At a missed deadline the watchdog raises an NMI. Zephyr's handler
checks the interrupt status first. If the status is already 0, it calls `sys_reboot()`,
which hangs the core. The program puts its own NMI entry in front of that handler and
counts every entry with a status of 0.

## Build

One image per run. From inside the west workspace:

```sh
T=<alp-sdk>/tests/zephyr/wdt_aen_expiry
tan build --sdk-root <alp-sdk> --project "$T" \
  --board alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he -D CONFIG_WDT_BENCH_FAST=y
```

| Run | Option | Steps | Time |
|---|---|---|---|
| fast | `CONFIG_WDT_BENCH_FAST=y` (default) | a, b, c, e, h | about 70 s |
| race | `CONFIG_WDT_BENCH_RACE=y` | d | about 40 s |
| slow | `CONFIG_WDT_BENCH_SLOW=y` | f | about 95 s |
| control | `CONFIG_WDT_BENCH_CONTROL=y` | g | hangs after 1 s |

For the M55-HP use `--board alp_e1m_aen803_m55_hp/ae822fa0e5597ls0/rtss_hp`. Delete
`$T/build` before you change the option or the board. `<build-dir>` below is
`$T/build/m55_he-zephyr/build` (or `m55_hp-zephyr`).

## Run

1. Hold the reservation for the bench place.
2. Load and start the image from RAM. M55-HE:
   `tan flash --sdk-root <alp-sdk> --project "$T" --ram --core m55_he --confirm --probe-usb-path <bus-port> --ram-console --wait <seconds>`,
   or `scripts/bench/aen/openocd-ram-run.sh <build-dir> he`. M55-HP:
   `scripts/bench/aen/openocd-ram-run.sh <build-dir> hp`; this works only if the core is
   out of reset, that is, if an M55-HP image was started at boot.
3. Leave the debugger off while the program runs.
4. Read the record: `arm-zephyr-eabi-nm <build-dir>/zephyr/zephyr.elf | grep g_wdt_record`
   gives the address; read 52 words there (J-Link: `mem32 <address>, 34`, the count is
   hexadecimal). Reading does not need a halt. The console text is in `ram_console_buf`.
5. After a hang (always after the control run), pulse nRESET or power-cycle before the next
   image: the core is still inside the NMI handler.

Order: control first. If it does not hang, the other runs prove nothing.

## The record

Word numbers in decimal, all values 32 bits.

| Word | Name | Meaning |
|---|---|---|
| 0, 1, 2 | `magic`, `version`, `size` | `0x57445431`, 1, 208 |
| 3 | `boots` | starts of this image; it must not change during a run |
| 4 | `step` | step being run: 0 = a, 1 = b, ... 7 = h |
| 5 | `heartbeat` | rises while `main()` runs |
| 6 | `done` | 1 = finished |
| 7, 8 | `passed`, `failed` | one bit per step, bit 0 = a |
| 9 | `callbacks` | calls of `on_expire` |
| 10 | `nmi_entries` | NMI entries |
| 11 | `status_zero` | NMI entries that found the status 0 |
| 12 | `reboots` | `sys_reboot()` was called: the core hangs |
| 13 | `open_error` | code of the last failed `alp_wdt_open()` |
| 14..16 | `a_*` | callbacks, run time in ms, longest gap of `main()` in ms |
| 17, 18 | `b_*` | NMI entries, callbacks |
| 19..21 | `c_*` | callbacks after the reopen, good feeds, NMI entries while feeding |
| 22..24 | `e_*` | codes for `RESET_CPU`, limit + 1 ms, limit |
| 25..31 | `f_*` | callbacks in 60 s, shortest and longest period in ms, NMI entries after close, 1 = no callback after close, callbacks after the reopen, callbacks after disable |
| 32..34 | `h_*` | callbacks, late callbacks, failed feeds |
| 35..37 | `d_op`, `d_round`, `d_offset` | the try being made (0 = feed, 1 = disable), written before it starts |
| 38..44 | `d[0]` (feed) | tries, in time, expired first, bad, first and last bad offset, failed opens |
| 45..51 | `d[1]` (disable) | the same |

## Expected values

**Every run except control:** `done` = 1, `failed` = 0, `reboots` = 0, `boots` unchanged.
**Every run except race:** `status_zero` = 0.

| Run | Step | Expected |
|---|---|---|
| fast | all | `passed` = `0x97` |
| fast | a | word 14 at least 5000 (about 5100 in 25500 ms), word 16 about 10 to 11 ms |
| fast | b | word 17 at least 5000, word 18 = 0 |
| fast | c | word 19 about 200, word 20 = 500, word 21 = 0 |
| fast | e | words 22..24 = -6 (`0xFFFFFFFA`), -1 (`0xFFFFFFFF`), 0. The limit is 26843 ms on the HE, 10737 ms on the HP |
| fast | h | word 33 at least 200 (about 500), word 34 = 0 |
| slow | f | `passed` = `0x20`; word 25 = 29 or 30, words 26 and 27 about 2000, word 28 at least 9, word 29 = 1, word 30 = 2, word 31 = 0 |
| race | d | `passed` = `0x08`; words 38 and 45 = 18030; words 41 and 48 are the measurement |
| control | g | `heartbeat` stops after about 1 s, `callbacks` keeps rising quickly between two reads, `done` = 0 |

**Race run.** It feeds or disables at offsets from -1500 to +300 clock cycles around the
deadline, 30 times each. `bad` counts the tries where the call cleared the status after the
NMI was raised and before the handler read it. A `bad` above 0 is expected: this case is not
fixed yet (step 3 of #3273). The window is about `bad` / 10 clock cycles wide (30 rounds,
one offset every 3 cycles). If `in time` or `expired first` is 0, the sweep missed the
deadline and the step fails.

By default the race run survives a bad try, so that it can count them. To see the hang
itself, add `-D CONFIG_WDT_BENCH_SWALLOW=n`. Then `reboots` = 1, `heartbeat` stops, and words
35..37 name the try.

## If it fails

- `reboots` = 1 in fast or slow: the core hung in the case this fix is about. `step` names it.
- `status_zero` above 0 in step a or b: the interrupt clear did not arrive before the handler
  returned, although the status read back as 0.
- `boots` rose, or the record is gone: the chip restarted.
