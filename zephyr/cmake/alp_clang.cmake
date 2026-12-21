# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Alp Lab AB
#
# Clang-only build settings for Zephyr images that include the alp-sdk module
# (alp-sdk#3200).  A GCC build never enters this file's branches, so GCC output
# does not change.
#
# Inputs: COMPILER (set by the Zephyr toolchain files, "clang" for
# ZEPHYR_TOOLCHAIN_VARIANT=zephyr/llvm or zephyr plus
# TOOLCHAIN_VARIANT_COMPILER=llvm), CONFIG_*.

if(NOT COMPILER STREQUAL "clang" OR NOT CONFIG_CPU_CORTEX_M)
  return()
endif()

# Enum size.  arm-zephyr-eabi GCC makes an enum only as large as its values
# need (build attribute Tag_ABI_enum_size "Packed"); Clang's Arm bare-metal
# target makes every enum 4 bytes ("Int32"), and neither Zephyr v4.5.0 nor the
# Zephyr SDK's LLVM toolchain file changes that.  lld does not check the tag,
# so a mismatch links and only shows up as a wrong struct layout at run time.
#
# Prebuilt code a Clang AEN image can link, measured with llvm-readelf -A
# (Zephyr SDK 1.0.1, hal_alif v2.4.0):
#
#   Packed (GCC)  libisp_gcc.a, libjpeg_hantro_sw_gcc.a, lvgl's nema_gfx
#                 libnemagfx*.a, a GCC-built MCUboot
#   Int32 (LLVM)  picolibc libc.a, libc++.a, libc++abi.a,
#                 libjpeg_hantro_sw_llvm.a
#
# -fshort-enums gives alp-sdk, Zephyr and application objects the GCC layout,
# so the Packed column matches.  The ISP library is GCC-only (hal_alif ships no
# other build), so this is the side that has to match.  The Int32 column was
# checked for enums that cross the boundary in memory:
#   - picolibc: no header this SDK's Cortex-M code includes declares an enum
#     (stdio, string, stdlib, math, time, errno, ...).  The picolibc headers
#     that do (langinfo.h, search.h, wordexp.h, unwind.h, libunwind.h) are not
#     included anywhere in alp-sdk.
#   - libc++ / libc++abi: an aen-npu-inference-alif link pulls in only
#     string.cpp, new_helpers.cpp, verbose_abort.cpp, abort_message.cpp,
#     cxa_guard.cpp, cxa_handlers.cpp, cxa_default_handlers.cpp and
#     stdlib_new_delete.cpp.  None of them stores or passes an enum without a
#     fixed underlying type (std::align_val_t is `enum class : size_t`).
#   - libjpeg_hantro_sw_llvm.a: its API (jpeg_hantro_vc9000e_sw.h) has no enum.
#     hal_alif patch 0018 still links this library, not the Packed GCC one,
#     under Clang: both export the same eight symbols and carry the same
#     cortex-m55 / MVE / hard-float (AAPCS VFP) attributes, the only
#     difference at the boundary is the enum tag, which nothing at the
#     boundary uses, and the LLVM build is the one Alif ships for Clang.  Its
#     one undefined symbol, __aeabi_memset, comes from picolibc.
# A new prebuilt library, or a new libc++ object in the link, needs the same
# check.  alp_enum_size_guard.cmake (alp-sdk#3215) fails the build when one
# that is not Packed links; its allow list is the Int32 column above.
#
# Scope: every Clang Cortex-M image in a workspace that has the alp-sdk module,
# not only images with CONFIG_ALP_SDK=y.  That is why zephyr/CMakeLists.txt
# includes this file before its CONFIG_ALP_SDK early return.  The GCC-built
# libraries above are linked by hal_alif and lvgl whether or not
# CONFIG_ALP_SDK is set (any image that enables the hal_alif ISP driver links
# libisp_gcc.a), so gating on CONFIG_ALP_SDK would leave exactly those
# images with the mismatch.  The cost is that an upstream sample built with
# Clang in this workspace gets GCC's enum size, which is what the same sample
# gets from GCC anyway.
#
# One generator expression per language, not $<COMPILE_LANGUAGE:C,CXX>: Zephyr's
# zephyr_get_compile_options_for_lang() (process_flags) only understands the
# single-language form.  Modules that build an external project with the
# Zephyr flags (micro-ROS's libmicroros) otherwise get the raw expression in a
# custom command, which CMake refuses at generate time, and their objects
# would miss -fshort-enums.
zephyr_compile_options($<$<COMPILE_LANGUAGE:C>:-fshort-enums>)
zephyr_compile_options($<$<COMPILE_LANGUAGE:CXX>:-fshort-enums>)

# Orphan sections stay at Zephyr's --orphan-handling=warn.  =error would catch
# a mis-named DMA buffer section at link time, but lld also reports its own
# .symtab, .strtab and .shstrtab as orphans (Zephyr's linker script does not
# name them) and, in C++ images, libc++abi's __lcxx_override, so =error fails
# every image.  Watch the link output for "is being placed in" instead.
