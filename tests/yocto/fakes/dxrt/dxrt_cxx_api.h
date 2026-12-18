/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Test-only stand-in for DEEPX dx_rt's dxrt/dxrt_cxx_api.h, the single
 * header dx_rt 3.5 declares its C++ API in.  NOT vendor source -- see
 * datatype.h in this directory for why.  The stand-ins stay split per
 * class for readability; this header gathers them the way the real one
 * does.
 */
#pragma once

#include "dxrt/dxrt_c_api.h"
#include "dxrt/datatype.h"
#include "dxrt/tensor.h"
#include "dxrt/inference_option.h"
#include "dxrt/inference_engine.h"
