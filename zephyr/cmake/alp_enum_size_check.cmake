# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Alp Lab AB
#
# Post-link enum-size check (alp-sdk#3215), run with `cmake -P` as a post-build
# command of the final Zephyr ELF.  alp_enum_size_guard.cmake registers it and
# explains why it exists.
#
# Every object the linker pulled into the image must carry the Arm build
# attribute Tag_ABI_enum_size "Packed" (GCC's enum layout; Clang gets it from
# -fshort-enums in alp_clang.cmake).  An input with any other value fails the
# build and is named.  An input with no tag (assembly) or tag value 0 (no enums
# used) is ignored.  So is an input whose file name matches ALP_ENUM_SIZE_ALLOW:
# a library whose 4-byte enums were checked not to cross into the image's code
# (alp_clang.cmake lists them and why).
#
# Inputs, as -D or from the file ALP_ENUM_SIZE_INPUTS names (the build passes
# that file; the tests pass -D):
#   ALP_MAP_FILE         the final link map (zephyr.map); its paths are
#                         relative to ALP_WORKDIR
#   ALP_WORKDIR           the directory the link ran in (CMAKE_BINARY_DIR)
#   ALP_READELF           readelf of the image's toolchain (GNU or LLVM)
#   ALP_ELF               the final ELF; deleted on failure, so the next build
#                         links and checks again instead of skipping the step
#   ALP_IMAGE             image name for the messages
#   ALP_ENUM_SIZE_ALLOW   regex matched against an input's file name (the
#                         archive's for an archive member); "" allows nothing
#   ALP_READELF_OUTPUT    test hook: a file holding readelf -A output, used
#                         instead of running ALP_READELF
#
# Which inputs: the map file lists every object and archive member the linker
# pulled in (GNU ld and lld both write their paths into it), and only those
# reach the image; an archive member nobody referenced does not.  Zephyr's own
# libraries (libzephyr.a, libapp.a, module libraries) go into the link as whole
# archives, and prebuilt libraries as plain archives, so this covers both.  The
# ELF's own attribute section cannot be used instead: the linker merges the
# inputs' attributes into one value and does not keep the odd one out.

cmake_minimum_required(VERSION 3.20)

if(ALP_ENUM_SIZE_INPUTS)
  include("${ALP_ENUM_SIZE_INPUTS}")
endif()

foreach(_v ALP_MAP_FILE ALP_WORKDIR)
  if(NOT ${_v})
    message(FATAL_ERROR "alp_enum_size_check.cmake: ${_v} is not set")
  endif()
endforeach()

if(NOT DEFINED ALP_ENUM_SIZE_ALLOW)
  set(ALP_ENUM_SIZE_ALLOW "")
endif()

# 1. The inputs the map names.  `lib.a(member.o)` for an archive member;
#    otherwise a path ending in .o / .obj.
file(READ "${ALP_MAP_FILE}" _map)
set(_member_re "[^ \t\r\n()]+\\.a\\([^()\r\n]+\\)")
string(REGEX MATCHALL "${_member_re}" _members "${_map}")
list(REMOVE_DUPLICATES _members)
string(REGEX REPLACE "${_member_re}" "" _map "${_map}")
string(REGEX MATCHALL "[^ \t\r\n()]+\\.o(bj)?" _objects "${_map}")
list(REMOVE_DUPLICATES _objects)
unset(_map)

# A file named in the map but absent on disk is not a linker input (a linker
# script pattern, a section name ending in .o); skip it.
macro(_alp_exists out path)
  if(IS_ABSOLUTE "${path}")
    set(${out} "${path}")
  else()
    set(${out} "${ALP_WORKDIR}/${path}")
  endif()
  if(NOT ALP_READELF_OUTPUT AND NOT EXISTS "${${out}}")
    set(${out} "")
  endif()
endmacro()

set(_files "")
foreach(_m IN LISTS _members)
  string(REGEX REPLACE "\\(.*$" "" _archive "${_m}")
  set("_alp_pulled_${_m}" 1)
  list(APPEND _files "${_archive}")
endforeach()
list(APPEND _files ${_objects})
list(REMOVE_DUPLICATES _files)

set(_inputs "")
foreach(_f IN LISTS _files)
  _alp_exists(_p "${_f}")
  if(_p)
    list(APPEND _inputs "${_f}")
  endif()
endforeach()

if(NOT _inputs)
  return()
endif()

# 2. readelf -A over those files, a chunk at a time to stay well inside the
#    Windows command-line limit.  Paths are passed as the map wrote them, so
#    readelf's `File: lib.a(member)` headers match the map's spelling.
set(_out "")
if(ALP_READELF_OUTPUT)
  file(READ "${ALP_READELF_OUTPUT}" _out)
else()
  if(NOT ALP_READELF)
    message(FATAL_ERROR "alp_enum_size_check.cmake: ALP_READELF is not set")
  endif()
  set(_chunk "")
  list(LENGTH _inputs _n)
  set(_i 0)
  foreach(_f IN LISTS _inputs)
    list(APPEND _chunk "${_f}")
    math(EXPR _i "${_i} + 1")
    list(LENGTH _chunk _c)
    if(_c EQUAL 48 OR _i EQUAL _n)
      list(LENGTH _chunk _c)
      if(_c EQUAL 1)
        # One file: readelf prints no `File:` header, so add it here.
        string(APPEND _out "\nFile: ${_chunk}\n")
      endif()
      execute_process(COMMAND "${ALP_READELF}" -A ${_chunk}
                      WORKING_DIRECTORY "${ALP_WORKDIR}"
                      OUTPUT_VARIABLE _o ERROR_VARIABLE _e
                      RESULT_VARIABLE _rc)
      if(NOT _rc EQUAL 0)
        message(FATAL_ERROR
          "alp-sdk enum-size check (alp-sdk#3215): '${ALP_READELF} -A' "
          "failed (${_rc}) in ${ALP_WORKDIR}:\n${_e}\nSkip the check with "
          "-DALP_SKIP_ENUM_SIZE_CHECK=ON.")
      endif()
      string(APPEND _out "${_o}")
      set(_chunk "")
    endif()
  endforeach()
endif()

# 3. Parse.  GNU readelf:   `  Tag_ABI_enum_size: small|int|forced to int|unused`
#            llvm-readelf:  `Value: <0..3>` then `TagName: ABI_enum_size`
#    Keep only the lines that matter before looping.
string(REGEX MATCHALL
  "File: [^\r\n]+|Tag_ABI_enum_size: [^\r\n]+|Value: [0-9]+[\r\n]+[ \t]*TagName: ABI_enum_size"
  _lines "${_out}")
unset(_out)

set(_bad "")
set(_allowed "")
set(_packed 0)
set(_cur "")
foreach(_l IN LISTS _lines)
  if(_l MATCHES "^File: (.+)$")
    set(_cur "${CMAKE_MATCH_1}")
    continue()
  endif()
  if(_l MATCHES "Tag_ABI_enum_size: (.+)$")
    set(_v "${CMAKE_MATCH_1}")
  elseif(_l MATCHES "^Value: ([0-9]+)")
    set(_v "${CMAKE_MATCH_1}")
  else()
    continue()
  endif()
  string(STRIP "${_v}" _v)
  if(_v STREQUAL "small" OR _v STREQUAL "1")
    set(_v "packed")
  elseif(_v STREQUAL "int" OR _v STREQUAL "2")
    set(_v "int")
  elseif(_v STREQUAL "forced to int" OR _v STREQUAL "3")
    set(_v "forced-int")
  elseif(_v STREQUAL "unused" OR _v STREQUAL "0")
    continue()
  endif()

  # An archive member counts only if the linker pulled it in.
  if(_cur MATCHES "^(.+\\.a)\\(.+\\)$")
    if(NOT DEFINED "_alp_pulled_${_cur}")
      continue()
    endif()
    set(_file "${CMAKE_MATCH_1}")
  else()
    set(_file "${_cur}")
  endif()

  if(_v STREQUAL "packed")
    math(EXPR _packed "${_packed} + 1")
    continue()
  endif()
  get_filename_component(_name "${_file}" NAME)
  if(NOT ALP_ENUM_SIZE_ALLOW STREQUAL "" AND _name MATCHES "${ALP_ENUM_SIZE_ALLOW}")
    list(APPEND _allowed "${_name}")
  else()
    list(APPEND _bad "${_cur}: ${_v}")
  endif()
endforeach()

list(LENGTH _allowed _n_allowed)
list(REMOVE_DUPLICATES _allowed)
list(JOIN _allowed ", " _allowed_names)

if(_bad)
  list(LENGTH _bad _n_bad)
  list(SUBLIST _bad 0 20 _shown)
  list(JOIN _shown "\n  " _shown)
  if(_n_bad GREATER 20)
    math(EXPR _more "${_n_bad} - 20")
    string(APPEND _shown "\n  ... and ${_more} more")
  endif()
  if(ALP_ELF)
    file(REMOVE "${ALP_ELF}")
  endif()
  message(FATAL_ERROR
    "alp-sdk enum-size check (alp-sdk#3215): image '${ALP_IMAGE}' links "
    "${_n_bad} object(s) whose enums are not packed (Arm build attribute "
    "Tag_ABI_enum_size), while every Zephyr Arm image in an alp-sdk build "
    "uses GCC's packed enums:\n  ${_shown}\n"
    "A struct holding an enum then has a different layout on each side of "
    "the call.  Usual cause: the object was compiled with Clang outside this "
    "build (a prebuilt library, out-of-tree code) without -fshort-enums; "
    "rebuild it with -fshort-enums.  If its enums were checked not to cross "
    "into this image's code, allow its file name with "
    "-DALP_ENUM_SIZE_ALLOW_EXTRA=<regex>; -DALP_SKIP_ENUM_SIZE_CHECK=ON skips "
    "the check.  ${ALP_ELF} was deleted so the next build checks again.")
endif()

if(_n_allowed GREATER 0)
  message(STATUS
    "alp-sdk enum-size check: ${ALP_IMAGE}: ${_packed} packed object(s), "
    "${_n_allowed} allowed non-packed object(s) from ${_allowed_names}")
else()
  message(STATUS
    "alp-sdk enum-size check: ${ALP_IMAGE}: ${_packed} packed object(s)")
endif()
