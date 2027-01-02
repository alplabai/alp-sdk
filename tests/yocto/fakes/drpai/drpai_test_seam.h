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
#include <new>
#include <stdexcept>
#include <string>
#include <thread>
#include <cstdint>
#include <vector>

#include <sys/stat.h>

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

/* When true, LoadModel() returns false.  Its signature allows that; the real
 * runtime was measured to throw instead (g_throw_at below). */
inline bool g_load_fails = false;

/* The call into the fake runtime that throws, and what: std::bad_alloc when
 * g_throw_bad_alloc is set, else a std::runtime_error carrying g_throw_text
 * (the real tvm::runtime::InternalError is a std::runtime_error too). */
enum class Site {
	None,
	Constructor,
	LoadModel,
	LastAddress,
	InputInfo,
	OutputInfo,
	SetInput,
	Run,
	GetOutput,
	Destructor
};
inline Site        g_throw_at        = Site::None;
inline bool        g_throw_bad_alloc = false;
inline const char *g_throw_text      = "fake runtime error";

inline void maybe_throw(Site site)
{
	if (g_throw_at != site) {
		return;
	}
	if (g_throw_bad_alloc) {
		throw std::bad_alloc();
	}
	throw std::runtime_error(g_throw_text);
}

/* When true, LoadModel() throws, like the real runtime, unless the model dir
 * holds a complete deploy.json and a deploy.so. */
inline bool g_check_bundle = false;

/* When true, the model has one FLOAT32 input and one FLOAT32 output. */
inline bool g_with_tensors = false;

/* Fake runtimes alive: 0 after every handle is gone, else the SDK leaked one. */
inline std::atomic<int> g_runtimes{ 0 };

/* The dir the last LoadModel() was given, as it looked at that moment, and
 * the same for its parent. */
inline std::string g_model_dir;
inline struct stat g_model_dir_stat  = {};
inline struct stat g_parent_dir_stat = {};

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
/* A runtime that keeps its fd until the process exits: the last close() then
 * does not reset the device.  By default the fd goes with the last runtime. */
inline bool g_fd_outlives_runtime = false;
inline bool runtime_fd_held()
{
	return g_runtime_fd_held && (g_runtimes.load() > 0 || g_fd_outlives_runtime);
}
/* This many status queries report a job in RUN before g_status_state counts. */
inline int g_run_queries  = 0;
inline int g_status_opens = 0; /* opens made by the status query */
/* How long each status query takes, like a wait on the driver semaphore. */
inline int g_status_delay_ms = 0;

} /* namespace drpai_test */
