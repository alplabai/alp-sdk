/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Portable TFLM-backed inference backend.  Registered at
 * priority 50 against silicon_ref="*" so it wins everywhere
 * unless a vendor-specific NPU backend (ethos_u_aen on AEN)
 * registers at priority 100 on the matching silicon.
 *
 * Why C++?  TFLM exposes tflite::MicroInterpreter +
 * tflite::MicroMutableOpResolver only via its C++ surface; the
 * C wrapper in TFL is for the full runtime, not the micro
 * variant.  The .cpp file keeps the binding simple and lets
 * the AEN Ethos-U backend layers on top by reusing
 * AddEthosU() against the same op resolver.
 *
 * Variant logging
 *   The build-time CPU-kernel + Ethos-U variant pair (NEON /
 *   Helium / scalar-ref and U55 / U85 / none) get logged
 *   once on first open() so a HIL operator running on a multi-
 *   variant SoM (E4 / E6 / E8 ship U55 pair + U85) can confirm
 *   which kernel set the build linked against.
 *
 * Native-sim coverage
 *   On an alp-sdk-topdir west workspace (the customer setup -- west.yml
 *   pulls the tflite-micro module in unconditionally) TENSORFLOW_LITE_MICRO
 *   is y, so this file DOES compile under native_sim and runs the real TFLM
 *   CPU executor; any Ethos-U custom op resolves to the module's stub
 *   Register_ETHOSU().  Only a bare upstream-`zephyr` workspace (the repo's
 *   own twister CI, `west init -m .../zephyr`) lacks the module -- there
 *   TENSORFLOW_LITE_MICRO degrades to n, this TU is excluded, and the
 *   dispatcher falls back to sw_fallback (priority 0, NOSUPPORT).  Real
 *   Ethos-U NPU acceleration lands on AEN HIL with CONFIG_ETHOS_U + Vela.
 */

#include <cstring>
#include <cstdint>
#include <new>

/* The TFLM headers go BEFORE any Zephyr header, and that order is
 * load-bearing on native_sim.  They pull in libstdc++'s <memory>, which
 * reaches the host's <pthread.h>; Zephyr's toolchain header defines
 * `__unused` as an attribute macro, and glibc 2.43 names a member of
 * struct __pthread_mutex_s exactly that (`short __unused;`, x86
 * bits/struct_mutex.h).  With Zephyr first the member expands to a bare
 * attribute and the TU dies with "declaration does not declare anything".
 * Host headers first means glibc is parsed before the macro exists. */
#include "tensorflow/lite/micro/micro_interpreter.h"
#include "tensorflow/lite/micro/micro_mutable_op_resolver.h"
#include "tensorflow/lite/schema/schema_generated.h"

#include <zephyr/logging/log.h>

extern "C" {
#include <alp/backend.h>
#include <alp/cap_instance.h>
#include <alp/inference.h>
#include <alp/peripheral.h>
}

/* src/common/alp_slot_claim.h has no extern "C" guard of its own, and its
 * out-of-line declarations (alp_slot_sleep_tick, the close-drain helpers)
 * are compiled with C linkage in src/common/alp_slot_claim.c -- so the
 * include is wrapped here rather than left to link by luck. */
extern "C" {
#include "alp_slot_claim.h"
}

#include "inference_ops.h"
/* tflm_shared.h carries the extern "C" declarations of
 * alp_inference_tflm_ops + the variant helpers.  Including it here is
 * load-bearing: without the prior extern "C" declaration the `const`
 * vtable definition below gets C++ INTERNAL linkage and every
 * ethos_u_aen build fails to link with undefined
 * references to alp_inference_tflm_ops. */
#include "tflm_shared.h"

#if defined(CONFIG_ALP_SDK_INFERENCE_BACKEND_ETHOS_U_AEN)
/* The Register_ETHOSU() registration header lives at kernels/ethosu.h in the
 * pinned (Zephyr v4.4) tflite-micro fork -- NOT kernels/ethos_u/ethosu.h.  The
 * fork keeps the kernel implementation in kernels/ethos_u/ethosu.cc but the
 * declaring header one level up.  Do not "correct" this to the ethos_u/ subdir:
 * that path does not exist and fatally breaks every ETHOS_U backend build
 * (native_sim AEN emit + real AEN silicon alike). */
#include "tensorflow/lite/micro/kernels/ethosu.h"
#define ALP_INFERENCE_TFLM_HAS_ETHOS_U 1
#endif

LOG_MODULE_REGISTER(alp_inference_tflm, CONFIG_LOG_DEFAULT_LEVEL);

namespace
{

#if defined(CONFIG_ALP_SDK_INFERENCE_ETHOS_U_VARIANT_U85)
constexpr const char *kEthosUVariantName = "ethos-u85";
#elif defined(CONFIG_ALP_SDK_INFERENCE_ETHOS_U_VARIANT_U55)
constexpr const char *kEthosUVariantName = "ethos-u55";
#else
constexpr const char *kEthosUVariantName = "none";
#endif

#if defined(CONFIG_ALP_SDK_INFERENCE_TFLM_KERNEL_NEON)
constexpr const char *kTflmKernelVariant = "neon";
#elif defined(CONFIG_ALP_SDK_INFERENCE_TFLM_KERNEL_HELIUM)
constexpr const char *kTflmKernelVariant = "helium-mve";
#elif defined(CONFIG_ALP_SDK_INFERENCE_TFLM_KERNEL_REF)
constexpr const char *kTflmKernelVariant = "scalar-ref";
#else
/* Orchestrator always emits one of the three on real builds; this
 * branch fires on hand-edited prj.conf without the variant.
 * Default to scalar-ref so the build still functions. */
constexpr const char *kTflmKernelVariant = "scalar-ref-default";
#endif

/* Per-handle TFLM state.  Lives in the backend state's be_data slot. */
struct TflmState {
	const tflite::Model *model = nullptr;
	/* Op resolver -- 32 ops covers MobileNetV2-style models with
     * room for a couple of custom Ethos-U ops.  Bigger models can
     * raise the bound via CONFIG_ALP_SDK_INFERENCE_TFLM_MAX_OPS. */
	tflite::MicroMutableOpResolver<32> resolver;
	tflite::MicroInterpreter          *interp = nullptr;
	/* Tensor arena -- caller-supplied via cfg.arena, or a built-in
     * static fall-back when cfg.arena is NULL. */
	uint8_t *arena_buf  = nullptr;
	size_t   arena_size = 0;
	bool     own_arena  = false;
};

/* The arena for a handle opened with cfg.arena == NULL.  It costs its full
 * size in .bss whether or not anything opens that way, so an app that brings
 * its own arena sets the size to 0 and the buffer is not built (#3229). */
constexpr size_t kDefaultArenaBytes = CONFIG_ALP_SDK_INFERENCE_TFLM_DEFAULT_ARENA_SIZE;
#if CONFIG_ALP_SDK_INFERENCE_TFLM_DEFAULT_ARENA_SIZE > 0
alignas(16) uint8_t g_default_arena[kDefaultArenaBytes];
#else
constexpr uint8_t *g_default_arena = nullptr;
#endif
bool g_default_arena_in_use = false;

/* Map a TFL data type onto the alp_inference dtype enum.  Only types
 * tfl_dtype_known() accepts reach here (tflm_open() refuses the rest). */
alp_inference_dtype_t tfl_dtype_to_alp(TfLiteType t)
{
	switch (t) {
	case kTfLiteFloat32:
		return ALP_INFERENCE_DTYPE_F32;
	case kTfLiteFloat16:
		return ALP_INFERENCE_DTYPE_F16;
	case kTfLiteInt8:
		return ALP_INFERENCE_DTYPE_INT8;
	case kTfLiteUInt8:
		return ALP_INFERENCE_DTYPE_UINT8;
	case kTfLiteInt16:
		return ALP_INFERENCE_DTYPE_INT16;
	case kTfLiteInt32:
		return ALP_INFERENCE_DTYPE_INT32;
	default:
		return ALP_INFERENCE_DTYPE_F32; /* unreachable: refused by all_tensor_dtypes_known() */
	}
}

/* True when @p t has an alp_inference dtype.  int64, bool, int4, complex ...
 * have none; reporting them as F32 made the app reinterpret 1- or 8-byte
 * elements as floats. */
bool tfl_dtype_known(TfLiteType t)
{
	switch (t) {
	case kTfLiteFloat32:
	case kTfLiteFloat16:
	case kTfLiteInt8:
	case kTfLiteUInt8:
	case kTfLiteInt16:
	case kTfLiteInt32:
		return true;
	default:
		return false;
	}
}

void register_default_ops(tflite::MicroMutableOpResolver<32> &r, bool allow_ethos_u)
{
	/* Minimum op set for the v0.2 reference MobileNetV2.  Vela-
     * compiled models replace the bulk of these with Ethos-U
     * custom ops; the fallback ones still need to be registered
     * for the layers Vela leaves in CPU-land. */
	r.AddConv2D();
	r.AddDepthwiseConv2D();
	r.AddFullyConnected();
	r.AddSoftmax();
	r.AddReshape();
	r.AddAveragePool2D();
	r.AddMaxPool2D();
	r.AddAdd();
	r.AddMul();
	r.AddQuantize();
	r.AddDequantize();
	r.AddPad();
	r.AddMean();
	r.AddRelu();
	r.AddRelu6();
	r.AddLogistic();
#if defined(ALP_INFERENCE_TFLM_HAS_ETHOS_U)
	/* Skipped on an explicit BACKEND_CPU pin, so the pin cannot offload. */
	if (allow_ethos_u) {
		r.AddEthosU();
	}
#else
	(void)allow_ethos_u;
#endif
}

/** True if every dim of every input/output tensor TFLM has allocated
 *  fits the descriptor's uint16_t shape[4] slots -- called from
 *  tflm_open() right after AllocateTensors(), alongside the rank check
 *  below, so a model with an unrepresentable dim VALUE fails to load
 *  instead of silently truncating it into the shape[] descriptor on the
 *  first get_input()/get_output() (#1645, same bug-class as
 *  inference_ort.cpp's _gather_tensor_info() gate and
 *  the DEEPX backend's fill_fixed_shape() check).  TFLM tensors are
 *  always fully static once allocated -- unlike ORT/dx_rt there is no
 *  symbolic/dynamic-dim case, so a dim outside [0, UINT16_MAX] is
 *  simply rejected. */
bool tensor_shapes_fit_descriptor(tflite::MicroInterpreter *interp)
{
	for (size_t i = 0; i < interp->inputs_size(); ++i) {
		const TfLiteIntArray *dims = interp->input(i)->dims;
		for (int d = 0; d < dims->size; ++d) {
			if (dims->data[d] < 0 || dims->data[d] > UINT16_MAX) {
				return false;
			}
		}
	}
	for (size_t i = 0; i < interp->outputs_size(); ++i) {
		const TfLiteIntArray *dims = interp->output(i)->dims;
		for (int d = 0; d < dims->size; ++d) {
			if (dims->data[d] < 0 || dims->data[d] > UINT16_MAX) {
				return false;
			}
		}
	}
	return true;
}

/** Fill an alp tensor descriptor from a TFLM TfLiteTensor.
 *
 *  PRECONDITION: @p t's rank is <= 4 AND every dim value fits a
 *  uint16_t -- tflm_open() refuses (ALP_ERR_NOSUPPORT) any model
 *  carrying a tensor that doesn't hold, via the all_tensor_ranks_fit()
 *  walk and tensor_shapes_fit_descriptor() above (issues #1729, #1645,
 *  same posture as the ORT/DEEPX backends). */
void fill_tensor_descriptor(const TfLiteTensor *t, alp_inference_tensor_t *out)
{
	out->data       = t->data.raw;
	out->size_bytes = t->bytes;
	out->dtype      = tfl_dtype_to_alp(t->type);
	out->rank       = (uint8_t)((t->dims->size <= 4) ? t->dims->size : 4);
	for (int i = 0; i < out->rank; ++i) {
		out->shape[i] = (uint16_t)t->dims->data[i];
	}
	out->scale =
	    (t->quantization.type == kTfLiteAffineQuantization)
	        ? static_cast<TfLiteAffineQuantization *>(t->quantization.params)->scale->data[0]
	        : 1.0f;
	out->zero_point =
	    (t->quantization.type == kTfLiteAffineQuantization)
	        ? static_cast<TfLiteAffineQuantization *>(t->quantization.params)->zero_point->data[0]
	        : 0;
}

/** True when every tensor @p interp exposes (inputs + outputs) has rank <= 4
 *  -- the maximum alp_inference_tensor_t's fixed shape[4] descriptor can
 *  hold without truncating.  fill_tensor_descriptor() above used to
 *  silently truncate a longer shape to the first 4 dims instead of saying
 *  so; the caller read back a shape that no longer matched the model, with
 *  no signal anything was wrong (issue #1729) -- same bug the ORT and DEEPX
 *  backends carried and already fixed at their own open() time.  Called
 *  from tflm_open() right after AllocateTensors() succeeds (the first point
 *  the tensors' real dims are known), before state is handed to a caller. */
bool all_tensor_ranks_fit(tflite::MicroInterpreter *interp)
{
	for (size_t i = 0; i < interp->inputs_size(); ++i) {
		if (interp->input(i)->dims->size > 4) {
			return false;
		}
	}
	for (size_t i = 0; i < interp->outputs_size(); ++i) {
		if (interp->output(i)->dims->size > 4) {
			return false;
		}
	}
	return true;
}

/** True when every input/output tensor's type has an alp_inference dtype
 *  (see tfl_dtype_known()).  Called next to all_tensor_ranks_fit(). */
bool all_tensor_dtypes_known(tflite::MicroInterpreter *interp)
{
	for (size_t i = 0; i < interp->inputs_size(); ++i) {
		if (!tfl_dtype_known(interp->input(i)->type)) {
			return false;
		}
	}
	for (size_t i = 0; i < interp->outputs_size(); ++i) {
		if (!tfl_dtype_known(interp->output(i)->type)) {
			return false;
		}
	}
	return true;
}

/* True when the model carries the Ethos-U custom op, i.e. it dispatches onto the
 * NPU.  NPU routing is OP-driven (the "ethos-u" custom op the Vela compiler
 * fuses in), NOT cfg->format-driven: a Vela model is still a .tflite flatbuffer
 * and ALP_INFERENCE_CONFIG_DEFAULT reports format=TFLITE, so the arena guard in
 * tflm_open() must key on the op, not the format enum.  The op's custom_code is
 * "ethos-u" (tflite-micro GetString_ETHOSU(), kernels/ethos_u/ethosu.cc) -- kept
 * as a literal here so this check works in a CPU-only build that does not
 * include the Ethos-U kernel header. */
bool model_uses_ethos_u(const tflite::Model *model)
{
	const auto *codes = model->operator_codes();
	if (codes == nullptr) return false;
	for (const auto *oc : *codes) {
		const flatbuffers::String *cc = oc->custom_code();
		if (cc != nullptr && cc->str() == "ethos-u") {
			return true;
		}
	}
	return false;
}

} // namespace

/* ------------------------------------------------------------------ */
/* Backend ops bodies.  C++-linkage internally; the ops vtable is
 * declared in an extern "C" header so the symbols below see the
 * same `alp_inference_backend_state_t` layout as the dispatcher. */
/* ------------------------------------------------------------------ */

extern "C" {

static alp_status_t tflm_open(const alp_inference_config_t  *cfg,
                              alp_inference_backend_state_t *state,
                              alp_capabilities_t            *caps_out)
{
	(void)caps_out;
	/* Pinned-backend gate (the dispatcher contract in
	 * src/inference_dispatch.c: a pinned open the serving backend
	 * cannot honour returns NOSUPPORT).  This vtable serves the CPU
	 * TFLM executor and -- when the Ethos-U op-resolver entry is
	 * compiled in -- the ethos_u_aen registration.
	 * DRP-AI3 and DEEPX DX-M1 are A55/Linux-side engines (issues
	 * #58/#59): no Zephyr registry backend can ever serve those
	 * pins, so reject them here instead of failing deep inside the
	 * flatbuffer parse with a misleading INVAL. */
	switch (cfg->backend) {
	case ALP_INFERENCE_BACKEND_AUTO:
	case ALP_INFERENCE_BACKEND_CPU:
		break;
#if defined(ALP_INFERENCE_TFLM_HAS_ETHOS_U)
	case ALP_INFERENCE_BACKEND_ETHOS_U:
		break;
#endif
	default:
		return ALP_ERR_NOSUPPORT;
	}

	/* accel_unit_mask: the CPU executor has no selectable unit (0 only).  The
	 * Ethos-U path serves the single NPU instance visible to this core, so bit
	 * 0 is accepted when it is compiled in and the caller did not pin CPU.
	 * Unverified for multi-NPU parts. */
	uint32_t allowed_mask = 0u;
#if defined(ALP_INFERENCE_TFLM_HAS_ETHOS_U)
	if (cfg->backend != ALP_INFERENCE_BACKEND_CPU) {
		allowed_mask = 1u;
	}
#endif
	if ((cfg->accel_unit_mask & ~allowed_mask) != 0u) {
		return ALP_ERR_NOSUPPORT;
	}

	/* One-shot variant log so HIL operators can confirm which
     * kernel set the build actually linked against.  Drops to
     * LOG_DBG after the first call to keep per-model open() noise
     * down. */
	static bool s_variant_logged = false;
	if (!s_variant_logged) {
		LOG_INF(
		    "tflm backend: cpu_kernels=%s npu_variant=%s", kTflmKernelVariant, kEthosUVariantName);
		s_variant_logged = true;
	} else {
		LOG_DBG(
		    "tflm backend: cpu_kernels=%s npu_variant=%s", kTflmKernelVariant, kEthosUVariantName);
	}

	auto *st = new (std::nothrow) TflmState();
	if (st == nullptr) return ALP_ERR_NOMEM;

	/* Validate + parse the flatbuffer FIRST -- the arena decision below needs to
	 * know which ops the model uses.  tflite::GetModel is a zero-copy
	 * reinterpret_cast (it does not inspect the buffer), so a stub, truncated,
	 * or corrupt model would segfault at ->version(); VerifyModelBuffer walks
	 * the flatbuffer against the caller-supplied model_size (mandatory per
	 * <alp/inference.h>) and rejects anything that isn't a well-formed TFLite
	 * model, so a placeholder / mismatched .alpmodel gets a clean ALP_ERR_INVAL
	 * instead of a crash. */
	if (cfg->model_data == nullptr || cfg->model_size == 0) {
		delete st;
		return ALP_ERR_INVAL;
	}
	flatbuffers::Verifier model_verifier(static_cast<const uint8_t *>(cfg->model_data),
	                                     cfg->model_size);
	if (!tflite::VerifyModelBuffer(model_verifier)) {
		delete st;
		return ALP_ERR_INVAL;
	}
	st->model = tflite::GetModel(cfg->model_data);
	if (st->model->version() != TFLITE_SCHEMA_VERSION) {
		delete st;
		return ALP_ERR_INVAL;
	}

	/* A CPU pin cannot honour a Vela model: the dispatcher contract is NOSUPPORT. */
	if (cfg->backend == ALP_INFERENCE_BACKEND_CPU && model_uses_ethos_u(st->model)) {
		delete st;
		return ALP_ERR_NOSUPPORT;
	}

	/* Arena selection.  Dispatch onto the Ethos-U NPU is OP-driven, not
	 * format-driven: a model routes to the NPU when it carries the "ethos-u"
	 * custom op (model_uses_ethos_u), regardless of cfg->format -- a Vela model
	 * opened with ALP_INFERENCE_CONFIG_DEFAULT reports format=TFLITE.  The NPU
	 * is a DMA master whose accesses are pinned to the SRAM AXI port
	 * (ethos_u_aen.cpp ethosu_config_select), so the built-in default arena --
	 * an M55-local .bss buffer that port cannot reach -- would bus-abort at
	 * ethosu_invoke (NPU STATUS bus_status=1) on a buffer the CPU thinks is
	 * fine.  An NPU model therefore has NO safe implicit arena: require an
	 * explicit NPU-reachable (SRAM0-resident) one sized to the model (see
	 * examples/aen/aen-npu-inference-alp).  CPU/TFLite models keep the default. */
	if (cfg->arena != nullptr && cfg->arena_bytes > 0) {
		st->arena_buf  = static_cast<uint8_t *>(cfg->arena);
		st->arena_size = cfg->arena_bytes;
		st->own_arena  = false;
	} else if (model_uses_ethos_u(st->model)) {
		LOG_ERR("Ethos-U NPU model requires an explicit NPU-reachable "
		        "(SRAM0-resident) arena; arena=NULL selects an M55-local default "
		        "the NPU DMA cannot reach.  See examples/aen/aen-npu-inference-alp.");
		delete st;
		return ALP_ERR_INVAL;
	} else if (kDefaultArenaBytes == 0) {
		LOG_ERR("arena=NULL, but this build has no default arena "
		        "(CONFIG_ALP_SDK_INFERENCE_TFLM_DEFAULT_ARENA_SIZE=0)");
		delete st;
		return ALP_ERR_NOMEM;
	} else {
		/* Atomic claim of the single shared default arena
		 * (src/common/alp_slot_claim.h, issue #1115).  The plain
		 * check-then-set this replaces let two interpreters opening
		 * concurrently BOTH win the one arena and run inference over
		 * each other's activations -- silent corruption, where one of
		 * them should have got a clean ALP_ERR_NOMEM.  No loop and no
		 * array subscript here, which is why every array-shaped grep
		 * in #1115's remediation walked past this site. */
		if (!alp_slot_try_claim(&g_default_arena_in_use)) {
			delete st;
			return ALP_ERR_NOMEM;
		}
		st->arena_buf  = g_default_arena;
		st->arena_size = kDefaultArenaBytes;
		st->own_arena  = true;
	}

	/* A CPU pin must not offload: leave the Ethos-U op out of the resolver as a second
	 * line of defence (a Vela model was already refused with NOSUPPORT above). */
	register_default_ops(st->resolver, cfg->backend != ALP_INFERENCE_BACKEND_CPU);

	st->interp = new (std::nothrow)
	    tflite::MicroInterpreter(st->model, st->resolver, st->arena_buf, st->arena_size);
	if (st->interp == nullptr) {
		if (st->own_arena) alp_slot_release(&g_default_arena_in_use);
		delete st;
		return ALP_ERR_NOMEM;
	}

	if (st->interp->AllocateTensors() != kTfLiteOk) {
		delete st->interp;
		if (st->own_arena) alp_slot_release(&g_default_arena_in_use);
		delete st;
		return ALP_ERR_IO;
	}

	if (!all_tensor_ranks_fit(st->interp) || !all_tensor_dtypes_known(st->interp)) {
		/* alp_inference_tensor_t's shape[] has exactly 4 slots; refuse a model
		 * rather than let tflm_get_input()/tflm_get_output() hand back a shape
		 * silently truncated to the first 4 dims (issue #1729).
		 * Also refuse a tensor type with no alp dtype (int64, bool, ...) instead
		 * of reporting it as F32 (issue #2978).  NOSUPPORT, not IO: the model
		 * loaded and allocated fine, it is this portable descriptor that has no
		 * slot for the rank or dtype -- same posture the ORT and DEEPX backends
		 * already take. */
		delete st->interp;
		if (st->own_arena) alp_slot_release(&g_default_arena_in_use);
		delete st;
		return ALP_ERR_NOSUPPORT;
	}

	if (!tensor_shapes_fit_descriptor(st->interp)) {
		/* Same posture, for dim VALUE rather than rank (#1645) -- see the
		 * function doc above. */
		delete st->interp;
		if (st->own_arena) alp_slot_release(&g_default_arena_in_use);
		delete st;
		return ALP_ERR_NOSUPPORT;
	}

	/* Leave *caps_out untouched: the dispatcher has already pre-seeded it
     * from the registry's base_caps/base_class_flags (#1640). Zeroing
     * caps_out->flags here would clobber that pre-seed and turn a
     * REPORTED descriptor back into "not reported". */
	state->be_data = st;
	state->dev     = nullptr;
	return ALP_OK;
}

static size_t tflm_num_inputs(alp_inference_backend_state_t *state)
{
	auto *st = static_cast<TflmState *>(state->be_data);
	return (st != nullptr && st->interp != nullptr) ? st->interp->inputs_size() : 0u;
}

static size_t tflm_num_outputs(alp_inference_backend_state_t *state)
{
	auto *st = static_cast<TflmState *>(state->be_data);
	return (st != nullptr && st->interp != nullptr) ? st->interp->outputs_size() : 0u;
}

static alp_status_t
tflm_get_input(alp_inference_backend_state_t *state, size_t index, alp_inference_tensor_t *out)
{
	auto *st = static_cast<TflmState *>(state->be_data);
	if (st == nullptr || st->interp == nullptr) return ALP_ERR_NOT_READY;
	if (index >= st->interp->inputs_size()) return ALP_ERR_OUT_OF_RANGE;
	fill_tensor_descriptor(st->interp->input(index), out);
	return ALP_OK;
}

static alp_status_t
tflm_get_output(alp_inference_backend_state_t *state, size_t index, alp_inference_tensor_t *out)
{
	auto *st = static_cast<TflmState *>(state->be_data);
	if (st == nullptr || st->interp == nullptr) return ALP_ERR_NOT_READY;
	if (index >= st->interp->outputs_size()) return ALP_ERR_OUT_OF_RANGE;
	fill_tensor_descriptor(st->interp->output(index), out);
	return ALP_OK;
}

static alp_status_t tflm_invoke(alp_inference_backend_state_t *state)
{
	auto *st = static_cast<TflmState *>(state->be_data);
	if (st == nullptr || st->interp == nullptr) return ALP_ERR_NOT_READY;
	return (st->interp->Invoke() == kTfLiteOk) ? ALP_OK : ALP_ERR_IO;
}

static void tflm_close(alp_inference_backend_state_t *state)
{
	auto *st = static_cast<TflmState *>(state->be_data);
	if (st == nullptr) return;

	delete st->interp;
	if (st->own_arena) alp_slot_release(&g_default_arena_in_use);
	delete st;
	state->be_data = nullptr;
}

/* Shared ops vtable.  Exported via the C ABI as
 * alp_inference_tflm_ops so the ethos_u_aen
 * backend can register against the same body without
 * duplicating it -- the only thing that changes across the
 * registrations is silicon_ref + vendor + priority. */
const alp_inference_ops_t alp_inference_tflm_ops = {
	/* .open        */ tflm_open,
	/* .num_inputs  */ tflm_num_inputs,
	/* .num_outputs */ tflm_num_outputs,
	/* .get_input   */ tflm_get_input,
	/* .get_output  */ tflm_get_output,
	/* .invoke      */ tflm_invoke,
	/* .close       */ tflm_close,
};

ALP_BACKEND_REGISTER(inference,
                     tflm,
                     {
                         /* .silicon_ref */ "*",
                         /* .vendor      */ "tflm",
                         /* .base_caps   */ 0u,
                         /* .base_class_flags */ 0u,
                         /* .priority    */ 50,
                         /* .ops         */ &alp_inference_tflm_ops,
                         /* .probe       */ NULL,
                     });

/* ------------------------------------------------------------------ */
/* Variant introspection.  Apps + integration tests can ask the SDK
 * which kernel-variant the build actually selected -- handy when the
 * runtime is on a multi-variant SoM (E4 / E6 / E8: U55 pair + U85)
 * and the customer needs to confirm the Vela target on their model-
 * compile pipeline matches.
 *
 * The returned pointers are static-storage string literals; callers
 * must NOT free.  Stable across builds for the same CONFIG_* set.
 */
/* ------------------------------------------------------------------ */

const char *alp_inference_tflm_cpu_kernel_variant(void)
{
	return kTflmKernelVariant;
}

const char *alp_inference_tflm_npu_variant_name(void)
{
	/* TODO(v0.7 + Arm driver vendor pack): when multiple Ethos-U
     * variants are linked (U55+U85 on E4/E6/E8), the active variant
     * for a given handle is decided by the Vela-compiled model's
     * accelerator-config tag -- not by build-time selection.  Surface
     * a per-handle variant query once the Arm driver pack lands.
     * Today we return the highest-tier variant the build linked,
     * which is the right answer for the headline log line. */
	return kEthosUVariantName;
}

} /* extern "C" */
