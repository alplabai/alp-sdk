/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Test-only stand-in for DEEPX dx_rt's dxrt/dxrt_c_api.h (dx_rt 3.5).
 * NOT vendor source -- see datatype.h in this directory for why.  Declares
 * only the status codes and the device-telemetry calls
 * alp_inference_deepx_get_status() makes.
 *
 * dxrt_test::g_device_rc is a seam this stand-in adds: every call below
 * returns it, so a test can make libdxrt report a device error.
 */
#pragma once

#include <cstdint>

typedef enum {
	DXRT_OK         = 0,
	DXRT_ERR_DEVICE = -3,
} dxrt_status_t;

namespace dxrt_test
{

inline dxrt_status_t g_device_rc      = DXRT_OK;
inline int           g_temperature_c  = 51;
inline uint32_t      g_npu_clock_mhz  = 1000;
inline uint32_t      g_npu_voltage_mv = 750;
inline int64_t       g_memory_bytes   = 4211081216;

} /* namespace dxrt_test */

inline dxrt_status_t dxrt_device_get_temperature(int, int, int *temp_c)
{
	*temp_c = dxrt_test::g_temperature_c;
	return dxrt_test::g_device_rc;
}

inline dxrt_status_t dxrt_device_get_npu_clock(int, int, uint32_t *clock_mhz)
{
	*clock_mhz = dxrt_test::g_npu_clock_mhz;
	return dxrt_test::g_device_rc;
}

inline dxrt_status_t dxrt_device_get_voltage(int, int, uint32_t *voltage_mv)
{
	*voltage_mv = dxrt_test::g_npu_voltage_mv;
	return dxrt_test::g_device_rc;
}

inline dxrt_status_t dxrt_device_get_memory_size_bytes(int, int64_t *bytes)
{
	*bytes = dxrt_test::g_memory_bytes;
	return dxrt_test::g_device_rc;
}
