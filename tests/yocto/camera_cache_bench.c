/* SPDX-License-Identifier: Apache-2.0 */
/**
 * @file camera_cache_bench.c
 * @brief Board benchmark, no camera needed: read one CR10 frame from uncached
 *        and from cached memory, cache maintenance included (#2792).
 *
 * Usage: camera_cache_bench [width height stride [heap]]
 *        defaults 1456 1088 width*8 (the CRU's line pitch); heap is a path
 *        below /dev/dma_heap, default: the first CMA heap found.
 *        "1456 1088 2048" measures the smallest line pitch the CRU can use.
 *
 * Every row runs the real unpack functions of src/backends/camera/yocto_drv.c:
 *   uncached  a DRM dumb buffer, bounce copy + unpack: the path without cached
 *             V4L2 buffers.  Needs a /dev/dri/card* with dumb buffers.
 *   cached    ordinary memory + the same by-line maintenance over the whole
 *             padded buffer that the kernel does for NON_COHERENT V4L2
 *             buffers: clean at QBUF, invalidate when the driver completes the
 *             frame (for the RZ CRU: in its interrupt).  This only estimates
 *             the kernel's cost from user space, which may run DC CIVAC but not
 *             DC IVAC; the lines are clean, so it writes nothing back.
 *             AArch64 only.
 *   dma-heap  a cached CMA heap buffer + DMA_BUF_IOCTL_SYNC.  A heap syncs only
 *             for attached devices, so the buffer is first imported into the
 *             DRM device; without that import the sync does nothing, and the
 *             row is skipped.  Needs CONFIG_DMABUF_HEAPS_CMA.
 *
 * Not measured: memory load of the running CRU.  Emulator numbers mean nothing.
 * Exit code: 0 = measured, 1 = a wrong picture or no memory, 2 = bad arguments.
 */
#include <dirent.h>
#include <time.h>

#include <drm/drm.h>
#include <drm/drm_mode.h>
#include <linux/dma-buf.h>
#include <linux/dma-heap.h>

#include "../../src/backends/camera/yocto_drv.c"

enum { ITERS = 50, OUT_BYTES = 2 };

static uint32_t g_w, g_h, g_stride;
static size_t   g_len; /* whole buffer, line padding included */
static uint8_t *g_want, *g_got, *g_scratch;
static int      g_bad;

static double now_ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

static int cmp_double(const void *a, const void *b)
{
	double x = *(const double *)a, y = *(const double *)b;
	return (x > y) - (x < y);
}

static void report(const char *name, double *t)
{
	qsort(t, ITERS, sizeof(*t), cmp_double);
	printf("  %-28s median %7.3f ms  (%.3f to %.3f)\n", name, t[ITERS / 2], t[0], t[ITERS - 1]);
}

static void fill(uint8_t *p)
{
	for (size_t i = 0; i < g_len; ++i)
		p[i] = (uint8_t)((uint32_t)i * 2654435761u >> 24);
}

static void check(const char *name)
{
	if (memcmp(g_want, g_got, (size_t)g_w * g_h * OUT_BYTES) == 0) return;
	printf("  %s: WRONG PICTURE\n", name);
	g_bad = 1;
}

/* First /dev/dri/card* that makes a dumb buffer of g_len bytes; maps it. */
static int open_dumb(uint8_t **map)
{
	for (int i = 0; i < 8; ++i) {
		char path[32];
		(void)snprintf(path, sizeof(path), "/dev/dri/card%d", i);
		int fd = open(path, O_RDWR | O_CLOEXEC);
		if (fd < 0) continue;
		struct drm_mode_create_dumb cr;
		struct drm_mode_map_dumb    mp;
		memset(&cr, 0, sizeof(cr));
		memset(&mp, 0, sizeof(mp));
		cr.width  = 1024; /* 4 KiB per line, so height = pages */
		cr.height = (uint32_t)((g_len + 4095u) / 4096u);
		cr.bpp    = 32;
		if (ioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &cr) == 0 && cr.size >= g_len) {
			mp.handle = cr.handle;
			if (ioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &mp) == 0) {
				void *p =
				    mmap(NULL, g_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)mp.offset);
				if (p != MAP_FAILED) {
					printf("DRM device: %s\n", path);
					*map = p;
					return fd;
				}
			}
		}
		close(fd);
	}
	return -1;
}

static void bench_uncached(uint8_t *src)
{
	double t[ITERS];
	fill(src);
	for (int i = 0; i < ITERS; ++i) {
		double t0 = now_ms();
		cam_cr10_unpack_mapped(src, g_stride, g_w, g_h, g_got, OUT_BYTES, 0, g_scratch);
		t[i] = now_ms() - t0;
	}
	puts("uncached (DRM dumb buffer)");
	report("read + unpack = total", t);
	check("uncached");
}

#if defined(__aarch64__)
static void cache_lines(const uint8_t *p, size_t len, int invalidate)
{
	uint64_t ctr;
	__asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
	size_t line = (size_t)4u << ((ctr >> 16) & 0xFu);
	for (uintptr_t a = (uintptr_t)p; a < (uintptr_t)p + len; a += line) {
		if (invalidate) {
			__asm__ volatile("dc civac, %0" : : "r"(a) : "memory");
		} else {
			__asm__ volatile("dc cvac, %0" : : "r"(a) : "memory");
		}
	}
	__asm__ volatile("dsb sy" : : : "memory");
}

static void bench_cached(void)
{
	double   clean[ITERS], inval[ITERS], read[ITERS], total[ITERS];
	uint8_t *src = mmap(NULL, g_len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (src == MAP_FAILED) {
		puts("cached: no memory");
		g_bad = 1;
		return;
	}
	fill(src);
	cache_lines(src, g_len, 1);
	for (int i = 0; i < ITERS; ++i) {
		double t0 = now_ms();
		cache_lines(src, g_len, 0);
		double t1 = now_ms();
		cache_lines(src, g_len, 1);
		double t2 = now_ms();
		cam_cr10_unpack_cached(src, g_stride, g_w, g_h, g_got, OUT_BYTES, 0);
		double t3 = now_ms();
		clean[i]  = t1 - t0;
		inval[i]  = t2 - t1;
		read[i]   = t3 - t2;
		total[i]  = t3 - t0;
	}
	puts("cached (ordinary memory, V4L2 NON_COHERENT maintenance)");
	report("clean (as QBUF)", clean);
	report("invalidate (frame done)", inval);
	report("read + unpack", read);
	report("total", total);
	check("cached");
	munmap(src, g_len);
}
#else
static void bench_cached(void)
{
	puts("cached: SKIP, AArch64 only");
}
#endif

/* The heap named by the user, else the first one with "cma" or "reserved" in
 * its name; the system heap is not contiguous, so neither DRM nor the CRU takes it. */
static int open_heap(const char *want)
{
	char path[320];
	if (want != NULL) return open(want, O_RDWR | O_CLOEXEC);
	DIR *d = opendir("/dev/dma_heap");
	if (d == NULL) return -1;
	int            fd = -1;
	struct dirent *e;
	while (fd < 0 && (e = readdir(d)) != NULL) {
		if (strstr(e->d_name, "cma") == NULL && strstr(e->d_name, "reserved") == NULL) continue;
		(void)snprintf(path, sizeof(path), "/dev/dma_heap/%s", e->d_name);
		fd = open(path, O_RDWR | O_CLOEXEC);
		if (fd >= 0) printf("dma-heap: %s\n", path);
	}
	closedir(d);
	return fd;
}

static int heap_sync(int fd, uint64_t flags)
{
	struct dma_buf_sync s = { .flags = flags };
	return ioctl(fd, DMA_BUF_IOCTL_SYNC, &s);
}

static void bench_heap(int drm, const char *want)
{
	double start[ITERS], read[ITERS], end[ITERS], total[ITERS];
	int    heap = open_heap(want);
	if (heap < 0) {
		puts("dma-heap: SKIP, no CMA heap in /dev/dma_heap");
		return;
	}
	struct dma_heap_allocation_data a  = { .len = g_len, .fd_flags = O_RDWR | O_CLOEXEC };
	int                             rc = ioctl(heap, DMA_HEAP_IOCTL_ALLOC, &a);
	close(heap);
	if (rc < 0) {
		puts("dma-heap: SKIP, allocation failed");
		return;
	}
	int                     fd = (int)a.fd;
	struct drm_prime_handle ph = { .fd = fd };
	if (drm < 0 || ioctl(drm, DRM_IOCTL_PRIME_FD_TO_HANDLE, &ph) < 0) {
		puts("dma-heap: SKIP, no DRM import, so the sync would do nothing");
		close(fd);
		return;
	}
	uint8_t *src = mmap(NULL, g_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (src == MAP_FAILED) {
		puts("dma-heap: SKIP, mmap failed");
		close(fd);
		return;
	}
	int bad = heap_sync(fd, DMA_BUF_SYNC_START | DMA_BUF_SYNC_WRITE);
	fill(src);
	bad |= heap_sync(fd, DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE);
	for (int i = 0; i < ITERS; ++i) {
		double t0 = now_ms();
		bad |= heap_sync(fd, DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ);
		double t1 = now_ms();
		cam_cr10_unpack_cached(src, g_stride, g_w, g_h, g_got, OUT_BYTES, 0);
		double t2 = now_ms();
		bad |= heap_sync(fd, DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ);
		double t3 = now_ms();
		start[i]  = t1 - t0;
		read[i]   = t2 - t1;
		end[i]    = t3 - t2;
		total[i]  = t3 - t0;
	}
	if (bad != 0) {
		puts("dma-heap: SKIP, DMA_BUF_IOCTL_SYNC failed");
	} else {
		puts("dma-heap (cached, DMA_BUF_IOCTL_SYNC)");
		report("sync start (invalidate)", start);
		report("read + unpack", read);
		report("sync end (clean)", end);
		report("total", total);
		check("dma-heap");
	}
	munmap(src, g_len);
	close(fd);
}

int main(int argc, char **argv)
{
	g_w        = argc > 1 ? (uint32_t)atoi(argv[1]) : 1456u;
	g_h        = argc > 2 ? (uint32_t)atoi(argv[2]) : 1088u;
	g_stride   = argc > 3 ? (uint32_t)atoi(argv[3]) : g_w * 8u;
	size_t row = (size_t)((g_w + 5u) / 6u) * 8u;
	if (g_w == 0u || g_h == 0u || g_w > 8192u || g_h > 8192u || g_stride < row) return 2;
	g_len        = (size_t)g_stride * g_h;
	g_want       = malloc((size_t)g_w * g_h * OUT_BYTES);
	g_got        = malloc((size_t)g_w * g_h * OUT_BYTES);
	g_scratch    = malloc(row * CAM_CR10_BOUNCE_ROWS);
	uint8_t *ref = malloc(g_len);
	if (!g_want || !g_got || !g_scratch || !ref) return 1;
	memset(g_got, 0, (size_t)g_w * g_h * OUT_BYTES); /* no page faults in the first run */
	fill(ref);
	for (uint32_t y = 0; y < g_h; ++y) {
		cam_cr10_unpack_row_scalar(
		    ref + (size_t)y * g_stride, g_w, g_want + (size_t)y * g_w * OUT_BYTES, OUT_BYTES, 0);
	}
	free(ref);

	printf("%ux%u, %u bytes per line, %zu bytes per buffer, %d runs; 60 fps = 16.7 ms\n",
	       (unsigned)g_w,
	       (unsigned)g_h,
	       (unsigned)g_stride,
	       g_len,
	       (int)ITERS);
	uint8_t *dumb = NULL;
	int      drm  = open_dumb(&dumb);
	if (drm >= 0) {
		bench_uncached(dumb);
	} else {
		puts("uncached: SKIP, no DRM device with dumb buffers");
	}
	bench_cached();
	bench_heap(drm, argc > 4 ? argv[4] : NULL);
	return g_bad;
}
