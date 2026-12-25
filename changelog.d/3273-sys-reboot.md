### Changed — E1M-AEN: `sys_reboot()` restarts the whole chip instead of hanging the core (#3273)

**With `CONFIG_ALP_SDK_ALIF_SE_SYS_REBOOT`, `sys_reboot()` asks the Secure Enclave to restart the chip, and repeats that until it does.** The other M55 core and Linux on the A32 restart too, without a clean shutdown, so Linux can lose data it has not written yet. Before, `sys_reboot()` hung the core without a message.

The option is on by default if `CONFIG_REBOOT` is on, the Secure Enclave services are built and the main RAM (`zephyr,sram`) is in DTCM. Otherwise `sys_reboot()` still hangs, and the build now prints a warning. `CONFIG_ALP_SDK_ALIF_SE_SYS_REBOOT=n` turns the restart off; the core then hangs as before. The watchdog does not use this option: a restart by the watchdog stays off by default until #3293 is solved.

- **Everything that calls `sys_reboot()` now restarts the chip:** the console command `alp reboot`, the reset command of MCUmgr, and Zephyr's fault handler with `CONFIG_RESET_ON_FATAL_ERROR=y`. With that last option, a program that crashes at every start restarts the chip again and again, and Linux may never come up.
- **If Linux runs on the A32, shut it down first,** and call `sys_reboot()` as the last step. The SDK does not do this.
- **`SYS_REBOOT_WARM` and `SYS_REBOOT_COLD` do the same.** The Secure Enclave has one kind of restart.
- **An application with its own `sys_arch_reboot()` must set `CONFIG_ALP_SDK_ALIF_SE_SYS_REBOOT=n`.** The link fails with a duplicate symbol otherwise.
- **The restart can cut a flash or MRAM write** by Linux, the other M55 or a debugger. A crash loop with `CONFIG_RESET_ON_FATAL_ERROR=y` can make single attempts to flash a repaired program fail; the bench scripts (#3293) and `tan flash` halt the core first and write nothing if that fails. Flashing in such a loop is not measured.
- **If the chip does not restart,** the core prints one message after about 15 s and goes on trying. Only a reset or a power cycle helps then.
- **With a running watchdog, set `CONFIG_ALP_SDK_ALIF_SE_SOC_RESET=y` too.** Without it `sys_reboot()` stops the core's watchdog before the first attempt. A deadline before that, for example while the fault handler still prints, keeps the core in the watchdog's handler, and nothing restarts. The option covers only a watchdog opened with `alp_wdt_open()` and `ALP_WDT_RESET_SOC`.

Tested on both M55 cores of an E1M-AEN803 with the program in RAM (`tests/zephyr/aen_se_soc_reset`, mode R6): all 46 runs that asked for a restart restarted the whole chip, Linux included, and the boot messages of Linux began 0.16 to 0.21 s after the request. With a simulated Secure Enclave that does not answer, the message came after 15 s and the core went on trying (8 runs). With the option off the core hung (2 runs). Not tested: a Secure Enclave that has really stopped, a program that runs from MRAM, and other modules. It is not measured whether a newly flashed program starts after this restart.
