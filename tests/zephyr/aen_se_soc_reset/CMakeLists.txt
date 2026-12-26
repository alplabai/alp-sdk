# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.20)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(aen_se_soc_reset LANGUAGES C)
target_sources(app PRIVATE src/main.c)

# R7 puts its own NMI entry in front of the SDK's, to mark the missed deadline.
zephyr_ld_options(-Wl,--wrap=z_arm_nmi_set_handler)
# R6 marks the attempts of the SDK's sys_arch_reboot() the same way.
zephyr_ld_options(-Wl,--wrap=alp_se_soc_reset_try)
