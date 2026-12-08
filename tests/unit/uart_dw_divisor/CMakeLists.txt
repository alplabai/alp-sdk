# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(test_uart_dw_divisor)

# alp_dw_uart_divisor() is the dependency-free static inline in
# src/backends/uart/dw_uart_div.h that the Zephyr UART backend calls on
# Alif Ensemble (issue #3135), so it runs here on the host.
target_sources(app PRIVATE src/test_uart_dw_divisor.c)
target_include_directories(app PRIVATE
	${CMAKE_CURRENT_SOURCE_DIR}/../../../src/backends/uart)
