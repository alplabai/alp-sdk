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
# Kconfig drops either one with only a warning when its dependencies are not
# met: BUILD_WITH_TFM needs TRUSTED_EXECUTION_NONSECURE, a non-empty TFM_BOARD
# and ARM_TRUSTZONE_M (a `/ns` target without a TF-M port passes the planner's
# check and still builds no TF-M); MBEDTLS_PSA_KEY_SLOT_COUNT lives inside
# `if MBEDTLS_PSA_CRYPTO_C`.  This file fails the configure instead, so a
# board.yaml setting is never silently ignored.
#
# Any conf file the image read counts as a request, not only alp.conf: an app
# prj.conf that asks for TF-M and does not get it is the same failure.
#
# Inputs: CONF_FILE / EXTRA_CONF_FILE (relative entries resolve against
# APPLICATION_SOURCE_DIR) and the resolved CONFIG_BUILD_WITH_TFM /
# CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT.  Under `cmake -P`
# (tests/scripts/test_zephyr_psa_guard.py) the same inputs come in as -D
# variables.

set(_alp_psa_confs ${CONF_FILE} ${EXTRA_CONF_FILE})
set(_alp_tfm_requested FALSE)
set(_alp_slots_requested "")
set(_alp_slots_conf "")
foreach(_alp_conf IN LISTS _alp_psa_confs)
  if(NOT IS_ABSOLUTE "${_alp_conf}")
    set(_alp_conf "${APPLICATION_SOURCE_DIR}/${_alp_conf}")
  endif()
  if(NOT EXISTS "${_alp_conf}")
    continue()
  endif()
  file(STRINGS "${_alp_conf}" _alp_tfm_req REGEX "^CONFIG_BUILD_WITH_TFM=y")
  if(_alp_tfm_req)
    set(_alp_tfm_requested TRUE)
    set(_alp_tfm_conf "${_alp_conf}")
  endif()
  file(STRINGS "${_alp_conf}" _alp_slot_req
       REGEX "^CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT=")
  foreach(_alp_line IN LISTS _alp_slot_req)
    string(REGEX REPLACE "^CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT=[ ]*([0-9]+).*$"
           "\\1" _alp_slots_requested "${_alp_line}")
    set(_alp_slots_conf "${_alp_conf}")
  endforeach()
endforeach()

if(_alp_tfm_requested AND NOT CONFIG_BUILD_WITH_TFM)
  message(FATAL_ERROR
    "${_alp_tfm_conf} sets CONFIG_BUILD_WITH_TFM=y (board.yaml "
    "`security.psa.tfm: true`), but the resolved configuration has no "
    "BUILD_WITH_TFM, so no TF-M image would be built.  Zephyr builds TF-M "
    "only on a non-secure (`/ns`) board target with a TF-M port "
    "(TFM_BOARD) and ARM_TRUSTZONE_M; see the Kconfig warning above and "
    "docs/adr/0013-tfm-boundary-m55-hp-trustzone.md (alp-sdk#3217).")
endif()

if(NOT "${_alp_slots_requested}" STREQUAL ""
   AND NOT "${CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT}" STREQUAL "${_alp_slots_requested}")
  message(FATAL_ERROR
    "${_alp_slots_conf} sets CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT="
    "${_alp_slots_requested} (board.yaml `security.psa.persistent_slots`), "
    "but the resolved configuration has "
    "'${CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT}': the symbol only exists with "
    "MBEDTLS_PSA_CRYPTO_C (Mbed TLS's PSA Crypto core, off under TF-M).  "
    "Build PSA Crypto on this core or drop `persistent_slots` (alp-sdk#3217).")
endif()

unset(_alp_psa_confs)
unset(_alp_tfm_requested)
unset(_alp_tfm_conf)
unset(_alp_tfm_req)
unset(_alp_slot_req)
unset(_alp_slots_requested)
unset(_alp_slots_conf)
