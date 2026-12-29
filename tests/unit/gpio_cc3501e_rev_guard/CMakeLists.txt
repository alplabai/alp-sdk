# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(test_gpio_cc3501e_rev_guard)
target_sources(app PRIVATE
  src/test_gpio_cc3501e_rev_guard.c
  src/test_gpio_cc3501e_rev_routes.c
)
# test_gpio_cc3501e_rev_routes.c records which raw CC3501E GPIO the proxy
# drives, instead of sending the frame to a bridge that is not there.
zephyr_ld_options(
  -Wl,--wrap=cc3501e_gpio_configure
  -Wl,--wrap=cc3501e_gpio_write
)
# cc3501e_proxy_internal.h: the internal, non-public declarations shared with
# src/backends/gpio/cc3501e_proxy.c itself.
target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../src/backends/gpio)
# hw_info_manifest.h (alp_hw_info_crc32() + alp_hw_info_classify_manifest(),
# to build CRC-valid crafted manifests -- issue #2144 review, finding 2b) is
# already reachable: zephyr/CMakeLists.txt exposes src/common globally
# (the same path tests/zephyr/hw_info's test uses).
