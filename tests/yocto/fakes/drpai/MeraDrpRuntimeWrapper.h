/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Test-only stand-in for the EdgeCortix/Renesas DRP-AI TVM application
 * runtime wrapper (rzv_drp-ai_tvm/apps/MeraDrpRuntimeWrapper.h).
 *
 * NOT vendor source.  The real header ships only inside the RZ/V Yocto
 * SDK sysroot (the prebuilt MERA2 runtime libs + DRP-AI Translator are
 * Renesas/EdgeCortix account-gated -- see src/yocto/inference_drpai.cpp's
 * "Vendor-artifact handling" note) and cannot be vendored into this
 * public repo or built in CI (issue #1747: no PR gate builds this
 * backend, same reason the ORT/DEEPX fakes in this directory exist).
 * This declares only the shape inference_drpai.cpp documents itself as
 * using (its own "Real vendor API" header comment), reconstructed from
 * that documentation alone -- clean-room, same treatment
 * tests/yocto/fakes/dxrt/ already gives dx_rt.
 *
 * inference_drpai.cpp's open() resolves the DRP-AI arena through
 * `::open("/dev/drpai0")` + `::ioctl()` BEFORE it touches this class.
 * The fake linux/drpai.h next to this file intercepts both: by default
 * the device is absent (ENOENT, as on a CI host); drpai_test::g_device_present
 * (drpai_test_seam.h) lets a test reach LoadModel()/Run().  The seam also
 * records LoadModel start addresses, detects overlapping Run() calls and can
 * make any call here throw, as the real runtime does on an error.
 * See inference_drpai_regression.cpp for what is covered.
 */
#pragma once

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include <unistd.h>

#include "drpai_test_seam.h"

enum class InOutDataType { FLOAT32, FLOAT16, INT32, INT64, OTHER };

class MeraDrpRuntimeWrapper
{
  public:
	MeraDrpRuntimeWrapper()
	{
		drpai_test::maybe_throw(drpai_test::Site::Constructor);
		++drpai_test::g_runtimes;
	}

	bool LoadModel(const std::string &model_dir, uint64_t start_address)
	{
		if (drpai_test::g_in_flight.load() > 0) {
			++drpai_test::g_overlap_events;
		}
		drpai_test::g_model_dir = model_dir;
		(void)::lstat(model_dir.c_str(), &drpai_test::g_model_dir_stat);
		(void)::lstat((model_dir + "/..").c_str(), &drpai_test::g_parent_dir_stat);
		drpai_test::maybe_throw(drpai_test::Site::LoadModel);
		if (drpai_test::g_check_bundle && !bundle_is_complete(model_dir)) {
			throw std::runtime_error("fake runtime: broken model bundle");
		}
		drpai_test::g_load_starts.push_back(start_address);
		last_address_ = drpai_test::g_cpu_only ? 0 : start_address + drpai_test::g_model_bytes;
		return !drpai_test::g_load_fails;
	}

	/* noexcept(false) so that a test can throw from here.  Whether the real
	 * destructor may throw is not known; with the C++ default it may not. */
	~MeraDrpRuntimeWrapper() noexcept(false)
	{
		--drpai_test::g_runtimes;
		if (drpai_test::g_in_flight.load() > 0) {
			++drpai_test::g_overlap_events;
		}
		drpai_test::maybe_throw(drpai_test::Site::Destructor);
	}

	/* End of the model placed by LoadModel(), like the real wrapper. */
	uint64_t GetLastAddress()
	{
		drpai_test::maybe_throw(drpai_test::Site::LastAddress);
		return last_address_;
	}

	void SetInput(int idx, const float *data)
	{
		(void)idx;
		(void)data;
		drpai_test::maybe_throw(drpai_test::Site::SetInput);
	}

	void SetInput(int idx, const uint16_t *data)
	{
		(void)idx;
		(void)data;
		drpai_test::maybe_throw(drpai_test::Site::SetInput);
	}

	std::vector<std::tuple<std::string, size_t, InOutDataType>> GetInputInfo()
	{
		drpai_test::maybe_throw(drpai_test::Site::InputInfo);
		return tensors("in");
	}

	std::vector<std::tuple<std::string, size_t, InOutDataType>> GetOutputInfo()
	{
		drpai_test::maybe_throw(drpai_test::Site::OutputInfo);
		return tensors("out");
	}

	std::tuple<InOutDataType, void *, int64_t> GetOutput(int idx)
	{
		(void)idx;
		drpai_test::maybe_throw(drpai_test::Site::GetOutput);
		return std::make_tuple(InOutDataType::FLOAT32,
		                       static_cast<void *>(output_),
		                       static_cast<int64_t>(sizeof(output_) / sizeof(output_[0])));
	}

	/* Records how many Run()s are in flight at once; the SDK must never
	 * let that exceed 1 (DRP-AI is one job at a time). */
	void Run()
	{
		drpai_test::maybe_throw(drpai_test::Site::Run);
		const int now  = ++drpai_test::g_in_flight;
		int       prev = drpai_test::g_max_in_flight.load();
		while (now > prev && !drpai_test::g_max_in_flight.compare_exchange_weak(prev, now)) {
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
		while (drpai_test::g_run_block.load()) {
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		++drpai_test::g_runs;
		--drpai_test::g_in_flight;
	}

  private:
	static bool bundle_is_complete(const std::string &dir)
	{
		/* stdio: the fake linux/drpai.h redefines open(), which <fstream> uses. */
		int last = EOF;
		if (FILE *json = std::fopen((dir + "/deploy.json").c_str(), "rb")) {
			for (int c; (c = std::fgetc(json)) != EOF;) {
				last = c;
			}
			std::fclose(json);
		}
		return last == '}' && ::access((dir + "/deploy.so").c_str(), R_OK) == 0;
	}

	std::vector<std::tuple<std::string, size_t, InOutDataType>> tensors(const char *name) const
	{
		if (!drpai_test::g_with_tensors) {
			return {};
		}
		return { std::make_tuple(std::string(name), sizeof(output_), InOutDataType::FLOAT32) };
	}

	uint64_t last_address_ = 0;
	float    output_[4]    = {};
};
