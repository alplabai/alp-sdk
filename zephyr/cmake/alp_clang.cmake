# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Alp Lab AB
#
# Clang-only build settings for Zephyr images that include the alp-sdk module
# (alp-sdk#3200).  A GCC build never enters this file's branches, so GCC output
# does not change.
#
# Included from zephyr/CMakeLists.txt BEFORE the CONFIG_ALP_SDK early return,
# so every image in a sysbuild (application, MCUboot, the other core) gets the
# same enum ABI, not only the images that set CONFIG_ALP_SDK.
#
# Inputs: COMPILER (set by the Zephyr toolchain files, "clang" for
# ZEPHYR_TOOLCHAIN_VARIANT=llvm and zephyr/llvm), CONFIG_*.

if(NOT COMPILER STREQUAL "clang" OR NOT CONFIG_CPU_CORTEX_M)
  return()
endif()

# Enum size.  arm-zephyr-eabi GCC makes an enum only as large as its values
# need (build attribute Tag_ABI_enum_size = "Packed"); Clang's Arm bare-metal
# target makes every enum 4 bytes ("Int32"), and neither Zephyr v4.5.0 nor the
# Zephyr SDK's LLVM toolchain file changes that.  A struct with an enum member
# then has a different layout in a Clang object than in a GCC-built prebuilt
# library (libisp_gcc.a, the nema_gfx libraries) or a GCC-built MCUboot, and
# lld does not reject the mismatch.  -fshort-enums gives Clang the GCC layout.
# The flip side: the LLVM toolchain's own picolibc and libc++, and hal_alif's
# libjpeg_hantro_sw_llvm.a, are built with 4-byte enums, so an enum without a
# fixed underlying type passed in memory across those boundaries would still
# mismatch.  The JPEG library's API has no enum; the prebuilt-library ABI
# check planned in alp-sdk#3200 is what covers the rest.
zephyr_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:-fshort-enums>)

# Orphan sections stay at Zephyr's --orphan-handling=warn.  =error would catch
# a mis-named DMA buffer section at link time, but lld also reports its own
# .symtab, .strtab and .shstrtab as orphans (Zephyr's linker script does not
# name them) and, in C++ images, libc++abi's __lcxx_override, so =error fails
# every image.  Watch the link output for "is being placed in" instead.
