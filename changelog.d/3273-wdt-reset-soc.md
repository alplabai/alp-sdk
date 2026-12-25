### Added — E1M-AEN: a missed watchdog deadline restarts the chip with `CONFIG_ALP_SDK_ALIF_SE_SOC_RESET=y` (#3273)

**With this option, `ALP_WDT_RESET_SOC` asks the Secure Enclave to restart the whole chip at a missed deadline.** The request comes from the watchdog's NMI, so locked interrupts or an endless loop do not stop it, and it is repeated until the chip restarts. The other M55 core and Linux on the A32 restart too, without a clean shutdown.

- **It is not a hardware reset.** If the Secure Enclave does not answer, the chip does not restart, and the core stays in the handler until the board is reset or power-cycled.
- **`alp_wdt_open()` returns `ALP_ERR_NOT_READY`** in this mode if the mailboxes to the Secure Enclave are not ready.
- **A feed or a disable at the moment of the deadline counts as in time.** It does not restart the chip.
- **Flashing a module whose program has this watchdog running may be cut by the restart.** The watchdog stands still while a debugger halts the core, but it counts while J-Link writes the MRAM. The bench scripts in `scripts/bench/aen/` (#3293) and `tan flash` switch off the watchdog of the core that they halt before they write; the watchdogs of the other cores can still restart the chip.

The option is off by default, and without it nothing changes: the core stops in the handler. `ALP_WDT_INTERRUPT_ONLY` is the same with and without it, and `ALP_WDT_RESET_CPU` is still refused.

Tested on both M55 cores of an E1M-AEN803 with the program in RAM: all 68 missed deadlines restarted the whole chip, also over locked interrupts, in a fault handler, during another Secure Enclave call and with an idle core (all threads blocked). No feed in time did. Not tested: a chip on which every core is idle, a boot from flash without a debug probe, and another module. `docs/bench/aen-wdt-expiry.md` has the results.
