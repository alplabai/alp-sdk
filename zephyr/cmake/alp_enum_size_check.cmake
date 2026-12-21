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
#   ALP_MAP_FILE          the final link map (zephyr.map)
#   ALP_WORKDIR           directory a relative map path is tried against first
#                         (CMAKE_BINARY_DIR: the Ninja generator links there)
#   ALP_LINKDIR           tried second (PROJECT_BINARY_DIR, build/zephyr: the
#                         Makefile generators link there)
#   ALP_READELF           readelf of the image's toolchain (GNU or LLVM)
#   ALP_OUTPUTS           the image files (ELF, HEX, BIN, ...); every failure
#                         deletes them, so nothing flashable is left from a
#                         rejected image and the next build links and checks
#                         again instead of calling the image up to date
#   ALP_IMAGE             image name for the messages
#   ALP_ENUM_SIZE_ALLOW   regex matched against an input's file name (the
#                         archive's for an archive member); "" allows nothing
#   ALP_READELF_OUTPUT    test hook: a file holding readelf -A output, used
#                         instead of running ALP_READELF.  The map is still
#                         parsed and every input must still exist.
#   ALP_READELF_ERRORS    test hook, with ALP_READELF_OUTPUT: readelf's stderr,
#                         as if readelf had exited with status 1
#
# Which inputs: the map lists every object and archive member the linker pulled
# in, and only those reach the image; an archive member nobody referenced does
# not.  Zephyr's own libraries (libzephyr.a, libapp.a, module libraries) go
# into the link as whole archives, and prebuilt libraries as plain archives, so
# this covers both.  The ELF's own attribute section cannot be used instead:
# the linker merges the inputs' attributes into one value and does not keep
# the odd one out.
#
# Map formats.  The input file is read as a whole field, so a path may hold
# spaces and parentheses (`OneDrive - Alp Lab`, `Program Files (x86)`):
#   GNU ld:  ` <section> 0x<addr> 0x<size> <input>`, the section name possibly
#            on the line before; <input> is the rest of the line.
#   lld:     `<vma> <lma> <size> <align>         <input>:(<section>)`, input
#            sections indented 8 past the Out column; <input> runs up to the
#            final `:(`.
# <input> is an object path, or `<archive>(<member>)`.  A path that is neither
# an existing file nor an existing archive plus member fails the check: a
# silently skipped input is an unchecked input.

cmake_minimum_required(VERSION 3.20)

if(ALP_ENUM_SIZE_INPUTS)
  include("${ALP_ENUM_SIZE_INPUTS}")
endif()

foreach(_v ALP_MAP_FILE ALP_WORKDIR)
  if(NOT ${_v})
    message(FATAL_ERROR "alp_enum_size_check.cmake: ${_v} is not set")
  endif()
endforeach()
if(NOT ALP_LINKDIR)
  set(ALP_LINKDIR "${ALP_WORKDIR}")
endif()
if(NOT DEFINED ALP_ENUM_SIZE_ALLOW)
  set(ALP_ENUM_SIZE_ALLOW "")
endif()

set(_alp_tail
  "-DALP_SKIP_ENUM_SIZE_CHECK=ON skips the check.  The image files were deleted so the next build links and checks again.")

# Delete the image files, then stop the build.  The message parts must not
# hold a `;`: ARGN would split there and the `;` would be lost.
function(_alp_fail)
  foreach(_o IN LISTS ALP_OUTPUTS)
    file(REMOVE "${_o}")
  endforeach()
  string(CONCAT _msg ${ARGN})
  message(FATAL_ERROR "alp-sdk enum-size check (alp-sdk#3215): image "
                      "'${ALP_IMAGE}': ${_msg}")
endfunction()

# An existing file named by a map path, or "".
function(_alp_resolve out path)
  set(_r "")
  if(IS_ABSOLUTE "${path}")
    if(EXISTS "${path}" AND NOT IS_DIRECTORY "${path}")
      set(_r "${path}")
    endif()
  else()
    foreach(_d "${ALP_WORKDIR}" "${ALP_LINKDIR}")
      if(EXISTS "${_d}/${path}" AND NOT IS_DIRECTORY "${_d}/${path}")
        set(_r "${_d}/${path}")
        break()
      endif()
    endforeach()
  endif()
  set(${out} "${_r}" PARENT_SCOPE)
endfunction()

# 1. The input field of every input-section line.
file(STRINGS "${ALP_MAP_FILE}" _head LIMIT_COUNT 1)
if(_head MATCHES "VMA +LMA +Size +Align +Out +In")
  set(_prefix "^ *[0-9a-fA-F]+ +[0-9a-fA-F]+ +[0-9a-fA-F]+ +[0-9]+         ")
  file(STRINGS "${ALP_MAP_FILE}" _fields REGEX "${_prefix}[^ ].*:\\(")
  list(TRANSFORM _fields REPLACE "${_prefix}" "")
  list(TRANSFORM _fields REPLACE ":\\([^()]*\\)$" "")
else()
  set(_prefix "^ [^ \t]* +0x[0-9a-fA-F]+ +0x[0-9a-fA-F]+ ")
  file(STRINGS "${ALP_MAP_FILE}" _fields REGEX "${_prefix}[^ ]")
  list(FILTER _fields EXCLUDE REGEX "^ \\*fill\\* ")
  list(TRANSFORM _fields REPLACE "${_prefix}" "")
  # An output section whose name is too long for its column continues on the
  # next line with the same shape: ` 0x<addr> 0x<size> load address 0x<lma>`.
  list(FILTER _fields EXCLUDE REGEX "^load address 0x[0-9a-fA-F]+$")
endif()
list(TRANSFORM _fields STRIP)
list(REMOVE_DUPLICATES _fields)
# Linker-made sections, not files.
list(REMOVE_ITEM _fields "" "linker stubs" "<internal>")

# 2. Resolve each field to an object or an archive member.  Keys are the
#    resolved paths, spelled as readelf will print them in `File:` headers.
set(_inputs "")
set(_n_fields 0)
foreach(_f IN LISTS _fields)
  math(EXPR _n_fields "${_n_fields} + 1")
  _alp_resolve(_p "${_f}")
  if(_p)
    set("_alp_obj_${_p}" 1)
    list(APPEND _inputs "${_p}")
    continue()
  endif()
  if(_f MATCHES "^(.+)\\(([^()]+)\\)$")
    set(_member "${CMAKE_MATCH_2}")
    _alp_resolve(_p "${CMAKE_MATCH_1}")
    if(_p)
      set("_alp_member_${_p}(${_member})" 1)
      list(APPEND _inputs "${_p}")
      continue()
    endif()
  endif()
  _alp_fail("the link map ${ALP_MAP_FILE} names the input '${_f}', which "
            "is neither a file nor a member of an archive that exists "
            "(relative paths tried against ${ALP_WORKDIR} and "
            "${ALP_LINKDIR}), so its enum size cannot be checked.  "
            "${_alp_tail}")
endforeach()
list(REMOVE_DUPLICATES _inputs)

if(NOT _inputs)
  _alp_fail("found no linker input in ${ALP_MAP_FILE}: the map format is "
            "not one this check reads (GNU ld or lld).  ${_alp_tail}")
endif()

# 3. readelf -A over those files, a chunk at a time to stay well inside the
#    Windows command-line limit.
set(_out "")
set(_err "")
set(_failed_rc "")
if(ALP_READELF_OUTPUT)
  file(READ "${ALP_READELF_OUTPUT}" _out)
  if(ALP_READELF_ERRORS)
    file(READ "${ALP_READELF_ERRORS}" _err)
    set(_failed_rc 1)
  endif()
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
      if(_c EQUAL 1)
        # One file: readelf prints no `File:` header for an object.
        string(APPEND _out "\nFile: ${_chunk}\n")
      endif()
      execute_process(COMMAND "${ALP_READELF}" -A ${_chunk}
                      OUTPUT_VARIABLE _o ERROR_VARIABLE _e
                      RESULT_VARIABLE _rc)
      string(APPEND _out "${_o}")
      string(APPEND _err "${_e}")
      if(NOT _rc EQUAL 0)
        set(_failed_rc "${_rc}")
      endif()
      set(_chunk "")
    endif()
  endforeach()
endif()

# readelf errors.  GNU readelf exits non-zero on a non-ELF archive member
# (`readelf: Error: <archive>(<member>): Failed to read file header`); one the
# linker never pulled in cannot affect the image, so it only warns.  Any other
# error, or a non-zero exit with no error to account for it, fails.
string(REGEX MATCHALL "[^\r\n]*[Ee]rror[^\r\n]*" _err_lines "${_err}")
set(_ignored "")
set(_fatal "")
foreach(_l IN LISTS _err_lines)
  set(_key "")
  if(_l MATCHES "[Ee]rror: '?(.+\\([^()]+\\))'?: ")
    set(_key "${CMAKE_MATCH_1}")
  endif()
  if(_key AND NOT DEFINED "_alp_member_${_key}")
    list(APPEND _ignored "${_l}")
  else()
    list(APPEND _fatal "${_l}")
  endif()
endforeach()
if(_fatal OR (_failed_rc AND NOT _ignored))
  list(JOIN _fatal "\n  " _fatal)
  _alp_fail("'${ALP_READELF} -A' failed (exit ${_failed_rc}):\n  ${_fatal}\n"
            "${_alp_tail}")
endif()
if(_ignored)
  list(JOIN _ignored "\n  " _ignored)
  message(WARNING "alp-sdk enum-size check (alp-sdk#3215): image "
                  "'${ALP_IMAGE}': readelf could not read archive members "
                  "the linker did not pull in; ignored:\n  ${_ignored}")
endif()

# 4. Parse.  GNU readelf:   `  Tag_ABI_enum_size: small|int|forced to int|unused`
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

  # Count an object the map named, or an archive member the linker pulled in.
  if(DEFINED "_alp_obj_${_cur}")
    set(_file "${_cur}")
  elseif(DEFINED "_alp_member_${_cur}" AND _cur MATCHES "^(.+)\\([^()]+\\)$")
    set(_file "${CMAKE_MATCH_1}")
  else()
    continue()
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
  _alp_fail(
    "links ${_n_bad} object(s) whose enums are not packed (Arm build "
    "attribute Tag_ABI_enum_size), while every Zephyr Arm image in an "
    "alp-sdk build is built for GCC's packed enums:\n  ${_shown}\n"
    "A struct holding an enum then has a different layout on each side of "
    "the call.  Usual cause: the object was compiled with Clang outside this "
    "build (a prebuilt library, out-of-tree code) without -fshort-enums.  "
    "Rebuild it with -fshort-enums.  If its enums were checked not to cross "
    "into this image's code, allow its file name with "
    "-DALP_ENUM_SIZE_ALLOW_EXTRA=<regex>.  ${_alp_tail}")
endif()

if(_packed EQUAL 0 AND _n_allowed EQUAL 0)
  message(WARNING "alp-sdk enum-size check (alp-sdk#3215): image "
                  "'${ALP_IMAGE}': none of the ${_n_fields} linker inputs in "
                  "${ALP_MAP_FILE} carries Tag_ABI_enum_size, so nothing was "
                  "checked.  Is '${ALP_READELF}' this image's readelf?")
elseif(_n_allowed GREATER 0)
  message(STATUS
    "alp-sdk enum-size check: ${ALP_IMAGE}: ${_packed} packed object(s), "
    "${_n_allowed} allowed non-packed object(s) from ${_allowed_names}")
else()
  message(STATUS
    "alp-sdk enum-size check: ${ALP_IMAGE}: ${_packed} packed object(s)")
endif()
