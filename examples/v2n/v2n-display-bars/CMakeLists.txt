# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20)
project(v2n-display-bars C)

# Linux-only example: puts one known frame on the screen through
# <alp/display.h> alone -- no libdrm, no LVGL, no vendor header.  The SDK's
# Yocto backend talks DRM/KMS itself.
#
# Build via the Yocto alp-display-bars recipe, or cross-compile standalone
# against an SDK sysroot that holds libalp_sdk:
#
#   cmake -DCMAKE_TOOLCHAIN_FILE=<sysroot>/toolchain.cmake \
#         -S examples/v2n/v2n-display-bars -B build/display-bars
#   cmake --build build/display-bars
#
add_executable(v2n-display-bars src/main.c)

# alp-sdk is a Yocto-installed runtime (shared lib + headers) provided by the
# alp-sdk recipe's DEPENDS -- same find_library/find_path pattern as
# v2n-gpu2d-compose.
find_library(ALP_SDK_LIB alp_sdk REQUIRED)
find_path(ALP_SDK_INC alp/display.h REQUIRED)

target_include_directories(v2n-display-bars PRIVATE ${ALP_SDK_INC})
target_link_libraries(v2n-display-bars ${ALP_SDK_LIB})

install(TARGETS v2n-display-bars RUNTIME DESTINATION bin)
