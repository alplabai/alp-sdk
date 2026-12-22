/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Process-wide placement of DRP-AI models inside the reserved working-memory
 * arena, the lock that serialises DRP-AI work, and the one-process-per-board
 * file lock.  Split out of
 * inference_drpai.cpp -- like drpai_deploy_shapes.h -- because none of it
 * needs MeraDrpRuntimeWrapper.h or the driver; tests/yocto/
 * inference_drpai_regression.cpp exercises it through inference_drpai.cpp
 * against the fakes in tests/yocto/fakes/drpai/.
 *
 * Why it exists: LoadModel(dir, start_address) writes the model's DRP
 * descriptors, weights and I/O buffers at start_address, and every
 * DRPAI_GET_DRPAI_AREA on a fresh fd answers with the same base.  Without a
 * placement policy a second handle loaded at the base and silently overwrote
 * the first.  Renesas' own two-model sample gives each model its own range
 * and runs the models one after the other; this does the same.
 *
 * Policy: each model starts at the first aligned address at or after the end
 * of the highest live range.  GetLastAddress() of the Renesas wrapper
 * (rzv_drp-ai_tvm Release-2026-04-17, apps/MeraDrpRuntimeWrapper.h,
 * `uint64_t GetLastAddress()`) returns the ABSOLUTE end address of the model
 * just loaded, or 0 for a CPU-only model that used no DRP-AI memory; Renesas'
 * own tutorial aligns the next start to 16 MiB, so that is the alignment
 * here.  When a handle closes, its range is dropped and the cursor falls back
 * to the highest end among the handles still open (the arena base if none),
 * so a LIFO close, or closing a model and loading another, reuses the space.
 * A hole below a still-open higher range is not reused.  The tail of the
 * arena is kept free for DRP-AI pre-processing objects, which PreRuntime
 * places at the END of the region.
 *
 * One process per board: the placement above is per process, and two
 * processes would each load at the arena base and corrupt each other.  The
 * first DRP-AI handle in a process therefore takes an exclusive, non-blocking
 * flock() on a lock file and keeps it until the last DRP-AI handle in the
 * process closes; another process finds it held and its open() fails with
 * ALP_ERR_BUSY.  Handles inside one process share the one lock.  The file is
 * ALWAYS /run/alp/drpai.lock, opened O_NOFOLLOW, mode 0660.  The directory is
 * not created here: the image ships it (systemd tmpfiles.d, root:drpai 0775;
 * root:video without PACKAGECONFIG[drpai]), so root and non-root processes lock the
 * SAME file.  There is deliberately no fallback to another path: two processes
 * locking different files would both proceed and silently break the rule.  If
 * the file is missing or not accessible to this user, the DRP-AI open fails
 * with ALP_ERR_NOSUPPORT (any other open error: ALP_ERR_IO) and the path and
 * errno are logged on stderr.
 *
 * A job that outlives its handle: after a timeout or an exception the NPU may
 * still write into the closed handle's range.  close() then keeps that range
 * reserved (reserve_locked()) unless the device is quiet, and the next open()
 * or close() that finds it quiet frees it.  Quiet means that the driver
 * reports no job in RUN, or that this process has no /dev/drpai0 fd left: the
 * driver resets the device when its last fd closes.  Normally the last close()
 * is such a case and frees everything.
 *
 * What protects another process then: the file lock.  It is not dropped while
 * a range is reserved, even with no handle open, so no other process can load
 * a model over a running job.  At process exit the kernel closes both the
 * device (which resets it) and the lock.  It does that fd by fd, so for a
 * moment the lock may be free before the reset.  If another process opens the
 * device in that moment, the reset may not happen at all, because the driver
 * is then never without an open fd; the old job could still write into the
 * range where that process loads its model.
 */
#ifndef ALP_SDK_YOCTO_DRPAI_ARENA_H
#define ALP_SDK_YOCTO_DRPAI_ARENA_H

#include <algorithm>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace alp_drpai
{

/** Model ranges start on a 16 MiB boundary, as Renesas' own tutorial does. */
constexpr uint64_t kArenaAlign = 16ull << 20;

/** Bytes kept free at the end of the arena for DRP-AI pre-processing.
 *  ponytail: an estimate -- no compiled bundle is available to measure it
 *  (alp-sdk#2236); retune once PreRuntime's real footprint is known. */
constexpr uint64_t kArenaPreprocReserve = 32ull << 20;

/** Directory holding drpai.lock (see the file comment).  Production code
 *  never changes it; host tests point it at a temp dir to avoid needing
 *  /run/alp, and at a missing dir to prove an unopenable lock fails the open. */
inline const char *g_lock_dir = "/run/alp";

/** Renesas memory-manager nodes the DRP-AI runtime allocates its buffers
 *  through (see meta-alp-sdk's 99-alp-drpai.rules).  The SDK never opens
 *  them; it only checks them to explain a failed LoadModel().  Bench,
 *  E1M-V2M103: without g_mmngr_node the load fails ("MMNGR allocated
 *  failed"); without g_mmngr_buf_node the tested model still loads, so that
 *  one never decides the status.  Like g_lock_dir, only host tests change
 *  these. */
inline const char *g_mmngr_node     = "/dev/rgnmm";
inline const char *g_mmngr_buf_node = "/dev/rgnmmbuf";

/** A model's [start, end) in the arena.  start == end means "uses none"
 *  (CPU-only model); releasing it is a no-op. */
struct Range {
	uint64_t start = 0;
	uint64_t end   = 0;
	/* No handle owns it any more, but a job may still write into it. */
	bool reserved = false;
};

class Arena
{
  public:
	/** Held by open() from begin() until commit() has run, so two concurrent
	 *  opens cannot be handed the same range. */
	std::mutex &mutex()
	{
		return mu_;
	}

	/** Where the next model should be loaded, or false when no room is left
	 *  or the driver's area changed under live handles.  Caller holds
	 *  mutex().  @p base/@p size are the driver's area. */
	bool begin(uint64_t base, uint64_t size, uint64_t &start)
	{
		if (live_.empty()) {
			base_ = base;
			size_ = size;
		} else if (base_ != base || size_ != size) {
			return false;
		}
		start = align_up(cursor_());
		return start < limit_() && start >= base_;
	}

	/** Record that the model loaded at @p start ends at @p last_address (the
	 *  runtime's GetLastAddress(); 0 = CPU-only, uses no arena).  Caller holds
	 *  mutex().
	 *  @return false when the model does not fit below the pre-processing
	 *          reserve (or the runtime reported nonsense); nothing is
	 *          recorded -- the caller unloads the model.  On success @p out
	 *          is what release() must be given back. */
	bool commit(uint64_t start, uint64_t last_address, Range &out)
	{
		if (last_address == 0) {
			out = Range{};
			return true;
		}
		if (last_address <= start || last_address > limit_()) {
			return false;
		}
		out = Range{ start, last_address, false };
		live_.push_back(out);
		return true;
	}

	/** Drop @p r (a commit() result).  The cursor then falls back to the
	 *  highest end among the remaining ranges.  Caller holds mutex(). */
	void release_locked(const Range &r)
	{
		auto it = find_(r);
		if (it != live_.end()) {
			live_.erase(it);
		}
	}

	/** Instead of release_locked(): keep @p r in place although its handle is
	 *  gone, because a job may still write into it.  Caller holds mutex(). */
	void reserve_locked(const Range &r)
	{
		auto it = find_(r);
		if (it != live_.end()) {
			it->reserved = true;
		}
	}

	/** True while a reserve_locked() range is held.  Caller holds mutex(). */
	bool has_reserved_locked() const
	{
		return std::any_of(live_.begin(), live_.end(), [](const Range &x) { return x.reserved; });
	}

	/** Drop every reserved range; the device is quiet.  Caller holds mutex(). */
	void release_reserved_locked()
	{
		live_.erase(
		    std::remove_if(live_.begin(), live_.end(), [](const Range &x) { return x.reserved; }),
		    live_.end());
	}

	/** Path of the one-process-per-board lock file. */
	static std::string lock_path()
	{
		return std::string(g_lock_dir) + "/drpai.lock";
	}

	/** Take (or share, if this process already holds it) the one-process-per-
	 *  board lock.  Caller holds mutex().  Returns 0, EWOULDBLOCK when another
	 *  process holds it, or another errno.  Every success must be paired with
	 *  one lock_release_locked(). */
	int lock_acquire_locked()
	{
		if (lock_fd_ < 0) {
			const std::string path = lock_path();
			/* No fallback path (see the file comment). */
			const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0660);
			if (fd < 0) {
				return errno;
			}
			if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
				const int err = errno;
				::close(fd);
				return err;
			}
			lock_fd_ = fd;
		}
		++lock_holders_;
		return 0;
	}

	/** Drop one hold; the file lock goes with the last, unless a range is still
	 *  reserved (see the file comment).  Caller holds mutex(). */
	void lock_release_locked()
	{
		if (lock_holders_ != 0 && --lock_holders_ == 0 && !has_reserved_locked()) {
			::close(lock_fd_); /* closing the fd drops the flock */
			lock_fd_ = -1;
		}
	}

	/** Test hook: ranges currently held. */
	size_t live()
	{
		std::lock_guard<std::mutex> lk(mu_);
		return live_.size();
	}

  private:
	/* end() for a CPU-only model's empty range: commit() never stored it. */
	std::vector<Range>::iterator find_(const Range &r)
	{
		return std::find_if(live_.begin(), live_.end(), [&](const Range &x) {
			return x.start == r.start && x.end == r.end;
		});
	}
	uint64_t cursor_() const
	{
		uint64_t c = base_;
		for (const Range &r : live_) {
			c = std::max(c, r.end);
		}
		return c;
	}
	uint64_t limit_() const
	{
		return size_ > kArenaPreprocReserve ? base_ + size_ - kArenaPreprocReserve : base_;
	}
	static uint64_t align_up(uint64_t v)
	{
		return (v + kArenaAlign - 1u) & ~(kArenaAlign - 1u);
	}

	std::mutex         mu_;
	uint64_t           base_ = 0;
	uint64_t           size_ = 0;
	std::vector<Range> live_;
	int                lock_fd_      = -1;
	unsigned           lock_holders_ = 0;
};

/** The one DRP-AI arena of this process. */
inline Arena &arena()
{
	static Arena a;
	return a;
}

/** Held around SetInput()+Run() AND around every other call that touches the
 *  DRP-AI device: the model load in open() and the runtime teardown in
 *  close().  DRP-AI runs one job at a time and the driver answers a second
 *  DRPAI_START with -EBUSY instead of queueing it; the closed runtime treats
 *  that as a hard failure.  One lock for every handle in the process makes
 *  concurrent users wait their turn.  Lock order: arena().mutex() first,
 *  then run_mutex(); invoke never takes the arena lock.
 *  ponytail: plain mutex, no FIFO fairness; add a ticket lock if a starved
 *  handle is ever measured. */
inline std::mutex &run_mutex()
{
	static std::mutex m;
	return m;
}

} /* namespace alp_drpai */

#endif /* ALP_SDK_YOCTO_DRPAI_ARENA_H */
