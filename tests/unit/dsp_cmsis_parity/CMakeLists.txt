# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(test_dsp_cmsis_parity)

# Parity tests for the SDK paths that switch to CMSIS-DSP when the build
# links it (#3203).  The header-only volume scale and saturation helpers
# are included directly from src/.
target_sources(app PRIVATE src/test_dsp_cmsis_parity.c)
target_include_directories(app PRIVATE
	${CMAKE_CURRENT_SOURCE_DIR}/../../../src/backends/audio
	${CMAKE_CURRENT_SOURCE_DIR}/../../../src/common)
