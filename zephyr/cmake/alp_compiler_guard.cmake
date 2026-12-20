# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Alp Lab AB
#
# Configure-time compiler guard for board.yaml `build.compiler:` (alp-sdk#3200).
#
# The build plan passes -DALP_REQUESTED_COMPILER=<gnu|llvm> on every Zephyr
# slice, and for llvm also -D<app_image>_ZEPHYR_TOOLCHAIN_VARIANT=zephyr/llvm
# (sysbuild) or -DZEPHYR_TOOLCHAIN_VARIANT=zephyr/llvm.  This file fails the
# configure when the image did not end up with that compiler, instead of
# producing an image nobody asked for:
#
#   1. ALP_REQUESTED_COMPILER is set and differs from the compiler this image
#      configured: a stale CMakeCache.txt (llvm -> gnu or gnu -> llvm in the
#      same build dir), a variant inherited from the environment, or an
#      image-prefixed -D that named the wrong image.
#   2. A sysbuild image other than the main application (MCUboot, or any
#      other non-main image) configured Clang although nothing requested it
#      for that image: an environment ZEPHYR_TOOLCHAIN_VARIANT=zephyr/llvm
#      leaks into every sysbuild image.  Opt out with
#      -DALP_SKIP_COMPILER_CHECK=ON (e.g. a deliberate all-Clang sysbuild).
#
# ALP_REQUESTED_COMPILER is read with zephyr_get(... SYSBUILD LOCAL): the main
# image sees the global value, any other sysbuild image only an
# <image>_ALP_REQUESTED_COMPILER, which the planner never emits.
#
# Toolchains this guard does not judge, unless the request is llvm:
#   - host toolchains (native_sim; ZEPHYR_TOOLCHAIN_VARIANT host or
#     host/llvm): board.yaml `build.compiler` selects the Zephyr SDK compiler,
#     so a gnu or absent request returns silently;
#   - any compiler other than GCC or Clang (armclang, IAR, ...): a customer's
#     supported Zephyr toolchain must keep building, so a gnu or absent
#     request only warns.
# An llvm request is always checked by rule 1: it must never quietly build
# with something other than Clang.
#
# Inputs: COMPILER (set by Zephyr's toolchain files: "gcc", "clang",
# "host-gcc", "armclang", "iar", ...), ZEPHYR_TOOLCHAIN_VARIANT, the sysbuild
# cache.  Under `cmake -P` (the tests/scripts/test_zephyr_compiler_guard.py
# harness) there is no zephyr_get or sysbuild_cache target; the same inputs
# come in as -D variables, with SYSBUILD_NAME / SYSBUILD_MAIN_APP standing in
# for the sysbuild_cache properties.

if(COMMAND zephyr_get)
  zephyr_get(ALP_REQUESTED_COMPILER SYSBUILD LOCAL)
  zephyr_get(ALP_SKIP_COMPILER_CHECK)
endif()

if(NOT "${ALP_REQUESTED_COMPILER}" MATCHES "^(|gnu|llvm)$")
  message(FATAL_ERROR
    "ALP_REQUESTED_COMPILER='${ALP_REQUESTED_COMPILER}' is not gnu or llvm "
    "(board.yaml `build.compiler:`, alp-sdk#3200).")
endif()

if(COMPILER STREQUAL "clang")
  set(_alp_effective_compiler "llvm")
elseif(COMPILER STREQUAL "gcc" OR COMPILER STREQUAL "host-gcc")
  set(_alp_effective_compiler "gnu")
else()
  set(_alp_effective_compiler "${COMPILER}")
endif()

if(NOT "${ALP_REQUESTED_COMPILER}" STREQUAL "llvm")
  if("${ZEPHYR_TOOLCHAIN_VARIANT}" MATCHES "^host")
    unset(_alp_effective_compiler)
    return()
  endif()
  if(NOT _alp_effective_compiler MATCHES "^(gnu|llvm)$")
    message(WARNING
      "alp-sdk's compiler check (board.yaml `build.compiler`, alp-sdk#3200) "
      "does not cover the '${COMPILER}' compiler "
      "(ZEPHYR_TOOLCHAIN_VARIANT='${ZEPHYR_TOOLCHAIN_VARIANT}'); skipping "
      "it.  alp-sdk is tested with the Zephyr SDK's GCC and Clang only.")
    unset(_alp_effective_compiler)
    return()
  endif()
endif()

set(_alp_image "${SYSBUILD_NAME}")
set(_alp_main_image TRUE)
if(SYSBUILD)
  if(TARGET sysbuild_cache)
    get_property(_alp_image TARGET sysbuild_cache PROPERTY SYSBUILD_NAME)
    get_property(_alp_main_image TARGET sysbuild_cache PROPERTY SYSBUILD_MAIN_APP)
  else()
    set(_alp_main_image "${SYSBUILD_MAIN_APP}")
  endif()
endif()

if(DEFINED ALP_REQUESTED_COMPILER AND NOT ALP_REQUESTED_COMPILER STREQUAL "")
  if(NOT ALP_REQUESTED_COMPILER STREQUAL _alp_effective_compiler)
    message(FATAL_ERROR
      "board.yaml requested compiler '${ALP_REQUESTED_COMPILER}' "
      "(build.compiler, ALP_REQUESTED_COMPILER) for image '${_alp_image}', "
      "but this image configured '${_alp_effective_compiler}': "
      "ZEPHYR_TOOLCHAIN_VARIANT='${ZEPHYR_TOOLCHAIN_VARIANT}', "
      "TOOLCHAIN_VARIANT_COMPILER='${TOOLCHAIN_VARIANT_COMPILER}', "
      "CMAKE_C_COMPILER='${CMAKE_C_COMPILER}'.  Usual causes: a stale "
      "CMakeCache.txt (rebuild with --pristine), ZEPHYR_TOOLCHAIN_VARIANT "
      "set in the environment, or a -D<image>_ZEPHYR_TOOLCHAIN_VARIANT whose "
      "<image> is not this image ('${_alp_image}').  alp-sdk#3200.")
  endif()
elseif(NOT _alp_main_image AND _alp_effective_compiler STREQUAL "llvm"
       AND NOT ALP_SKIP_COMPILER_CHECK)
  message(FATAL_ERROR
    "sysbuild non-main image '${_alp_image}' configured Clang "
    "(ZEPHYR_TOOLCHAIN_VARIANT='${ZEPHYR_TOOLCHAIN_VARIANT}', "
    "TOOLCHAIN_VARIANT_COMPILER='${TOOLCHAIN_VARIANT_COMPILER}', "
    "CMAKE_C_COMPILER='${CMAKE_C_COMPILER}') but nothing requested it: only "
    "the main application image follows board.yaml `build.compiler: llvm`.  "
    "Unset ZEPHYR_TOOLCHAIN_VARIANT in the environment and select Clang per "
    "image with -D<app_image>_ZEPHYR_TOOLCHAIN_VARIANT=zephyr/llvm, or pass "
    "-DALP_SKIP_COMPILER_CHECK=ON if this image is meant to use Clang.  "
    "alp-sdk#3200.")
endif()

unset(_alp_effective_compiler)
unset(_alp_image)
unset(_alp_main_image)
