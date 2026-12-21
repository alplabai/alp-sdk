# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Alp Lab AB
#
# Post-link enum-size check for Zephyr Arm images (alp-sdk#3215).
#
# arm-zephyr-eabi GCC makes an enum only as large as its values need (build
# attribute Tag_ABI_enum_size "Packed"); Clang's Arm bare-metal target makes
# every enum 4 bytes ("Int32").  alp_clang.cmake adds -fshort-enums to every
# C/C++ source a Clang image compiles, so both compilers produce the same
# layout.  An object compiled with Clang anywhere else does not get it: a
# prebuilt library, out-of-tree code linked in by path.  lld does not compare
# the tag and GNU ld only warns, so such an object links, and any struct
# holding an enum that crosses into it has a different layout on each side.
#
# After the final link, alp_enum_size_check.cmake reads the tag of every object
# and archive member the link map names and fails the build, naming each
# object that is not Packed, and deleting the image files.  Every Zephyr Arm
# image of an alp-sdk project is built for packed enums, which the system
# manifest records as `enum_size: packed` on each arm-zephyr-eabi Zephyr slice.
#
# Hook: Zephyr's `extra_post_build_commands` global property, which Zephyr
# appends to the final ELF target's POST_BUILD after it copies the map to
# ${KERNEL_MAP_NAME}.  It runs once per image (MCUboot too) and only when the
# ELF is relinked.  The link map was chosen over the link command line: Zephyr
# assembles the library list from generator expressions and target properties
# that are only final at generate time, while the map, written by GNU ld and
# lld alike, names exactly the inputs that reached the image, prebuilt archives
# included.  Cost: one readelf run per 48 input files, 0.2 s for an AEN image
# linking TensorFlow Lite Micro (1977468-byte map, 548 objects).
#
# Scope: every Arm (AArch32) image in a workspace that has the alp-sdk module,
# GCC or Clang, CONFIG_ALP_SDK or not, for the reason alp_clang.cmake gives.
# Not checked: other architectures (no such tag), compilers other than GCC or
# Clang, and a toolchain whose readelf was not found (a warning).
#
# Allowed by default (ALP_ENUM_SIZE_ALLOW): the Clang toolchain's runtime
# libraries and hal_alif's libjpeg_hantro_sw_llvm.a, which are Int32 and were
# checked in alp_clang.cmake for enums crossing into the image.
# -DALP_ENUM_SIZE_ALLOW_EXTRA=<regex> allows more file names after the same
# review; -DALP_SKIP_ENUM_SIZE_CHECK=ON skips the check.

if(NOT CONFIG_ARM)
  return()
endif()

zephyr_get(ALP_SKIP_ENUM_SIZE_CHECK)
if(ALP_SKIP_ENUM_SIZE_CHECK)
  return()
endif()

if(NOT COMPILER STREQUAL "gcc" AND NOT COMPILER STREQUAL "clang")
  return()
endif()

if(NOT CMAKE_READELF)
  message(WARNING
    "alp-sdk enum-size check (alp-sdk#3215): no readelf found for the "
    "'${COMPILER}' toolchain (CMAKE_READELF); skipping it.")
  return()
endif()

set(_alp_enum_allow
  "^(libc|libm|libc\\+\\+|libc\\+\\+abi|libunwind|libclang_rt\\.[^/]*|libjpeg_hantro_sw_llvm)\\.a$")
zephyr_get(ALP_ENUM_SIZE_ALLOW_EXTRA)
if(ALP_ENUM_SIZE_ALLOW_EXTRA)
  string(APPEND _alp_enum_allow "|${ALP_ENUM_SIZE_ALLOW_EXTRA}")
endif()

get_filename_component(_alp_enum_image "${APPLICATION_SOURCE_DIR}" NAME)
if(SYSBUILD AND TARGET sysbuild_cache)
  get_property(_alp_enum_image TARGET sysbuild_cache PROPERTY SYSBUILD_NAME)
endif()

# Deleted on any failure: the ELF so the next build relinks and checks again,
# and the flashable files Zephyr's earlier post-build steps already made from it.
set(_alp_enum_outputs "")
foreach(_alp_n ELF HEX BIN UF2 S19 MOT EXE)
  if(KERNEL_${_alp_n}_NAME)
    list(APPEND _alp_enum_outputs "${PROJECT_BINARY_DIR}/${KERNEL_${_alp_n}_NAME}")
  endif()
endforeach()

# No path goes on the post-build command line: it is not VERBATIM, so a
# workspace path holding `(` breaks it under /bin/sh, and the allow regex holds
# shell metacharacters (| + ( )).  The checker is copied, and its inputs
# written, into ${PROJECT_BINARY_DIR}, the directory the final ELF's
# post-build commands run in, and named relative to it.
configure_file(${CMAKE_CURRENT_LIST_DIR}/alp_enum_size_check.cmake
               ${PROJECT_BINARY_DIR}/alp_enum_size_check.cmake COPYONLY)
set(_alp_enum_cfg ${PROJECT_BINARY_DIR}/alp_enum_size_check_inputs.cmake)
file(CONFIGURE OUTPUT ${_alp_enum_cfg} CONTENT
"set(ALP_MAP_FILE [==[${PROJECT_BINARY_DIR}/${KERNEL_MAP_NAME}]==])
set(ALP_WORKDIR [==[${CMAKE_BINARY_DIR}]==])
set(ALP_LINKDIR [==[${PROJECT_BINARY_DIR}]==])
set(ALP_READELF [==[${CMAKE_READELF}]==])
set(ALP_OUTPUTS [==[${_alp_enum_outputs}]==])
set(ALP_IMAGE [==[${_alp_enum_image}]==])
set(ALP_ENUM_SIZE_ALLOW [==[${_alp_enum_allow}]==])
" @ONLY)

set_property(GLOBAL APPEND PROPERTY extra_post_build_commands
  COMMAND ${CMAKE_COMMAND} -DALP_ENUM_SIZE_INPUTS=alp_enum_size_check_inputs.cmake
    -P alp_enum_size_check.cmake
)

unset(_alp_enum_allow)
unset(_alp_enum_cfg)
unset(_alp_enum_outputs)
unset(_alp_n)
unset(_alp_enum_image)
