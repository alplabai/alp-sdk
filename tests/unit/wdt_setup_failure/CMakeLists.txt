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
    src/test_wdt_close_in_irq.c
    ${test_source})
# test_wdt_close_in_irq.c looks at the handle itself.
target_include_directories(app PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../src
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../src/common)
# It also interrupts the dispatcher between two steps of a call.
get_property(zephyr_libs GLOBAL PROPERTY ZEPHYR_LIBS)
get_filename_component(dispatcher
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../src/wdt_dispatch.c REALPATH)
set_source_files_properties(${dispatcher}
    TARGET_DIRECTORY ${zephyr_libs}
    PROPERTIES COMPILE_OPTIONS
    "-DHOOK_THE_DISPATCHER;-include;${CMAKE_CURRENT_SOURCE_DIR}/src/dispatch_hooks.h")
if(WDT_TEST_CMSDK)
    target_compile_definitions(app PRIVATE FAKE_WDT_CMSDK)
    # The fake stands in for this driver and for the NMI it uses, which Kconfig
    # offers only on Arm.
    zephyr_compile_definitions(CONFIG_WDOG_CMSDK_APB=1 CONFIG_RUNTIME_NMI=1)
    target_sources(native_simulator INTERFACE src/host_regs.c)
endif()
if(WDT_TEST_SE_RESET)
    # The .cmsdk tests again, with the restart through a fake Secure Enclave.
    # Kconfig offers the options only on the Alif parts.
    zephyr_compile_definitions(
        CONFIG_ALP_SDK_ALIF_SE_SOC_RESET=1 CONFIG_HWINFO_ALIF_ENSEMBLE=1)
    zephyr_include_directories(${CMAKE_CURRENT_SOURCE_DIR}/../../../zephyr/soc-bridge/alif)
    target_sources(app PRIVATE src/test_wdt_se_reset.c)
    # The backend reads its registers through the fake.
    target_compile_definitions(app PRIVATE FAKE_WDT_SYS_READ)
    get_filename_component(backend
        ${CMAKE_CURRENT_SOURCE_DIR}/../../../src/backends/wdt/zephyr_drv.c REALPATH)
    set_source_files_properties(${backend}
        TARGET_DIRECTORY ${zephyr_libs}
        PROPERTIES COMPILE_OPTIONS
        "-include;${CMAKE_CURRENT_SOURCE_DIR}/src/fake_sys_read.h")
endif()
