# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(alp_sdk_wdt_aen_expiry LANGUAGES C)

target_sources(app PRIVATE src/main.c)

# main.c puts its own NMI entry in front of the watchdog driver's, to count
# the entries that find the interrupt status already cleared.
zephyr_ld_options(-Wl,--wrap=z_arm_nmi_set_handler)
