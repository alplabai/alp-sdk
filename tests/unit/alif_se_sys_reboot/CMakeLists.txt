# SPDX-License-Identifier: Apache-2.0
#
# native_sim test of zephyr/soc-bridge/alif/se_sys_reboot.c (#3273): the loop
# behind sys_reboot(). The option that builds the file depends on hal_alif, which
# native_sim does not have, so the test includes the real TU itself. It fakes the
# request (alp_se_soc_reset_try()) and, in fake_include/, the cycle counter.
cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(test_alif_se_sys_reboot)

get_filename_component(ALP_SDK_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../.. ABSOLUTE)

target_include_directories(app PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/fake_include
    ${ALP_SDK_ROOT}/zephyr/soc-bridge/alif)
target_sources(app PRIVATE src/test_alif_se_sys_reboot.c)
