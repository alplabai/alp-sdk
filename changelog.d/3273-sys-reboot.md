### Changed — E1M-AEN: `sys_reboot()` restarts the whole chip instead of hanging the core (#3273)

**With `CONFIG_ALP_SDK_ALIF_SE_SYS_REBOOT`, `sys_reboot()` asks the Secure Enclave to restart the chip, and repeats that until it does.** The other M55 core and Linux on the A32 restart too, without a clean shutdown, so Linux can lose data it has not written yet. Before, `sys_reboot()` hung the core without a message.

The option is on by default if `CONFIG_REBOOT` is on, the Secure Enclave services are built and the main RAM (`zephyr,sram`) is in DTCM. Otherwise `sys_reboot()` still hangs, and the build now prints a warning. The watchdog does not use this option.

- **Everything that calls `sys_reboot()` now restarts the chip:** the console command `alp reboot`, the reset command of MCUmgr, and Zephyr's fault handler with `CONFIG_RESET_ON_FATAL_ERROR=y`. With that last option, a program that crashes at every start restarts the chip again and again, and Linux may never come up.
- **`SYS_REBOOT_WARM` and `SYS_REBOOT_COLD` do the same.** The Secure Enclave has one kind of restart.
- **An application with its own `sys_arch_reboot()` must set `CONFIG_ALP_SDK_ALIF_SE_SYS_REBOOT=n`.** The link fails with a duplicate symbol otherwise.
- **If the Secure Enclave does not answer,** the core prints one message after about 15 s and goes on trying. Only a reset or a power cycle helps then.

Not tested on a board yet. `tests/zephyr/aen_se_soc_reset` (mode R6) is the board program.
