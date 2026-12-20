# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Alp Lab AB
#
# Configure-time compiler guard for board.yaml `compiler:` (alp-sdk#3200).
#
# The build plan selects Clang for a `compiler: llvm` core's application image
# with -D<app_image>_ZEPHYR_TOOLCHAIN_VARIANT=zephyr/llvm (sysbuild) or
# -DZEPHYR_TOOLCHAIN_VARIANT=zephyr/llvm, plus -DALP_REQUESTED_COMPILER=llvm.
# This file fails the configure when the image did not end up with that
# compiler, instead of producing a GCC (or Clang) image nobody asked for:
#
#   1. ALP_REQUESTED_COMPILER is set and differs from the compiler this image
#      configured: a stale CMakeCache.txt, a variant inherited from the
#      environment, or an image-prefixed -D that named the wrong image.
#   2. A sysbuild image other than the main application (MCUboot) configured
#      Clang although nothing requested it for that image: an environment
#      ZEPHYR_TOOLCHAIN_VARIANT=zephyr/llvm leaks into every sysbuild image,
#      and MCUboot stays on GCC by design.
#
# ALP_REQUESTED_COMPILER is read with zephyr_get(... SYSBUILD LOCAL): the main
# image sees the global value, any other sysbuild image only an
# <image>_ALP_REQUESTED_COMPILER, which the planner never emits.
#
# Inputs: COMPILER (set by Zephyr's toolchain files: "gcc" or "clang"), the
# sysbuild cache.  A build with neither a request nor a sysbuild side image is
# never touched.

zephyr_get(ALP_REQUESTED_COMPILER SYSBUILD LOCAL)

if(COMPILER STREQUAL "clang")
  set(_alp_effective_compiler "llvm")
elseif(COMPILER STREQUAL "gcc")
  set(_alp_effective_compiler "gnu")
else()
  # host / native_sim / third-party toolchains: board.yaml `compiler:` does
  # not apply, and the planner never emits a request for them.
  set(_alp_effective_compiler "${COMPILER}")
endif()

set(_alp_image "")
set(_alp_main_image TRUE)
if(SYSBUILD)
  get_property(_alp_image TARGET sysbuild_cache PROPERTY SYSBUILD_NAME)
  get_property(_alp_main_image TARGET sysbuild_cache PROPERTY SYSBUILD_MAIN_APP)
endif()

if(DEFINED ALP_REQUESTED_COMPILER AND NOT ALP_REQUESTED_COMPILER STREQUAL "")
  if(NOT ALP_REQUESTED_COMPILER MATCHES "^(gnu|llvm)$")
    message(FATAL_ERROR
      "ALP_REQUESTED_COMPILER='${ALP_REQUESTED_COMPILER}' is not gnu or llvm "
      "(board.yaml `compiler:`, alp-sdk#3200).")
  endif()
  if(NOT ALP_REQUESTED_COMPILER STREQUAL _alp_effective_compiler)
    message(FATAL_ERROR
      "board.yaml requested compiler '${ALP_REQUESTED_COMPILER}' "
      "(ALP_REQUESTED_COMPILER) for image '${_alp_image}', but this image "
      "configured '${_alp_effective_compiler}': "
      "ZEPHYR_TOOLCHAIN_VARIANT='${ZEPHYR_TOOLCHAIN_VARIANT}', "
      "TOOLCHAIN_VARIANT_COMPILER='${TOOLCHAIN_VARIANT_COMPILER}', "
      "CMAKE_C_COMPILER='${CMAKE_C_COMPILER}'.  Usual causes: a stale "
      "CMakeCache.txt (rebuild with --pristine), or ZEPHYR_TOOLCHAIN_VARIANT "
      "set in the environment.  alp-sdk#3200.")
  endif()
elseif(NOT _alp_main_image AND _alp_effective_compiler STREQUAL "llvm")
  message(FATAL_ERROR
    "sysbuild image '${_alp_image}' configured Clang "
    "(ZEPHYR_TOOLCHAIN_VARIANT='${ZEPHYR_TOOLCHAIN_VARIANT}', "
    "TOOLCHAIN_VARIANT_COMPILER='${TOOLCHAIN_VARIANT_COMPILER}', "
    "CMAKE_C_COMPILER='${CMAKE_C_COMPILER}') but nothing requested it: only "
    "the application image follows board.yaml `compiler: llvm`, and MCUboot "
    "stays on GCC.  Unset ZEPHYR_TOOLCHAIN_VARIANT in the environment and "
    "select Clang per image with -D<app_image>_ZEPHYR_TOOLCHAIN_VARIANT="
    "zephyr/llvm.  alp-sdk#3200.")
endif()

unset(_alp_effective_compiler)
unset(_alp_image)
unset(_alp_main_image)
