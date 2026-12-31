<!--
Copyright (c) 2026 Alp Lab AB
SPDX-License-Identifier: Apache-2.0
-->

# Secure-Enclave (SE) runtime services — E1M-AEN (Alif Ensemble)

How an M55 application talks to the **Secure Enclave (SES)** at *runtime* on an
**E1M-AEN** SoM — querying device identity / lifecycle, reading the power
profile, and (gated) changing DVFS or the secure-boot table. This is the
**`se_service_*` API** path, distinct from the one-time
[`aen-provisioning.md`](aen-provisioning.md) SES→MRAM flash flow.

> Bench-verified on a real **E1M-AEN801** (E8, RTSS-HE) — see the
> `aen-se-service-info` (#192), `aen-se-service-query` (#197) examples and
> [`bring-up-aen.md`](bring-up-aen.md).

> **Portable-first.** Application code does **not** call `se_service_*`
> directly — the SDK wraps the read-only + boot services behind portable
> surfaces backed by registry backends (`silicon_ref="alif:ensemble:e8"`):
> SoC identity via `alp_soc_info_read` / `alp_soc_secure_fw_ping`
> (`<alp/hw_info.h>`), RUN/STANDBY operating-point profiles via
> `alp_power_profile_get`/`_set` (`<alp/power.h>`), peer-core release via
> `alp_mproc_boot_core` (`<alp/mproc.h>`), and TRNG/crypto via
> `<alp/security.h>` (SE CryptoCell).  This doc remains the TRANSPORT +
> bring-up reference (what the backends and the vendor-scoped
> `aen-se-service-info` regcheck ride); `aen-se-service-query` shows the
> portable consumer path.

## 0. The model

The SES is always running on the SE core. The M55 reaches it over **two Arm
MHUv2 mailboxes** (`seservice0r` RX @0x40040000 IRQ 37, `seservice0s` TX
@0x40050000 IRQ 38), tied together by the `se_service` DT node. The Apache-2.0
hal_alif client (`se_services/zephyr/src/se_service.c`) drives them through
Zephyr's IPM API.

On the alp-sdk (upstream-Zephyr + hal_alif) stack you must enable the in-tree
glue — upstream Zephyr ships none of it:

```ini
CONFIG_ALP_SDK=y
CONFIG_ARM_MHUV2=y            # the in-tree alif,mhuv2-ipm IPM driver
CONFIG_HAS_ALIF_SE_SERVICES=y # compiles hal_alif se_service.c
```

…plus the board overlay that okays `seservice0r` / `seservice0s` / `se_service`
and sets the `itcm`/`dtcm` `global_base` props `local_to_global()` needs. Copy
the overlay from `examples/aen/aen-se-service-info/boards/`. The SE answers even
on a J-Link RAM-run, so these examples validate without a flashed image.

Every `se_service_*` call has a limit on its wait and returns `0`, `-EAGAIN`
(timeout, retry), `-EBUSY` (SE busy) or a positive SE error code. The limit can
be long. Most requests wait up to 10 s for an answer. If the SE reads requests but
does not answer them, the calls that try again take much longer:

- The first call of a program synchronises with the SE first, up to 100 tries of
  500 ms: about 50 s.
- `se_service_boot_reset_soc()`, `se_service_boot_reset_cpu()` and
  `se_service_clock_set_divider()` try up to 100 times with 10 s each, so they
  can block for about 17 minutes.

These calls take a mutex and wait on semaphores: use them from a thread only.

**Restarting the chip from an NMI or a fault handler.** With
`CONFIG_ALP_SDK_ALIF_SE_SOC_RESET=y` (default off),
`alp_se_soc_reset_try()` in `zephyr/soc-bridge/alif/se_soc_reset.h` makes one
bounded attempt to ask the SE for a restart, without a mutex or kernel time. It
restarts the whole chip, including the other M55 core and Linux on the A32. Its
return value never says that the chip was restarted, only how far the request
got; repeat the call after `0`, `-EAGAIN` and `-EBUSY`. With an SE that does not
react at all, one attempt should take about 1.2 s on the M55-HE and 0.5 s on the
M55-HP. These times were measured with an emulated silent mailbox, not with a
Secure Enclave that had stopped. A thread that calls it must not go back to
normal work, because it can take the answer to another thread's SE request, or
give that request a wrong one.

**`sys_reboot()` uses it** with its own option, `CONFIG_ALP_SDK_ALIF_SE_SYS_REBOOT`
([#3273](https://github.com/alplabai/alp-sdk/issues/3273)). The option is on by
default if `CONFIG_REBOOT` is on, the SE services are built and the main RAM
(`zephyr,sram`) is the core's own DTCM. `CONFIG_ALP_SDK_ALIF_SE_SYS_REBOOT=n` turns it
off. It does not change what the watchdog does at a missed deadline: a restart by the
watchdog stays off by default (`CONFIG_ALP_SDK_ALIF_SE_SOC_RESET=n`). The bench scripts
and `tan flash` switch off the watchdog of the core that they halt before they write
([#3293](https://github.com/alplabai/alp-sdk/issues/3293)). On the Ensemble E8 both also
hold the other M55 for the write: `tan flash` from tan v0.9.0 on
([tan-cli#1825](https://github.com/alplabai/tan-cli/issues/1825)), and the bench scripts
([#3331](https://github.com/alplabai/alp-sdk/issues/3331)), whose hold was tested in
only one real write with a script. Linux on the A32 can still restart the chip.

- `SYS_REBOOT_WARM` and `SYS_REBOOT_COLD` do the same: the whole chip restarts,
  including the other M55 core and Linux on the A32. Linux gets no clean shutdown,
  and data that it has not written yet is lost.
- **If Linux runs on the A32, shut it down first.** Let the application tell Linux to
  stop its programs, unmount its file systems and halt, wait until it has done so, and
  call `sys_reboot()` as the last step. The SDK does not do this for you.
- The same holds for everything that calls `sys_reboot()`: `alp reboot`, the reset
  command of MCUmgr, and Zephyr's fault handler with
  `CONFIG_RESET_ON_FATAL_ERROR=y`. With that last option, a program that crashes at
  every start restarts the chip again and again, and Linux may never come up.
- The restart can cut a flash or MRAM write by Linux, the other M55 or a debugger.
  A crash loop with `CONFIG_RESET_ON_FATAL_ERROR=y` can make single attempts to flash
  a repaired program fail. The bench scripts and `tan flash` first check in a
  session of its own that the core halts, and start no write if it does not
  ([#3293](https://github.com/alplabai/alp-sdk/issues/3293)). Flashing in such a crash
  loop is not measured.
- If the chip does not restart, the core prints one message after about 15 s and
  goes on trying. Only a reset or a power cycle helps then. The attempts are
  measured with the program in ITCM only. From MRAM they take longer, because
  `sys_reboot()` switches the caches off, and the message can come later by one long
  attempt. How much is not measured.
- After a set-up error, for example a call before the mailbox drivers have started,
  the core prints the error and stops with its interrupts locked.
- **With a running watchdog, set `CONFIG_ALP_SDK_ALIF_SE_SOC_RESET=y` too.** Without
  it, `sys_reboot()` stops the core's watchdog before the first attempt, because a
  missed deadline would keep the core in the watchdog's handler. A deadline before
  that point, for example while Zephyr's fault handler still prints its report, does
  keep it there: the chip does not restart, also not with
  `CONFIG_RESET_ON_FATAL_ERROR=y`. With the option, the handler of a watchdog that was
  opened with `alp_wdt_open()` and `ALP_WDT_RESET_SOC` asks for the restart itself.
  This does not hold for a watchdog that was started in another way, for example with
  Zephyr's own watchdog API or `CONFIG_TASK_WDT`: a missed deadline still keeps the
  core in the handler.
- `sys_reboot()` gives up a restart by the watchdog's hardware when it stops the
  watchdog. On the M55-HE of an E1M-AEN803 the hardware restarted nothing; on the
  M55-HP that is not measured.
- Without the option `sys_reboot()` hangs the core until the board is reset or
  power-cycled. The build prints a warning. This is also the case for an application
  with its main RAM in SRAM0.
- An application with its own `sys_arch_reboot()` has to set the option to `n`, or
  the link fails with a duplicate symbol.

**`sys_reboot()` is tested on both M55 cores of an E1M-AEN803** with the program in RAM
(`tests/zephyr/aen_se_soc_reset`, mode R6). All 56 runs gave the expected result:

| Case | Runs | Result |
|---|---|---|
| from a thread, from the fault handler, during an open SE call, while the other M55 made SE calls, and with `alp reboot` | 46 | the whole chip restarted every time, Linux included; the boot messages of Linux began 0.16 to 0.21 s after the request |
| a simulated SE that does not answer | 8 | one message after 15 s, no restart, the core went on trying |
| the option off | 2 | the core hung, no restart in 75 s |

Not tested: an SE that has really stopped, a program that runs from MRAM, and other
modules. Whether a newly flashed program starts after this restart is not measured
either. MCUboot does not have this path.

**The watchdog uses it.** With `CONFIG_ALP_SDK_ALIF_SE_SOC_RESET=y`, a missed deadline
of `alp_wdt_open()` with `ALP_WDT_RESET_SOC` restarts the whole chip:

- The watchdog raises an NMI, and the SDK's handler makes the request. By
  design it comes through locked interrupts, an endless loop at any thread
  priority and a fault handler. The interrupted code never runs again.
- The handler repeats the request until the chip restarts. **This is not a
  hardware reset.** If the SE does not answer, the chip does not restart: the
  core stays in the handler until the board is reset or power-cycled.
- The other M55 core and Linux on the A32 restart too, without a clean shutdown.
  Data that Linux has not written yet is lost.
- A feed or a disable that meets the deadline within a few clock cycles counts as
  in time: the handler returns, and nothing restarts.
- `alp_wdt_open()` returns `ALP_ERR_NOT_READY` if the mailboxes to the SE are not
  ready.
- After `alp_wdt_close()` without `alp_wdt_disable()` the watchdog runs on, and
  the next missed deadline restarts the chip.
- The option needs the main RAM (`zephyr,sram`) in the core's own DTCM; the build
  stops otherwise. An application with its main RAM in SRAM0 cannot use it.
- The chip also does not restart if a bus access never completes, if the core
  locks up inside the handler, or if the RAM the handler needs is destroyed.
- A hang before the first `alp_wdt_open()` does not restart the chip either, also
  not with `CONFIG_WDOG_CMSDK_APB_START_AT_BOOT`.
- The restart can cut a flash or MRAM write by Linux, the other M55 or a debugger.
- The watchdog stands still while a debugger halts the core, and goes on with it: a
  5 s halt at a timeout of 2 s did not restart the chip. Measured on both M55 cores
  of an E1M-AEN803, for a halt through the core's DHCSR register and a program in
  RAM. A flash tool halts the core too, but lets it run its own program for the write:
  the watchdog counted 464.5 to 471.3 ms while J-Link V10.16 wrote 96 KiB of MRAM (6 of
  6 writes on an E1M-AEN803).
- Writing 0 to the watchdog's control register (`0x40100008`) while the core is
  halted stops the watchdog. It is then off until the next successful
  `alp_wdt_open()` or a restart, also after the debugger has gone.

> **Warning: flashing a module whose program has this watchdog running may be cut
> by the restart.** The watchdog counts while J-Link programs the MRAM (measured on an
> E1M-AEN803). The scripts in `scripts/bench/aen/`
> ([alp-sdk#3293](https://github.com/alplabai/alp-sdk/issues/3293)) and `tan flash`
> ([tan-cli#1754](https://github.com/alplabai/tan-cli/issues/1754)) switch it off before
> they write over the debug port. On the Ensemble E8 both also hold the other M55
> core: `tan flash` from tan v0.9.0 on
> ([tan-cli#1825](https://github.com/alplabai/tan-cli/issues/1825)), and the scripts, tested in
> only one real write with a script (alp-sdk#3331). `tan flash --ram` does not hold it. For
> other ways to write the MRAM, see section 3 of [debugging-aen.md](debugging-aen.md).

Without the option the core stops in the handler, as before.

**The watchdog path is tested on both M55 cores of an E1M-AEN803** (2026-12-24, program
in RAM): all 68 missed deadlines restarted the whole chip, and no feed in time did. The
cases include locked interrupts, a fault handler, a core that has locked up, an open SE
call and an idle core, where all threads are blocked and the core sleeps in WFI. The
results are in [bench/aen-wdt-expiry.md](bench/aen-wdt-expiry.md). Not tested: a chip on
which every core is idle, a boot from flash without a debug probe, and another module.

The table below is for the request itself.

Measured on an E1M-AEN803 on 2026-12-23 and 2026-12-24 with `tests/zephyr/aen_se_soc_reset`,
on both M55 cores:

| Request from | Runs per core | Result |
|---|---|---|
| a thread | 6 (M55-HE), 5 (M55-HP) | the chip restarted every time |
| the watchdog NMI, over a busy loop | 5 | the chip restarted every time |
| the watchdog NMI, over `irq_lock()` | 5 | the chip restarted every time |
| the watchdog NMI, during another SE call (3 runs in each of its 4 states) | 12 | the chip restarted every time |
| a thread, posted once without waiting for the SE to read it | 5 | the chip restarted every time |
| `sys_arch_reboot()` of the test program, called by `sys_reboot()` | 3 | the chip restarted every time |
| none, only the watchdog NMI or the emulated silent mailbox | 3 | no restart, as wanted |

If the interrupted call has posted a request that the SE has not read yet, the
first attempt returns `-EBUSY` and the restart comes with the next one. That was
5 s later here, because the test waits that long between two attempts.

**Why did the module restart?** On the Ensemble E8 a program can ask that with Zephyr's
`hwinfo` API. Set `CONFIG_HWINFO=y`; one of the two restart options above has to be on.
Without one of them, on the other Ensemble chips, or with the devicetree node `bkram` disabled there is
no driver, and the calls return `-ENOSYS`.

```c
#include <zephyr/drivers/hwinfo.h>

uint32_t cause;

if (hwinfo_get_reset_cause(&cause) == 0) {
	if (cause & RESET_WATCHDOG) {
		/* this core missed its watchdog deadline */
	} else if (cause & RESET_SOFTWARE) {
		/* this core called sys_reboot() */
	} else {
		/* cause is 0: unknown */
	}
	(void)hwinfo_clear_reset_cause(); /* optional: later calls give 0 */
}
```

Each core learns only what it did itself, as the last thing before the restart:

| What happened | Cause | Needs |
|---|---|---|
| this core called `sys_reboot()`; also `alp reboot`, the reset command of MCUmgr, and a crash with `CONFIG_RESET_ON_FATAL_ERROR=y`. The cause does not tell these apart | `RESET_SOFTWARE` | `CONFIG_ALP_SDK_ALIF_SE_SYS_REBOOT=y` (default) |
| this core missed the deadline of `alp_wdt_open()` with `ALP_WDT_RESET_SOC` | `RESET_WATCHDOG` | `CONFIG_ALP_SDK_ALIF_SE_SOC_RESET=y` |
| power-on, the reset pin or a debugger (unless an unanswered request came before, see the limits), a wake from STOP, a restart by Linux or by the other M55 core | 0, unknown | |
| the application's own `sys_arch_reboot()`, or a direct call of `alp_se_soc_reset_try()` | 0, unknown | |

`hwinfo_get_supported_reset_cause()` returns the causes whose option is on in this
build. For the reason of a wake from STOP, use `alp_power_boot_wake_info()`.

How it works: directly before the request the core writes a mark into its own word of the
backup RAM. The next boot reads the mark, keeps it in RAM and clears the word. If a
watchdog deadline falls into a running `sys_reboot()`, the first mark stays. The limits:

- **The mark means "a restart was requested", not "the restart worked".** If the Secure
  Enclave never acts on the request and somebody then resets the board, the next boot can
  report the old request (seen on the board, see the table below). A full power cycle
  loses the mark.
- **A program without this driver does not clear the mark.** The next program with the
  driver, on the same core, then reports it. MCUboot has no driver on purpose: it would
  take the cause away from the application.
- **A mark from an earlier program is reported even if this build does not list that cause
  as supported.** For example, a build without `CONFIG_ALP_SDK_ALIF_SE_SOC_RESET` can
  report `RESET_WATCHDOG` once, right after it has replaced a program that had the option.
  In the board runs below, the reading program was built without
  `CONFIG_ALP_SDK_ALIF_SE_SYS_REBOOT` and still reported `RESET_SOFTWARE`.
- Cause 0 never proves a power-on. If the backup RAM cannot be used, the mark is lost and
  the cause is 0 too.
- Linux and the other M55 core can write to the backup RAM. Use the cause for diagnosis,
  not for a security decision.
- `hwinfo_get_device_id()` is not implemented and returns `-ENOSYS`.
- The driver switches the clock of the backup RAM on in a register that both M55 cores and
  Linux share (`0x4902F000`), without a lock. If the other core changes another bit there at
  the same moment, for example an SPI or PDM clock, that change can be lost. The driver
  writes the register only while the clock is off, normally once, early in the boot.
- Without `CONFIG_HWINFO=y` nothing is written or read. Other options can switch it on:
  Zephyr's secure storage (`CONFIG_SECURE_STORAGE=y`) does so by default. The driver does
  not change how secure storage derives its keys.

**The cause is tested on both M55 cores of an E1M-AEN803** (2026-12-28, program in RAM, no
debugger active on the cores), with `tests/zephyr/aen_se_soc_reset`. After each run the marks
were read first. Then a program with the driver was started on the same core and printed the
cause:

| What happened | Runs per core | Mark of this core | Cause at the next start |
|---|---|---|---|
| `sys_reboot()`: 5 from a thread, 1 each with `SYS_REBOOT_WARM`, during another SE call, from the fault handler, with `alp reboot`, and while the other M55 made SE calls | 10 | `0x9D3AC65E` | `RESET_SOFTWARE` |
| missed deadline of `alp_wdt_open()` with `ALP_WDT_RESET_SOC` | 5 | `0x62B1395C` | `RESET_WATCHDOG` |
| control: the test misses a deadline on purpose, and its own NMI handler asks for the restart without a mark | 1 | 0 | 0 |
| the test asks for the restart from a thread, without a mark | 1 | 0 | 0 |
| the other M55 core restarted the chip | 1 | 0 | 0 |
| `sys_reboot()` with `CONFIG_ALP_SDK_ALIF_SE_SYS_REBOOT=n`: the core hung in Zephyr's own version and wrote no mark; then the reset pin | 1 | 0 | 0 |
| simulated SE that does not answer `sys_reboot()`, then the reset pin | 1 | `0x9D3AC65E` | `RESET_SOFTWARE`, the old request |
| cold power cycle, with the marks of both cores set | 1, both cores together | gone | 0 |

No run changed the word of the other core. When the marks were read, after the restart and
with Linux started and halted again, the clock of the backup RAM was off. So the driver had
to switch it on before it could read the mark. In one more watchdog run on the M55-HE the
chip restarted, but the test script stopped before the mark and the cause were read, so that
run is not in the table.

Not tested on a board:

- a program that starts from MRAM, and a board without a debug probe attached
- a wake from STOP, a restart by Linux, a reset by a debugger, and the reset command of MCUmgr
- a Secure Enclave that has really stopped (it was simulated)
- a watchdog deadline during `sys_reboot()`
- a mark that is written while the clock of the backup RAM is off
- the other core changing `0x4902F000` at the same moment
- secure storage together with this driver
- another module

The host test
`tests/unit/hwinfo_alif_ensemble` covers the deadline during `sys_reboot()` and the clock,
over fakes.

The SE backends for storage key provisioning, peer-core boot, power, power
profiles, SoC identity and random numbers turn these results into an
`alp_status_t` with one shared function, `se_rc_to_alp()` in
`src/common/alif_se_rc.h`: `0` is `ALP_OK`, `-EINVAL` is `ALP_ERR_INVAL`,
`-EAGAIN` and `-EBUSY` are `ALP_ERR_NOT_READY`, and anything else, including
every positive SE error code, is `ALP_ERR_IO`.

Two paths do not report a busy SE or a timeout as `ALP_ERR_NOT_READY`:

- **SHA-256 and AEAD requests** (AES-GCM and ChaCha20-Poly1305) return
  `ALP_ERR_IO` for every transport failure, including `-EAGAIN` and `-EBUSY`.
  Only the error code inside the SE response goes through `se_rc_to_alp()`. So
  `ALP_ERR_IO` from an AEAD decrypt can mean a failed tag check or an SE that
  did not answer. Never use the output in either case.
- **The update-log boot metadata backend** returns `ALP_ERR_NOSUPPORT` when it
  cannot read the number of TOC entries. It skips a single entry that it cannot
  read, and returns `ALP_ERR_NOSUPPORT` if no other entry matches.

### 0.1 Version pairing — the SERAM image and the services library must match

The SE firmware image is called **SERAM**. It is the thing
`se_service_get_se_revision()` reports (`SES A0 v1.110.0 Mar 4 2026`) — hal_alif
documents that call as "Retrieve SERAM version banner"
(`se_services/include/services_lib_protocol.h`) — and it is
independent of your application: it is programmed into the module, not built
from this SDK. The **services library** is the client half — the hal_alif
`se_services/zephyr/src/se_service.c` this SDK links, whose upstream is Alif's
SETOOLS release of the same number.

**These two are versioned together and are not independently upgradable.** Alif
Semiconductor, 2026-08-28, on an E8 (AE822) module:

> there is an API break between SERAM v106 and v109 for E8 devices. v106 is a
> really early version for E8 platform, and you definitely need to update SERAM
> on your HWs to a newer version (v110 is recommended). It works ok with also
> with services library v109. General guideline is that you should always use a
> matching SERAM and services library.

| SERAM on the module | Services library | Supported |
| --- | --- | --- |
| **v110** | v110 | **Yes** — Alif's recommendation, and the E1M-AEN801 reference baseline |
| v109 | v109 | Yes |
| **v106** | v109 / v110 | **No** — straddles the API break; v106 is, in Alif's words, "a really early version for E8" |
| any | any other number | No — Alif's general guideline is to match them |

Alif name these versions by the middle number of the SES string: SES
`1.110.0` is SERAM **v110**, `1.106.2` is **v106**. That mapping is our
reading of their reply, not something they spelled out — if you are quoting a
version back to Alif, quote the full string.

**Check what a module is running before you debug anything else**, over the
already-safe read-only path of §1:

```c
uint8_t rev[80];
se_service_get_se_revision(rev);   /* "SES A0 v1.110.0 Mar 4 2026" */
```

**The SDK now runs this check for you, automatically, on the portable path.**
`src/backends/soc_info/alif_se.c` parses the SERAM number out of every
`alp_soc_info_read()` / `alp_soc_secure_fw_ping()` revision read and logs one
`LOG_WRN` the first time it sees a version below the v110 floor, naming ADR-0030
and this issue. **This is a diagnostic, not a fix** — it cannot re-establish a
clock the SE itself dropped (see the "no workaround is safe to ship" reasoning
above; the same reasoning rules out attempting one here), so it only turns a
silent 76.8 MHz stall into an actionable log line. It also only fires on THIS
backend's own read path — whichever `se_service_*` call an application happens
to issue first (the customer's #1700 trigger was `SERVICE_CRYPTOCELL_GET_RND`,
not a soc-info read) is not intercepted. Call `se_service_get_se_revision()` (or
`alp_soc_info_read()`) explicitly as the first diagnostic step regardless of
whether the warning has fired.

With the `alif,se-trng` entropy driver chosen as `zephyr,entropy`, the first
`sys_csrand_get()` / `sys_rand_get()` (and so the first TLS handshake or DHCP
transaction) becomes an SE `SERVICE_CRYPTOCELL_GET_RND` request -- exactly
this first-request trigger. Check the SERAM version before enabling it.

A module below v109 must have its SERAM updated — a **System Package update**
over the SE-UART with SETOOLS. Changing the application cannot fix a mismatched
pair; it can only move the symptom.

**Symptom seen on a mismatched pair.** On a customer AE822 running SERAM
**1.106.2** (Jul 14 2025) against a services library from SETOOLS **1.109**, the
*first* Secure Enclave service request stops **HFXTAL** and unlocks the **PLL**:
the M55-HP drops from **400 MHz** to **76.8 MHz** and stays there. It reproduced
through `SERVICE_CRYPTOCELL_GET_RND` (reached from a DHCP client's randomness
source) but is not RNG-specific — shifting application code by `0x100` changes
the outcome, which points at the first-request path rather than at the service.
The healthy E1M-AEN801 reference board, on matched v1.110.0 / SETOOLS 1.110.00,
does not reproduce it (#1700).

Whether the break *causes* that particular fault is the wrong question to wait
on. **Across an API break any behaviour is permissible** — a clean error, a
wrong answer, or hardware left in a state neither side intended. Nothing you
measure on a mismatched pair is evidence about anything, a workaround built on
one is not safe to ship even when it appears to work, and the next mismatched
module can fail differently. Fix the pairing first; triage after.

**Alp Lab's position: E1M-AEN tracks Alif's latest released SERAM**, currently
**v110**, with the services library re-pinned alongside it — see
[ADR 0030](adr/0030-aen-seram-tracks-alif-latest-as-a-matched-pair.md). If you
run an E1M-AEN module below that floor, update it; do not wait for a symptom.

> **Open question — which SERAM floor does this SDK's pin require?** alp-sdk
> pins `hal_alif v2.4.0` (`west.yml`), the newest `hal_alif` release, which
> supplies the services library. You cannot read the answer off the pin: that
> library versions itself independently of SETOOLS — `services_lib_protocol.h`
> declares `SE_SERVICES_VERSION_STRING "0.50.10"`, which is not a number
> comparable to SERAM v106/v109/v110. Only Alif can supply the mapping, so the
> module baseline is **v110** on the strength of their recommendation and the
> reference board, not on a published correspondence.

## 1. Read-only services — safe, zero-risk

These never change device state. All confirmed `rc=0` on the E8 bench (#197):

| Service | Returns | E8 bench value |
| --- | --- | --- |
| `se_service_heartbeat()` | liveness | rc=0 |
| `se_service_get_se_revision(u8 buf[80])` | SERAM (SE firmware) version string | `SES A0 v1.110.0 Mar 4 2026` — was `SES A0 v1.106.2 Jul 14 2025` before the bench System Package update; see §0.1 |
| `se_service_get_toc_number(u32*)` | TOC entry count | 5 |
| `se_service_get_toc_version(u32*)` | TOC version | `0x016a0200` |
| `se_service_get_device_part_number(u32*)` | part id | `0x000002a0` |
| `se_service_system_get_device_data(get_device_revision_data_t*)` | LCS + ids + keys digests + serial | LCS `0x01` (**DM**), `ALIF_PN="AE822FA0E5597LS0"` |
| `se_service_get_run_cfg(run_profile_t*)` | live power/clock profile | DCDC **825 mV**, `power_domains=0x16d`, `cpu_clk_freq=4`, `run_clk_src=2` |
| `se_service_get_off_cfg(off_profile_t*)` | standby/wake profile | DCDC 825 mV, no wake/EWIC configured |
| `se_service_get_rnd_num(u8*, len)` | SE TRNG bytes | 8 random bytes |
| `alif,se-trng` entropy driver (`CONFIG_ENTROPY_ALIF_SE`, #2192) | `zephyr,entropy` over `se_service_get_rnd_num()` in <= `MAX_RND_LENGTH` chunks | two 300 B draws differ, `sys_csrand_get()` rc=0, on M55-HE and M55-HP |

`se_service_get_last_set_run_cfg()` returns the cached run profile without an SE
round-trip (faster).

### SERAM version, per physical board (#1797)

ADR 0030 sets the supported SERAM floor for E1M-AEN at **v110**, and says a
board below it "is updated before it is trusted to produce evidence". There is
more than one AEN board in play, so the version has to be recorded per board,
not once for the family.

| Board | SEROM | SES / SERAM | LCS | Meets the v110 floor? | Captured |
|---|---|---|---|---|---|
| The AEN bench unit (`AE822FA0E5597LS0`, module rev **r1**, serial `2617-0001`) | `v1.105.65 0x000002A0` | `SES A0 v1.110.0 Mar  4 2026`, SERAM0/SERAM1 `1.110.0` | `1` (DM) | **Yes** | 2026-08-30, re-confirmed 2026-08-31 |

**There is only one AEN board.** This table used to carry a second row for "the
second AEN bench board (on the internal board farm)", marked `TBD` /
**Unverified**, and #1797 existed largely because of it. That row described
hardware that does not exist. That board-farm place definition is stale:
every resource on it reports `avail: False` with `port: None` and
`path: None`, the exporter host has no `/dev/ttyUSB*` at all, and the exporter's
own udev match rules name `ID_SERIAL_SHORT` `BG01028C` and `BG04503B` — the same
two FTDI adapters this bench enumerates as its SE-UART and app-console ports. One
board, moved off the farm. Retire or re-point that place if the board ever goes
back.

The capture is the SES boot header on the SE-UART at 57600 8N1 — it streams on
every reset, no app or SE service call needed:

```
SEROM v1.105.65 0x000002A0
SES A0 v1.110.0 Mar  4 2026 19:05:34
[SES] SERAM bank 0x0 is valid and booted
[SES] LCS=1
| * SERAM0 |  CM0+  | ---------- | 0x000000C0 | ...  |    64528 |    1.110.0| ------ |
|   SERAM1 |  CM0+  | ---------- | 0x00020AC0 | ...  |    64528 |    1.110.0| ------ |
```

That is the cheapest way to answer "is this board above the floor" for any AEN
unit: power-cycle it with the SE-UART open and read the first two lines.

**Two other facts fall out of the same header and are worth keeping here.**

`[SES] No LF XTAL` — this unit has no low-frequency crystal detected, so the
LPRTC runs from the internal LFRC rather than the 32 kHz LFXO, and it does so
**permanently**, not only while POR_N is asserted. That compounds the RTC
errata recorded in `src/backends/rtc/lprtc_calendar_shim.c`: AERR0012 ER002
describes the LFXO-to-LFRC fallback as a transient during POR_N, but on a
board with no LF XTAL at all it is the steady state, present on every boot —
not a transient startup condition and not a warning that clears itself. Treat
LPRTC calendar accuracy on this unit as LFRC-grade at all times, not only
across a reset: Alif quotes ~5% offset from LFXO, which is roughly **72
minutes of drift per day** of continuous operation. See #1814.

`[SES] SE frequency is 78.31 MHz` — an independent corroboration of the ADC
clock measurement in #1823, which derived `ADC_CLK` at `clock_div = 2` as
~78.3 MHz and therefore `PERIPH_CLK` ~156.5 MHz. The SE reporting 78.31 MHz for
itself lands on the same divide-by-two of the same ~156.6 MHz source, from a
completely different path.

**Lifecycle-state (LCS) legend:** `0x0` CM (chip mfr) · `0x1` **DM** (device
mfr, the maker-provisioned state) · `0x5` SE (secure-enabled) · `0x7` RMA.

## 2. Mutating services — GATED (recovery required before any bench run)

These change live device state. **Do not run them on a single bench board
without a sacrificial unit and a proven SETOOLS recovery path** (§3). They are
documented here so the path is review-ready, not so it is run casually.

### 2.1 `se_service_set_run_cfg(run_profile_t*)` — DVFS / power

Sets the run power/clock profile (DCDC voltage 750–850 mV, clock sources, CPU
frequency, power domains, memory retention, IO-flex 3V3).

> **Gen1/gen2 mask layout.** hal_alif's `aipm.h` selects its `memory_block_t`
> and `*_MASK` layout with `CONFIG_ENSEMBLE_GEN2`. Since
> [#2785](https://github.com/alplabai/alp-sdk/issues/2785) alp-sdk sets it for
> `SOC_SERIES_E8` and `SOC_SERIES_E4` (gen2 parts), so the hal masks are the
> gen2 layout there; before that they were gen1, where `BACKUP4K_MASK` is bit20
> (gen2 `FWRAM_MASK`) instead of bit21. The power backend still builds
> `memory_blocks` from `ALP_AIPM_GEN2_*` in
> `src/backends/power/alif_aipm_gen2.h`, and `alif_se_power.c` fails the build
> if the hal masks ever disagree with it; new code should do the same.

```c
run_profile_t p;
se_service_get_run_cfg(&p);     /* read the live baseline first */
p.cpu_clk_freq = <target>;      /* change ONE field for DVFS    */
int rc = se_service_set_run_cfg(&p);
```

**Two traps:**

1. **Cache short-circuit.** `set_run_cfg` *skips the SE call entirely if the
   profile equals the cached value* — so re-asserting the value `get_run_cfg`
   just returned is a **no-op that returns `rc=0` without any SE round-trip**.
   It validates nothing about the SE set path; it only proves the wrapper's
   cache logic. To actually exercise the SE you must change a field — which
   changes the live operating point.
2. **Brownout risk.** A `dcdc_voltage` / `cpu_clk_freq` / `run_clk_src` the rail
   can't sustain browns out or hangs the core. Recovery is a **power cycle**
   (the operator must do it physically — a J-Link `loadbin` reset does not
   restore a collapsed rail). Always read → change one field → `set` → re-read
   to confirm → keep the baseline to restore.

`se_service_set_off_cfg()` is the standby twin; same caution.
`se_service_clock_set_divider()` changes a PLL/bus divider directly — same
brownout class.

### 2.2 `se_service_boot_cpu(cpu_id, entry_addr)` — peer-core release

Backs `alp_mproc_boot_core()` (`<alp/mproc.h>`, `src/backends/mproc/alif_se_boot.c`).
Asks the SES to release a peer M55 at `entry_addr` -- per the vendor manual
(`SE_Host_Services_API_v1.109.0.pdf` p.112, `SERVICES_boot_cpu`) it "does not
perform image loading, verification, etc., it just boots the core"; residency
at `entry_addr` is the caller's responsibility, arranged before this call.

> **Direction-specific failure (E8, `AE822FA0E5597LS0`, 2026-07-31):** a plain
> `"flags": ["load"]` ATOC entry + `se_service_boot_cpu()` **works** in the
> HP-master → HE-peer direction -- `ALP-HE` read `uLV` (Loaded, Verified) with
> Dest Addr `0x58000000` populated (28.52 ms load time), the bytes at
> `0x58000000` matched the staged binary on a repeat read, and the link
> carried 16/16 PING/PONG round-trips. The **same recipe fails** in the
> HE-master → HP-peer direction: the ATOC still reported `uLV`, but two
> independent debug access ports read the HP peer's ITCM as uninitialized
> SRAM from t+0.80s to t+60s. Releasing that core vectors from garbage and
> locks up immediately (`CFSR = 0x00000101`, `PC = 0xEFFFFFFE`).
>
> **Root cause is vendor-documented, not an inaccurate `uLV`.** The SES does
> place the bytes at ATOC-processing time in both directions; M55-HP's TCM is
> separately invalidated by the reset `SERVICES_boot_cpu()` issues before
> release, so HP's TCM is empty again by release time even though the SES
> table (correctly, as of load time) still says `uLV`. Two vendor passages
> describe this and **disagree on device scope**:
> - p.112, `SERVICES_boot_cpu`: "For the M55 cores, there are cases in which
>   this service does not work. The currently known case is the **M55-HP
>   core in FUSION REV_Bx devices**, where resetting the core also
>   invalidates its TCM content."
> - p.115, `SERVICES_boot_release_cpu`: "A known case is the **M55-HP core
>   in Ensemble devices**. Because of that, after calling
>   `SERVICES_boot_reset_cpu()` to stop the core, the image in the TCM must
>   be reloaded, before calling `SERVICES_boot_release_cpu()`."
>
> E8 is Ensemble, so the second passage applies here. M55-HE is not
> documented with this erratum, matching the working direction above.
>
> The fix for the HE-master → HP-peer direction is deferred ATOC processing
> -- `"flags": ["load", "boot", "deferred"]` (`"deferred"` is a flags-array
> member, not a sibling boolean key) sets `TOC_IMAGE_DEFERRED`, the SES skips
> the boot-time release, and the host reloads + releases at runtime with
> `SERVICES_boot_process_toc_entry` (service 500) -- the vendor manual
> (p.112) calls 500 the "higher-level ... convenient way to boot a CPU core"
> and recommends it over 501 for M55 cores generally. That combination
> carried an RPMsg link through 495 consecutive PING/PONG round-trips over
> 4m11s, and 16/16 on the in-tree `aen-rpc-pingpong` example. This backend
> now implements that path too, gated by
> `CONFIG_ALP_SDK_MPROC_BOOT_ALIF_SE_DEFERRED_TOC` (default ON only when the
> configured peer is HP -- `CONFIG_ALP_SDK_MPROC_BOOT_ALIF_SE_DEFERRED_TOC_PEER_IS_HP`,
> see the Kconfig help in `zephyr/kconfigs/mproc-rpc-usb.kconfig`) -- but
> every shipped example still rides service 501 as-is: all six that call
> `alp_mproc_boot_core()` (`aen-alp-rpc`, `aen-rpc-pingpong`,
> `aen-dualcore-ipc`, `aen-dualcore-doorbell`, `aen-dualcore-master`,
> `firmware-update-log`) release **HE from an HP master**, the working
> direction for the plain path, and none of them set `PEER_IS_HP`. The
> `aen-dualcore-he-master` example is the in-tree consumer of the deferred
> path (`examples/aen/aen-dualcore-he-master/testcase.yaml`), silicon-proven
> releasing an HP peer via a cold-cycle bench run. Full writeup: the
> precondition comment on `alif_se_boot_core()` and
> `docs/aen-bench-bringup.md` § Flow A — Dual-core deferred-TOC boot.
>
> **Open:** whether `entry_addr` is honoured by service 501 at all was not
> isolated by either run above -- the entry point came from the ATOC in
> both cases.

### 2.3 `se_service_update_stoc(u8 *img, u32 size)` — A/B secure-boot update

Rewrites the **System TOC (STOC)** in MRAM — the customer secure-boot / A-B
field-update path. This is the most destructive SE service: a malformed STOC
leaves the SES with nothing valid to boot → **the module does not boot → brick**,
recoverable only over the SE-UART with SETOOLS (§3), and not always recoverable.

It ties into the SoM-maker provisioning model (the module ships DM-provisioned
with a dev-signed ATOC; see `aen-provisioning.md`) and is the SES-native answer
to customer secure-boot + A/B that the
[`aen-bench-bringup.md`](aen-bench-bringup.md) MCUboot analysis lands on — the
SES verifies the signed slot content cert, so the field-update is a *STOC swap*,
not a software-MCUboot chainload.

```c
/* img/size = a SETOOLS-built, signed STOC image staged in RAM/MRAM. */
int rc = se_service_update_stoc(stoc_img, stoc_size);
/* rc=0 => SES accepted + wrote the new STOC; next boot uses it. */
```

**Do not bench this without:** (a) a sacrificial board, (b) the SETOOLS recovery
chain (§3) proven on that board first, (c) a known-good STOC image to roll back
to. Until then it stays design-only.

### 2.4 Also mutating (out of scope here)

`se_service_boot_es0` / `shutdown_es0` (power a subsystem; needs an NVDS config
blob), `se_service_se_sleep_req` (clears the SE-ready flag — next call
re-syncs), `se_service_boot_reset_soc` / `boot_reset_cpu` (reset),
`se_service_system_set_services_debug` (changes the SE debug posture). All change
state; none are needed for the read-only characterisation.

### 2.5 `SERVICE_APPLICATION_OSPI_WRITE_KEY_ID` (service 105) — OSPI SecAES key provisioning

Issue #224: this was deferred as "blocked on the vendor HAL pack" -- wrongly.
The E8 HWRM's `AES_CONTROL` description makes `AES_CONTROL_LD_KEY` (hal_alif
`drivers/ospi/include/ospi.h`) the bit the **SE** arms once it has written the
key; the host never pokes raw key bytes into an OSPI register (no code in
`drivers/ospi/src/ospi.c` ever touches that bit -- it isn't the host's job).
The host-side entry Alif publish for this is `AUGD0014` "SE Host Services
API" v1.109.0's `SERVICES_application_ospi_write_key(handle, command, key,
error_code)`, with `OSPI_WRITE_OTP_KEY_OSPI0/1` and
`OSPI_WRITE_EXTERNAL_KEY_OSPI0/1` command codes
(`se_services/include/services_lib_api.h`).

That symbol's *body* is not compiled anywhere in the Apache-2.0 hal_alif
module pinned by this SDK (v2.4.0) -- `se_services/` ships only
`se_service.c`, and every low-level `SERVICES_*` prototype in
`services_lib_api.h` (pinmux, pad control, uart_write, ospi_write_key, dmpu,
verify_image, ...) is declared, never defined, there; only the higher
`se_service_*` wrappers get bodies. So `src/backends/ext/alif/storage.c`
does not call that symbol -- it builds the identical wire packet
(`ospi_write_key_svc_t`, `services_lib_protocol.h`;
`SERVICE_APPLICATION_OSPI_WRITE_KEY_ID`, `services_lib_ids.h`) by hand and
hands it to the *public* generic transport hal_alif does export for exactly
this shape of caller:

```c
ospi_write_key_svc_t pkt;
memset(&pkt, 0, sizeof(pkt));
pkt.header.hdr_service_id = SERVICE_APPLICATION_OSPI_WRITE_KEY_ID;
pkt.send_command          = OSPI_WRITE_EXTERNAL_KEY_OSPI0; /* no AEN SoM wires an OSPI1 bus device */
memcpy((void *)pkt.send_key, key, sizeof(pkt.send_key));   /* fixed 16 B -- AES-128 only */
pkt.resp_error_code       = UINT32_MAX;                    /* sentinel -- see below */
int rc = se_service_send_request((uint32_t *)&pkt, (uint32_t)sizeof(pkt));
/* rc==0 && pkt.header.hdr_error_code == SERVICES_REQ_SUCCESS
 *       && pkt.resp_error_code == OSPI_WRITE_KEY_SUCCESS => the SE wrote the key */
```

`se_service_send_request()` is the same public seam
`src/backends/security/se_cryptocell.c` rides for its CryptoCell AES/SHA/AEAD
packets (added by
`zephyr/patches/hal_alif/0002-se-service-add-public-send-request.patch`),
over the identical MHUv2 mailbox this doc's §1 read-only path is bench-proven
on. `pkt.send_key` is an **inline** 16-byte field in the request packet (not
a DMA address like the CryptoCell key fields) -- it is the one place the SDK
holds the key in clear, and the caller (`alp_alif_storage_secaes_key_provision`)
wipes the whole packet with a compiler barrier immediately after the call
returns, success or failure.

**Both verdict fields are checked, not just one.** `send_msg_to_se()` (hal_alif
`se_service.c`) returns `rc==0` as soon as *any* response frame arrives over
the mailbox -- it never itself inspects `header.hdr_error_code` or
`resp_error_code`, and no `se_service_*` wrapper in hal_alif does either. A
first cut of this backend checked only `resp_error_code != OSPI_WRITE_KEY_SUCCESS`,
which is a **false-`ALP_OK` bug**: `OSPI_WRITE_KEY_SUCCESS` is `0x0`, and the
packet is `memset` to 0 before the send, so an SE that answers with a
transport-layer NACK (e.g. `SERVICES_RESP_UNKNOWN_COMMAND` if this firmware
simply doesn't implement service 105 at all) and never touches
`resp_error_code` would read back indistinguishable from success. The fix
pre-seeds `resp_error_code` to a non-success sentinel (`UINT32_MAX`) before
the send and checks `header.hdr_error_code != SERVICES_REQ_SUCCESS` as well
-- so a provisioning tool cannot report success while the OSPI AES slot was
never keyed.

**The call blocks -- for up to ~35 s -- and is bracketed against a
concurrent close.** `se_service_send_request()`'s `se_service_ensure_ready()`
+ `svc_mutex` each carry hal_alif's 15 s `MUTEX_TIMEOUT`, plus a 10 s
`SERVICE_TIMEOUT`. `alp_alif_storage_secaes_key_provision()` /
`_get_status()` both enter via `alp_handle_op_enter()` before touching the
handle and leave via `alp_handle_op_leave()` on every exit path (issue #629's
open/op/close guard, `src/common/alp_slot_claim.h`) -- the same pairing
`alp_storage_close()` drains on, so a close racing an in-flight provision
call blocks until it returns instead of freeing/recycling the handle out
from under it.

**Key width is fixed at 16 bytes (AES-128).** `OSPI_KEY_LENGTH_BYTES` in
`services_lib_api.h` and `ospi_write_key_svc_t.send_key`'s array size both
say 16 -- there is no 192/256-bit OSPI SecAES key option in this service,
unlike the portable (still-unimplemented) `alp_storage_configure_inline_aes`
surface.

**No status read-back exists.** Alif has not published an SE service that
reads the OSPI SecAES engine's ARMED/ENGAGED/error state back --
`alp_alif_storage_secaes_get_status()` stays `ALP_ERR_NOSUPPORT`
unconditionally. The host-side `ospi_aes_regs` register block is the SE's
own domain for the `LD_KEY` sequence; reading it from the host without a
vendor-confirmed sequence would repeat the exact "guess the register timing"
mistake issue #224 was reopened to avoid.

**SES version.** No document available here states a per-service SES floor
for this call specifically (`AUGD0014` is Alif-confidential; the passages
above are paraphrased, not quoted). §0.1's general SES **v110** floor
(ADR 0030) is what this SDK tracks; the bench unit's `SES A0 v1.110.0`
already exceeds both it and `AUGD0014`'s own v1.109.0 doc revision.

**Gated `CONFIG_ALP_SDK_STORAGE_ALIF_SECAES`, default OFF.** About eight
in-tree AEN examples already set `CONFIG_HAS_ALIF_SE_SERVICES=y`
(`aen-aipm-read`, `aen-alp-rpc`, `aen-dualcore-doorbell`/`-ipc`/`-master`/
`-he-master`, `aen-rpc-pingpong`, `aen-se-service-*`), which would otherwise
turn this real SE transaction on by default for all of them. Unlike
`CONFIG_ALP_SDK_SECURITY_SE_CRYPTOCELL_SEND_SEAM` (default ON *because* that
path bench-PASSED, `docs/aen-bench-bringup.md`), this gate stays OFF until
the round-trip below is proven; flip the default in the same change that
adds a bench PASS row.

**UNVERIFIED ON SILICON.** No bench unit reachable at implementation time has
an OSPI SecAES-relevant part populated -- the bench module is board rev r1
(EEPROM manifest "E1M-AEN801 r1", serial `2617-0001`), and E1M-AEN801
populates NEITHER external OSPI memory on any revision
(`metadata/e1m_modules/E1M-AEN801.yaml`:
`on_module.ospi_memories.ospi0.assembled: false`) -- it runs from the SoC's
on-die MRAM instead.  This call targets OSPI0 because that is the only OSPI
bus any AEN SKU wires at all; E1M-AEN803 is the SKU that populates OSPI0 on
this shared PCB, and issue #2041 measured that part as an ISSI
`IS25WX256-JHLE` on CS1 -- not the Macronix `MX25UM25645GXDI00` this section
previously named. The transport half of this call reuses the identical
`se_service_send_request()` path already bench-proven for SE CryptoCell
(`aen-se-crypto`: SHA-256 + AES-128-GCM MATCH); the OSPI write-key
round-trip itself has not been run against real SE firmware.

## 3. Recovery (a bad STOC / collapsed rail)

- **Collapsed rail (bad `set_run_cfg`/divider):** physically power-cycle the
  board, then re-flash via J-Link RAM-run or the SES path. The bad profile is
  not persisted unless you also wrote it to an off/boot config, so a power cycle
  returns the default.
- **Bad STOC (`update_stoc`):** the M55 will not come up. Recover over the
  **SE-UART** with **SETOOLS** — re-provision a known-good STOC
  (`maintenance` / `app-write-mram` per `aen-provisioning.md`). Validate this
  chain on a sacrificial board *before* ever calling `update_stoc` on a unit you
  care about.

## 4. Bench-execution policy (summary)

| Service class | Bench-runnable now? |
| --- | --- |
| §1 read-only queries | **Yes** — zero risk, validated on E8 (#197) |
| §2.1 `set_run_cfg` (real change) | No — needs power-cycle recovery on hand; idempotent re-assert is a cache no-op |
| §2.2 `boot_cpu` (peer-core release) | **Yes** for HP-master → HE-peer with plain `["load"]`; HE-master → HP-peer needs `["load","boot","deferred"]` — a plain `["load"]` entry locks the HP peer up (see §2.2) |
| §2.3 `update_stoc` | No — sacrificial board + proven SETOOLS recovery required first |
| §2.5 `ospi_write_key` (OSPI SecAES key provisioning) | No — every bench unit reachable here is board rev r1 with no OSPI SecAES-relevant part populated; the code path is real (`CONFIG_ALP_SDK_STORAGE_ALIF_SECAES`) but its silicon round-trip is unverified |

See `examples/aen/aen-se-service-info` (vendor-scoped transport + LCS regcheck)
and `aen-se-service-query` (the read-only surface via the portable `alp_*`
wrappers) for the runnable parts.
