# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(edgeai_vision_aen LANGUAGES C)

# Clang makes a larger image than GCC here: at -Oz it is still 14 KB over the
# 256 KB ITCM (#3270; Kconfig picks the level).  Three more steps make it fit:
#   --icf=safe  one copy of identical functions whose address nothing compares
#               (mostly TFLM kernel templates).
#   -O2         lld merges strings that end the same.
#   NDEBUG      no assert() in TFLM, as in its own release builds.  Clang
#               stores the full template signature with each one.
if(COMPILER STREQUAL "clang" AND CONFIG_CPU_CORTEX_M)
  zephyr_ld_options(-Wl,--icf=safe -Wl,-O2)
  if(TARGET modules__tflite-micro)
    target_compile_definitions(modules__tflite-micro PRIVATE NDEBUG)
  endif()
endif()

target_sources(app PRIVATE src/main.c)
