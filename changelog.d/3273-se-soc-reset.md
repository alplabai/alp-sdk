### Added — E1M-AEN: `CONFIG_ALP_SDK_ALIF_SE_SOC_RESET`, a restart request that works from an NMI (#3273)

**The new option builds `alp_se_soc_reset_try()`, which asks the Secure Enclave to restart the whole chip.** It takes no mutex, uses no kernel time and every wait has a limit, so it can be called from the watchdog's NMI, a fault handler or `sys_arch_reboot()`. The restart includes the other M55 core and Linux on the A32.

The option is off by default. With it the watchdog uses the request (see the entry for `ALP_WDT_RESET_SOC`); `sys_reboot()` has its own option and entry. On both M55 cores of an E1M-AEN803 the request restarted the chip in every run: from a thread, from the watchdog's NMI, from an NMI that interrupts another Secure Enclave call, and from a `sys_arch_reboot()` of the test program. `tests/zephyr/aen_se_soc_reset` is the board program.

The mailbox driver behind it changes in one point, with or without the option: when `ipm_poll_out()` times out and the word is still unread, `ACCESS_REQUEST` now stays raised, so the Secure Enclave can still read the word. The next call that succeeds clears it.

`scripts/bench/aen/openocd-ram-run.sh` has a new option, `--debug-off`, that switches debug off on both M55 cores once the image runs. Without it nothing changes.

`docs/aen-se-services.md` no longer says that `se_service_*` calls never hang. If the Secure Enclave reads requests but does not answer, `se_service_boot_reset_soc()`, `se_service_boot_reset_cpu()` and `se_service_clock_set_divider()` can block for about 17 minutes.
