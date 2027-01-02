# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(test_gpio_cc3501e_unrouted)
target_sources(app PRIVATE
  src/test_gpio_cc3501e_unrouted.c
  src/test_gpio_cc3501e_irq.c
)
# cc3501e_proxy_internal.h: the CONFIG_ZTEST-only bridge-context reset hook.
target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../src/backends/gpio)
