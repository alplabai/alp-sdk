# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Alp Lab AB
#
# Build CMSIS-DSP from a source tree the caller gives and link it into
# alp_sdk: the ALP_HAS_CMSIS_DSP opt-in of a plain-CMake Linux build
# (ALP_OS=yocto).  Nothing is downloaded or vendored, and the library is
# used unchanged (ADR 0017).
#
# Licences of what goes into libalp_sdk.so, all three installed with it:
#   CMSIS-DSP                                        Apache-2.0    LICENSE
#   Ne10, Neon builds (Ne10/)                        BSD-3-Clause  Ne10/LICENSE
#   Compute Library parts, Neon builds               MIT           ComputeLibrary/LICENSE.txt
#     (ComputeLibrary/: NEMath.h, arm_cl_tables.c)
#
# Shared libalp_sdk only.  A static archive would export the ordinary arm_*
# names; beside an application's own CMSIS-DSP built the other way round
# for Neon, the linker takes one of the two without an error, and
# arm_rfft_fast_f32 and its instance differ between them.
#
# The library's own CMake does the build.  HOST=ON is its switch for a
# target without CMSIS-Core headers, which is what Linux user space is.
#
# On 64-bit Arm, ALP_CMSIS_DSP_NEON (default ON) sets its NEON option.  Two
# kernels the SDK calls are slower with Neon than without it on a Cortex-A55
# (tests/bench/a55/README.md), so their two source files are compiled with
# ARM_MATH_NEON removed again.  Neither uses a type whose layout depends on
# that macro.

function(alp_sdk_add_cmsis_dsp target)
    if(NOT ALP_SDK_BUILD_SHARED)
        message(FATAL_ERROR
            "alp-sdk: ALP_HAS_CMSIS_DSP=ON with ALP_OS=yocto needs "
            "-DALP_SDK_BUILD_SHARED=ON, because a static libalp_sdk.a would put "
            "CMSIS-DSP's arm_* names beside an application's own copy, whose "
            "Neon ABI can differ and corrupt memory without a link error.")
    endif()
    set(_hint "Set -DALP_CMSIS_DSP_DIR=<CMSIS-DSP source tree> (the directory "
        "that holds Include/ and Source/, in a west workspace "
        "modules/lib/cmsis-dsp), or turn ALP_HAS_CMSIS_DSP off.")
    string(CONCAT _hint ${_hint})
    if(NOT ALP_CMSIS_DSP_DIR)
        message(FATAL_ERROR
            "alp-sdk: ALP_HAS_CMSIS_DSP=ON needs a CMSIS-DSP source tree and "
            "ALP_CMSIS_DSP_DIR is not set.  ${_hint}")
    endif()
    get_filename_component(_root "${ALP_CMSIS_DSP_DIR}" ABSOLUTE
        BASE_DIR "${CMAKE_BINARY_DIR}")
    if(NOT EXISTS "${_root}/Source/CMakeLists.txt" OR NOT EXISTS "${_root}/Include/arm_math.h")
        message(FATAL_ERROR
            "alp-sdk: ALP_CMSIS_DSP_DIR='${ALP_CMSIS_DSP_DIR}' is not a CMSIS-DSP "
            "source tree (no Source/CMakeLists.txt or no Include/arm_math.h).  ${_hint}")
    endif()

    set(_neon OFF)
    if(ALP_CMSIS_DSP_NEON AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)")
        set(_neon ON)
    endif()

    # CMSIS-DSP reads these with option(); a normal variable wins over it.
    set(HOST ON)
    set(NEON ${_neon})
    set(DISABLEFLOAT16 ON)
    set(FASTBUILD OFF) # one object per kernel: the per-file flags below need it
    set(CMSISDSP_INSTALL OFF)
    add_subdirectory("${_root}/Source" "${CMAKE_CURRENT_BINARY_DIR}/cmsis-dsp" EXCLUDE_FROM_ALL)
    # Own file name: never collides with a system libCMSISDSP.a.  PIC: it goes
    # into libalp_sdk.so.
    set_target_properties(CMSISDSP PROPERTIES
        OUTPUT_NAME alp_cmsisdsp
        POSITION_INDEPENDENT_CODE ON)

    if(_neon)
        foreach(_kernel arm_fir_f32.c arm_biquad_cascade_df1_f32.c)
            set(_src "${_root}/Source/FilteringFunctions/${_kernel}")
            if(NOT EXISTS "${_src}")
                message(FATAL_ERROR
                    "alp-sdk: ${_src} not found, so its Neon path cannot be left "
                    "out.  This CMSIS-DSP tree differs from the one alp-sdk pins in "
                    "west.yml; use that one, or set ALP_CMSIS_DSP_NEON=OFF.")
            endif()
            set_source_files_properties("${_src}" TARGET_DIRECTORY CMSISDSP
                PROPERTIES COMPILE_OPTIONS "-UARM_MATH_NEON")
        endforeach()
    endif()

    target_link_libraries(${target} PRIVATE CMSISDSP)
    # Its headers are not ours to warn about (ALP_SDK_STRICT_WARNINGS).
    target_include_directories(${target} SYSTEM PRIVATE "${_root}/Source/../Include")
    # libalp_sdk.so keeps the kernels to itself: an application that brings
    # its own CMSIS-DSP must not get ours in its place, nor we its.
    if(UNIX AND NOT APPLE)
        target_link_options(${target} PRIVATE "LINKER:--exclude-libs,libalp_cmsisdsp.a")
    endif()
    # The licence texts travel with the library that contains the code.
    set(_licences "LICENSE=LICENSE.CMSIS-DSP")
    if(_neon)
        list(APPEND _licences "Ne10/LICENSE=LICENSE.Ne10"
            "ComputeLibrary/LICENSE.txt=LICENSE.ComputeLibrary")
    endif()
    include(GNUInstallDirs)
    foreach(_entry IN LISTS _licences)
        string(REPLACE "=" ";" _entry "${_entry}")
        list(GET _entry 0 _file)
        list(GET _entry 1 _name)
        if(EXISTS "${_root}/${_file}")
            install(FILES "${_root}/${_file}"
                DESTINATION "${CMAKE_INSTALL_DATADIR}/licenses/alp-sdk"
                RENAME "${_name}")
        else()
            message(FATAL_ERROR "alp-sdk: ${_root}/${_file} is missing.  It is the "
                "licence text of code that goes into libalp_sdk.so, and it is "
                "installed with the library.  Use a complete CMSIS-DSP tree.")
        endif()
    endforeach()

    message(STATUS "alp-sdk: CMSIS-DSP from ${_root} (Neon: ${_neon})")
endfunction()
