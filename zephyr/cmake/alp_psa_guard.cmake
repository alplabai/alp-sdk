# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Alp Lab AB
#
# Configure-time guard for board.yaml `security.psa:` (alp-sdk#3217).
#
# The planner writes these lines into a core's alp.conf:
#
#   CONFIG_BUILD_WITH_TFM=y                  security.psa.tfm on a `/ns` target
#   CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT=<n>    security.psa.persistent_slots
#
# and passes -DALP_PSA_KEY_SLOTS=<n> on every Zephyr slice when
# `persistent_slots` is set.  Kconfig drops a conf line with only a warning
# when its dependencies are not met: BUILD_WITH_TFM needs
# TRUSTED_EXECUTION_NONSECURE, a non-empty TFM_BOARD and ARM_TRUSTZONE_M (a
# `/ns` target without a TF-M port passes the planner's check and still
# builds no TF-M); MBEDTLS_PSA_KEY_SLOT_COUNT lives inside
# `if MBEDTLS_PSA_CRYPTO_C`.  This file fails the configure instead, so a
# board.yaml setting is never silently ignored.
#
# Three checks:
#   1. The last CONFIG_BUILD_WITH_TFM assignment across the conf files (in
#      merge order) is `y`, but the resolved configuration has no
#      BUILD_WITH_TFM.
#   2. The last CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT assignment differs
#      (numerically; decimal or hex) from the resolved value.
#   3. ALP_PSA_KEY_SLOTS is set and the resolved configuration builds PSA
#      Crypto (CONFIG_MBEDTLS_PSA_CRYPTO_C=y) with a different slot count.
#      This catches a core the planner could not predict would build PSA
#      Crypto (a Kconfig `select`, a snippet, a SoC conf, an EXTRA_CONF_FILE
#      the app's CMakeLists adds) and so wrote no slot line for.
# Checks 1 and 2 blame board.yaml only when the line came from alp.conf;
# any other conf file is named as the source.
#
# Inputs: CONF_FILE / EXTRA_CONF_FILE (relative entries resolve against
# APPLICATION_CONFIG_DIR, else APPLICATION_SOURCE_DIR, as Zephyr does),
# ALP_PSA_KEY_SLOTS, and the resolved CONFIG_BUILD_WITH_TFM /
# CONFIG_MBEDTLS_PSA_CRYPTO_C / CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT.
# ALP_PSA_KEY_SLOTS is read with zephyr_get(... SYSBUILD LOCAL), like
# ALP_REQUESTED_COMPILER in alp_compiler_guard.cmake: under sysbuild a bare
# -D lands in the sysbuild cache and only the main image sees it.  Under
# `cmake -P` (tests/scripts/test_zephyr_psa_guard.py) there is no zephyr_get;
# the same inputs come in as -D variables.

if(COMMAND zephyr_get)
  zephyr_get(ALP_PSA_KEY_SLOTS SYSBUILD LOCAL)
endif()

# Last assignment of CONFIG_<symbol> across the conf files, in merge order.
# `# CONFIG_<symbol> is not set` counts as `n`.  Sets <out_value> and
# <out_file> in the caller ("" when no file assigns the symbol).
function(alp_psa_last_assignment symbol out_value out_file)
  if(DEFINED APPLICATION_CONFIG_DIR AND NOT "${APPLICATION_CONFIG_DIR}" STREQUAL "")
    set(base "${APPLICATION_CONFIG_DIR}")
  else()
    set(base "${APPLICATION_SOURCE_DIR}")
  endif()
  set(value "")
  set(source "")
  foreach(conf IN LISTS CONF_FILE EXTRA_CONF_FILE)
    if(NOT IS_ABSOLUTE "${conf}")
      set(conf "${base}/${conf}")
    endif()
    if(NOT EXISTS "${conf}")
      continue()
    endif()
    file(STRINGS "${conf}" lines
         REGEX "^(CONFIG_${symbol}=|# CONFIG_${symbol} is not set)")
    foreach(line IN LISTS lines)
      if(line MATCHES "^# CONFIG_${symbol} is not set")
        set(value "n")
      else()
        string(REGEX REPLACE "^CONFIG_${symbol}=[ ]*\"?([^\" ]*)\"?.*$" "\\1"
               value "${line}")
      endif()
      set(source "${conf}")
    endforeach()
  endforeach()
  set(${out_value} "${value}" PARENT_SCOPE)
  set(${out_file} "${source}" PARENT_SCOPE)
endfunction()

# Decimal or hex integer -> decimal; anything else comes back unchanged.
function(alp_psa_normalise_int in out)
  if("${in}" MATCHES "^(0[xX][0-9a-fA-F]+|[0-9]+)$")
    math(EXPR value "${in}" OUTPUT_FORMAT DECIMAL)
  else()
    set(value "${in}")
  endif()
  set(${out} "${value}" PARENT_SCOPE)
endfunction()

# "<file> sets <line>" plus "(board.yaml `<field>`)" when <file> is alp.conf.
function(alp_psa_source file line field out)
  get_filename_component(name "${file}" NAME)
  if(name STREQUAL "alp.conf")
    set(${out} "${file} sets ${line} (board.yaml `${field}`)" PARENT_SCOPE)
  else()
    set(${out} "${file} sets ${line}" PARENT_SCOPE)
  endif()
endfunction()

# ---- 1. TF-M -------------------------------------------------------------
alp_psa_last_assignment(BUILD_WITH_TFM _alp_tfm_value _alp_tfm_file)
if(_alp_tfm_value STREQUAL "y" AND NOT CONFIG_BUILD_WITH_TFM)
  alp_psa_source("${_alp_tfm_file}" "CONFIG_BUILD_WITH_TFM=y"
                 "security.psa.tfm: true" _alp_src)
  message(FATAL_ERROR
    "${_alp_src}, but the resolved configuration has no "
    "BUILD_WITH_TFM, so no TF-M image would be built.  Zephyr builds TF-M "
    "only on a non-secure (`/ns`) board target with a TF-M port "
    "(TFM_BOARD) and ARM_TRUSTZONE_M; see the Kconfig warning above and "
    "docs/adr/0013-tfm-boundary-m55-hp-trustzone.md (alp-sdk#3217).")
endif()

# ---- 2. Key-slot count asked for by a conf file ----------------------------
alp_psa_normalise_int("${CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT}" _alp_slots_resolved)
alp_psa_last_assignment(MBEDTLS_PSA_KEY_SLOT_COUNT _alp_slots_value _alp_slots_file)
alp_psa_normalise_int("${_alp_slots_value}" _alp_slots_requested)
if(NOT "${_alp_slots_requested}" STREQUAL ""
   AND NOT "${_alp_slots_resolved}" STREQUAL "${_alp_slots_requested}")
  alp_psa_source("${_alp_slots_file}"
                 "CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT=${_alp_slots_value}"
                 "security.psa.persistent_slots" _alp_src)
  message(FATAL_ERROR
    "${_alp_src}, but the resolved configuration has "
    "'${CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT}': the symbol only exists with "
    "MBEDTLS_PSA_CRYPTO_C (Mbed TLS's PSA Crypto core, off under TF-M).  "
    "Build PSA Crypto on this core or drop the setting (alp-sdk#3217).")
endif()

# ---- 3. Key-slot count asked for by board.yaml, on any PSA Crypto image ----
alp_psa_normalise_int("${ALP_PSA_KEY_SLOTS}" _alp_slots_board)
if(NOT "${_alp_slots_board}" STREQUAL "" AND CONFIG_MBEDTLS_PSA_CRYPTO_C
   AND NOT "${_alp_slots_resolved}" STREQUAL "${_alp_slots_board}")
  message(FATAL_ERROR
    "board.yaml `security.psa.persistent_slots: ${ALP_PSA_KEY_SLOTS}` "
    "applies to every image that builds Mbed TLS's PSA Crypto, but this "
    "image resolved CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT="
    "'${CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT}'.  PSA Crypto was enabled here "
    "without the planner knowing (a Kconfig select, snippet or extra conf "
    "file); set CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT=${ALP_PSA_KEY_SLOTS} in "
    "this app's prj.conf, or CONFIG_PSA_CRYPTO=y so the planner adds it "
    "(alp-sdk#3217).")
endif()

unset(_alp_tfm_value)
unset(_alp_tfm_file)
unset(_alp_src)
unset(_alp_slots_resolved)
unset(_alp_slots_value)
unset(_alp_slots_file)
unset(_alp_slots_requested)
unset(_alp_slots_board)
