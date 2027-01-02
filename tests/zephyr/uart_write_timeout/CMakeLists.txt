# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(test_uart_write_timeout)

target_sources(app PRIVATE
    src/test_dw_tx.c
    src/test_dispatch.c
)

# uart_ops.h and dw_uart_tx.h are internal headers of the SDK.
target_include_directories(app PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../src/backends/uart)
