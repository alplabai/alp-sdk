# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(test_spi_dw_alif_lock)
# The test includes spi_dw_alif.c; that needs Zephyr's private spi_context.h.
target_include_directories(app PRIVATE
	include
	${CMAKE_CURRENT_SOURCE_DIR}/../../../zephyr/drivers/spi
	${ZEPHYR_BASE}/drivers/spi)
target_sources(app PRIVATE src/test_spi_dw_alif_lock.c)
