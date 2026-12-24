### Added — E1M-AEN: a missed watchdog deadline restarts the chip with `CONFIG_ALP_SDK_ALIF_SE_SOC_RESET=y` (#3273)

**With this option, `ALP_WDT_RESET_SOC` asks the Secure Enclave to restart the whole chip at a missed deadline.** The request comes from the watchdog's NMI, so locked interrupts or an endless loop do not stop it, and it is repeated until the chip restarts. The other M55 core and Linux on the A32 restart too, without a clean shutdown.

- **It is not a hardware reset.** If the Secure Enclave does not answer, the chip does not restart, and the core stays in the handler until the board is reset or power-cycled.
- **`alp_wdt_open()` returns `ALP_ERR_NOT_READY`** in this mode if the mailboxes to the Secure Enclave are not ready.
- **A feed or a disable at the moment of the deadline counts as in time.** It does not restart the chip.
- **Flashing a module whose program has this watchdog running can be cut by the restart.** The flash tools halt the core and do not stop the watchdog (#3293). A debugger halt longer than the timeout ends in a restart too.

The option is off by default, and without it nothing changes: the core stops in the handler. `ALP_WDT_INTERRUPT_ONLY` is the same with and without it, and `ALP_WDT_RESET_CPU` is still refused.

Tested with a fake watchdog and a fake Secure Enclave. The request itself has restarted an E1M-AEN803 from both M55 cores; the watchdog path has not been run on a board yet, and not with an idle core (all threads blocked). Mode R7 of `tests/zephyr/aen_se_soc_reset` is the board test.
