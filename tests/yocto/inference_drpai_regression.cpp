/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Regression + compile coverage for src/yocto/inference_drpai.cpp
 * (issue #1747: alongside inference_ort.cpp and inference_deepx.cpp,
 * this backend was compiled by NO PR gate -- all three default OFF, so a
 * change to any of them could ship broken straight into a release).
 *
 * The EdgeCortix MERA2 / DRP-AI TVM runtime is Renesas/EdgeCortix
 * account-gated and only exists on the RZ/V Yocto SDK sysroot, not in
 * CI -- same constraint inference_ort_regression.cpp and
 * inference_deepx_regression.cpp already solve for ORT/DEEPX. This test
 * applies the same technique: compile src/yocto/inference_drpai.cpp
 * directly against tests/yocto/fakes/drpai/, a clean-room stand-in for
 * MeraDrpRuntimeWrapper.h (see that file's own comment) plus a fake
 * linux/drpai.h for the DRP-AI driver uapi struct/ioctl it also needs.
 *
 * Two kinds of test below.  The device-absent tests run against the
 * default fake (no /dev/drpai0).  The multi-model tests (arena
 * placement, serialised Run()) flip drpai_test::g_device_present so the
 * fake linux/drpai.h answers the area ioctl and open() reaches the fake
 * MeraDrpRuntimeWrapper; they need a `tar` that accepts an empty
 * archive (open() extracts the blob with `tar -xf -`).
 *
 * Coverage of the prerequisite path (issue #3179): with the default fake,
 * /dev/drpai0 is absent (ENOENT), so open() returns ALP_ERR_NOSUPPORT
 * before it constructs a MeraDrpRuntimeWrapper.  The same status covers a
 * node or lock file the user may not open and a missing /dev/rgnmm behind a
 * failed LoadModel(); ALP_ERR_IO stays for a broken model.
 * Each case also checks that stderr names the failing path.
 *
 * The real runtime reports errors by throwing (measured on an E1M-V2M103),
 * so the fake can throw from every call (drpai_test::g_throw_at).  Those
 * tests check the status, that nothing is left behind (runtime, arena range,
 * file lock, staging folder in /tmp) and that the next open works.
 *
 * Build with:
 *   cmake -B build -DALP_OS=yocto -DALP_BUILD_TESTS=ON
 *   cmake --build build --target alp_test_inference_drpai_regression
 *   ctest --test-dir build -R alp_test_inference_drpai_regression
 */

#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <glob.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

extern "C" {
#include "alp/inference.h"
}

#include "drpai_arena.h"
#include "drpai_test_seam.h"
#include "inference_handle_internal.h"
#include "test_assert.h"

/* Forward declarations -- mirrors src/yocto/inference_yocto.c's own
 * #if defined(ALP_SDK_USE_DRPAI_V2N) block; this test links
 * inference_drpai.cpp directly rather than through the dispatcher, so it
 * declares the same hook prototypes itself. */
extern "C" {
alp_status_t alp_inference_drpai_open(struct alp_inference *h, const alp_inference_config_t *cfg);
std::size_t  alp_inference_drpai_num_inputs(struct alp_inference *h);
std::size_t  alp_inference_drpai_num_outputs(struct alp_inference *h);
alp_status_t alp_inference_drpai_get_input(struct alp_inference   *h,
                                           std::size_t             index,
                                           alp_inference_tensor_t *out);
alp_status_t alp_inference_drpai_get_output(struct alp_inference   *h,
                                            std::size_t             index,
                                            alp_inference_tensor_t *out);
alp_status_t alp_inference_drpai_invoke(struct alp_inference *h);
void         alp_inference_drpai_close(struct alp_inference *h);
}

namespace
{

const uint8_t          k_dummy_model[4] = { 'D', 'R', 'P', 'a' };
alp_inference_config_t base_cfg()
{
	alp_inference_config_t cfg = {};
	cfg.model_data             = k_dummy_model;
	cfg.model_size             = sizeof(k_dummy_model);
	cfg.format                 = ALP_INFERENCE_MODEL_DRPAI;
	cfg.backend                = ALP_INFERENCE_BACKEND_DRPAI;
	return cfg;
}

/* Test 1: open() rejects a NULL model_data before touching the device
 * (the earliest guard in the function -- host-independent). */
void test_open_rejects_null_model_data()
{
	struct alp_inference   h   = {};
	alp_inference_config_t cfg = base_cfg();
	cfg.model_data             = nullptr;

	alp_status_t rc = alp_inference_drpai_open(&h, &cfg);

	ALP_ASSERT_EQ_INT(rc, ALP_ERR_INVAL);
	ALP_ASSERT_NULL(h.be_state);
}

/* Test 1b: open() rejects a zero model_size the same way. */
void test_open_rejects_zero_model_size()
{
	struct alp_inference   h   = {};
	alp_inference_config_t cfg = base_cfg();
	cfg.model_size             = 0;

	alp_status_t rc = alp_inference_drpai_open(&h, &cfg);

	ALP_ASSERT_EQ_INT(rc, ALP_ERR_INVAL);
	ALP_ASSERT_NULL(h.be_state);
}

/* Run alp_inference_drpai_open() and return what it wrote to stderr. */
std::string
open_capturing_stderr(struct alp_inference *h, const alp_inference_config_t *cfg, alp_status_t *rc)
{
	FILE *tmp = std::tmpfile();
	ALP_ASSERT_TRUE(tmp != nullptr);
	std::fflush(stderr);
	const int saved = ::dup(STDERR_FILENO);
	::dup2(::fileno(tmp), STDERR_FILENO);

	*rc = alp_inference_drpai_open(h, cfg);

	std::fflush(stderr);
	::dup2(saved, STDERR_FILENO);
	::close(saved);
	std::rewind(tmp);
	std::string text;
	char        buf[256];
	size_t      n;
	while ((n = std::fread(buf, 1, sizeof buf, tmp)) > 0) {
		text.append(buf, n);
	}
	std::fclose(tmp);
	return text;
}

bool contains(const std::string &text, const std::string &what)
{
	return text.find(what) != std::string::npos;
}

std::string errno_text(int err)
{
	return "(errno " + std::to_string(err) + ")";
}

/* Test 2: with a well-formed cfg, open() still fails cleanly when
 * /dev/drpai0 is absent (ENOENT): ALP_ERR_NOSUPPORT, no be_state, and the
 * node and errno on stderr (issue #3179). */
void test_open_fails_cleanly_when_device_absent()
{
	struct alp_inference   h   = {};
	alp_inference_config_t cfg = base_cfg();
	alp_status_t           rc  = ALP_OK;

	const std::string log = open_capturing_stderr(&h, &cfg, &rc);

	ALP_ASSERT_EQ_INT(rc, ALP_ERR_NOSUPPORT);
	ALP_ASSERT_NULL(h.be_state);
	ALP_ASSERT_TRUE(contains(log, "missing DRP-AI prerequisite /dev/drpai0"));
	ALP_ASSERT_TRUE(contains(log, errno_text(ENOENT)));
}

/* Test 2b: DRP-AI3 is one unit -- accel_unit_mask 0 (default) and 0x1 pass the
 * mask gate (and then log the absent device); anything else is refused before
 * the device is touched, so nothing is logged about it. */
void test_open_accel_unit_mask_is_zero_or_one()
{
	struct alp_inference   h   = {};
	alp_inference_config_t cfg = base_cfg();

	for (uint32_t mask : { 0x2u, 0x3u, 0x80000000u }) {
		cfg.accel_unit_mask   = mask;
		alp_status_t      rc  = ALP_OK;
		const std::string log = open_capturing_stderr(&h, &cfg, &rc);
		ALP_ASSERT_EQ_INT(rc, ALP_ERR_NOSUPPORT);
		ALP_ASSERT_NULL(h.be_state);
		ALP_ASSERT_TRUE(!contains(log, "/dev/drpai0"));
	}
	for (uint32_t mask : { 0x0u, 0x1u }) {
		cfg.accel_unit_mask   = mask;
		alp_status_t      rc  = ALP_OK;
		const std::string log = open_capturing_stderr(&h, &cfg, &rc);
		ALP_ASSERT_EQ_INT(rc, ALP_ERR_NOSUPPORT);
		ALP_ASSERT_TRUE(contains(log, "/dev/drpai0"));
	}
}

/* An empty tar archive (two zero blocks): what open() stages for the fake. */
const std::vector<uint8_t> k_empty_tar(1024, 0);

alp_inference_config_t tar_cfg()
{
	alp_inference_config_t cfg = base_cfg();
	cfg.model_data             = k_empty_tar.data();
	cfg.model_size             = k_empty_tar.size();
	return cfg;
}

void fake_device(uint64_t model_bytes)
{
	drpai_test::g_device_present = true;
	drpai_test::g_model_bytes    = model_bytes;
	drpai_test::g_cpu_only       = false;
	drpai_test::g_load_starts.clear();
	drpai_test::g_max_in_flight   = 0;
	drpai_test::g_in_flight       = 0;
	drpai_test::g_runs            = 0;
	drpai_test::g_run_block       = false;
	drpai_test::g_overlap_events  = 0;
	drpai_test::g_throw_at        = drpai_test::Site::None;
	drpai_test::g_throw_bad_alloc = false;
	drpai_test::g_throw_text      = "fake runtime error";
	drpai_test::g_check_bundle    = false;
	drpai_test::g_with_tensors    = false;

	drpai_test::g_status_state        = 1; /* DRPAI_STATUS_IDLE */
	drpai_test::g_run_queries         = 0;
	drpai_test::g_fd_outlives_runtime = false;
	drpai_test::g_status_delay_ms     = 0;
}

constexpr uint64_t kMiB = 1ull << 20;

/* Test 2b: open handles get DISJOINT, ordered, 16 MiB-aligned ranges, and a
 * handle that does not fit is refused with ALP_ERR_NOMEM.  Before the arena
 * allocator every handle loaded at the arena base and overwrote the previous
 * one. */
void test_handles_get_disjoint_arena_ranges()
{
	fake_device(64 * kMiB);
	alp_inference_config_t cfg = tar_cfg();
	struct alp_inference   a = {}, b = {};

	ALP_ASSERT_EQ_INT(alp_inference_drpai_open(&a, &cfg), ALP_OK);
	ALP_ASSERT_EQ_INT(alp_inference_drpai_open(&b, &cfg), ALP_OK);
	ALP_ASSERT_EQ_INT((int)drpai_test::g_load_starts.size(), 2);
	ALP_ASSERT_TRUE(drpai_test::g_load_starts[0] == drpai_test::g_area_base);
	ALP_ASSERT_TRUE(drpai_test::g_load_starts[1] == drpai_test::g_area_base + 64 * kMiB);
	ALP_ASSERT_TRUE(drpai_test::g_load_starts[1] % (16 * kMiB) == 0);

	/* 512 MiB - 32 MiB pre-processing reserve = 480 MiB usable; 2 x 64 MiB
	 * used, so 5 more 64 MiB models fit and the 6th does not. */
	struct alp_inference more[6] = {};
	int                  opened  = 0;
	alp_status_t         last    = ALP_OK;
	for (auto &h : more) {
		last = alp_inference_drpai_open(&h, &cfg);
		if (last != ALP_OK) {
			break;
		}
		++opened;
	}
	ALP_ASSERT_EQ_INT(opened, 5);
	ALP_ASSERT_EQ_INT(last, ALP_ERR_NOMEM);
	ALP_ASSERT_NULL(more[opened].be_state); /* failed open left no state */

	for (int i = opened - 1; i >= 0; --i) {
		alp_inference_drpai_close(&more[i]);
	}
	alp_inference_drpai_close(&b);
	alp_inference_drpai_close(&a);
	drpai_test::g_device_present = false;
}

/* Test 2c: a single model larger than the usable arena is refused. */
void test_oversized_model_is_refused()
{
	fake_device(496 * kMiB); /* > 480 MiB usable */
	alp_inference_config_t cfg = tar_cfg();
	struct alp_inference   h   = {};
	ALP_ASSERT_EQ_INT(alp_inference_drpai_open(&h, &cfg), ALP_ERR_NOMEM);
	ALP_ASSERT_NULL(h.be_state);
	drpai_test::g_device_present = false;
}

/* Test 2e: ranges are reclaimed.  LIFO close then reopen reuses the space,
 * and the "swap B while A stays open" cycle repeated far more often than the
 * arena could hold never hits NOMEM. */
void test_closed_ranges_are_reclaimed()
{
	fake_device(64 * kMiB);
	alp_inference_config_t cfg = tar_cfg();
	struct alp_inference   a = {}, b = {}, c = {};

	ALP_ASSERT_EQ_INT(alp_inference_drpai_open(&a, &cfg), ALP_OK);
	ALP_ASSERT_EQ_INT(alp_inference_drpai_open(&b, &cfg), ALP_OK);
	alp_inference_drpai_close(&b); /* LIFO */
	drpai_test::g_load_starts.clear();
	ALP_ASSERT_EQ_INT(alp_inference_drpai_open(&c, &cfg), ALP_OK);
	ALP_ASSERT_TRUE(drpai_test::g_load_starts[0] == drpai_test::g_area_base + 64 * kMiB);
	alp_inference_drpai_close(&c);

	for (int i = 0; i < 40; ++i) { /* 40 x 64 MiB >> 480 MiB */
		struct alp_inference x = {};
		ALP_ASSERT_EQ_INT(alp_inference_drpai_open(&x, &cfg), ALP_OK);
		alp_inference_drpai_close(&x);
	}
	/* Closing the LOWER handle first leaves the upper range live: the cursor
	 * stays above it, then falls back once it closes too. */
	ALP_ASSERT_EQ_INT(alp_inference_drpai_open(&b, &cfg), ALP_OK);
	alp_inference_drpai_close(&a);
	alp_inference_drpai_close(&b);
	drpai_test::g_load_starts.clear();
	ALP_ASSERT_EQ_INT(alp_inference_drpai_open(&a, &cfg), ALP_OK);
	ALP_ASSERT_TRUE(drpai_test::g_load_starts[0] == drpai_test::g_area_base);
	alp_inference_drpai_close(&a);
	drpai_test::g_device_present = false;
}

/* Test 2f: a CPU-only model (GetLastAddress() == 0) opens and uses no arena. */
void test_cpu_only_model_uses_no_arena()
{
	fake_device(64 * kMiB);
	drpai_test::g_cpu_only     = true;
	alp_inference_config_t cfg = tar_cfg();
	struct alp_inference   a = {}, b = {};
	ALP_ASSERT_EQ_INT(alp_inference_drpai_open(&a, &cfg), ALP_OK);
	drpai_test::g_cpu_only = false;
	ALP_ASSERT_EQ_INT(alp_inference_drpai_open(&b, &cfg), ALP_OK);
	ALP_ASSERT_TRUE(drpai_test::g_load_starts[1] == drpai_test::g_area_base);
	alp_inference_drpai_close(&b);
	alp_inference_drpai_close(&a);
	drpai_test::g_device_present = false;
}

/* Test 2g: a driver area that changes under live handles is refused. */
void test_area_change_with_live_handle_is_refused()
{
	fake_device(64 * kMiB);
	alp_inference_config_t cfg = tar_cfg();
	struct alp_inference   a = {}, b = {};
	ALP_ASSERT_EQ_INT(alp_inference_drpai_open(&a, &cfg), ALP_OK);
	const uint64_t old_base = drpai_test::g_area_base;
	drpai_test::g_area_base = old_base + 0x10000000ull;
	ALP_ASSERT_EQ_INT(alp_inference_drpai_open(&b, &cfg), ALP_ERR_NOMEM);
	drpai_test::g_area_base = old_base;
	alp_inference_drpai_close(&a);
	drpai_test::g_device_present = false;
}

/* Point the SDK's lock dir at a private temp dir (the real /run/alp is
 * image-provided and root:drpai-owned).  Done once, from main(). */
char g_tmp_lock_dir[] = "/tmp/alp-drpai-test-XXXXXX";

/* The lock file the SDK uses.  Returns an fd on it (or -1). */
int open_lock_file()
{
	const std::string path = std::string(alp_drpai::g_lock_dir) + "/drpai.lock";
	return ::open(path.c_str(), O_RDWR | O_CLOEXEC);
}

/* True when some other open file description holds the lock (what a second
 * process would see): a non-blocking flock() on our own fd fails EWOULDBLOCK. */
bool lock_is_held_by_others()
{
	int fd = open_lock_file();
	if (fd < 0) {
		return false;
	}
	const bool held = ::flock(fd, LOCK_EX | LOCK_NB) != 0 && errno == EWOULDBLOCK;
	::close(fd); /* also drops the lock if we got it */
	return held;
}

/* Test 2i: one DRP-AI process per board.  The first handle takes a file
 * lock that stays until the LAST handle in the process closes; handles in
 * the same process share it; a lock held elsewhere (a second process -- a
 * flock on another file description behaves the same as a fork()ed child)
 * makes open() return ALP_ERR_BUSY and leaves nothing behind. */
void test_one_drpai_process_per_board()
{
	fake_device(16 * kMiB);
	alp_inference_config_t cfg = tar_cfg();
	struct alp_inference   a = {}, b = {}, other = {};

	ALP_ASSERT_EQ_INT(alp_inference_drpai_open(&a, &cfg), ALP_OK);
	ALP_ASSERT_TRUE(lock_is_held_by_others());
	ALP_ASSERT_EQ_INT(alp_inference_drpai_open(&b, &cfg), ALP_OK); /* same process: fine */
	alp_inference_drpai_close(&a);
	ALP_ASSERT_TRUE(lock_is_held_by_others()); /* b still open */
	alp_inference_drpai_close(&b);
	ALP_ASSERT_TRUE(!lock_is_held_by_others()); /* last close released it */

	/* "Another process" holds the board. */
	int fd = open_lock_file();
	ALP_ASSERT_TRUE(fd >= 0);
	ALP_ASSERT_EQ_INT(::flock(fd, LOCK_EX | LOCK_NB), 0);
	ALP_ASSERT_EQ_INT(alp_inference_drpai_open(&other, &cfg), ALP_ERR_BUSY);
	ALP_ASSERT_NULL(other.be_state);
	::close(fd);

	/* The refused open took nothing: once the other holder is gone it works. */
	ALP_ASSERT_EQ_INT(alp_inference_drpai_open(&other, &cfg), ALP_OK);
	alp_inference_drpai_close(&other);
	ALP_ASSERT_TRUE(!lock_is_held_by_others());
	drpai_test::g_device_present = false;
}

/* Test 2d: invoke() from several threads on several handles never has two
 * Run()s in flight at once (the fake sleeps inside Run() to widen the
 * window; without the process-wide lock the high-water mark reaches >1). */
void test_concurrent_invokes_are_serialised()
{
	fake_device(16 * kMiB);
	alp_inference_config_t cfg  = tar_cfg();
	struct alp_inference   h[3] = {};
	for (auto &x : h) {
		ALP_ASSERT_EQ_INT(alp_inference_drpai_open(&x, &cfg), ALP_OK);
	}

	std::vector<std::thread> th;
	for (auto &x : h) {
		th.emplace_back([&x]() {
			for (int i = 0; i < 10; ++i) {
				(void)alp_inference_drpai_invoke(&x);
			}
		});
	}
	for (auto &t : th) {
		t.join();
	}
	ALP_ASSERT_EQ_INT(drpai_test::g_runs.load(), 30);
	ALP_ASSERT_EQ_INT(drpai_test::g_max_in_flight.load(), 1);

	for (auto &x : h) {
		alp_inference_drpai_close(&x);
	}
	drpai_test::g_device_present = false;
}

/* Test 2i (#2980): Run() is void, so invoke() asks the driver for the job
 * result.  Idle/no error is ALP_OK; a job still in RUN is ALP_ERR_TIMEOUT; a
 * DRP/AIMAC error or a failed status query is ALP_ERR_IO. */
void test_invoke_reports_driver_job_status()
{
	fake_device(64 * kMiB);
	alp_inference_config_t cfg = tar_cfg();
	struct alp_inference   a   = {};
	ALP_ASSERT_EQ_INT(alp_inference_drpai_open(&a, &cfg), ALP_OK);

	ALP_ASSERT_EQ_INT(alp_inference_drpai_invoke(&a), ALP_OK);

	drpai_test::g_status_state       = 2; /* DRPAI_STATUS_RUN */
	drpai_test::g_status_ioctl_errno = EBUSY;
	ALP_ASSERT_EQ_INT(alp_inference_drpai_invoke(&a), ALP_ERR_TIMEOUT);

	drpai_test::g_status_state       = 1;  /* DRPAI_STATUS_IDLE */
	drpai_test::g_status_err         = -1; /* DRPAI_ERRINFO_DRP_ERR */
	drpai_test::g_status_ioctl_errno = EIO;
	ALP_ASSERT_EQ_INT(alp_inference_drpai_invoke(&a), ALP_ERR_IO);

	drpai_test::g_status_err         = 0; /* DRPAI_ERRINFO_SUCCESS */
	drpai_test::g_status_ioctl_errno = ENOTTY;
	ALP_ASSERT_EQ_INT(alp_inference_drpai_invoke(&a), ALP_ERR_IO);

	drpai_test::g_status_ioctl_errno = ETIMEDOUT;
	ALP_ASSERT_EQ_INT(alp_inference_drpai_invoke(&a), ALP_ERR_TIMEOUT);
	drpai_test::g_status_ioctl_errno = EINPROGRESS;
	ALP_ASSERT_EQ_INT(alp_inference_drpai_invoke(&a), ALP_ERR_BUSY);

	drpai_test::g_status_ioctl_errno = 0;
	drpai_test::g_status_err         = -3; /* suspend/reset: any recorded error */
	ALP_ASSERT_EQ_INT(alp_inference_drpai_invoke(&a), ALP_ERR_IO);
	drpai_test::g_status_err = 0;

	drpai_test::g_status_open_errno = ETIMEDOUT;
	ALP_ASSERT_EQ_INT(alp_inference_drpai_invoke(&a), ALP_ERR_TIMEOUT);
	drpai_test::g_status_open_errno = EACCES;
	ALP_ASSERT_EQ_INT(alp_inference_drpai_invoke(&a), ALP_ERR_IO);
	drpai_test::g_status_open_errno = 0;

	/* No runtime fd: our open would be the driver's first (init + resets),
	 * so nothing is opened or queried and even a bad status reads ALP_OK. */
	drpai_test::g_runtime_fd_held = false;
	drpai_test::g_status_err      = -1;
	const int opens_before        = drpai_test::g_status_opens;
	ALP_ASSERT_EQ_INT(alp_inference_drpai_invoke(&a), ALP_OK);
	ALP_ASSERT_EQ_INT(drpai_test::g_status_opens, opens_before);
	drpai_test::g_runtime_fd_held = true;
	drpai_test::g_status_err      = 0;

	ALP_ASSERT_EQ_INT(alp_inference_drpai_invoke(&a), ALP_OK);

	alp_inference_drpai_close(&a);
	drpai_test::g_device_present = false;
}

/* Test 2h: open() and close() of one handle wait for another handle's job:
 * the model load and the runtime teardown touch the device, which runs one
 * job at a time.  A job is held open on handle A; B is opened and C closed
 * from other threads and neither may finish (nor touch the device) until
 * A's Run() returns. */
void test_open_and_close_wait_for_a_running_job()
{
	fake_device(64 * kMiB);
	alp_inference_config_t cfg = tar_cfg();
	struct alp_inference   a = {}, b = {}, c = {};
	ALP_ASSERT_EQ_INT(alp_inference_drpai_open(&a, &cfg), ALP_OK);
	ALP_ASSERT_EQ_INT(alp_inference_drpai_open(&c, &cfg), ALP_OK);

	drpai_test::g_run_block = true;
	std::thread run_a([&a]() { (void)alp_inference_drpai_invoke(&a); });
	while (drpai_test::g_in_flight.load() == 0) { /* A is inside Run() */
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}

	std::atomic<int> opened{ 0 }, closed{ 0 };
	alp_status_t     open_rc = ALP_ERR_IO;
	std::thread      open_b([&]() {
		open_rc = alp_inference_drpai_open(&b, &cfg);
		opened  = 1;
	});
	std::thread      close_c([&]() {
		alp_inference_drpai_close(&c);
		closed = 1;
	});
	std::this_thread::sleep_for(std::chrono::milliseconds(100));
	ALP_ASSERT_EQ_INT(opened.load(), 0); /* still waiting for A's job */
	ALP_ASSERT_EQ_INT(closed.load(), 0);

	drpai_test::g_run_block = false;
	run_a.join();
	open_b.join();
	close_c.join();
	ALP_ASSERT_EQ_INT(open_rc, ALP_OK);
	ALP_ASSERT_EQ_INT(drpai_test::g_overlap_events.load(), 0);

	alp_inference_drpai_close(&b);
	alp_inference_drpai_close(&a);
	drpai_test::g_device_present = false;
}

/* Test 3: num_inputs()/num_outputs() on a never-opened handle report 0,
 * not a crash on a NULL be_state. */
void test_num_inputs_outputs_zero_when_not_open()
{
	struct alp_inference h = {};

	ALP_ASSERT_EQ_INT(alp_inference_drpai_num_inputs(&h), 0);
	ALP_ASSERT_EQ_INT(alp_inference_drpai_num_outputs(&h), 0);
}

/* Test 4: get_input()/get_output() on a never-opened handle report
 * ALP_ERR_NOT_READY, not a NULL-deref. */
void test_get_input_output_not_ready_when_not_open()
{
	struct alp_inference   h   = {};
	alp_inference_tensor_t out = {};

	ALP_ASSERT_EQ_INT(alp_inference_drpai_get_input(&h, 0, &out), ALP_ERR_NOT_READY);
	ALP_ASSERT_EQ_INT(alp_inference_drpai_get_output(&h, 0, &out), ALP_ERR_NOT_READY);
}

/* Test 5: invoke() on a never-opened handle reports ALP_ERR_NOT_READY. */
void test_invoke_not_ready_when_not_open()
{
	struct alp_inference h = {};

	ALP_ASSERT_EQ_INT(alp_inference_drpai_invoke(&h), ALP_ERR_NOT_READY);
}

/* Test 6: close() on a never-opened (be_state == NULL) handle is a
 * no-op, not a crash. */
void test_close_on_null_state_is_noop()
{
	struct alp_inference h = {};

	alp_inference_drpai_close(&h);

	ALP_ASSERT_NULL(h.be_state);
}

} /* namespace */

/* Test 2j: an unopenable lock file fails the open (ALP_ERR_NOSUPPORT, with
 * the path on stderr) instead of falling back to another path, where a second
 * process could lock a different file and break the one-process-per-board
 * rule.  An errno that is not "missing or not permitted" stays ALP_ERR_IO. */
void test_unopenable_lock_fails_open()
{
	fake_device(16 * kMiB);
	alp_inference_config_t cfg   = tar_cfg();
	struct alp_inference   inf   = {};
	const char            *saved = alp_drpai::g_lock_dir;
	alp_status_t           rc    = ALP_OK;

	alp_drpai::g_lock_dir = "/nonexistent-alp-lock-dir";
	std::string log       = open_capturing_stderr(&inf, &cfg, &rc);
	ALP_ASSERT_EQ_INT(rc, ALP_ERR_NOSUPPORT);
	ALP_ASSERT_NULL(inf.be_state);
	ALP_ASSERT_TRUE(
	    contains(log, "missing DRP-AI prerequisite /nonexistent-alp-lock-dir/drpai.lock"));
	ALP_ASSERT_TRUE(contains(log, errno_text(ENOENT)));

	alp_drpai::g_lock_dir = "/dev/null"; /* not a directory: ENOTDIR */
	log                   = open_capturing_stderr(&inf, &cfg, &rc);
	ALP_ASSERT_EQ_INT(rc, ALP_ERR_IO);
	ALP_ASSERT_TRUE(contains(log, "cannot use /dev/null/drpai.lock"));
	ALP_ASSERT_TRUE(contains(log, errno_text(ENOTDIR)));
	alp_drpai::g_lock_dir = saved;

	ALP_ASSERT_EQ_INT(alp_inference_drpai_open(&inf, &cfg), ALP_OK); /* nothing leaked */
	alp_inference_drpai_close(&inf);
	drpai_test::g_device_present = false;
}

/* Test 2k (issue #3179): errno of the /dev/drpai0 open -> status.  A driver
 * or permission problem is a missing prerequisite, a contended driver keeps
 * its retryable status and is not logged, anything else is ALP_ERR_IO. */
void test_driver_open_errno_maps_to_status()
{
	const struct {
		int          err;
		alp_status_t want;
		bool         logged;
	} cases[] = {
		{ EACCES, ALP_ERR_NOSUPPORT, true }, /* user not in the drpai group */
		{ EPERM, ALP_ERR_NOSUPPORT, true },    { ENODEV, ALP_ERR_NOSUPPORT, true },
		{ ENXIO, ALP_ERR_NOSUPPORT, true },    { EIO, ALP_ERR_IO, true },
		{ ETIMEDOUT, ALP_ERR_TIMEOUT, false }, { EINPROGRESS, ALP_ERR_BUSY, false },
	};
	fake_device(16 * kMiB);
	alp_inference_config_t cfg = tar_cfg();
	for (const auto &c : cases) {
		struct alp_inference h          = {};
		alp_status_t         rc         = ALP_OK;
		drpai_test::g_status_open_errno = c.err;
		const std::string log           = open_capturing_stderr(&h, &cfg, &rc);
		ALP_ASSERT_EQ_INT(rc, c.want);
		ALP_ASSERT_NULL(h.be_state);
		ALP_ASSERT_TRUE(contains(log, "/dev/drpai0") == c.logged);
		ALP_ASSERT_TRUE(contains(log, errno_text(c.err)) == c.logged);
	}
	drpai_test::g_status_open_errno = 0;
	drpai_test::g_device_present    = false;
}

constexpr const char *kNoNode = "/nonexistent-alp-rgnmm";

/* Memory-manager nodes for one test: "/dev/null" stands for a usable node. */
struct MmngrNodes {
	MmngrNodes(const char *node, const char *buf_node)
	    : saved_node(alp_drpai::g_mmngr_node), saved_buf_node(alp_drpai::g_mmngr_buf_node)
	{
		alp_drpai::g_mmngr_node     = node;
		alp_drpai::g_mmngr_buf_node = buf_node;
	}
	~MmngrNodes()
	{
		alp_drpai::g_mmngr_node     = saved_node;
		alp_drpai::g_mmngr_buf_node = saved_buf_node;
	}
	const char *saved_node;
	const char *saved_buf_node;
};

/* Staging folders in /tmp (mkdtemp: six characters after the prefix). */
std::vector<std::string> staging_folders()
{
	glob_t                   g = {};
	std::vector<std::string> out;
	if (::glob("/tmp/alp-drpai-??????", 0, nullptr, &g) == 0) {
		out.assign(g.gl_pathv, g.gl_pathv + g.gl_pathc);
	}
	::globfree(&g);
	return out;
}

/* A failed open() or a close() left nothing behind: no runtime, no arena
 * range, no file lock, no staging folder beyond those in @p before. */
void assert_nothing_leaked(const std::vector<std::string> &before)
{
	ALP_ASSERT_EQ_INT(drpai_test::g_runtimes.load(), 0);
	ALP_ASSERT_EQ_INT(alp_drpai::arena().live(), 0);
	ALP_ASSERT_TRUE(!lock_is_held_by_others());
	ALP_ASSERT_TRUE(staging_folders() == before);
}

/* open() fails with @p want and leaves nothing behind.  Returns the log. */
std::string assert_open_fails(const alp_inference_config_t &cfg, alp_status_t want)
{
	const std::vector<std::string> before = staging_folders();
	struct alp_inference           h      = {};
	alp_status_t                   rc     = ALP_OK;
	const std::string              log    = open_capturing_stderr(&h, &cfg, &rc);
	ALP_ASSERT_EQ_INT(rc, want);
	ALP_ASSERT_NULL(h.be_state);
	assert_nothing_leaked(before);
	return log;
}

/* open() + invoke() + close() work: an earlier failure did no lasting harm. */
void assert_healthy_cycle(const alp_inference_config_t &cfg)
{
	const std::vector<std::string> before = staging_folders();
	struct alp_inference           h      = {};
	drpai_test::g_load_starts.clear();
	ALP_ASSERT_EQ_INT(alp_inference_drpai_open(&h, &cfg), ALP_OK);
	ALP_ASSERT_EQ_INT(drpai_test::g_load_starts.size(), 1);
	ALP_ASSERT_TRUE(!drpai_test::g_load_starts.empty() &&
	                drpai_test::g_load_starts[0] == drpai_test::g_area_base);
	ALP_ASSERT_EQ_INT(alp_inference_drpai_invoke(&h), ALP_OK);
	alp_inference_drpai_close(&h);
	assert_nothing_leaked(before);
}

int count(const std::string &text, const std::string &what)
{
	int n = 0;
	for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + 1)) {
		++n;
	}
	return n;
}

/* Append one ustar member to @p tar; a @p name ending in '/' is a folder. */
void tar_add(std::vector<uint8_t> &tar,
             const std::string    &name,
             unsigned              mode,
             unsigned              uid,
             const std::string    &body = "")
{
	char hdr[512] = {};
	std::snprintf(hdr, 100, "%s", name.c_str());
	std::snprintf(hdr + 100, 8, "%07o", mode);
	std::snprintf(hdr + 108, 8, "%07o", uid);
	std::snprintf(hdr + 116, 8, "%07o", uid);
	std::snprintf(hdr + 124, 12, "%011o", static_cast<unsigned>(body.size()));
	std::snprintf(hdr + 136, 12, "%011o", 0u);
	hdr[156] = name.back() == '/' ? '5' : '0';
	std::memcpy(hdr + 257, "ustar\00000", 8);
	std::memset(hdr + 148, ' ', 8);
	unsigned sum = 0;
	for (char c : hdr) {
		sum += static_cast<unsigned char>(c);
	}
	std::snprintf(hdr + 148, 8, "%06o", sum);
	tar.insert(tar.end(), hdr, hdr + sizeof hdr);
	tar.insert(tar.end(), body.begin(), body.end());
	tar.resize((tar.size() + 511u) / 512u * 512u, 0);
}

/* End the archive and point a config at it.  @p tar must outlive the config. */
alp_inference_config_t tar_finish(std::vector<uint8_t> &tar)
{
	tar.resize(tar.size() + 1024u, 0);
	alp_inference_config_t cfg = base_cfg();
	cfg.model_data             = tar.data();
	cfg.model_size             = tar.size();
	return cfg;
}

/* Test 2l (issue #3179): LoadModel() returns a bare false.  Without
 * /dev/rgnmm that is ALP_ERR_NOSUPPORT naming the node; with it, it is a model
 * problem, ALP_ERR_IO.  A missing node alone does not refuse a model that
 * loads. */
void test_load_failure_names_missing_mmngr_node()
{
	fake_device(16 * kMiB);
	const alp_inference_config_t cfg = tar_cfg();
	{
		MmngrNodes nodes(kNoNode, "/dev/null");
		drpai_test::g_load_fails = true;
		const std::string log    = assert_open_fails(cfg, ALP_ERR_NOSUPPORT);
		ALP_ASSERT_TRUE(contains(log, std::string("missing DRP-AI prerequisite ") + kNoNode));
		ALP_ASSERT_TRUE(contains(log, errno_text(ENOENT)));

		drpai_test::g_load_fails = false;
		assert_healthy_cycle(cfg);
	}
	MmngrNodes nodes("/dev/null", "/dev/null");
	drpai_test::g_load_fails = true;
	const std::string log    = assert_open_fails(cfg, ALP_ERR_IO);
	ALP_ASSERT_TRUE(contains(log, "LoadModel failed"));
	ALP_ASSERT_TRUE(!contains(log, "missing DRP-AI prerequisite"));
	ALP_ASSERT_TRUE(!contains(log, "note:"));

	drpai_test::g_load_fails     = false;
	drpai_test::g_device_present = false;
}

/* Test 2m: the runtime can load a model without /dev/rgnmmbuf, so a missing
 * one must not turn another load failure into a missing prerequisite.  It is
 * only noted in the log. */
void test_missing_rgnmmbuf_does_not_explain_a_load_failure()
{
	fake_device(16 * kMiB);
	const alp_inference_config_t cfg = tar_cfg();
	MmngrNodes                   nodes("/dev/null", "/nonexistent-alp-rgnmmbuf");

	drpai_test::g_load_fails = true;
	const std::string log    = assert_open_fails(cfg, ALP_ERR_IO);
	ALP_ASSERT_TRUE(!contains(log, "missing DRP-AI prerequisite"));
	ALP_ASSERT_TRUE(contains(log, "note: /nonexistent-alp-rgnmmbuf is not accessible"));

	drpai_test::g_load_fails = false;
	assert_healthy_cycle(cfg);
	drpai_test::g_device_present = false;
}

/* Test 2n: without /dev/rgnmm the real runtime throws from LoadModel().  Same
 * status and log line as for `return false`, the exception's text once, and
 * the next open works. */
void test_load_throw_names_missing_mmngr_node()
{
	fake_device(16 * kMiB);
	const alp_inference_config_t cfg = tar_cfg();
	MmngrNodes                   nodes(kNoNode, "/dev/null");

	drpai_test::g_throw_at   = drpai_test::Site::LoadModel;
	drpai_test::g_throw_text = "MMNGR allocated failed";
	const std::string log    = assert_open_fails(cfg, ALP_ERR_NOSUPPORT);
	ALP_ASSERT_TRUE(contains(log, std::string("missing DRP-AI prerequisite ") + kNoNode));
	ALP_ASSERT_TRUE(contains(log, errno_text(ENOENT)));
	ALP_ASSERT_EQ_INT(count(log, "MMNGR allocated failed"), 1);

	drpai_test::g_throw_at = drpai_test::Site::None;
	assert_healthy_cycle(cfg);
	drpai_test::g_device_present = false;
}

/* Test 2o: a broken bundle makes the real runtime throw.  An archive without a
 * model, with a cut-off deploy.json or without deploy.so is ALP_ERR_IO, like
 * bytes that are no archive at all; a complete one then opens. */
void test_broken_bundle_is_io_error()
{
	fake_device(16 * kMiB);
	drpai_test::g_check_bundle = true;
	MmngrNodes        nodes("/dev/null", "/dev/null");
	const std::string json = "{\"nodes\": []}";

	std::vector<uint8_t> no_model, cut_json, no_so, good;
	tar_add(no_model, "readme.txt", 0644, 0, "no model here");
	tar_add(cut_json, "deploy.json", 0644, 0, json.substr(0, json.size() / 2));
	tar_add(cut_json, "deploy.so", 0755, 0, "x");
	tar_add(no_so, "deploy.json", 0644, 0, json);
	tar_add(good, "deploy.json", 0644, 0, json);
	tar_add(good, "deploy.so", 0755, 0, "x");

	for (std::vector<uint8_t> *tar : { &no_model, &cut_json, &no_so }) {
		const std::string log = assert_open_fails(tar_finish(*tar), ALP_ERR_IO);
		ALP_ASSERT_EQ_INT(count(log, "fake runtime: broken model bundle"), 1);
		ALP_ASSERT_TRUE(contains(
		    log, "LoadModel failed: check the model bundle and the runtime message above\n"));
		ALP_ASSERT_TRUE(!contains(log, "accessible")); /* no claim about the nodes */
		ALP_ASSERT_TRUE(!contains(log, "missing DRP-AI prerequisite"));
	}
	(void)assert_open_fails(base_cfg(), ALP_ERR_IO); /* four bytes, no archive */

	assert_healthy_cycle(tar_finish(good));
	drpai_test::g_device_present = false;
}

/* Test 2p: an exception from the runtime's constructor takes the same
 * prerequisite check, and does not blame the model. */
void test_constructor_throw_fails_open()
{
	fake_device(16 * kMiB);
	const alp_inference_config_t cfg = tar_cfg();
	drpai_test::g_throw_at           = drpai_test::Site::Constructor;
	{
		MmngrNodes        nodes(kNoNode, "/dev/null");
		const std::string log = assert_open_fails(cfg, ALP_ERR_NOSUPPORT);
		ALP_ASSERT_TRUE(contains(log, std::string("missing DRP-AI prerequisite ") + kNoNode));
	}
	MmngrNodes        nodes("/dev/null", "/dev/null");
	const std::string log = assert_open_fails(cfg, ALP_ERR_IO);
	ALP_ASSERT_TRUE(!contains(log, "model bundle"));

	drpai_test::g_throw_at = drpai_test::Site::None;
	assert_healthy_cycle(cfg);
	drpai_test::g_device_present = false;
}

/* Test 2q: std::bad_alloc is ALP_ERR_NOMEM wherever open() meets it, also with
 * /dev/rgnmm missing. */
void test_bad_alloc_in_open_is_nomem()
{
	fake_device(16 * kMiB);
	const alp_inference_config_t cfg = tar_cfg();
	MmngrNodes                   nodes(kNoNode, "/dev/null");
	drpai_test::g_throw_bad_alloc = true;
	for (drpai_test::Site site : { drpai_test::Site::Constructor,
	                               drpai_test::Site::LoadModel,
	                               drpai_test::Site::LastAddress,
	                               drpai_test::Site::InputInfo }) {
		drpai_test::g_throw_at = site;
		const std::string log  = assert_open_fails(cfg, ALP_ERR_NOMEM);
		ALP_ASSERT_TRUE(!contains(log, "missing DRP-AI prerequisite"));
	}
	drpai_test::g_throw_at = drpai_test::Site::None;
	assert_healthy_cycle(cfg);
	drpai_test::g_device_present = false;
}

/* Test 2r: a query that throws after the model is loaded fails the open and
 * gives the model's arena range back. */
void test_query_throw_after_load_fails_open()
{
	fake_device(16 * kMiB);
	const alp_inference_config_t cfg = tar_cfg();
	for (drpai_test::Site site : { drpai_test::Site::LastAddress,
	                               drpai_test::Site::InputInfo,
	                               drpai_test::Site::OutputInfo }) {
		drpai_test::g_throw_at = site;
		(void)assert_open_fails(cfg, ALP_ERR_IO);
	}
	drpai_test::g_throw_at = drpai_test::Site::None;
	assert_healthy_cycle(cfg);
	drpai_test::g_device_present = false;
}

/* Test 2s: after an exception from SetInput() or Run() the handle is out of
 * use -- ALP_ERR_NOT_READY without touching the runtime -- while another
 * handle keeps working, and closing and reopening recovers. */
void test_invoke_throw_retires_the_handle()
{
	const struct {
		drpai_test::Site site;
		bool             bad_alloc;
		alp_status_t     want;
	} cases[] = {
		{ drpai_test::Site::SetInput, false, ALP_ERR_IO },
		{ drpai_test::Site::Run, false, ALP_ERR_IO },
		{ drpai_test::Site::Run, true, ALP_ERR_NOMEM },
	};
	fake_device(16 * kMiB);
	drpai_test::g_with_tensors              = true;
	const alp_inference_config_t   cfg      = tar_cfg();
	const std::vector<std::string> before   = staging_folders();
	alp_inference_tensor_t         out      = {};
	struct alp_inference           survivor = {};
	ALP_ASSERT_EQ_INT(alp_inference_drpai_open(&survivor, &cfg), ALP_OK);

	for (const auto &c : cases) {
		struct alp_inference h = {};
		ALP_ASSERT_EQ_INT(alp_inference_drpai_open(&h, &cfg), ALP_OK);
		drpai_test::g_throw_at        = c.site;
		drpai_test::g_throw_bad_alloc = c.bad_alloc;
		ALP_ASSERT_EQ_INT(alp_inference_drpai_invoke(&h), c.want);
		drpai_test::g_throw_at = drpai_test::Site::None;

		const int runs = drpai_test::g_runs.load();
		ALP_ASSERT_EQ_INT(alp_inference_drpai_invoke(&h), ALP_ERR_NOT_READY);
		ALP_ASSERT_EQ_INT(drpai_test::g_runs.load(), runs);
		ALP_ASSERT_EQ_INT(alp_inference_drpai_get_output(&h, 0, &out), ALP_ERR_NOT_READY);

		ALP_ASSERT_EQ_INT(alp_inference_drpai_invoke(&survivor), ALP_OK);
		ALP_ASSERT_EQ_INT(alp_inference_drpai_get_output(&survivor, 0, &out), ALP_OK);
		alp_inference_drpai_close(&h);
	}
	alp_inference_drpai_close(&survivor);
	assert_nothing_leaked(before);
	assert_healthy_cycle(cfg);
	drpai_test::g_device_present = false;
}

/* How an invoke() can leave its job running on the NPU. */
enum class Left { ByThrow, ByTimeout };

/* Open @p h, let its invoke() fail with the job still in RUN, and return the
 * address the model was loaded at. */
uint64_t leave_job_running(struct alp_inference *h, const alp_inference_config_t &cfg, Left how)
{
	drpai_test::g_load_starts.clear();
	ALP_ASSERT_EQ_INT(alp_inference_drpai_open(h, &cfg), ALP_OK);
	const uint64_t start = drpai_test::g_load_starts.empty() ? 0 : drpai_test::g_load_starts[0];

	drpai_test::g_status_state = 2; /* DRPAI_STATUS_RUN */
	if (how == Left::ByThrow) {
		drpai_test::g_throw_at = drpai_test::Site::Run;
	}
	ALP_ASSERT_EQ_INT(alp_inference_drpai_invoke(h),
	                  how == Left::ByThrow ? ALP_ERR_IO : ALP_ERR_TIMEOUT);
	drpai_test::g_throw_at = drpai_test::Site::None;
	return start;
}

/* Open @p h and return the address its model was loaded at. */
uint64_t open_start(struct alp_inference *h, const alp_inference_config_t &cfg)
{
	drpai_test::g_load_starts.clear();
	ALP_ASSERT_EQ_INT(alp_inference_drpai_open(h, &cfg), ALP_OK);
	return drpai_test::g_load_starts.empty() ? 0 : drpai_test::g_load_starts[0];
}

/* Test 2s1: a job that is still running when its handle closes keeps its arena
 * range while another handle is open: the next model must not load there.
 * Once the driver reports the device idle, the next open() reuses the range. */
void test_running_job_keeps_its_arena_range()
{
	for (Left how : { Left::ByThrow, Left::ByTimeout }) {
		fake_device(16 * kMiB);
		const alp_inference_config_t   cfg    = tar_cfg();
		const std::vector<std::string> before = staging_folders();
		struct alp_inference           other = {}, h = {}, next = {};
		ALP_ASSERT_EQ_INT(alp_inference_drpai_open(&other, &cfg), ALP_OK);
		const uint64_t old_start = leave_job_running(&h, cfg, how);

		const auto t0 = std::chrono::steady_clock::now();
		alp_inference_drpai_close(&h);
		ALP_ASSERT_TRUE(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(1));
		ALP_ASSERT_NULL(h.be_state);

		ALP_ASSERT_EQ_INT(alp_drpai::arena().live(), 2); /* other + the reserved range */
		ALP_ASSERT_TRUE(open_start(&next, cfg) >= old_start + 16 * kMiB);
		alp_inference_drpai_close(&next);

		drpai_test::g_status_state = 1; /* the job has ended */
		ALP_ASSERT_TRUE(open_start(&next, cfg) == old_start);
		alp_inference_drpai_close(&next);
		alp_inference_drpai_close(&other);
		assert_nothing_leaked(before);
	}
	drpai_test::g_device_present = false;
}

/* Test 2s2: a job that ends within close()'s short wait keeps nothing. */
void test_job_that_ends_during_close_frees_its_range()
{
	for (Left how : { Left::ByThrow, Left::ByTimeout }) {
		fake_device(16 * kMiB);
		const alp_inference_config_t cfg   = tar_cfg();
		struct alp_inference         other = {}, h = {}, next = {};
		ALP_ASSERT_EQ_INT(alp_inference_drpai_open(&other, &cfg), ALP_OK);
		const uint64_t old_start = leave_job_running(&h, cfg, how);

		drpai_test::g_status_state = 1; /* idle after three more queries */
		drpai_test::g_run_queries  = 3;
		alp_inference_drpai_close(&h);
		ALP_ASSERT_EQ_INT(drpai_test::g_run_queries, 0);
		ALP_ASSERT_EQ_INT(alp_drpai::arena().live(), 1);
		ALP_ASSERT_TRUE(open_start(&next, cfg) == old_start);
		alp_inference_drpai_close(&next);
		alp_inference_drpai_close(&other);
	}
	drpai_test::g_device_present = false;
}

/* Test 2s3: a driver that does not answer counts as "still running". */
void test_unanswered_status_query_keeps_the_range()
{
	fake_device(16 * kMiB);
	const alp_inference_config_t cfg   = tar_cfg();
	struct alp_inference         other = {}, h = {}, next = {};
	ALP_ASSERT_EQ_INT(alp_inference_drpai_open(&other, &cfg), ALP_OK);
	const uint64_t old_start = leave_job_running(&h, cfg, Left::ByThrow);

	drpai_test::g_status_state      = 1;
	drpai_test::g_status_open_errno = ETIMEDOUT;
	alp_inference_drpai_close(&h);
	drpai_test::g_status_open_errno = 0;
	ALP_ASSERT_EQ_INT(alp_drpai::arena().live(), 2);

	ALP_ASSERT_TRUE(open_start(&next, cfg) == old_start); /* it answers again: idle */
	alp_inference_drpai_close(&next);
	alp_inference_drpai_close(&other);
	drpai_test::g_device_present = false;
}

/* Test 2s3b: the 100 ms of close() are time, not a number of queries.  With
 * 60 ms per query only the ones at 0 ms and 70 ms start before the deadline. */
void test_slow_status_queries_do_not_stretch_close()
{
	fake_device(16 * kMiB);
	const alp_inference_config_t cfg   = tar_cfg();
	struct alp_inference         other = {}, h = {};
	ALP_ASSERT_EQ_INT(alp_inference_drpai_open(&other, &cfg), ALP_OK);
	(void)leave_job_running(&h, cfg, Left::ByThrow);

	drpai_test::g_status_delay_ms = 60;
	drpai_test::g_status_opens    = 0;
	alp_inference_drpai_close(&h);
	ALP_ASSERT_TRUE(drpai_test::g_status_opens >= 1 && drpai_test::g_status_opens <= 2);
	ALP_ASSERT_EQ_INT(alp_drpai::arena().live(), 2);

	drpai_test::g_status_delay_ms = 0;
	alp_inference_drpai_close(&other);
	drpai_test::g_device_present = false;
}

/* Test 2s4: the last close() ends with the runtime's fd gone, so the driver
 * has reset the device: everything is released, whatever ran before. */
void test_last_close_releases_a_reserved_range()
{
	for (Left how : { Left::ByThrow, Left::ByTimeout }) {
		fake_device(16 * kMiB);
		const alp_inference_config_t   cfg    = tar_cfg();
		const std::vector<std::string> before = staging_folders();
		struct alp_inference           other = {}, h = {};
		ALP_ASSERT_EQ_INT(alp_inference_drpai_open(&other, &cfg), ALP_OK);
		(void)leave_job_running(&h, cfg, how);
		alp_inference_drpai_close(&h);
		ALP_ASSERT_EQ_INT(alp_drpai::arena().live(), 2);
		alp_inference_drpai_close(&other);
		assert_nothing_leaked(before);

		/* The same with a single handle. */
		drpai_test::g_status_state = 1;
		(void)leave_job_running(&h, cfg, how);
		alp_inference_drpai_close(&h);
		assert_nothing_leaked(before);

		drpai_test::g_status_state = 1;
		assert_healthy_cycle(cfg);
	}
	drpai_test::g_device_present = false;
}

/* Test 2s5: if the runtime keeps its fd after the last close(), nothing resets
 * the device.  The file lock then stays, so that no other process loads a model
 * over the running job, and goes once the device is idle. */
void test_running_job_keeps_the_process_lock()
{
	fake_device(16 * kMiB);
	drpai_test::g_fd_outlives_runtime     = true;
	const alp_inference_config_t   cfg    = tar_cfg();
	const std::vector<std::string> before = staging_folders();
	struct alp_inference           h = {}, next = {};
	const uint64_t                 old_start = leave_job_running(&h, cfg, Left::ByThrow);
	alp_inference_drpai_close(&h);
	ALP_ASSERT_EQ_INT(drpai_test::g_runtimes.load(), 0);
	ALP_ASSERT_TRUE(lock_is_held_by_others());

	ALP_ASSERT_TRUE(open_start(&next, cfg) >= old_start + 16 * kMiB);
	alp_inference_drpai_close(&next);
	ALP_ASSERT_TRUE(lock_is_held_by_others()); /* the job still runs */

	drpai_test::g_status_state = 1;
	ALP_ASSERT_TRUE(open_start(&next, cfg) == old_start);
	alp_inference_drpai_close(&next);
	assert_nothing_leaked(before);
	drpai_test::g_device_present = false;
}

/* Test 2t: GetOutput() only reads, so an exception there fails that call and
 * leaves the handle usable. */
void test_get_output_throw_is_reported()
{
	fake_device(16 * kMiB);
	drpai_test::g_with_tensors       = true;
	const alp_inference_config_t cfg = tar_cfg();
	struct alp_inference         h   = {};
	alp_inference_tensor_t       out = {};
	ALP_ASSERT_EQ_INT(alp_inference_drpai_open(&h, &cfg), ALP_OK);

	drpai_test::g_throw_at = drpai_test::Site::GetOutput;
	ALP_ASSERT_EQ_INT(alp_inference_drpai_get_output(&h, 0, &out), ALP_ERR_IO);
	drpai_test::g_throw_bad_alloc = true;
	ALP_ASSERT_EQ_INT(alp_inference_drpai_get_output(&h, 0, &out), ALP_ERR_NOMEM);
	drpai_test::g_throw_at = drpai_test::Site::None;
	ALP_ASSERT_EQ_INT(alp_inference_drpai_invoke(&h), ALP_OK);
	ALP_ASSERT_EQ_INT(alp_inference_drpai_get_output(&h, 0, &out), ALP_OK);

	alp_inference_drpai_close(&h);
	drpai_test::g_device_present = false;
}

/* Test 2u: a throwing teardown does not leave close(), nor a failed open(),
 * and everything the SDK holds is still released.  (This needs a destructor
 * that may throw, as the fake's does; see its comment.) */
void test_teardown_throw_is_contained()
{
	fake_device(16 * kMiB);
	const alp_inference_config_t   cfg    = tar_cfg();
	const std::vector<std::string> before = staging_folders();
	struct alp_inference           h      = {};
	ALP_ASSERT_EQ_INT(alp_inference_drpai_open(&h, &cfg), ALP_OK);
	drpai_test::g_throw_at = drpai_test::Site::Destructor;
	alp_inference_drpai_close(&h);
	ALP_ASSERT_NULL(h.be_state);
	assert_nothing_leaked(before);

	drpai_test::g_load_fails = true;
	{
		MmngrNodes nodes("/dev/null", "/dev/null");
		(void)assert_open_fails(cfg, ALP_ERR_IO);
	}
	drpai_test::g_load_fails = false;

	drpai_test::g_throw_at = drpai_test::Site::None;
	assert_healthy_cycle(cfg);
	drpai_test::g_device_present = false;
}

/* Test 2v: the staging folder stays private (0700, owned by this process) when
 * the archive has a `./` entry with another mode and owner, and it is removed
 * even when the archive holds a read-only folder. */
void test_staging_folder_stays_private()
{
	fake_device(16 * kMiB);
	std::vector<uint8_t> tar;
	tar_add(tar, "./", 0777, 12345);
	tar_add(tar, "./deploy.json", 0666, 12345, "{}");
	tar_add(tar, "./preprocess/", 0555, 12345);
	tar_add(tar, "./preprocess/a.bin", 0444, 12345, "a");
	const alp_inference_config_t cfg = tar_finish(tar);

	drpai_test::g_model_dir_stat  = {};
	drpai_test::g_parent_dir_stat = {};
	assert_healthy_cycle(cfg);
	for (const struct stat &sb : { drpai_test::g_model_dir_stat, drpai_test::g_parent_dir_stat }) {
		ALP_ASSERT_EQ_INT(sb.st_mode & 0777, 0700);
		ALP_ASSERT_EQ_INT(sb.st_uid, ::geteuid());
	}
	drpai_test::g_device_present = false;
}

/* Test 2w: a staging folder that is not private after the extraction is
 * refused before the runtime sees it.  A stand-in `tar` opens up the folder. */
void test_open_staging_folder_is_refused()
{
	fake_device(16 * kMiB);
	const alp_inference_config_t cfg    = tar_cfg();
	const std::string            bin    = std::string(g_tmp_lock_dir) + "/bin";
	const std::string            script = bin + "/tar";
	ALP_ASSERT_EQ_INT(::mkdir(bin.c_str(), 0700), 0);
	FILE *f = std::fopen(script.c_str(), "w");
	ALP_ASSERT_TRUE(f != nullptr);
	std::fputs("#!/bin/sh\n"
	           "cat >/dev/null\n"
	           "for d; do :; done\n" /* d = last argument, the target folder */
	           "case \"$d\" in */model) chmod 0755 \"${d%/model}\" ;; esac\n",
	           f);
	std::fclose(f);
	ALP_ASSERT_EQ_INT(::chmod(script.c_str(), 0700), 0);

	const std::string path = std::getenv("PATH");
	::setenv("PATH", (bin + ":" + path).c_str(), 1);
	drpai_test::g_load_starts.clear();
	const std::string log = assert_open_fails(cfg, ALP_ERR_IO);
	::setenv("PATH", path.c_str(), 1);
	ALP_ASSERT_TRUE(contains(log, "is not private"));
	ALP_ASSERT_TRUE(drpai_test::g_load_starts.empty());

	::unlink(script.c_str());
	::rmdir(bin.c_str());
	assert_healthy_cycle(cfg);
	drpai_test::g_device_present = false;
}

int main(void)
{
	ALP_ASSERT_TRUE(::mkdtemp(g_tmp_lock_dir) != nullptr);
	alp_drpai::g_lock_dir = g_tmp_lock_dir;
	test_open_rejects_null_model_data();
	test_open_rejects_zero_model_size();
	test_open_fails_cleanly_when_device_absent();
	test_open_accel_unit_mask_is_zero_or_one();
	test_handles_get_disjoint_arena_ranges();
	test_oversized_model_is_refused();
	test_closed_ranges_are_reclaimed();
	test_cpu_only_model_uses_no_arena();
	test_area_change_with_live_handle_is_refused();
	test_concurrent_invokes_are_serialised();
	test_open_and_close_wait_for_a_running_job();
	test_invoke_reports_driver_job_status();
	test_one_drpai_process_per_board();
	test_unopenable_lock_fails_open();
	test_driver_open_errno_maps_to_status();
	test_load_failure_names_missing_mmngr_node();
	test_missing_rgnmmbuf_does_not_explain_a_load_failure();
	test_load_throw_names_missing_mmngr_node();
	test_broken_bundle_is_io_error();
	test_constructor_throw_fails_open();
	test_bad_alloc_in_open_is_nomem();
	test_query_throw_after_load_fails_open();
	test_invoke_throw_retires_the_handle();
	test_running_job_keeps_its_arena_range();
	test_job_that_ends_during_close_frees_its_range();
	test_unanswered_status_query_keeps_the_range();
	test_slow_status_queries_do_not_stretch_close();
	test_last_close_releases_a_reserved_range();
	test_running_job_keeps_the_process_lock();
	test_get_output_throw_is_reported();
	test_teardown_throw_is_contained();
	test_staging_folder_stays_private();
	test_open_staging_folder_is_refused();
	test_num_inputs_outputs_zero_when_not_open();
	test_get_input_output_not_ready_when_not_open();
	test_invoke_not_ready_when_not_open();
	test_close_on_null_state_is_noop();

	::unlink((std::string(g_tmp_lock_dir) + "/drpai.lock").c_str());
	::rmdir(g_tmp_lock_dir);

	ALP_TEST_SUMMARY();
}
