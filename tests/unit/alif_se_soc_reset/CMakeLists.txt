# SPDX-License-Identifier: Apache-2.0
#
# native_sim test of zephyr/soc-bridge/alif/se_soc_reset.c (#3273): the request
# to the Secure Enclave against fake mailboxes. The option that builds the file
# depends on hal_alif, which native_sim does not have, so the test compiles the
# real TU itself and supplies the three hal_alif headers it reads (fakes in
# fake_hal_alif_include/). app.overlay supplies the devicetree nodes.
cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(test_alif_se_soc_reset)

get_filename_component(ALP_SDK_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../.. ABSOLUTE)

target_include_directories(app PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/fake_hal_alif_include
    ${ALP_SDK_ROOT}/zephyr/soc-bridge/alif)
target_sources(app PRIVATE src/test_alif_se_soc_reset.c)

# The file needs the IPM poll API from the alp-sdk Zephyr patch; a plain
# upstream tree (pr-twister) lacks it, so the suite builds as a skip there.
file(READ ${ZEPHYR_BASE}/include/zephyr/drivers/ipm.h ALP_IPM_H)
string(FIND "${ALP_IPM_H}" "poll_out" ALP_IPM_HAS_POLL)
if(ALP_IPM_HAS_POLL EQUAL -1)
  target_compile_definitions(app PRIVATE ALP_TEST_IPM_POLL_API_MISSING=1)
endif()
