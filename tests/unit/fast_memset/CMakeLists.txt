# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(test_fast_memset)

set(_fast_memset ${CMAKE_CURRENT_SOURCE_DIR}/../../../src/zephyr/fast_memset.c)
target_sources(app PRIVATE src/test_fast_memset.c ${_fast_memset})

# Rename the override's memset(), so it does not replace native_sim's host
# libc one (the __aeabi_ names do not exist on the host), and abort on a
# misaligned wide store, which the host would tolerate.
set_property(SOURCE ${_fast_memset} APPEND PROPERTY COMPILE_DEFINITIONS
    memset=alp_test_memset
    ALP_FAST_MEMSET_ASSERT_ALIGN
)
