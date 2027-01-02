# E1M-AEN watchdog expiry -- bench steps

These steps test what `<alp/wdt.h>` does on E1M-AEN when a deadline is missed
(alp-sdk#3273), with the program in `tests/zephyr/wdt_aen_expiry`.

**State: two faults were found on the board and are fixed in the SDK. Both fixes have passed on
the M55-HE of an E1M-AEN803** (2026-12-23): every run gave the expected values, race and
race_soc three times each, after a fault in this program was corrected. No other module has been
tested. The watchdog hardware did not reset anything on the M55-HE; that is not part of these
fixes.

**A close in the callback (alp-sdk#3285) has passed on both M55 cores** (2026-12-27), three runs
each; without the fix both cores hung. Race, and fast with one change, passed once more on both
cores; see "The close in the callback" below.

**The restart through the Secure Enclave** (`CONFIG_ALP_SDK_ALIF_SE_SOC_RESET`) **has passed on
both M55 cores** (2026-12-24), with mode R7 of `tests/zephyr/aen_se_soc_reset` and the run
race_soc_restart; see "The restart through the Secure Enclave" below.

Target: E1M-AEN803, M55-HE and M55-HP. On the M55-HP only race_soc_restart, close, race and the
changed fast have been run. The program runs from RAM (code in ITCM, data in DTCM). It does not write MRAM or SRAM0.

**What it looks for.** At a missed deadline the watchdog raises an NMI. Zephyr's handler
checks the interrupt status first. If the status is already 0, it calls `sys_reboot()`.
In this program that hangs the core, because it has its own `sys_arch_reboot()`; in a product
it can restart the whole chip (`CONFIG_ALP_SDK_ALIF_SE_SYS_REBOOT`). Every open through the SDK replaces that handler with one that ignores
a status of 0. The program puts its own NMI entry in front of either handler and counts
every entry with a status of 0.

**What only the board can show.** The SDK clears the interrupt and reads the status back
until it is 0. That proves that the watchdog has cleared, not that the core's NMI input has
dropped. The unit test uses a fake watchdog that clears at once, so it proves neither.
Steps a and b, and `both` in step d, are the proof.

## Measured so far

E1M-AEN803, M55-HE, 160 MHz, program in RAM. These runs were made **before** the two fixes.
Offsets are in clock cycles from the deadline to the start of the call.

| Run | Result |
|---|---|
| control, control2 | hang, as they must |
| slow | passes |
| fast | steps a, b, c and e pass. Step h fails: after one callback that missed several deadlines the watchdog never fired again. `main()` ran on, and nothing reported it |
| stopped, 3 times | the same each time, see the first fault |
| race | see the second fault |

**First fault: the reset request stops the watchdog.** When a deadline passes with the
interrupt still pending, the watchdog requests a reset. On this core that resets nothing, but
the counter then stands still.

| Long callback with | Callbacks in the 1000 ms after it | Registers after it |
|---|---|---|
| reset request off | 200 | |
| reset request on, as Zephyr's driver sets it | 0 | VALUE stays at LOAD (`0x000C3500`), CTRL 3, RAWINTSTAT 0, MASKINTSTAT 0, LOCK 0 |

A feed does not start it again (0 callbacks in 200 ms). A feed with the reset request off
meanwhile does (40 callbacks in 200 ms, then 200 in 1000 ms). The SDK now switches the
request off at every open with `ALP_WDT_INTERRUPT_ONLY`, so the counter never stops.

**Second fault: a feed or a disable at the moment of the deadline.** It clears the status
after the NMI was raised and before the handler reads it. Zephyr's handler then hangs the
core.

| Sweep | Tries | Bad tries | Bad offsets |
|---|---|---|---|
| feed, fine | 11000 | 700 | -88 to -82, 100 of 100 tries at each |
| disable, fine | 11300 | 500 | -92 to -88, 100 of 100 tries at each |
| coarse, feed and disable | 36060 | 60 and 90 | |

`status_zero` was 1350, the sum of the bad tries, and `both` was 0. The program kept these
NMIs away from Zephyr's handler, so the core did not hang. An earlier run with the coarse
sweep alone had no bad try in 36060, so the offsets depend on the build. The SDK's handler
now ignores such an NMI.

The fine sweep reached 94 of 110 offsets (feed) and 99 of 113 (disable). The program counted
that as a failure then; it does not any more.

### The runs with the fixes

The same module type and core, with both fixes. The last runs of race and race_soc, with the
record of version 7, all passed:

| Words | race, 3 runs | race_soc, 3 runs |
|---|---|---|
| 1, 2 | 7, 852 | 7, 852 |
| 7, 8 (`passed`, `failed`) | `0x08`, 0 | `0x800`, 0 |
| 61, 69 (bad tries, feed fine and disable fine) | 600, 600 | 600, 600 |
| 190 (repeated tries) | 1 | 1 |
| 191..194, 204..212 (outliers) | 0 | 0 |
| 202 (counter bits in the repeated try) | 6 | 6 |

So in each run the fine sweeps alone made 1200 NMIs with a status of 0. The SDK's handler
ignored every one, and the next expiry came as it should. No feed or disable was lost, and the
chip did not restart. In race_soc the program itself clears a missed deadline, so this says
nothing about a reset.

The runs before these, with the record of version 5:

| Run | Result |
|---|---|
| control, control2 | hang, as they must |
| stopped, fast, slow, driver | all words as expected |
| race and race_soc, two runs each | fail: word 61 = 0, the fine feed sweep was in the wrong place |

In each of those race runs exactly one feed try of the coarse sweep expired far from the deadline, at
-1476, -1461, -1482 and -1458. The program took this for the edge, so the fine sweep searched
400 offsets around it and never reached the deadline.

**The cause was a stopped cycle counter, not the watchdog or the feed.** When the debugger
detaches after the start, it clears `DEMCR.TRCENA`, and the core's cycle counter stands still.
`tan flash --ram` reports this as `flash.ram-debugger-detach-clears-trcena`, about 10 ms after
the start. The sweep makes one try per ms, so this hits one of its first tries, here the 7th to
the 15th. The program waits with that counter. Its wait then ended only at a limit of 1000000
loops, so it made the feed some 50 ms too late. The record agrees: in the three runs that were
read after the end, `callbacks` is 14567, which is 106 more than one for each expired try and
one for each bad one. So one try lasted about 107 periods of 1 ms. A feed that had been lost
would have given a single callback at most.

The six later runs confirm it. Each repeated one try, the 8th to the 14th of the first sweep
(asked for -1479 to -1461). At its end word 202 was 6, so `DEMCR.TRCENA` was off. Words 199,
200 and 203 were equal, so the counter stood still from before the call until after the first
NMI. The try had 94 callbacks. Word 198 was -3996 in five runs: the counter had stopped before
the wait began. In one race_soc run it was -2577: the counter stopped during the wait. That
the debugger cleared the bit follows from the time and from tan's message; the record shows
only that it was off.

A second event points the same way. The first race run was read while it was still running. It
has a disable try at exactly -4000 (word 81 = `0xFFFFF060`), and 192 surplus callbacks instead
of 106. The wait starts when the counter of the watchdog is at 4000 or just below, so -4000 is
what a cycle counter that stands still gives. The other 86 callbacks are not fully explained.
They would fit two more detaches of about 43 ms each, one after the console was read and one
after the first read of the record: that first read showed 148 surplus callbacks and -3999. The
record cannot prove that.

A try in which the counter stood still is now repeated, counted in word 190 and recorded in
words 195..203. The edge is the offset that leaves the fewest tries on the wrong side, so one
odd try cannot move it. Every other try that comes out wrong far from the edge is counted in
words 191..194 and fails the step.

### The close in the callback

E1M-AEN803, both M55 cores, program in RAM, 2026-12-27, record of version 9. Linux on the A32 cores
was shut down.

| Run | M55-HE | M55-HP |
|---|---|---|
| close, with `alp_wdt_close()` as it was before alp-sdk#3285 | hangs | hangs |
| close, 3 runs | pass | pass |
| fast, with interrupt-only opens instead of the two with a reset mode | pass | pass |
| race | pass | pass |

The three close runs of a core gave the same numbers:

| Words | M55-HE | M55-HP |
|---|---|---|
| 219, 226 (rounds with a feed, with a disable) | 6010, 6010 | 6010, 6010 |
| 221, 222 (feed: deferred, at once) | 160, 5850 | 130, 5880 |
| 228, 229 (disable: deferred, at once) | 160, 1140 | 130, 1150 |
| 225, 232 (calls with the old pointer, refused) | 80, 80 | 80, 80 |
| 223, 224, 230, 231 (faults) | 0 | 0 |

**The run without the fix** stopped at the first NMI that hit a feed: the callback did not return,
two reads 5 s apart were equal, the NMI was still active (ICSR `0x1440F802`) and the watchdog was off
(CTRL 0). It never came to the disable half, so the old fault is shown on the board for a feed only.

**Not covered:** fast ran with `ALP_WDT_INTERRUPT_ONLY` in place of `ALP_WDT_RESET_SOC`, so feed and
disable in a reset mode were not run again with this change. A core has one watchdog, so the close of
another handle has only the unit test.

### The restart through the Secure Enclave

E1M-AEN803, both M55 cores, 2026-12-24, commit `e830bd96f`, programs in RAM, debug off, Linux
shut down before each run. The other M55 slept in its boot stub, except in the run that says
otherwise.

**Every missed deadline restarted the whole chip, and no feed in time did.** 68 of 68 runs with
`alp_wdt_open()` and `ALP_WDT_RESET_SOC`, 34 on each core, with mode R7 of
`tests/zephyr/aen_se_soc_reset`. Both M55 were reset and Linux booted again in each one, and
there was no second restart in the 30 s after it.

| Case | What the core did at the deadline | Runs per core | Restarts |
|---|---|---|---|
| `l` | endless loop (one run per core also was the control of the register reads) | 4 | all |
| `w` | all threads blocked, tick off, asleep in WFI | 5 | all |
| `i` | endless loop with interrupts locked | 3 | all |
| `p` | endless loop in a thread of higher priority | 3 | all |
| `f` | in the fault handler | 3 | all |
| `h` | locked up by a fault in the HardFault handler | 3 | all |
| `s` | an SE call of another thread was open | 3 | all |
| `l` | endless loop, while the other M55 made SE calls all the time | 3 | all |
| `o` | the interrupt stack, which the NMI uses too, had overflowed | 2 | all |
| `r` | 6000 feeds 5 to 50 us before a 10 ms deadline, then none | 3 | none during the feeds, all after them |
| `l` | endless loop, after a debugger halt of 5 s during the feeds | 2 | all |

In 12 more runs the test's own NMI handler made the request, without a wait between two
attempts: 3 per core with a request that the SE had not read yet, 3 per core with an answer
that was waiting. All 12 restarted the chip.

| Measured | Result |
|---|---|
| Last feed to the NMI, timeout 2000 ms | 1996 to 2014 ms (62 runs) |
| NMI to the first boot message | 160 to 205 ms (62 runs) |
| `r`: last feed to the first boot message, timeout 10 ms | 177 to 219 ms (5 runs), 686 ms (1 run) |
| Watchdog registers of both M55, 30 s after the restart | LOAD `0xFFFFFFFF`, VALUE `0xFFFFFFFF`, CTRL 0, in every run |
| The same while the program fed | LOAD `0x1312D000` (HE), `0x2FAF0800` (HP), CTRL 3, VALUE falling |

The times come from the serial console, and the last feed is taken from the line printed just
before it, so they are good to some 20 ms. The 686 ms are probably a late delivery of the
serial text; that is not proven. The kept record agreed in every run: phase 3 after the NMI,
two entries of the fault handler in `h`, an open SE call in `s`.

**race_soc_restart passed once on each core.** `passed` = `0x800`, `failed` = 0, no restart.

| Words | M55-HE | M55-HP |
|---|---|---|
| 10 (NMI entries) | 23560 | 23020 |
| 11 (status 0 at the first read) | 1380 | 1380 |
| 213 (status stayed set for 1000 more reads) | 22180 | 21640 |
| 214 (longest time of those reads, in cycles) | 12013 | 12013 |
| 215 (status fell by itself) | 0 | 0 |
| 216 (highest read number at which it fell) | 0 | 0 |
| 218 (fell without a feed or disable) | 0 | 0 |
| Bad offsets, feed fine | -75 to -70 | -75 to -70 |
| Bad offsets, disable fine | -74 to -69 | -74 to -69 |

So a late clear was never **seen**: a status that was set at the first read stayed set. The
limit of 8 reads was kept, but not exercised.

**The next boot reads the watchdog as the cause** (2026-12-28, `CONFIG_HWINFO=y`, case `l`): in 5
of 5 runs on each core the mark was `0x62B1395C` and the cause `0x10` (`RESET_WATCHDOG`). From the
last feed to the NMI it took 2005 to 2015 ms, and from there to the first boot message 188 to
193 ms. In one more run on the M55-HE the chip restarted, but the mark and the cause were not
read. The other cases are in [the page on the SE services](../aen-se-services.md).

**The watchdog stands still while a debugger holds the core.** 6 of 6 halts, 3 on each core, at a
timeout of 2 s: the core was halted for 5 s by a write to its DHCSR (`0xE000EDF0`, which then
read `0x01130003`).

| Core | VALUE at the start of the halt | VALUE 5 s later |
|---|---|---|
| M55-HE | `0x123FC0ED`, `0x122D5DAD`, `0x12464E0F` | the same |
| M55-HP | `0x2D330D3D`, `0x2D504533`, `0x2D726E79` | the same |

There was no NMI and no restart in the halt or when the core went on. The program ended its
feeds later by the length of the halt, and in the four runs that left CTRL alone the normal
restart followed. In the other two, one on each core, 0 was written to CTRL (`0x40100008`)
during the halt. It stayed 0, and the watchdog was off for good: no restart came in the 60 s
after the feeds had ended.

**It counts while a flash tool writes.** A flash tool runs its own program on the core for that.
Measured later, for `tan flash` ([tan-cli#1754](https://github.com/alplabai/tan-cli/issues/1754)):
464.5 to 471.3 ms while J-Link V10.16 wrote 96 KiB of MRAM, 6 of 6 writes on an E1M-AEN803. So
the bench scripts ([#3293](https://github.com/alplabai/alp-sdk/issues/3293)) and `tan flash`
switch the watchdog of the halted core off before they write.

**Not tested:** a chip on which every core is idle, a boot from flash without a debug probe, and
another module.

## Build

One image per run. From inside the west workspace:

```sh
T=<alp-sdk>/tests/zephyr/wdt_aen_expiry
tan build --sdk-root <alp-sdk> --project "$T" \
  --board alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he -D CONFIG_WDT_BENCH_FAST=y
```

| Run | Option | Steps | Time |
|---|---|---|---|
| fast | `CONFIG_WDT_BENCH_FAST=y` (default) | a, b, c, e, h | about 80 s |
| race | `CONFIG_WDT_BENCH_RACE=y` | d | about 70 s |
| race_soc | `CONFIG_WDT_BENCH_RACE_SOC=y` | l | about 70 s |
| race_soc_restart | race_soc and `CONFIG_ALP_SDK_ALIF_SE_SOC_RESET=y` | l | about 70 s |
| close | `CONFIG_WDT_BENCH_CLOSE=y` | m | about 30 s |
| stopped | `CONFIG_WDT_BENCH_STOPPED=y` | j | about 3 s |
| slow | `CONFIG_WDT_BENCH_SLOW=y` | f | about 95 s |
| driver | `CONFIG_WDT_BENCH_DRIVER=y` | k | about 3 s |
| control | `CONFIG_WDT_BENCH_CONTROL=y` | g | hangs after 1 s |
| control2 | `CONFIG_WDT_BENCH_CONTROL2=y` | i | hangs after 0.2 s |

Race and race_soc make about 1.15 ms per try. 70 s is for a fine sweep of about 115 offsets; the
widest possible one, 400 offsets for both feed and disable, takes about 135 s. Wait 100 s before
the first read.

Fast, race, race_soc, close, stopped and slow test the SDK. Driver, control and control2 use Zephyr's API
directly and show what its driver does alone.

For the M55-HP use `--board alp_e1m_aen803_m55_hp/ae822fa0e5597ls0/rtss_hp`. Delete
`$T/build` before you change the option or the board. `<build-dir>` below is
`$T/build/m55_he-zephyr/build` (or `m55_hp-zephyr`).

## Run

1. Hold the reservation for the bench place. If Linux is running on the A32 cores, **shut it
   down before the first run**: a run or an nRESET pulse may restart the whole chip.
2. Load and start the image from RAM. M55-HE:
   `tan flash --sdk-root <alp-sdk> --project "$T" --ram --core m55_he --confirm --probe-usb-path <bus-port> --ram-console --wait <seconds>`,
   or `scripts/bench/aen/openocd-ram-run.sh <build-dir> he`. M55-HP:
   `scripts/bench/aen/openocd-ram-run.sh <build-dir> hp`; this works only if the core is
   out of reset, that is, if an M55-HP image was started at boot.
3. Leave the debugger off while the program runs.
4. Read the record: `arm-zephyr-eabi-nm <build-dir>/zephyr/zephyr.elf | grep g_wdt_record`
   gives the address; read 233 words there **without a halt**:
   `tan probe read 0x<address> 233 --core m55_he --probe-usb-path <bus-port> --format json`
   (`m55_hp` for the M55-HP). In J-Link Commander send only `connect`,
   `mem32 0x<address>, E9` (the count is hexadecimal) and `exit`; never `halt`, `r` or `go`.
   Wait for the time in the table above before the first read: if the debugger cannot
   connect, J-Link may reset the chip by itself, and the record is lost. If word 6 (`done`)
   is still 0, wait and read again. The console text is in `ram_console_buf`; `--ram-console`
   reads it without a halt after `--wait` seconds.
5. After a hang (always after control and control2), pulse nRESET or power-cycle before the
   next image: the core is still inside the NMI handler. **Both restart the whole chip**,
   Linux included. If Linux starts again, shut it down again before the next run.

Order: control and control2 first. If they do not hang, the other runs prove nothing. Then
stopped, fast, race, race_soc, close and slow, and driver last.

**If control did anything other than hang, do not run driver.** With the driver alone, the
watchdog requests a reset at the second missed deadline, in control and in driver, on the
M55-HE too. A control run that hangs shows that this request does nothing on that core. If
the core or the chip restarted instead, driver would do the same. Fast and stopped make no
such request: they check that it is off first, and if it is on, they fail without the long
callback. In race_soc the request is on, as in every reset mode, but the program clears each
missed deadline at once. Only a hang would still lead to a request there.

**Do not halt or reload race_soc before `done` = 1.** The watchdog stands still while a debugger
halts the core through DHCSR, but a halt disturbs the timing that this run measures, and a load
makes the core run again while the watchdog may be on. With a period of 1 ms the reset request
would come within 2 ms. `scripts/bench/aen/reread.sh` and `tan probe regs` halt the core too.
Read the record as in step 4 instead. If the run has to be aborted earlier, treat it like a
hang, as in step 5: pulse nRESET or power-cycle, and load nothing before that. After `done` = 1
the watchdog is off.

**M55-HP: a hang may turn into a restart.** On the M55-HE the reset request did nothing when
this was measured with a program in RAM. On the M55-HP it may restart the core or the whole
chip, Linux included. This concerns control, control2 and driver, and race_soc if it hangs.
If the image or its record is gone after such a run, or Linux has restarted, write that down
as the result. It does not mean "did not hang".

## The record

Word numbers in decimal, all values 32 bits.

| Word | Name | Meaning |
|---|---|---|
| 0, 1, 2 | `magic`, `version`, `size` | `0x57445431`, 9, 932 |
| 3 | `boots` | starts of this image; it must not change during a run |
| 4 | `step` | step being run: 0 = a, 1 = b, ... 12 = m |
| 5 | `heartbeat` | rises while `main()` runs |
| 6 | `done` | 1 = finished |
| 7, 8 | `passed`, `failed` | one bit per step, bit 0 = a |
| 9 | `callbacks` | calls of the callback; in race_soc the missed deadlines that the program cleared |
| 10 | `nmi_entries` | NMI entries |
| 11 | `status_zero` | NMI entries that found the status 0 |
| 12 | `reboots` | `sys_reboot()` was called: the core hangs |
| 13 | `open_error` | code of the last failed `alp_wdt_open()` |
| 14..16 | `a_*` | callbacks, run time in ms, longest gap of `main()` in ms |
| 17..19 | `b_*` | NMI entries, callbacks, run time in ms |
| 20..22 | `c_*` | callbacks after the reopen, good feeds, NMI entries while feeding |
| 23..25 | `e_*` | codes for `RESET_CPU`, limit + 1 ms, limit |
| 26..32 | `f_*` | callbacks in 60 s, shortest and longest period in ms, NMI entries after close, 1 = no callback after close, callbacks after the reopen, callbacks after disable |
| 33..38 | `h_*` | callbacks, late callbacks, failed feeds, rounds in which a late callback switched the watchdog off, long calls, callbacks in the 1000 ms after the long call |
| 39..41 | `d_op`, `d_round`, `d_offset` | the try being made (0 = feed, 1 = disable, 2 and 3 = the same in the fine sweep), written before it starts |
| 42..49 | `d[0]` (feed) | tries, in time, expired first, bad, first and last bad offset, failed opens, `both` |
| 50..57 | `d[1]` (disable) | the same |
| 58..65, 66..73 | `d[2]`, `d[3]` | the same for the fine sweep, feed and disable; its offsets are the measured ones |
| 74..81 | `d_edge` | for feed, disable, feed fine, disable fine: last offset in time, first offset expired |
| 82, 83 | `d_fine_offsets` | offsets asked for in the fine sweep, feed and disable |
| 84, 85 | `d_fine_distinct` | different offsets it really reached |
| 86 | `jk_long` | long calls that ended |
| 87, 88 | `j_after` | callbacks in the 1000 ms after the long call: first open, reopen |
| 89 | `k_after` | the same with the driver alone |
| 90..93 | `k_revive` | callbacks in the 200 ms after each attempt to start the watchdog again; `0xFFFFFFFF` = not tried |
| 94, 95 | `k_revived_by`, `k_after_revive` | the attempt that worked (1 to 4, 0 = none), callbacks in the 1000 ms after it |
| 96..183 | `regs` | eleven snapshots of eight words, see steps j and k |
| 184, 185 | `d_fine_gaps` | cycles left out between the lowest and the highest offset reached, feed and disable |
| 186..189 | `d_next_ok` | bad tries after which the next expiry worked: feed, disable, feed fine, disable fine |
| 190 | `d_stalls` | tries repeated because the cycle counter stood still |
| 191..194 | `d_outliers` | tries more than 10 cycles on the wrong side of the edge: feed, disable, feed fine, disable fine |
| 195..203 | `d_stall` | the first repeated try: sweep (0 to 3; 4 to 7 = the check after a bad try of sweep 0 to 3), round, offset asked for, offset reached, CYCCNT before and after the call, callbacks during the try, counter bits at its end (bit 0 = `DEMCR.TRCENA`, bit 1 = `CYCCNTENA`, bit 2 = this entry was filled in), CYCCNT at its first NMI (0 = none). All 0 = no such try |
| 204..212 | `d_outlier` | the same for one outlier |
| 213, 214 | `s_stayed`, `s_stayed_cycles` | race_soc: NMIs that found the status set and still read it as set 1000 times more; the longest time those reads took, in clock cycles |
| 215 | `s_fell` | NMIs in which the status then fell to 0 by itself |
| 216, 217 | `s_fell_read`, `s_fell_cycles` | the highest number of the read that found the 0 (1 = the first after the one that found it set), and the longest time until then |
| 218 | `s_fell_early` | falls although no feed or disable had started |
| 219..225 | `m[0]` (feed) | step m: rounds, callbacks, deferred closes, closes that were complete at once, faults, fault bits, calls with the old pointer that were refused after a reopen |
| 226..232 | `m[1]` (disable) | the same |

## Expected values

**fast, slow, race, race_soc, close and stopped:** `done` = 1, `failed` = 0, `reboots` = 0, `boots`
unchanged. **slow, stopped and driver:** `status_zero` = 0. **fast:** `status_zero` = 200,
all from the end of step h.

| Run | Step | Expected |
|---|---|---|
| fast | all | `passed` = `0x97` |
| fast | a | word 14 at least 5000 (about 5100 in 25500 ms), word 16 about 10 to 11 ms |
| fast | b | word 17 at least 5000 (about 5100), word 18 = 0 |
| fast | c | word 20 about 200, word 21 = 500, word 22 = 0 |
| fast | e | words 23..25 = -6 (`0xFFFFFFFA`), -1 (`0xFFFFFFFF`), 0. The limit is 26843 ms on the HE, 10737 ms on the HP |
| fast | h | word 34 at least 200 (about 600), word 35 = 0, word 36 = 200, word 37 = 1, word 38 about 200, word 11 = 200 |
| slow | f | `passed` = `0x20`; word 26 = 29 or 30, words 27 and 28 about 2000, word 29 at least 9, word 30 = 1, word 31 = 2, word 32 = 0 |
| race | d | `passed` = `0x08`; words 42 and 50 = 18030; words 58 and 66 = 100 times words 82 and 83; words 61 and 69 above 0 (some hundred); words 186..189 = words 45, 53, 61 and 69; words 49, 57, 65 and 73 = 0; word 11 = 45 + 53 + 61 + 69; words 184 and 185 are only reported, 0 is best; words 191..194 and 204..212 = 0; word 190 is usually 1, and more than 3 has to be explained; if it is not 0, word 202 has bit 2 = 1 and bit 0 = 0 (4 or 6) |
| race_soc, race_soc_restart | l | `passed` = `0x800`; words 213 and 214 above 0 (some ten thousand each); word 216 at most 8, word 218 = 0; all other words as in race |
| close | m | `passed` = `0x1000`; words 219 and 226 = 6010; words 221, 222, 228 and 229 at least 100; words 223, 224, 230 and 231 = 0; words 225 and 232 are only reported, and 0 means that the case was not met; word 11 may be above 0 |
| stopped | j | `passed` = `0x200`; word 86 = 2, words 87 and 88 about 200, words 99, 107, 115 and 123 (CTRL) = 1 |
| driver | k | HE: `passed` = `0x400`, `failed` = 0, `done` = 1; word 86 = 1, word 89 = 0, words 90..93 = 0, 40, `0xFFFFFFFF`, `0xFFFFFFFF`, word 94 = 2, word 95 about 200, word 131 (CTRL) = 3 |
| control | g | HE: `heartbeat` stops after about 1 s, `callbacks` keeps rising quickly between two reads, `status_zero` = 0, `reboots` = 0, `done` = 0 |
| control2 | i | HE: `callbacks` = 1, `nmi_entries` = 2, `status_zero` = 1, `reboots` = 1, `heartbeat` stops after about 0.1 s, `done` = 0 |

**The two controls.** Control is the old behaviour: nobody clears the interrupt. In control2
a late callback clears the second expiry itself. It proves that the core keeps the second
NMI, that the program sees a status of 0, and that Zephyr's handler then hangs the core.

**Step h.** First every second callback waits for the next deadline and then feeds. The feed
must do nothing, so the missed deadline is still reported by the next call. Then one callback
misses several deadlines. At the end, 200 times, a callback waits for the next deadline and
then calls `alp_wdt_disable()`. The NMI of that deadline is left over and finds the status 0.
A round counts if the disable returned `ALP_OK`, there was exactly one such NMI, the
watchdog's CTRL bits are 0, and no further callback came in about four periods.

**Race run.** It feeds or disables at offsets from -1500 to +300 clock cycles around the
deadline, 30 times each. After each of these sweeps a fine one tries every single cycle from
50 before to 50 after the point where the first one switched, 100 times each. `bad` counts
the tries where the call cleared the status after the NMI was raised and before the handler
read it. These are the tries that matter: the SDK's handler has to ignore the NMI, and the
next expiry has to give exactly one callback, after a reopen in the case of disable.

The step fails if

- a sweep saw no try in time, or none that expired first: it missed the deadline;
- a fine sweep had no bad try: it did not test the handler;
- a next expiry did not work;
- there was an outlier: a try far from the edge came out on the wrong side although the cycle
  counter ran. Words 204..212 show one. Compare its first NMI (word 212) with the two times
  around the call (words 208 and 209), as a signed difference, because the counter wraps. An
  NMI before the call means that the test was late. If the call was far before the deadline and
  the NMI came after it, the feed or disable was lost. Applications can meet that fault, so do
  not repeat the run and forget it. Word 212 = 0 means that the deadline passed without an NMI;
- more than 20 tries had to be repeated. Each detach of a debugger costs one, so more than 3
  is something to explain, even if the step passes;
- the watchdog's CTRL bits did not fit the mode after an open: they have to be 1 in step d and
  3 in step l. The console then says `CTRL was wrong`, and no word of the record shows it;
- `both` is above 0: a try with a callback and a status of 0, so the handler's own clear came
  too late;
- `status_zero` is not the sum of the four `bad` counts.

An offset that the fine sweep did not reach is not a failure. The delay cannot end at every
cycle, so every round uses one of four slightly different delays. `d_fine_gaps` shows what
is still left out. About 80 (race_soc) to 180 (race) there is normal: at the last offsets the
deadline seems to pass just before the program reads the time, so the handler's run time is
counted too.

`-D CONFIG_WDT_BENCH_SWALLOW=y` keeps the bad NMIs away from the handler, as in the
measurement above. The run then says nothing about the SDK's handler, so the step always
fails. The numbers are still valid.

**Race_soc run.** The same sweeps with `ALP_WDT_RESET_SOC`. In this mode nobody clears a
missed deadline, and the core would never leave the handler. So the program's own NMI entry
clears each one and counts it as a callback. Only the NMIs with a status of 0 reach the
SDK's handler. What the SDK does at a deadline that is really missed in this mode is not
tested here: it leaves the interrupt pending, as Zephyr's driver does, and the core stays in
the handler as in control. The unit test covers that.

**The late clear.** Before it restarts the chip, the SDK's handler reads the status again 8
times, in case the clear of a feed is still on its way. Whether 8 is enough is measured here,
on each core: when the program's NMI entry finds the status set, it reads it up to 1000 times
more before it clears it. If the status falls to 0 meanwhile, the feed was in time: word 215
counts it, word 216 keeps the highest read number, and the NMI goes to the SDK as one with a
status of 0. Word 216 above 8 means that the SDK would have restarted the chip after a feed in
time, so the step fails; a value just below 8 means that 8 is too few in practice. Word 215 = 0
means that no late clear was seen. If the NMI came before the call, nothing was on its way, so
the status has to stay set in all 1000 reads: word 218 above 0 fails the step too, and so does
word 213 = 0. In the two runs so far, one on each core, a late clear was never seen, so the
limit of 8 was kept, but not exercised.

**Race_soc_restart run.** The same with the restart through the Secure Enclave built in, and
the same expected values. It shows that the SDK's handler returns from an NMI with a status of
0 and that the watchdog goes on. **It says almost nothing about a wrong restart:** the
program's own NMI entry reads the status first and keeps every NMI with a status of 1 away from
the SDK, so the SDK sees a status of 0 nearly every time. If the chip restarts all the same,
that is a fail. What a late clear could do to the SDK is measured by the extra reads above. Mode
R7, case `r`, of `tests/zephyr/aen_se_soc_reset` sends every NMI straight to the SDK, but its
feeds come at least 5 us before the deadline: it is a test for a lost or slow feed, not for this
moment. **Shut Linux down first.**

**Close run (alp-sdk#3285).** The callback switches the watchdog off, closes the handle and
tries to reopen it. The program makes a feed or a disable at the offsets of the coarse sweep,
10 times each, so that many NMIs come while that call is in progress. Then the reopen has to fail with
`ALP_ERR_BUSY` (`deferred`), and the instance has to be free when the call has returned. If no
call was in progress, the reopen has to work (`at once`). Fewer than 100 of either kind for
feed or for disable: not tested, and the step fails. Before the fix the core hung at the first
NMI of the first kind: `heartbeat` and `d_offset` stand still and `done` stays 0.

If the NMI came just before the call began, the reopened watchdog stays on until the call has
returned. The call still has the old pointer, so it has to return `ALP_ERR_NOT_READY` (words 225
and 232 count that) and must not stop the new watchdog. Bits of words 224 and 231:

| Bit | Fault |
|---|---|
| 0 | the open of a round failed: the instance was not freed |
| 1 | `alp_wdt_disable()` failed in the callback |
| 2 | the handle still worked after the close |
| 3 | the reopen failed although no call was in progress, or with another code than `ALP_ERR_BUSY` |
| 4 | the interrupted call returned something other than `ALP_OK` or `ALP_ERR_NOT_READY` |
| 5 | not exactly one callback in a round with a feed, or more than one with a disable |
| 6 | the watchdog's CTRL bits were not 0 at the end of a round |
| 7 | the reopened watchdog was off after the call with the old pointer |

**Steps j and k.** Step j makes one callback that lasts four periods, and counts the
callbacks after it. It does that after an open, and again after a disable, a close and a
reopen, through the public API alone. Step k does it once with Zephyr's driver alone. When
the watchdog then stands still, it tries to start it again: 1 = a feed, 2 = a feed with the
reset request off meanwhile, 3 = the counter off and on, 4 = stop and start through the
driver. A pass of step k means that the measurement is complete, not that the watchdog
survived.

Each snapshot has eight words: LOAD, VALUE, VALUE 1000 cycles later, CTRL, RAWINTSTAT,
MASKINTSTAT, LOCK and the core's ICSR (bit 31 = NMI pending).

| Words | Taken |
|---|---|
| 96..103, 104..111 | step j, first open: end of the long call, 1000 ms later |
| 112..119, 120..127 | step j, reopen: the same |
| 128..135 | step k: before the long call |
| 136..143, 144..151 | step k: end of the long call, 1000 ms later |
| 152..183 | step k: after attempts 1 to 4, eight words each |

In step k the two VALUE words 145 and 146 are equal: the counter stands still. In step j the
words 105 and 106, and 121 and 122, differ.

## If it fails

- `reboots` = 1 in fast, slow, stopped, race, race_soc or close: the core hung in the case this fix is
  about. `step` names it, and in the two race runs words 39..41 name the try.
- Word 36 below 200 in step h: a late callback could not switch the watchdog off, or the NMI
  that was left over did not come exactly once (compare word 11).
- `status_zero` above 0 in step a or b, or `both` above 0 in step d: the core's NMI input had
  not dropped when the handler returned, although the status read back as 0.
- Word 37 = 0 in step h, or word 86 = 0 in step j: the reset request was on after the open,
  so the long callback was left out.
- Word 38, 87 or 88 far below 200: the watchdog stopped after the long callback.
- Word 61 or 69 = 0: the fine sweep did not hit the moment it looks for, so the result says
  nothing about the handler. The same image will probably miss it again. Build it with the code
  at other addresses, which may change the timing: delete `$T/build` and add
  `-D CONFIG_WDT_BENCH_PADDING=2` to the build command, then 4, 6 and so on. Each step moves
  the code of the sweep and of the SDK by 4 bytes. Write the number down with the result.
- `boots` rose, or the record is gone: the chip restarted.
