# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(alp_uhc_xhci_test)

include(${ZEPHYR_BASE}/samples/subsys/usb/common/common.cmake)

cmake_path(SET UHC_DIR NORMALIZE
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../zephyr/drivers/usb/uhc)

target_include_directories(app PRIVATE
    src
    ${UHC_DIR}
    ${ZEPHYR_BASE}/drivers/usb/uvb
    ${ZEPHYR_BASE}/subsys/usb/host)
target_sources(app PRIVATE src/fake_xhci.c)

# The driver is built by the alp-sdk module, unchanged.  Only its register
# accesses go to the model.
set_source_files_properties(${UHC_DIR}/uhc_xhci.c TARGET_DIRECTORY alp_sdk
    PROPERTIES COMPILE_OPTIONS "-include;${CMAKE_CURRENT_SOURCE_DIR}/src/fake_io.h")

if(CONFIG_TEST_ZEPHYR_HOST_SUITE)
    set(HOST_TESTS ${ZEPHYR_BASE}/tests/subsys/usb/host)
    target_include_directories(app PRIVATE ${HOST_TESTS}/include)
    target_sources(app PRIVATE ${HOST_TESTS}/src/main.c ${HOST_TESTS}/src/class.c)
else()
    target_sources(app PRIVATE src/main.c)
endif()
