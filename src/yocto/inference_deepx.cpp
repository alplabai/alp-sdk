/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * [vendor-ext] DEEPX DX-M1 backend hook for <alp/inference.h>.
 *
 * Runs on silicon (#1262, 2026-09-28): an E1M-V2M103 with dx-rt 3.2.0
 * and DX-M1 FW 2.4.0 opens and invokes a yolo11n `.dxnn` through this
 * file under both DEEPX_DXM1 and AUTO, and close() against an in-flight
 * invoke() drains cleanly.  Outputs match ONNX Runtime CPU on the same
 * model (box correlation 0.9997, class-score correlation 0.9946).
 * Moved to dx-rt 3.5.1 and FW 2.8.1 in #3141.
 *
 * ----------------------------------------------------------------------
 * Real vendor API
 *   This file is written against DEEPX's *real* dx_rt runtime (dx_rt
 *   3.5: `#include "dxrt/dxrt_cxx_api.h"`, namespace `dxrt`), NOT the
 *   fictional C `dxnn_*` surface the v0.3 scaffold used.  In dx_rt 3.5
 *   the C++ classes are thin header-only wrappers over the C API in
 *   dxrt/dxrt_c_api.h.  Surface used here (all in dxrt_cxx_api.h):
 *     - InferenceEngine(const uint8_t* buf, size_t size,
 *                       InferenceOption& opt)
 *     - Tensors GetInputs()  / Tensors GetOutputs()
 *     - TensorPtrs Run(void* inputPtr, ...)
 *     - Tensor::data() / size_in_bytes() / type() / shape()
 *     - enum DataType { FLOAT, UINT8, INT8, ... }
 *     - dxrt_device_get_temperature / _npu_clock / _voltage /
 *       _memory_size_bytes (C API, for alp_deepx_inference_get_status)
 *   `Tensors` is `std::vector<Tensor>`; `Run()` blocks until the NPU
 *   returns and yields the output `TensorPtrs`, which in dx_rt 3.5 own
 *   copies of the output data.
 *
 * Vendor-artifact handling (classifying-public-vs-internal)
 *   dx_rt is DEEPX's own runtime, published by DEEPX on GitHub for the
 *   users of its NPU (every V2M SoM carries one).  It is not vendored
 *   here: DEEPX's meta-deepx-m1 layer builds it into the Yocto sysroot,
 *   and the V2M MACHINEs turn ALP_SDK_USE_DEEPX_DXM1=ON automatically
 *   whenever that layer is present (#482; default OFF elsewhere).
 *
 * Blob format
 *   cfg.model_data is a `.dxnn` compiled model (magic "DXNN", 8 KiB
 *   self-describing header) produced by the host dxcom compiler
 *   (scripts/alp_model/adapters/deepx.py).  We hand the raw bytes to the
 *   in-memory InferenceEngine ctor; dx_rt parses the header and primes
 *   the device command-stream decoder.
 *
 * Dispatcher contract
 *   Mirrors the 7-symbol hook shape the Yocto dispatcher in
 *   inference_yocto.c calls (open/num_inputs/num_outputs/get_input/
 *   get_output/invoke/close).  The handle layout (struct alp_inference)
 *   is the shared definition in inference_handle_internal.h (issue #1257).
 */

#include <cstddef>
#include <cstdint>
#include <atomic>
#include <cstring>
#include <mutex>
#include <new>
#include <shared_mutex>
#include <vector>

/* dx_rt 3.5 declares its whole C++ API in dxrt/dxrt_cxx_api.h (which also
 * pulls in the C API, dxrt/dxrt_c_api.h).  Include it rather than the
 * dxrt/dxrt_api.h umbrella, which also drags in dxrt/cli.h and its
 * third-party cxxopts dependency. */
#include "dxrt/dxrt_cxx_api.h"

extern "C" {
#include "alp/ext/deepx/inference.h"
#include "alp/inference.h"

#include "inference_handle_internal.h"
}

#include "inference_tensor_shape.h"

/* The dispatcher's `struct alp_inference` comes from the shared internal
 * header (issue #1257).  This file used to hand-mirror the layout and cast
 * to the mirror; the mirror had a DIFFERENT field order and only worked
 * because pointers are 8 bytes.  One definition, compiler-enforced. */

namespace
{

/** Per-handle DEEPX state.  Owns the dx_rt InferenceEngine + a snapshot
 *  of the input/output tensor descriptors taken at open() time.  The
 *  input data buffers are owned by the SDK here (filled by the app via
 *  get_input, handed to Run() at invoke); the output buffers are owned
 *  by the InferenceEngine and refreshed each Run(). */
struct DeepxState {
	dxrt::InferenceEngine *engine = nullptr;

	/* Model bytes from open(): alp_deepx_inference_bind_cores() rebuilds
	 * the engine from them (libdxrt fixes the core binding at engine
	 * construction).  Borrowed, not copied -- the ext header documents
	 * that model_data must still be valid for a rebind. */
	const uint8_t *model      = nullptr;
	size_t         model_size = 0u;

	/* dxrt::InferenceOption::BOUND_OPTION this engine runs on, and whether
	 * it holds a slot in the process-wide core-set table below. */
	std::atomic<unsigned> bound{ 0u };
	bool                  core_held = false;

	/* Guards `engine`, `outputs` and `last_outputs` against a rebind:
	 * get_output takes it shared; invoke (writes last_outputs) and
	 * bind_cores take it exclusive. */
	std::shared_mutex engine_mtx;

	/* SDK-owned input staging buffers (one contiguous blob per input
     * tensor).  dx_rt's Run(inputPtr) takes a single pointer to the
     * concatenated inputs; for the common single-input model this is
     * just inputs[0]. */
	std::vector<std::vector<uint8_t>> input_bufs;

	/* Descriptor snapshots so get_input/get_output don't re-query the
     * engine on every call. */
	dxrt::Tensors inputs;
	dxrt::Tensors outputs;

	/* Output tensor pointers from the most recent Run(); the data()
     * pointers in `outputs` reference engine-owned device-mapped memory
     * after the first invoke. */
	dxrt::TensorPtrs last_outputs;
};

/* ------------------------------------------------------------------ */
/* Process-wide core-set admission.                                    */
/*                                                                     */
/* The DX-M1 kernel driver keeps one hardware request queue per        */
/* DISTINCT core set and has DX_NORMAL_QUEUE_MAX = 3 of them.  Engines */
/* on the same set share a queue (refcounted); a 4th distinct set is   */
/* refused by the driver (-EBUSY), and dx_rt turns that into a         */
/* DXRT_ASSERT -- it aborts the process (or kills dxrtd).  Count the   */
/* sets this process holds and refuse the 4th ourselves with           */
/* ALP_ERR_BUSY.  NPU_ALL (0) is a set like any other.  This only      */
/* sees THIS process; across processes the limit is dxrtd's problem.   */
/* ------------------------------------------------------------------ */

constexpr unsigned kDeepxBoundCount  = 7u; /* BOUND_OPTION values 0..6 */
constexpr unsigned kDeepxMaxCoreSets = 3u;

/* alp_inference_config_t::accel_unit_mask (bit n = NPU core n) ->
 * dxrt::InferenceOption::BOUND_OPTION.  This table is the ONLY place libdxrt's
 * numbering appears; the public headers speak masks.  Index = mask.  Mask 0
 * (backend default) and 0x7 both mean all three cores = BOUND_OPTION 0. */
constexpr unsigned kMaskToBound[8] = {
	0u, /* 0x0 default  -> all  */
	1u, /* 0x1 core 0   -> NPU_0 */
	2u, /* 0x2 core 1   -> NPU_1 */
	4u, /* 0x3 cores 01 -> NPU_01 */
	3u, /* 0x4 core 2   -> NPU_2 */
	6u, /* 0x5 cores 02 -> NPU_02 */
	5u, /* 0x6 cores 12 -> NPU_12 */
	0u, /* 0x7 all      -> all  */
};

/** Translate @p mask to a BOUND_OPTION; ALP_ERR_NOSUPPORT for a bit past core 2. */
alp_status_t mask_to_bound(uint32_t mask, unsigned &bound)
{
	if (mask >= (sizeof(kMaskToBound) / sizeof(kMaskToBound[0]))) {
		return ALP_ERR_NOSUPPORT;
	}
	bound = kMaskToBound[mask];
	return ALP_OK;
}

std::mutex g_cores_mtx;
unsigned   g_core_refs[kDeepxBoundCount];

alp_status_t cores_acquire(unsigned bound)
{
	if (bound >= kDeepxBoundCount) {
		return ALP_ERR_INVAL;
	}
	std::lock_guard<std::mutex> lk(g_cores_mtx);
	if (g_core_refs[bound] == 0u) {
		unsigned distinct = 0u;
		for (unsigned i = 0; i < kDeepxBoundCount; ++i) {
			distinct += (g_core_refs[i] != 0u) ? 1u : 0u;
		}
		if (distinct >= kDeepxMaxCoreSets) {
			return ALP_ERR_BUSY;
		}
	}
	++g_core_refs[bound];
	return ALP_OK;
}

void cores_release(unsigned bound)
{
	std::lock_guard<std::mutex> lk(g_cores_mtx);
	if (bound < kDeepxBoundCount && g_core_refs[bound] != 0u) {
		--g_core_refs[bound];
	}
}

/** Delete @p st with its engine and give back its core-set slot. */
void destroy_state(DeepxState *st)
{
	delete st->engine;
	if (st->core_held) {
		cores_release(st->bound.load());
	}
	delete st;
}

/** Map a dx_rt DataType onto the alp_inference dtype enum.  dx_rt's enum
 *  (datatype.h) carries device-only structured types (BBOX/FACE/POSE)
 *  and unsigned 16/32-bit ints the portable surface has no slot for; those fall back to UINT8 so the
 *  raw bytes are still reachable via the tensor's data()/size. */
alp_inference_dtype_t dxrt_dtype_to_alp(dxrt::DataType t)
{
	switch (t) {
	case dxrt::FLOAT:
		return ALP_INFERENCE_DTYPE_F32;
	case dxrt::UINT8:
		return ALP_INFERENCE_DTYPE_UINT8;
	case dxrt::INT8:
		return ALP_INFERENCE_DTYPE_INT8;
	case dxrt::INT16:
		return ALP_INFERENCE_DTYPE_INT16;
	case dxrt::INT32:
		return ALP_INFERENCE_DTYPE_INT32;
	default:
		/* UINT16/UINT32/INT64/UINT64/BBOX/FACE/POSE/NONE have no portable
         * slot (the public enum has no unsigned 16/32-bit dtype; issue
         * #2456) -- reporting UINT16/UINT32 as signed INT16/INT32 would
         * make values above the signed range read as negative.  Expose
         * the raw bytes as uint8 so the caller can still reach them. */
		return ALP_INFERENCE_DTYPE_UINT8;
	}
}

/** True when every tensor in @p tensors has rank <= 4 -- the maximum
 *  alp_inference_tensor_t's fixed shape[4] descriptor can hold without
 *  truncating.  fill_tensor_descriptor() below used to silently truncate a
 *  longer shape to the first 4 dims instead of saying so; the caller read
 *  back a shape that no longer matched the model, with no signal anything
 *  was wrong (issue #1729).  Called at open() time, before any tensor
 *  descriptor is handed to a caller -- validates st->inputs/st->outputs,
 *  the DECLARED metadata dx_rt reports before any Run().  It does NOT
 *  cover the LIVE last_outputs a Run() actually hands back; get_output()
 *  re-checks that path itself right before calling fill_tensor_descriptor()
 *  on it. */
bool all_tensor_ranks_fit(dxrt::Tensors &tensors)
{
	for (auto &t : tensors) {
		if (t.shape().size() > 4) {
			return false;
		}
	}
	return true;
}

/** Fill an alp tensor descriptor from a dx_rt Tensor.  `data` points at
 *  the engine/SDK-owned buffer; the app must not free it.
 *
 *  For st->inputs/st->outputs, open() already refuses (ALP_ERR_NOSUPPORT)
 *  any model carrying a declared tensor whose rank exceeds 4, via
 *  all_tensor_ranks_fit() above; for a live st->last_outputs[i] tensor
 *  (get_output() after invoke()), the caller re-checks the rank itself
 *  immediately before this call, for the same reason. Neither of those
 *  checks the per-axis EXTENT, though: shape[] is uint16_t, and a dim
 *  above 65535 or a symbolic/dynamic negative dim would silently wrap
 *  when cast, the same "plausible-looking wrong shape" issue #1729 is
 *  about, one level down. fill_fixed_shape() below checks both rank and
 *  every extent before writing anything to @p out.
 *
 *  @return false, leaving @p out untouched, when @p t's real rank exceeds
 *          the fixed shape[4] descriptor, or any extent does not fit
 *          uint16_t -- the caller must return ALP_ERR_NOSUPPORT instead of
 *          a truncated or wrapped shape (issue #1729). */
bool fill_tensor_descriptor(dxrt::Tensor &t, void *data, alp_inference_tensor_t *out)
{
	const std::vector<int64_t> &shape = t.shape();
	if (!alp_inference_shape::fill_fixed_shape(shape.data(), shape.size(), out)) {
		return false;
	}

	out->data       = data;
	out->size_bytes = static_cast<size_t>(t.size_in_bytes());
	out->dtype      = dxrt_dtype_to_alp(t.type());

	/* dx_rt models carry per-task quant params internally and emit
     * already-dequantized FLOAT outputs for the common case; the public
     * Tensor surface exposes no scale/zero_point accessor, so report the
     * identity transform.  Apps needing raw-quant access use the
     * <alp/ext/deepx/inference.h> escape hatch. */
	out->scale      = 1.0f;
	out->zero_point = 0;
	return true;
}

} /* namespace */

/* ------------------------------------------------------------------ */
/* Backend hooks (C ABI, matching inference_yocto.c's declarations).   */
/* ------------------------------------------------------------------ */

extern "C" alp_status_t alp_inference_deepx_open(struct alp_inference         *h_,
                                                 const alp_inference_config_t *cfg)
{
	struct alp_inference *h = h_;

	unsigned     bound = 0u;
	alp_status_t mrc   = mask_to_bound(cfg->accel_unit_mask, bound);
	if (mrc != ALP_OK) {
		return mrc;
	}

	/* Reserve the core-set slot BEFORE building the engine: the engine is
	 * constructed directly on `bound`, so no transient all-cores engine
	 * ever occupies one of the driver's 3 queues. */
	alp_status_t adm = cores_acquire(bound);
	if (adm != ALP_OK) {
		return adm;
	}

	auto *st = new (std::nothrow) DeepxState();
	if (st == nullptr) {
		cores_release(bound);
		return ALP_ERR_NOMEM;
	}
	st->bound     = bound;
	st->core_held = true;

	/* dx_rt reports load/device errors by throwing; a failed PCIe
     * enumeration or a bad .dxnn header surfaces as an exception, which
     * we translate to ALP_ERR_IO so the portable surface stays
     * exception-free for C callers. */
	try {
		dxrt::InferenceOption opt{};
		opt.boundOption = bound;
		st->engine      = new (std::nothrow) dxrt::InferenceEngine(
		    static_cast<const uint8_t *>(cfg->model_data), cfg->model_size, opt);
		if (st->engine == nullptr) {
			destroy_state(st);
			return ALP_ERR_NOMEM;
		}

		st->model      = static_cast<const uint8_t *>(cfg->model_data);
		st->model_size = cfg->model_size;
		st->inputs     = st->engine->GetInputs();
		st->outputs    = st->engine->GetOutputs();

		if (!all_tensor_ranks_fit(st->inputs) || !all_tensor_ranks_fit(st->outputs)) {
			/* alp_inference_tensor_t's shape[] has exactly 4 slots; refuse
			 * the model rather than let get_input()/get_output() hand back
			 * a shape silently truncated to the first 4 dims (issue
			 * #1729). NOSUPPORT, not IO: the model loaded fine, it is this
			 * portable descriptor that has no slot for its rank. */
			destroy_state(st);
			return ALP_ERR_NOSUPPORT;
		}

		if (st->inputs.size() > 1) {
			/* invoke() hands dx_rt's Run() a SINGLE pointer --
			 * st->input_bufs[0].data() -- which dx_rt treats as the base
			 * of one contiguous blob concatenating every input tensor
			 * (see the DeepxState::input_bufs doc above). This backend
			 * stages each input in its OWN separate std::vector
			 * allocation instead, so for any model with more than one
			 * input dx_rt would read past input_bufs[0]'s real size and
			 * DMA whatever unrelated heap memory follows it over PCIe to
			 * the DX-M1 (issue #1645). Refuse rather than mis-run until a
			 * real concatenating staging buffer lands -- this path is
			 * compiled in under ALP_SDK_USE_DEEPX_DXM1 (on deepx-dxm1
			 * MACHINEs). The backend has run on DX-M1 silicon (#1262);
			 * this multi-input path has not, so getting it wrong here
			 * would be read as a hardware/model problem. */
			destroy_state(st);
			return ALP_ERR_NOSUPPORT;
		}

		/* Stage one SDK-owned buffer per input tensor.  The app writes
         * into these via get_input(); invoke() hands inputs[0].data() to
         * Run().  (dx_rt concatenates multi-input models; the common
         * V2N-M1 vision model is single-input -- multi-input is refused
         * above until a real concatenating staging buffer lands.) */
		st->input_bufs.resize(st->inputs.size());
		for (size_t i = 0; i < st->inputs.size(); ++i) {
			st->input_bufs[i].resize(static_cast<size_t>(st->inputs[i].size_in_bytes()));
		}
	} catch (...) {
		destroy_state(st);
		return ALP_ERR_IO;
	}

	h->be_state = st;
	return ALP_OK;
}

extern "C" std::size_t alp_inference_deepx_num_inputs(struct alp_inference *h_)
{
	auto *h  = h_;
	auto *st = static_cast<DeepxState *>(h->be_state);
	return (st != nullptr) ? st->inputs.size() : 0u;
}

extern "C" std::size_t alp_inference_deepx_num_outputs(struct alp_inference *h_)
{
	auto *h  = h_;
	auto *st = static_cast<DeepxState *>(h->be_state);
	return (st != nullptr) ? st->outputs.size() : 0u;
}

extern "C" alp_status_t alp_inference_deepx_get_input(struct alp_inference   *h_,
                                                      std::size_t             index,
                                                      alp_inference_tensor_t *out)
{
	auto *h  = h_;
	auto *st = static_cast<DeepxState *>(h->be_state);
	if (st == nullptr) {
		return ALP_ERR_NOT_READY;
	}
	if (index >= st->inputs.size()) {
		return ALP_ERR_OUT_OF_RANGE;
	}
	/* Hand back the SDK-owned staging buffer, not the engine's internal
     * pointer -- the app fills this before invoke(). */
	try {
		if (!fill_tensor_descriptor(st->inputs[index], st->input_bufs[index].data(), out)) {
			return ALP_ERR_NOSUPPORT; /* real rank > 4 -- see #1729 */
		}
	} catch (...) { /* the dx_rt tensor accessors are not noexcept */
		return ALP_ERR_IO;
	}
	return ALP_OK;
}

extern "C" alp_status_t alp_inference_deepx_get_output(struct alp_inference   *h_,
                                                       std::size_t             index,
                                                       alp_inference_tensor_t *out)
{
	auto *h  = h_;
	auto *st = static_cast<DeepxState *>(h->be_state);
	if (st == nullptr) {
		return ALP_ERR_NOT_READY;
	}
	std::shared_lock<std::shared_mutex> lk(st->engine_mtx);
	if (index >= st->outputs.size()) {
		return ALP_ERR_OUT_OF_RANGE;
	}

	/* After the first invoke(), last_outputs[index] points at the live
     * engine-owned result buffer; before any invoke the descriptor's
     * data() is the engine's zero-initialised output area.
     *
     * all_tensor_ranks_fit() at open() time only validated st->outputs --
     * the declared metadata dx_rt reported before any Run().  It says
     * nothing about what a live Run() actually hands back in
     * last_outputs; fill_tensor_descriptor()'s PRECONDITION (rank <= 4)
     * does not hold for that path on its own, so re-check the live
     * tensor's rank here too before trusting it (issue #1729). */
	void *data = nullptr;
	bool  ok;
	try {
		if (index < st->last_outputs.size() && st->last_outputs[index] != nullptr) {
			if (st->last_outputs[index]->shape().size() > 4) {
				return ALP_ERR_NOSUPPORT;
			}
			data = st->last_outputs[index]->data();
			ok   = fill_tensor_descriptor(*st->last_outputs[index], data, out);
		} else {
			data = st->outputs[index].data();
			ok   = fill_tensor_descriptor(st->outputs[index], data, out);
		}
	} catch (...) {
		return ALP_ERR_IO;
	}
	if (!ok) {
		return ALP_ERR_NOSUPPORT; /* real rank > 4 -- see #1729 */
	}
	return ALP_OK;
}

extern "C" alp_status_t alp_inference_deepx_invoke(struct alp_inference *h_)
{
	auto *h  = h_;
	auto *st = static_cast<DeepxState *>(h->be_state);
	if (st == nullptr) {
		return ALP_ERR_NOT_READY;
	}
	/* Exclusive: this writes last_outputs, which get_output() reads under
	 * the shared lock, and Run() consumes the shared input_bufs.  A shared
	 * lock here let two invokes (or invoke vs get_output) race on the
	 * shared_ptr vector.  Run() is synchronous on one engine, so
	 * serialising invokes costs no real throughput. */
	std::unique_lock<std::shared_mutex> lk(st->engine_mtx);
	if (st->engine == nullptr) {
		return ALP_ERR_NOT_READY;
	}

	void *input_ptr = st->input_bufs.empty() ? nullptr : st->input_bufs[0].data();

	try {
		/* Synchronous run -- blocks until the NPU returns.  The returned
         * TensorPtrs reference engine-owned output memory; we stash them
         * so get_output() reflects this pass. */
		st->last_outputs = st->engine->Run(input_ptr);
	} catch (...) {
		return ALP_ERR_IO;
	}

	return st->last_outputs.empty() ? ALP_ERR_IO : ALP_OK;
}

/* <alp/ext/deepx/inference.h> hooks, called by inference_yocto.c's
 * alp_deepx_inference_* with the handle op-counted and the backend
 * already checked. */

extern "C" alp_status_t alp_inference_deepx_bind_cores(struct alp_inference *h_, uint32_t mask)
{
	auto *st = static_cast<DeepxState *>(h_->be_state);
	if (st == nullptr || st->model == nullptr) {
		return ALP_ERR_NOT_READY;
	}
	unsigned     bound = 0u;
	alp_status_t mrc   = mask_to_bound(mask, bound);
	if (mrc != ALP_OK) {
		return mrc;
	}
	if (bound == st->bound.load()) {
		return ALP_OK; /* already on this core set */
	}

	/* The new engine is built before the old one is deleted, so for that
	 * window this handle holds BOTH core sets; admission therefore counts
	 * the old one too and may answer ALP_ERR_BUSY.  Prefer
	 * alp_inference_config_t::accel_unit_mask at open. */
	alp_status_t adm = cores_acquire(bound);
	if (adm != ALP_OK) {
		return adm;
	}

	/* Build the new engine and query it first: on failure the old one keeps
	 * serving.  Nothing after this block can throw. */
	dxrt::InferenceEngine *fresh = nullptr;
	dxrt::Tensors          fresh_outputs;
	try {
		dxrt::InferenceOption opt{};
		opt.boundOption = bound;
		fresh           = new (std::nothrow) dxrt::InferenceEngine(st->model, st->model_size, opt);
		if (fresh != nullptr) {
			fresh_outputs = fresh->GetOutputs();
		}
	} catch (...) {
		delete fresh;
		cores_release(bound);
		return ALP_ERR_IO;
	}
	if (fresh == nullptr) {
		cores_release(bound);
		return ALP_ERR_NOMEM;
	}

	std::unique_lock<std::shared_mutex> lk(st->engine_mtx); /* waits out in-flight invokes */
	delete st->engine;
	cores_release(st->bound.exchange(bound)); /* under engine_mtx */
	st->engine = fresh;
	st->outputs.swap(fresh_outputs);
	st->last_outputs.clear(); /* results of the old engine */
	return ALP_OK;
}

extern "C" alp_status_t alp_inference_deepx_get_status(struct alp_inference      *h_,
                                                       alp_deepx_device_status_t *out)
{
	if (h_->be_state == nullptr) {
		return ALP_ERR_NOT_READY;
	}
	/* ponytail: device 0 -- a V2N-M1 carries exactly one DX-M1 and
	 * InferenceEngine exposes no device id; map per handle if a
	 * multi-DX-M1 carrier ever ships. */
	const int dev = 0;

	/* ponytail: each call below is its own device query (10 per status), so
	 * the readings are not one snapshot; batch them if that ever matters.
	 * The C API, not dxrt::DeviceStatus: in dx_rt 3.5 DeviceStatus's
	 * getters drop the dxrt_device_get_*() status and return 0 on a
	 * device error, which would report a dead link as ALP_OK with zero
	 * telemetry.  Fill a local copy so a failure leaves *out untouched. */
	alp_deepx_device_status_t s = {};
	for (unsigned ch = 0; ch < ALP_DEEPX_NPU_CORE_COUNT; ++ch) {
		int      temp_c = 0;
		uint32_t clk    = 0;
		uint32_t mv     = 0;
		if (dxrt_device_get_temperature(dev, static_cast<int>(ch), &temp_c) != DXRT_OK ||
		    dxrt_device_get_npu_clock(dev, static_cast<int>(ch), &clk) != DXRT_OK ||
		    dxrt_device_get_voltage(dev, static_cast<int>(ch), &mv) != DXRT_OK) {
			return ALP_ERR_IO;
		}
		s.temperature_c[ch]  = static_cast<int32_t>(temp_c);
		s.npu_clock_mhz[ch]  = clk;
		s.npu_voltage_mv[ch] = mv;
	}
	int64_t mem = 0;
	if (dxrt_device_get_memory_size_bytes(dev, &mem) != DXRT_OK || mem < 0) {
		return ALP_ERR_IO;
	}
	s.memory_bytes = static_cast<uint64_t>(mem);
	*out           = s;
	return ALP_OK;
}

extern "C" void alp_inference_deepx_close(struct alp_inference *h_)
{
	auto *h  = h_;
	auto *st = static_cast<DeepxState *>(h->be_state);
	if (st == nullptr) {
		return;
	}
	destroy_state(st);
	h->be_state = nullptr;
}
