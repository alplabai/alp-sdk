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
#   ALP_READELF_OUTPUT    test hook: a file holding readelf -A output, stdout
#                         and stderr merged, used instead of running
#                         ALP_READELF.  The map is still parsed and every input
#                         must still exist.
#   ALP_READELF_EXIT      test hook, with ALP_READELF_OUTPUT: readelf's exit
#                         status (default 0)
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
#
# LTO (CONFIG_LTO, board.yaml `build.lto: true`).  The input-section lines then
# name the object the LTO code generator made, a linker temporary that is gone
# by the time this runs: GNU `<tmp>/ccXXXX.ltrans0.ltrans.o` (plus, with -g,
# one `<tmp>/ccXXXX.debug.temp.o` early-debug object per input), lld
# `<output>.lto.o` or `<output>.lto.<input>.o` (older lld: `ld-temp.o`,
# `lto.tmp`).  Such a name marks the link as LTO whether or not the file is
# still there (-save-temps keeps it); a missing one is skipped instead of
# failing, a kept one is checked.  The objects that went into it are not in any
# input-section line:
#   GNU ld:  they are read from the `LOAD <file>` lines (ELF objects only;
#            archives and linker scripts such as `GROUP(...)` are skipped) and
#            the "Archive member included to satisfy reference"
#            list (`<archive>(<member>)`, cut at the first double space, where
#            ld pads before the referencing file).  GCC's LTO objects are ELF
#            and carry Tag_ABI_enum_size, so they are checked like any other.
#   lld:     its map names no input that went into LTO, and Clang's LTO
#            objects are LLVM bitcode, which carries no Arm build attributes.
#            The check warns that they were not checked and passes: every
#            source this build compiles gets -fshort-enums (alp_clang.cmake),
#            so only a prebuilt bitcode library escapes it.
# Linked LLVM bitcode that readelf meets anyway (GNU readelf: `This is a LLVM
# bitcode file`; llvm-readelf: `bitcode files are not supported`) warns the
# same way.

cmake_minimum_required(VERSION 3.20)

if(ALP_ENUM_SIZE_INPUTS)
  include("${ALP_ENUM_SIZE_INPUTS}")
endif()

if(NOT ALP_WORKDIR)
  message(FATAL_ERROR "alp_enum_size_check.cmake: ALP_WORKDIR is not set")
endif()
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

# Whether an existing file is an ELF object (`\x7fELF`), not an archive or a
# linker script standing in for a library (`GROUP(...)`).
function(_alp_is_elf out path)
  file(READ "${path}" _m LIMIT 4 HEX)
  if(_m STREQUAL "7f454c46")
    set(${out} 1 PARENT_SCOPE)
  else()
    set(${out} 0 PARENT_SCOPE)
  endif()
endfunction()

# The object an LTO code generator wrote for the linker (see "LTO" above).
set(_alp_lto_temp
  "[.]ltrans[0-9]*[.]ltrans[.]o$|[.]debug[.]temp[.]o$|[.]lto([.][^/]+)?[.]o$|(^|/|\\\\)(ld-temp[.]o|lto[.]tmp[0-9]*)$")

if(NOT ALP_MAP_FILE OR NOT EXISTS "${ALP_MAP_FILE}" OR IS_DIRECTORY "${ALP_MAP_FILE}")
  _alp_fail("the link map '${ALP_MAP_FILE}' does not exist, so no input "
            "could be checked.  ${_alp_tail}")
endif()
if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.29)
  if(NOT IS_READABLE "${ALP_MAP_FILE}")
    _alp_fail("the link map '${ALP_MAP_FILE}' cannot be read, so no input "
              "could be checked.  ${_alp_tail}")
  endif()
endif()

# 1. The input field of every input-section line.
file(STRINGS "${ALP_MAP_FILE}" _head LIMIT_COUNT 1)
set(_lld 0)
if(_head MATCHES "VMA +LMA +Size +Align +Out +In")
  set(_lld 1)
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

# 1a. LTO.  Any LTO-temporary name marks the link as LTO, whether or not the
#     file is still there: -save-temps keeps it, and it alone does not say
#     what went into it.  One that is gone is dropped; one that is kept is
#     checked like any other object.  Under GNU ld the inputs behind it come
#     from the LOAD lines and the archive-member list.
set(_lto_names "")
set(_lto_temps "")
foreach(_f IN LISTS _fields)
  if(_f MATCHES "${_alp_lto_temp}")
    list(APPEND _lto_names "${_f}")
    _alp_resolve(_p "${_f}")
    if(NOT _p)
      list(APPEND _lto_temps "${_f}")
    endif()
  endif()
endforeach()
if(_lto_temps)
  list(REMOVE_ITEM _fields ${_lto_temps})
endif()
if(_lto_names AND NOT _lld)
  # Objects only: an archive's members come from the member list, and a
  # linker script standing in for a library is not an input readelf can read.
  file(STRINGS "${ALP_MAP_FILE}" _loads REGEX "^LOAD ")
  list(TRANSFORM _loads REPLACE "^LOAD " "")
  list(TRANSFORM _loads STRIP)
  foreach(_f IN LISTS _loads)
    if(_f STREQUAL "linker stubs" OR _f STREQUAL "")
      continue()
    endif()
    _alp_resolve(_p "${_f}")
    if(_p)
      _alp_is_elf(_elf "${_p}")
      if(NOT _elf)
        continue()
      endif()
    elseif(_f MATCHES "${_alp_lto_temp}")
      continue()
    endif()
    list(APPEND _fields "${_f}")
  endforeach()

  file(STRINGS "${ALP_MAP_FILE}" _col0 REGEX "^[^ \t\r]")
  set(_in 0)
  foreach(_l IN LISTS _col0)
    string(STRIP "${_l}" _l)
    if(_l MATCHES "^Archive member included to satisfy reference by file")
      set(_in 1)
    elseif(NOT _in)
      continue()
    elseif(_l MATCHES "^(Discarded input sections|There are no discarded input sections|Allocating common symbols|Common symbol |Memory Configuration|Linker script and memory map|As-needed library included)")
      break()
    else()
      string(FIND "${_l}" "  " _at)
      if(_at GREATER 0)
        string(SUBSTRING "${_l}" 0 ${_at} _l)
      endif()
      if(_l MATCHES "\\([^()]+\\)$")
        list(APPEND _fields "${_l}")
      endif()
    endif()
  endforeach()
  list(REMOVE_DUPLICATES _fields)
endif()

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
#    Windows command-line limit.  stdout and stderr go to one file: readelf
#    flushes stdout before each message, so an error that does not name its
#    file (GNU readelf on a bitcode member) follows that file's `File:` header.
set(_out "")
set(_failed_rc "")
if(ALP_READELF_OUTPUT)
  file(READ "${ALP_READELF_OUTPUT}" _out)
  if(ALP_READELF_EXIT)
    set(_failed_rc "${ALP_READELF_EXIT}")
  endif()
else()
  if(NOT ALP_READELF)
    message(FATAL_ERROR "alp_enum_size_check.cmake: ALP_READELF is not set")
  endif()
  get_filename_component(_tmp "${ALP_MAP_FILE}.readelf.txt" ABSOLUTE)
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
                      OUTPUT_FILE "${_tmp}" ERROR_FILE "${_tmp}"
                      RESULT_VARIABLE _rc)
      file(READ "${_tmp}" _o)
      string(APPEND _out "${_o}")
      if(NOT _rc EQUAL 0)
        set(_failed_rc "${_rc}")
      endif()
      set(_chunk "")
    endif()
  endforeach()
  file(REMOVE "${_tmp}")
endif()

# 4. Parse, in output order.  GNU readelf:
#      `  Tag_ABI_enum_size: small|int|forced to int|unused`
#    llvm-readelf: `Value: <0..3>` then `TagName: ABI_enum_size`.
#    Plus readelf's own error and warning lines.  Keep only the lines that
#    matter before looping.
string(REGEX MATCHALL
  "File: [^\r\n]+|Tag_ABI_enum_size: [^\r\n]+|Value: [0-9]+[\r\n]+[ \t]*TagName: ABI_enum_size|[^\r\n]*: ([Ee]rror|[Ww]arning): [^\r\n]*"
  _lines "${_out}")
unset(_out)

# readelf errors.  The file an error is about is the one it names, else the
# last `File:` header.  GNU readelf exits non-zero on a non-ELF archive member
# (`readelf: Error: <archive>(<member>): Failed to read file header`, or for
# LLVM bitcode `readelf: Error: This is a LLVM bitcode file ...` after the
# member's header); one the linker never pulled in cannot affect the image, so
# it only warns.  Linked bitcode cannot be checked (see "LTO" above) and
# warns.  Any other error, or a non-zero exit with no error to account for it,
# fails.  Warnings other than bitcode ones are readelf's business.
set(_ignored "")
set(_bitcode "")
set(_fatal "")
set(_bad "")
set(_allowed "")
set(_packed 0)
set(_cur "")
foreach(_l IN LISTS _lines)
  if(_l MATCHES "^File: (.+)$")
    set(_cur "${CMAKE_MATCH_1}")
    continue()
  endif()
  if(_l MATCHES ": ([Ee]rror|[Ww]arning): ")
    set(_is_error 0)
    if(CMAKE_MATCH_1 MATCHES "^[Ee]")
      set(_is_error 1)
    endif()
    set(_key "${_cur}")
    if(_l MATCHES ": [EeWw][a-z]+: '?(.+\\([^()]+\\))'?: ")
      set(_key "${CMAKE_MATCH_1}")
    elseif(_l MATCHES ": [EeWw][a-z]+: '([^']+)': ")
      set(_key "${CMAKE_MATCH_1}")
    endif()
    set(_linked 0)
    if(NOT _key STREQUAL "" AND (DEFINED "_alp_obj_${_key}" OR DEFINED "_alp_member_${_key}"))
      set(_linked 1)
    endif()
    if(_key MATCHES "\\([^()]+\\)$" AND NOT _linked)
      if(_is_error)
        list(APPEND _ignored "${_key}: ${_l}")
      endif()
    elseif(_linked AND _l MATCHES "[Bb]itcode")
      list(APPEND _bitcode "${_key}")
    elseif(_is_error)
      list(APPEND _fatal "${_l}")
    endif()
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

if(_fatal OR (_failed_rc AND NOT _ignored AND NOT _bitcode))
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
if(_bitcode)
  list(REMOVE_DUPLICATES _bitcode)
  list(JOIN _bitcode "\n  " _bitcode)
  message(WARNING "alp-sdk enum-size check (alp-sdk#3215): image "
                  "'${ALP_IMAGE}': these linked inputs are LLVM bitcode, which "
                  "carries no Arm build attributes, so their enum size was "
                  "not checked:\n  ${_bitcode}")
endif()
if(_lto_names AND _lld)
  list(JOIN _lto_names ", " _lto_names)
  message(WARNING "alp-sdk enum-size check (alp-sdk#3215): image "
                  "'${ALP_IMAGE}': linked with LTO (${_lto_names}).  lld's "
                  "map does not name the bitcode inputs that went into LTO, "
                  "so their enum size was not checked.  Sources this build "
                  "compiles get -fshort-enums; a prebuilt bitcode library "
                  "must too.")
endif()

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

set(_how "")
if(_lto_names AND NOT _lld)
  set(_how " (LTO: inputs read from the LOAD lines and archive-member list)")
endif()
if(_packed EQUAL 0 AND _n_allowed EQUAL 0)
  message(WARNING "alp-sdk enum-size check (alp-sdk#3215): image "
                  "'${ALP_IMAGE}': none of the ${_n_fields} linker inputs in "
                  "${ALP_MAP_FILE} carries Tag_ABI_enum_size, so nothing was "
                  "checked.  Is '${ALP_READELF}' this image's readelf?")
elseif(_n_allowed GREATER 0)
  message(STATUS
    "alp-sdk enum-size check: ${ALP_IMAGE}: ${_packed} packed object(s), "
    "${_n_allowed} allowed non-packed object(s) from ${_allowed_names}${_how}")
else()
  message(STATUS
    "alp-sdk enum-size check: ${ALP_IMAGE}: ${_packed} packed object(s)${_how}")
endif()
