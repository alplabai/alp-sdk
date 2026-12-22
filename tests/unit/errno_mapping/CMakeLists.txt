# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(alp_sdk_errno_mapping_test LANGUAGES C)

target_sources(app PRIVATE src/test_errno_mapping.c src/test_alif_se_rc.c)
