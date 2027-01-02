# SPDX-License-Identifier: Apache-2.0
#
# native_sim test of zephyr/drivers/hwinfo/hwinfo_alif_ensemble.c (#3273): the
# reason of the last restart. The option that builds the file depends on the
# E1M-AEN chip, so the test includes the real TU itself, over a fake backup RAM.
cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(test_hwinfo_alif_ensemble)

get_filename_component(ALP_SDK_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../.. ABSOLUTE)

target_include_directories(app PRIVATE ${ALP_SDK_ROOT}/zephyr/soc-bridge/alif)
target_sources(app PRIVATE src/test_hwinfo_alif_ensemble.c)

# Kconfig offers none of these on native_sim.
target_compile_definitions(app PRIVATE CONFIG_HWINFO_ALIF_ENSEMBLE=1)
if(MARK_TEST_HP)
    target_compile_definitions(app PRIVATE CONFIG_SOC_AE822FA0E5597LS0_RTSS_HP=1)
else()
    target_compile_definitions(app PRIVATE CONFIG_SOC_AE822FA0E5597LS0_RTSS_HE=1)
endif()
if(NOT MARK_TEST_NO_SYS_REBOOT)
    target_compile_definitions(app PRIVATE CONFIG_ALP_SDK_ALIF_SE_SYS_REBOOT=1)
endif()
if(MARK_TEST_WATCHDOG)
    target_compile_definitions(app PRIVATE CONFIG_ALP_SDK_ALIF_SE_SOC_RESET=1)
endif()
