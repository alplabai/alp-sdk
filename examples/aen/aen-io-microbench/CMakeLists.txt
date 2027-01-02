# Copyright (c) 2026 Alp Lab AB
# SPDX-License-Identifier: Apache-2.0
#
# aen-io-microbench -- UART, SPI and I2C bulk-transfer timings for the
# E1M-AEN803 M55-HE (#3205).  See README.md.
#
# No board.yaml: build with
#   tan build --sdk-root <alp-sdk> --project <this-dir> \
#     --board alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he
# Zephyr applies boards/<fully-qualified-board>.overlay and .conf by itself.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(aen_io_microbench LANGUAGES C)

target_sources(app PRIVATE src/main.c)
