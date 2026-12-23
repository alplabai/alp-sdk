# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.20.0)
# The .cmsdk scenario gives the first fake the compatible of the CMSDK driver.
if(WDT_TEST_CMSDK)
    set(EXTRA_DTC_OVERLAY_FILE ${CMAKE_CURRENT_SOURCE_DIR}/cmsdk.overlay)
    set(test_source src/test_wdt_cmsdk.c)
else()
    set(test_source src/test_wdt_setup_failure.c)
endif()
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(test_wdt_setup_failure)
target_sources(app PRIVATE
    src/fake_wdt.c
    ${test_source})
if(WDT_TEST_CMSDK)
    target_compile_definitions(app PRIVATE FAKE_WDT_CMSDK)
    # The fake stands in for this driver and for the NMI it uses, which Kconfig
    # offers only on Arm.
    zephyr_compile_definitions(CONFIG_WDOG_CMSDK_APB=1 CONFIG_RUNTIME_NMI=1)
    target_sources(native_simulator INTERFACE src/host_regs.c)
endif()
