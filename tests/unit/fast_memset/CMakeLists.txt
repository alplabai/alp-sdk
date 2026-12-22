# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(test_fast_memset)

set(_alp_src ${CMAKE_CURRENT_SOURCE_DIR}/../../../src)

target_sources(app PRIVATE
    src/test_fast_memset.c
    ${_alp_src}/common/alp_fast_memset_core.c
    ${_alp_src}/zephyr/fast_memset.c
)
target_include_directories(app PRIVATE ${_alp_src}/common)

# Abort on a misaligned wide store, which the host would tolerate.
target_compile_definitions(app PRIVATE ALP_FAST_MEMSET_CORE_ASSERT_ALIGN)

# Rename the override's memset(), so it does not replace native_sim's host
# libc one. The __aeabi_ names do not exist on the host and need no rename.
set_property(SOURCE ${_alp_src}/zephyr/fast_memset.c APPEND PROPERTY COMPILE_DEFINITIONS
    memset=alp_test_memset
)
