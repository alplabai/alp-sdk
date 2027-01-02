# SPDX-License-Identifier: Apache-2.0
# Fail if the shared library LIB exports an arm_* symbol.  -DNM=<nm> -DLIB=<so>
execute_process(COMMAND "${NM}" -D --defined-only "${LIB}"
    OUTPUT_VARIABLE _symbols RESULT_VARIABLE _rc)
if(NOT _rc EQUAL 0 OR NOT _symbols MATCHES " T alp_dsp_chain_open")
    message(FATAL_ERROR "cannot read the exports of ${LIB}")
endif()
string(REGEX MATCHALL " arm_[A-Za-z0-9_]+" _arm "${_symbols}")
if(_arm)
    message(FATAL_ERROR "${LIB} exports CMSIS-DSP symbols: ${_arm}")
endif()
