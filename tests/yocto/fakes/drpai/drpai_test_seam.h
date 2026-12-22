/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Test-only control surface shared by the fake linux/drpai.h and the fake
 * MeraDrpRuntimeWrapper.h, and read by inference_drpai_regression.cpp.
 * Not a stand-in for any vendor header.
 */
#pragma once

#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <cstdint>
#include <vector>

namespace drpai_test
{

/* When false (the default) the fake `::open("/dev/drpai0")` fails with
 * ENOENT, exactly like a CI host: the original device-absent tests keep
 * covering that path.  A test that wants to reach LoadModel()/Run() flips
 * it to true. */
inline bool g_device_present = false;

/* What the fake DRPAI_GET_DRPAI_AREA reports. */
inline uint64_t g_area_base = 0xd0000000ull;
inline uint64_t g_area_size = 0x20000000ull;

/* Bytes the fake runtime "uses" per LoadModel (GetLastAddress = start + this). */
inline uint64_t g_model_bytes = 0x4000000ull;

/* Start addresses LoadModel() was called with, in call order. */
inline std::vector<uint64_t> g_load_starts;

/* Overlapping-Run detector: Run() bumps g_in_flight, sleeps briefly, and
 * records the high-water mark. */
inline std::atomic<int> g_in_flight{ 0 };
inline std::atomic<int> g_max_in_flight{ 0 };
inline std::atomic<int> g_runs{ 0 };

/* While true, Run() blocks after counting itself in flight (lets a test hold
 * a job open on the "NPU"). */
inline std::atomic<bool> g_run_block{ false };

/* LoadModel() or a runtime teardown that happened while a Run() was in
 * flight -- the SDK must never allow either. */
inline std::atomic<int> g_overlap_events{ 0 };

/* When true, LoadModel() returns false (what the real wrapper does both for a
 * broken model and for a device node it cannot open). */
inline bool g_load_fails = false;

/* When true, LoadModel() reports an end address of 0 (a CPU-only model). */
inline bool g_cpu_only = false;

/* What the fake DRPAI_GET_STATUS reports after a Run().  Defaults are an
 * idle driver with no error.  g_status_open_errno != 0 fails every open. */
inline uint32_t g_status_state       = 1; /* DRPAI_STATUS_IDLE */
inline int32_t  g_status_err         = 0; /* DRPAI_ERRINFO_SUCCESS */
inline int      g_status_ioctl_errno = 0; /* nonzero: ioctl fails with it */
inline int      g_status_open_errno  = 0; /* nonzero: open fails with it */
/* Whether the runtime holds /dev/drpai0 open; if false, no status query. */
inline bool g_runtime_fd_held = true;
inline int  g_status_opens    = 0; /* opens made by the status query */

} /* namespace drpai_test */
