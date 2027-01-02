/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Regression coverage for src/yocto/inference_deepx.cpp's tensor-rank
 * guards (issue #1729):
 *
 *   1. open()-time: all_tensor_ranks_fit() refuses (ALP_ERR_NOSUPPORT) a
 *      model whose DECLARED (GetInputs()/GetOutputs()) tensor rank exceeds
 *      alp_inference_tensor_t's 4-slot shape[].  Pre-fix, open() returned
 *      ALP_OK and get_input()/get_output() silently truncated the shape.
 *   2. LIVE-path: alp_inference_deepx_get_output() re-checks the rank of
 *      the tensor a real Run() hands back (st->last_outputs).  The
 *      open()-time check above does NOT cover this: it only sees the
 *      DECLARED metadata (GetOutputs()), not what invoke() actually
 *      returns.  A model whose live output rank differs from its declared
 *      rank (e.g. a dynamic/data-dependent shape) used to reach
 *      fill_tensor_descriptor() on this path with no guard at all.
 *
 * dx_rt is proprietary (DEEPX EULA) and not available in this repo or in
 * CI (issue #1747) -- these tests compile src/yocto/inference_deepx.cpp
 * directly against tests/yocto/fakes/dxrt/, a clean-room stand-in (see its
 * datatype.h) that gives the test full control over what the "device"
 * reports, so inference_deepx.cpp's OWN C++ logic is exercised
 * deterministically without any real DX-M1 hardware.
 *
 * Build with:
 *   cmake -B build -DALP_OS=yocto -DALP_BUILD_TESTS=ON
 *   cmake --build build --target alp_test_inference_deepx_regression
 *   ctest --test-dir build -R alp_test_inference_deepx_regression
 */

#include <cstdint>
#include <utility>
#include <vector>

#include "dxrt/dxrt_cxx_api.h" /* pulls in dxrt_test:: + dxrt::Tensor/Tensors */

extern "C" {
#include "alp/inference.h"
#include "alp/ext/deepx/inference.h"
}

#include "inference_handle_internal.h"
#include "test_assert.h"

/* Forward declarations -- mirrors src/yocto/inference_yocto.c's own
 * #if defined(ALP_SDK_USE_DEEPX_DXM1) block; this test links
 * inference_deepx.cpp directly rather than through the dispatcher, so it
 * declares the same hook prototypes itself. */
extern "C" {
alp_status_t alp_inference_deepx_open(struct alp_inference *h, const alp_inference_config_t *cfg);
alp_status_t alp_inference_deepx_bind_cores(struct alp_inference *h, uint32_t mask);
alp_status_t
alp_inference_deepx_get_input(struct alp_inference *h, size_t index, alp_inference_tensor_t *out);
alp_status_t
alp_inference_deepx_get_output(struct alp_inference *h, size_t index, alp_inference_tensor_t *out);
alp_status_t alp_inference_deepx_invoke(struct alp_inference *h);
void         alp_inference_deepx_close(struct alp_inference *h);
alp_status_t alp_inference_deepx_get_status(struct alp_inference      *h,
                                            alp_deepx_device_status_t *out);
}

namespace
{

static uint8_t s_scratch[4] = { 0, 0, 0, 0 };

dxrt::Tensor make_tensor(std::vector<int64_t> shape)
{
	dxrt::Tensor t;
	t.shape_      = std::move(shape);
	t.type_       = dxrt::FLOAT;
	t.size_bytes_ = sizeof(s_scratch);
	t.data_       = s_scratch;
	return t;
}

void reset_fakes()
{
	dxrt_test::g_declared_inputs.clear();
	dxrt_test::g_declared_outputs.clear();
	dxrt_test::g_run_outputs.clear();
	dxrt_test::g_run_should_throw     = false;
	dxrt_test::g_outputs_should_throw = false;
	dxrt_test::g_ctor_bounds.clear();
	dxrt_test::g_device_rc = DXRT_OK;
}

const uint8_t          k_dummy_model[4] = { 'D', 'X', 'N', 'N' };
alp_inference_config_t base_cfg()
{
	alp_inference_config_t cfg = {};
	cfg.model_data             = k_dummy_model;
	cfg.model_size             = sizeof(k_dummy_model);
	cfg.format                 = ALP_INFERENCE_MODEL_DXNN;
	cfg.backend                = ALP_INFERENCE_BACKEND_DEEPX_DXM1;
	return cfg;
}

/* Open with alp_inference_config_t::accel_unit_mask = @p mask. */
alp_status_t open_mask(struct alp_inference *h, const alp_inference_config_t &base, uint32_t mask)
{
	alp_inference_config_t cfg = base;
	cfg.accel_unit_mask        = mask;
	return alp_inference_deepx_open(h, &cfg);
}

/* Test 1: open()-time refusal of a rank-5 DECLARED input (issue #1729). */
void test_open_refuses_declared_rank_over_4()
{
	reset_fakes();
	dxrt_test::g_declared_inputs.push_back(make_tensor({ 1, 2, 3, 4, 5 })); /* rank 5 */
	dxrt_test::g_declared_outputs.push_back(make_tensor({ 1, 1 }));         /* rank 2, fine */

	struct alp_inference   h   = {};
	alp_inference_config_t cfg = base_cfg();
	alp_status_t           rc  = alp_inference_deepx_open(&h, &cfg);

	ALP_ASSERT_EQ_INT(rc, ALP_ERR_NOSUPPORT);
	ALP_ASSERT_NULL(h.be_state);
}

/* Test 1b: a model whose declared ranks all fit opens fine (no false
 * positive from the guard). */
void test_open_accepts_declared_rank_at_4()
{
	reset_fakes();
	dxrt_test::g_declared_inputs.push_back(make_tensor({ 1, 2, 3, 4 })); /* rank 4, fine */
	dxrt_test::g_declared_outputs.push_back(make_tensor({ 1, 1 }));      /* rank 2, fine */

	struct alp_inference   h   = {};
	alp_inference_config_t cfg = base_cfg();
	alp_status_t           rc  = alp_inference_deepx_open(&h, &cfg);

	ALP_ASSERT_EQ_INT(rc, ALP_OK);
	ALP_ASSERT_TRUE(h.be_state != nullptr);
	alp_inference_deepx_close(&h);
}

/* Test 2: the LIVE post-Run() rank guard in get_output() (this change,
 * issue #1729/#3).  Declared output rank is 2 (passes open()'s check);
 * Run() hands back a rank-5 tensor for that same output -- get_output()
 * must refuse it, not truncate. */
void test_get_output_refuses_live_rank_over_4()
{
	reset_fakes();
	dxrt_test::g_declared_inputs.push_back(make_tensor({ 1, 4 }));
	dxrt_test::g_declared_outputs.push_back(make_tensor({ 1, 1 })); /* declared: rank 2 */

	struct alp_inference   h   = {};
	alp_inference_config_t cfg = base_cfg();
	ALP_ASSERT_EQ_INT(alp_inference_deepx_open(&h, &cfg), ALP_OK);

	static dxrt::Tensor live_out = make_tensor({ 1, 2, 3, 4, 5 }); /* live: rank 5 */
	dxrt_test::g_run_outputs.push_back(&live_out);

	ALP_ASSERT_EQ_INT(alp_inference_deepx_invoke(&h), ALP_OK);

	alp_inference_tensor_t out = {};
	alp_status_t           rc  = alp_inference_deepx_get_output(&h, 0, &out);
	ALP_ASSERT_EQ_INT(rc, ALP_ERR_NOSUPPORT);

	alp_inference_deepx_close(&h);
}

/* Test 2b: a live output whose rank matches the declared one (<=4) still
 * round-trips normally (no false positive from the live-path guard). */
void test_get_output_accepts_live_rank_at_4()
{
	reset_fakes();
	dxrt_test::g_declared_inputs.push_back(make_tensor({ 1, 4 }));
	dxrt_test::g_declared_outputs.push_back(make_tensor({ 1, 1 }));

	struct alp_inference   h   = {};
	alp_inference_config_t cfg = base_cfg();
	ALP_ASSERT_EQ_INT(alp_inference_deepx_open(&h, &cfg), ALP_OK);

	static dxrt::Tensor live_out = make_tensor({ 1, 2, 3, 4 }); /* live: rank 4 */
	dxrt_test::g_run_outputs.push_back(&live_out);

	ALP_ASSERT_EQ_INT(alp_inference_deepx_invoke(&h), ALP_OK);

	alp_inference_tensor_t out = {};
	ALP_ASSERT_EQ_INT(alp_inference_deepx_get_output(&h, 0, &out), ALP_OK);
	ALP_ASSERT_EQ_INT(out.rank, 4);

	alp_inference_deepx_close(&h);
}

/* Test 3: open()-time refusal of a multi-input model (issue #1645).
 * invoke() hands dx_rt's Run() a single pointer -- st->input_bufs[0].data()
 * -- that dx_rt reads sum(size_in_bytes()) bytes from, treating it as one
 * contiguous concatenated blob.  This backend stages each input in its own
 * SEPARATE std::vector allocation, so for any model declaring more than one
 * input the real bytes read would run past input_bufs[0]'s allocation and
 * DMA whatever unrelated heap memory follows it over PCIe.  open() must
 * refuse before invoke() can ever reach that path. */
void test_open_refuses_multi_input_model()
{
	reset_fakes();
	dxrt_test::g_declared_inputs.push_back(make_tensor({ 1, 4 }));
	dxrt_test::g_declared_inputs.push_back(make_tensor({ 1, 4 })); /* 2nd input */
	dxrt_test::g_declared_outputs.push_back(make_tensor({ 1, 1 }));

	struct alp_inference   h   = {};
	alp_inference_config_t cfg = base_cfg();
	alp_status_t           rc  = alp_inference_deepx_open(&h, &cfg);

	ALP_ASSERT_EQ_INT(rc, ALP_ERR_NOSUPPORT);
	ALP_ASSERT_NULL(h.be_state);
}

/* Test 3b: a single-input model -- the common case -- still opens fine (no
 * false positive from the guard). */
void test_open_accepts_single_input_model()
{
	reset_fakes();
	dxrt_test::g_declared_inputs.push_back(make_tensor({ 1, 4 }));
	dxrt_test::g_declared_outputs.push_back(make_tensor({ 1, 1 }));

	struct alp_inference   h   = {};
	alp_inference_config_t cfg = base_cfg();
	alp_status_t           rc  = alp_inference_deepx_open(&h, &cfg);

	ALP_ASSERT_EQ_INT(rc, ALP_OK);
	ALP_ASSERT_TRUE(h.be_state != nullptr);
	alp_inference_deepx_close(&h);
}

/* Test 4: the engine is built directly on the requested cores -- no
 * transient all-cores (boundOption 0) engine (#2398 hypothesis). */
void test_open_builds_engine_on_requested_cores_only()
{
	reset_fakes();
	dxrt_test::g_declared_inputs.push_back(make_tensor({ 1, 4 }));
	dxrt_test::g_declared_outputs.push_back(make_tensor({ 1, 1 }));

	struct alp_inference   h   = {};
	alp_inference_config_t cfg = base_cfg();
	ALP_ASSERT_EQ_INT(open_mask(&h, cfg, 0x4u), ALP_OK); /* core 2 -> NPU_2 */
	ALP_ASSERT_EQ_INT((int)dxrt_test::g_ctor_bounds.size(), 1);
	ALP_ASSERT_EQ_INT((int)dxrt_test::g_ctor_bounds[0], 3);
	alp_inference_deepx_close(&h);
}

/* Test 5: at most 3 distinct core sets per process; a 4th is ALP_ERR_BUSY,
 * the same set is shared, and closing frees a slot. */
void test_fourth_distinct_core_set_is_busy()
{
	reset_fakes();
	dxrt_test::g_declared_inputs.push_back(make_tensor({ 1, 4 }));
	dxrt_test::g_declared_outputs.push_back(make_tensor({ 1, 1 }));

	struct alp_inference   h[5] = {};
	alp_inference_config_t cfg  = base_cfg();
	ALP_ASSERT_EQ_INT(open_mask(&h[0], cfg, 0x1u), ALP_OK);
	ALP_ASSERT_EQ_INT(open_mask(&h[1], cfg, 0x2u), ALP_OK);
	ALP_ASSERT_EQ_INT(open_mask(&h[2], cfg, 0x4u), ALP_OK);
	/* 4th distinct set: refused, no engine built for it. */
	const size_t built = dxrt_test::g_ctor_bounds.size();
	ALP_ASSERT_EQ_INT(open_mask(&h[3], cfg, 0x3u), ALP_ERR_BUSY);
	ALP_ASSERT_EQ_INT((int)dxrt_test::g_ctor_bounds.size(), (int)built);
	/* A set already live is shared, not counted again. */
	ALP_ASSERT_EQ_INT(open_mask(&h[3], cfg, 0x2u), ALP_OK);
	/* bind_cores to a new set would be a 4th too. */
	ALP_ASSERT_EQ_INT(alp_inference_deepx_bind_cores(&h[0], 0x3u), ALP_ERR_BUSY);

	/* Free set 1 (h[0] is its only user): a new set fits again. */
	alp_inference_deepx_close(&h[0]);
	ALP_ASSERT_EQ_INT(open_mask(&h[4], cfg, 0x3u), ALP_OK);

	alp_inference_deepx_close(&h[1]);
	alp_inference_deepx_close(&h[2]);
	alp_inference_deepx_close(&h[3]);
	alp_inference_deepx_close(&h[4]);
}

/* Test 6: a failed open (bad model rank) gives its core-set slot back. */
void test_failed_open_releases_core_slot()
{
	reset_fakes();
	dxrt_test::g_declared_inputs.push_back(make_tensor({ 1, 2, 3, 4, 5 })); /* rank 5 */
	dxrt_test::g_declared_outputs.push_back(make_tensor({ 1, 1 }));

	struct alp_inference   h   = {};
	alp_inference_config_t cfg = base_cfg();
	for (int i = 0; i < 6; ++i) { /* would exhaust 3 slots if each leaked */
		ALP_ASSERT_EQ_INT(open_mask(&h, cfg, 1u << (i % 3)), ALP_ERR_NOSUPPORT);
	}
	for (int b = 0; b < 8; ++b) {
		ALP_ASSERT_EQ_INT(dxrt_test::g_live_by_bound[b], 0);
	}
}

/* Test 7: a successful bind_cores() moves the handle's core-set slot instead
 * of leaking the old one: open(1), bind 1->4, close, then three NEW distinct
 * sets must all fit (and a fourth must still be refused) -- if either set had
 * leaked, one of these would be ALP_ERR_BUSY too early. */
void test_bind_cores_moves_the_slot()
{
	reset_fakes();
	dxrt_test::g_declared_inputs.push_back(make_tensor({ 1, 4 }));
	dxrt_test::g_declared_outputs.push_back(make_tensor({ 1, 1 }));

	struct alp_inference   m   = {};
	alp_inference_config_t cfg = base_cfg();
	ALP_ASSERT_EQ_INT(open_mask(&m, cfg, 0x1u), ALP_OK);
	ALP_ASSERT_EQ_INT(alp_inference_deepx_bind_cores(&m, 0x3u), ALP_OK);
	ALP_ASSERT_EQ_INT(dxrt_test::g_live_by_bound[1], 0); /* old engine gone */
	ALP_ASSERT_EQ_INT(dxrt_test::g_live_by_bound[4], 1);
	alp_inference_deepx_close(&m);

	struct alp_inference h[4] = {};
	ALP_ASSERT_EQ_INT(open_mask(&h[0], cfg, 0x1u), ALP_OK);
	ALP_ASSERT_EQ_INT(open_mask(&h[1], cfg, 0x3u), ALP_OK);
	ALP_ASSERT_EQ_INT(open_mask(&h[2], cfg, 0x6u), ALP_OK);
	ALP_ASSERT_EQ_INT(open_mask(&h[3], cfg, 0x5u), ALP_ERR_BUSY);
	alp_inference_deepx_close(&h[0]);
	alp_inference_deepx_close(&h[1]);
	alp_inference_deepx_close(&h[2]);
}

/* Test 7b: GetOutputs() of the new engine throws during bind_cores().  The
 * exception stays inside, the new engine and its slot are given back, and the
 * old engine keeps serving. */
void test_bind_cores_contains_get_outputs_throw()
{
	reset_fakes();
	dxrt_test::g_declared_inputs.push_back(make_tensor({ 1, 4 }));
	dxrt_test::g_declared_outputs.push_back(make_tensor({ 1, 1 }));

	struct alp_inference   m   = {};
	alp_inference_config_t cfg = base_cfg();
	ALP_ASSERT_EQ_INT(open_mask(&m, cfg, 0x1u), ALP_OK);
	dxrt_test::g_outputs_should_throw = true;
	ALP_ASSERT_EQ_INT(alp_inference_deepx_bind_cores(&m, 0x3u), ALP_ERR_IO);
	dxrt_test::g_outputs_should_throw = false;
	ALP_ASSERT_EQ_INT(dxrt_test::g_live_by_bound[1], 1); /* old engine still there */
	ALP_ASSERT_EQ_INT(dxrt_test::g_live_by_bound[4], 0);

	alp_inference_tensor_t out = {};
	ALP_ASSERT_EQ_INT(alp_inference_deepx_get_output(&m, 0, &out), ALP_OK);
	/* The slot was released too: two more distinct sets still fit. */
	struct alp_inference h[2] = {};
	ALP_ASSERT_EQ_INT(open_mask(&h[0], cfg, 0x6u), ALP_OK);
	ALP_ASSERT_EQ_INT(open_mask(&h[1], cfg, 0x5u), ALP_OK);
	alp_inference_deepx_close(&h[0]);
	alp_inference_deepx_close(&h[1]);
	alp_inference_deepx_close(&m);
}

/* Test 7c: a tensor accessor that throws fails get_input()/get_output() with
 * ALP_ERR_IO, for the declared and the live output, and the handle stays
 * usable. */
void test_tensor_accessor_throw_is_contained()
{
	reset_fakes();
	dxrt_test::g_declared_inputs.push_back(make_tensor({ 1, 4 }));
	dxrt_test::g_declared_outputs.push_back(make_tensor({ 1, 1 }));
	dxrt::Tensor           live = make_tensor({ 1, 1 });
	struct alp_inference   m    = {};
	alp_inference_config_t cfg  = base_cfg();
	alp_inference_tensor_t out  = {};
	ALP_ASSERT_EQ_INT(open_mask(&m, cfg, 0x1u), ALP_OK);

	dxrt_test::g_tensor_should_throw = true;
	ALP_ASSERT_EQ_INT(alp_inference_deepx_get_input(&m, 0, &out), ALP_ERR_IO);
	ALP_ASSERT_EQ_INT(alp_inference_deepx_get_output(&m, 0, &out), ALP_ERR_IO);
	dxrt_test::g_run_outputs.push_back(&live);
	ALP_ASSERT_EQ_INT(alp_inference_deepx_invoke(&m), ALP_OK);
	ALP_ASSERT_EQ_INT(alp_inference_deepx_get_output(&m, 0, &out), ALP_ERR_IO);
	dxrt_test::g_tensor_should_throw = false;

	ALP_ASSERT_EQ_INT(alp_inference_deepx_get_input(&m, 0, &out), ALP_OK);
	ALP_ASSERT_EQ_INT(alp_inference_deepx_get_output(&m, 0, &out), ALP_OK);
	alp_inference_deepx_close(&m);
}

/* Test 8: accel_unit_mask -> libdxrt BOUND_OPTION.  Mask 0 (default) and 0x7
 * are both "all cores" (one shared set); a bit past core 2 is NOSUPPORT and
 * builds no engine. */
void test_mask_maps_to_bound_option()
{
	struct {
		uint32_t mask;
		unsigned bound;
	} const k_map[] = {
		{ 0x0u, 0u }, { 0x1u, 1u }, { 0x2u, 2u }, { 0x4u, 3u },
		{ 0x3u, 4u }, { 0x6u, 5u }, { 0x5u, 6u }, { 0x7u, 0u },
	};
	for (const auto &e : k_map) {
		reset_fakes();
		dxrt_test::g_declared_inputs.push_back(make_tensor({ 1, 4 }));
		dxrt_test::g_declared_outputs.push_back(make_tensor({ 1, 1 }));
		struct alp_inference   h   = {};
		alp_inference_config_t cfg = base_cfg();
		ALP_ASSERT_EQ_INT(open_mask(&h, cfg, e.mask), ALP_OK);
		ALP_ASSERT_EQ_INT((int)dxrt_test::g_ctor_bounds.size(), 1);
		ALP_ASSERT_EQ_INT((int)dxrt_test::g_ctor_bounds[0], (int)e.bound);
		alp_inference_deepx_close(&h);
	}

	reset_fakes();
	struct alp_inference   h   = {};
	alp_inference_config_t cfg = base_cfg();
	ALP_ASSERT_EQ_INT(open_mask(&h, cfg, 0x8u), ALP_ERR_NOSUPPORT);
	ALP_ASSERT_EQ_INT(open_mask(&h, cfg, 0x80000000u), ALP_ERR_NOSUPPORT);
	ALP_ASSERT_EQ_INT((int)dxrt_test::g_ctor_bounds.size(), 0);
	ALP_ASSERT_NULL(h.be_state);
}

/* Test 9: mask 0 and mask 0x7 are the same core set for admission -- they
 * share one slot instead of counting as two of the three. */
void test_default_and_all_cores_share_a_set()
{
	reset_fakes();
	dxrt_test::g_declared_inputs.push_back(make_tensor({ 1, 4 }));
	dxrt_test::g_declared_outputs.push_back(make_tensor({ 1, 1 }));

	struct alp_inference   h[4] = {};
	alp_inference_config_t cfg  = base_cfg();
	ALP_ASSERT_EQ_INT(open_mask(&h[0], cfg, 0x0u), ALP_OK);
	ALP_ASSERT_EQ_INT(open_mask(&h[1], cfg, 0x7u), ALP_OK);
	ALP_ASSERT_EQ_INT(open_mask(&h[2], cfg, 0x1u), ALP_OK);
	ALP_ASSERT_EQ_INT(open_mask(&h[3], cfg, 0x2u), ALP_OK); /* 2nd+3rd distinct sets */
	alp_inference_deepx_close(&h[0]);
	alp_inference_deepx_close(&h[1]);
	alp_inference_deepx_close(&h[2]);
	alp_inference_deepx_close(&h[3]);

	/* bind_cores uses the same mask semantics. */
	struct alp_inference m = {};
	ALP_ASSERT_EQ_INT(open_mask(&m, cfg, 0x1u), ALP_OK);
	ALP_ASSERT_EQ_INT(alp_inference_deepx_bind_cores(&m, 0x8u), ALP_ERR_NOSUPPORT);
	ALP_ASSERT_EQ_INT(alp_inference_deepx_bind_cores(&m, 0x7u), ALP_OK);
	ALP_ASSERT_EQ_INT(dxrt_test::g_live_by_bound[0], 1);
	alp_inference_deepx_close(&m);
}

/* Test 10: device telemetry comes through, and a libdxrt device error is
 * ALP_ERR_IO with the caller's struct left untouched -- never ALP_OK with
 * zeroed readings (dx_rt 3.5's DeviceStatus getters would return 0). */
void test_get_status_maps_device_error_to_io()
{
	reset_fakes();
	dxrt_test::g_declared_inputs.push_back(make_tensor({ 1, 4 }));
	dxrt_test::g_declared_outputs.push_back(make_tensor({ 1, 1 }));
	struct alp_inference   h   = {};
	alp_inference_config_t cfg = base_cfg();
	ALP_ASSERT_EQ_INT(open_mask(&h, cfg, 0x0u), ALP_OK);

	alp_deepx_device_status_t st = {};
	ALP_ASSERT_EQ_INT(alp_inference_deepx_get_status(&h, &st), ALP_OK);
	ALP_ASSERT_EQ_INT(st.temperature_c[2], dxrt_test::g_temperature_c);
	ALP_ASSERT_EQ_INT((int)st.npu_clock_mhz[1], (int)dxrt_test::g_npu_clock_mhz);
	ALP_ASSERT_EQ_INT((int)st.npu_voltage_mv[0], (int)dxrt_test::g_npu_voltage_mv);
	ALP_ASSERT_TRUE(st.memory_bytes == (uint64_t)dxrt_test::g_memory_bytes);

	dxrt_test::g_device_rc         = DXRT_ERR_DEVICE;
	alp_deepx_device_status_t keep = {};
	keep.npu_voltage_mv[0]         = 12345u;
	ALP_ASSERT_EQ_INT(alp_inference_deepx_get_status(&h, &keep), ALP_ERR_IO);
	ALP_ASSERT_EQ_INT((int)keep.npu_voltage_mv[0], 12345);
	alp_inference_deepx_close(&h);
}

} /* namespace */

int main(void)
{
	test_open_refuses_declared_rank_over_4();
	test_open_accepts_declared_rank_at_4();
	test_get_output_refuses_live_rank_over_4();
	test_get_output_accepts_live_rank_at_4();
	test_open_refuses_multi_input_model();
	test_open_accepts_single_input_model();
	test_open_builds_engine_on_requested_cores_only();
	test_fourth_distinct_core_set_is_busy();
	test_failed_open_releases_core_slot();
	test_bind_cores_moves_the_slot();
	test_bind_cores_contains_get_outputs_throw();
	test_tensor_accessor_throw_is_contained();
	test_mask_maps_to_bound_option();
	test_default_and_all_cores_share_a_set();
	test_get_status_maps_device_error_to_io();

	ALP_TEST_SUMMARY();
}
