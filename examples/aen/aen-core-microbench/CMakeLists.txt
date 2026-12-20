# Copyright (c) 2026 Alp Lab AB
# SPDX-License-Identifier: Apache-2.0
#
# aen-core-microbench -- core micro-benchmarks (memcpy/memset, CRC-32,
# f32/q15 multiply-add, k_sem ping-pong) for the E1M-AEN803 M55-HE and M55-HP,
# timed with the DWT cycle counter.  The fixed app for the #3205 configuration
# matrix; see README.md.
#
# No board.yaml: build one core at a time with
#   tan build --sdk-root <alp-sdk> --project <this-dir> \
#     --board alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he
# Zephyr applies boards/<fully-qualified-board>.overlay and .conf by itself.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(aen_core_microbench LANGUAGES C)

target_sources(app PRIVATE src/main.c src/kernels.c)

# --------------------------------------------------------------------------
# Benchmark knobs -> preprocessor defines.  A `-DFOO=bar` on the cmake command
# line only sets a CACHE variable; it reaches the compiler only through this
# forwarding.  Each defaults to EMPTY so src/main.c keeps its own default.
# Build settings that are Kconfig options (optimisation level, LTO, D-cache,
# FPU, the SDK memcpy override) are NOT knobs here: pass them as
# -DCONFIG_<NAME>=y like any Kconfig option, and BENCH-CFG reports them.
# --------------------------------------------------------------------------
set(AEN_MICROBENCH_RUNS "" CACHE STRING
    "Timed runs per workload, 2..64 (default 20)")
set(AEN_MICROBENCH_BUF_SRAM0 "" CACHE STRING
    "1 = put the memcpy/memset/CRC buffers in the cacheable global SRAM0 instead of the DTCM (default 0)")

foreach(_knob AEN_MICROBENCH_RUNS AEN_MICROBENCH_BUF_SRAM0)
	if(NOT "${${_knob}}" STREQUAL "")
		target_compile_definitions(app PRIVATE ${_knob}=${${_knob}})
		message(STATUS "aen-core-microbench: ${_knob}=${${_knob}}")
	endif()
endforeach()
