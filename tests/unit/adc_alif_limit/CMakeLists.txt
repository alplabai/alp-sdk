# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(test_adc_alif_limit)

# The test source includes the real zephyr/drivers/adc/adc_alif.c and gives it
# fake registers, so CONFIG_ADC_ALIF stays off (prj.conf).  include/ holds
# stand-ins for the two headers a host build does not have.
target_sources(app PRIVATE src/test_adc_alif_limit.c)
target_include_directories(app PRIVATE
    include
    ${ZEPHYR_BASE}/drivers/adc
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../zephyr/soc-bridge/alif)
