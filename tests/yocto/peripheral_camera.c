/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Unit coverage for the Linux V4L2/media-controller camera backend
 * (src/backends/camera/yocto_drv.c): discovery failure, media-graph walk,
 * format negotiation along the chain, frame-rate programming, the CR10
 * unpacker, and the capture/release/timeout path.
 *
 * The real backend .c is #included (same technique as peripheral_pwm.c)
 * so every kernel call can be scripted through its g_cam_ioctl / g_cam_poll
 * / g_cam_mmap seam -- no /dev/media* or /dev/video* is touched.
 *
 * Build + run:
 *   cmake -B build -DALP_OS=yocto -DALP_BUILD_TESTS=ON
 *   cmake --build build --target alp_test_peripheral_camera
 *   ctest --test-dir build -R alp_test_peripheral_camera
 */

#include <fcntl.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "test_assert.h"

#include "../../src/backends/camera/yocto_drv.c"

#define FD_SENSOR 10
#define FD_CSI    11
#define FD_VIDEO  12

/**
 * @brief Unpack an RZ CRU CR10 frame from ordinary (cached) memory (test reference for the mapped variant).
 *
 * Six 10-bit pixels live in the low 60 bits of each little-endian
 * 64-bit word; rows start every @p stride bytes (8-aligned).  The caller
 * guarantees `stride >= ceil(w / 6) * 8`.  Each sample is `(v >> shift)`
 * written as one byte (@p out_bytes == 1) or one little-endian uint16 (== 2).
 */
static void cam_cr10_unpack(const uint8_t *src,
                            uint32_t       stride,
                            uint32_t       w,
                            uint32_t       h,
                            uint8_t       *dst,
                            unsigned       out_bytes,
                            unsigned       shift)
{
	for (uint32_t y = 0; y < h; ++y) {
		cam_cr10_unpack_row_scalar(
		    src + (size_t)y * stride, w, dst + (size_t)y * w * out_bytes, out_bytes, shift);
	}
}

/* ---- scripted kernel -------------------------------------------- */

static uint32_t g_sensor_codes[4]; /* media-bus codes the sensor offers */
static unsigned g_nsensor_codes;
static int      g_sfmt_calls; /* VIDIOC_SUBDEV_S_FMT count */
static int      g_sfmt_fd[8];
static uint32_t g_sfmt_pad[8];
static uint32_t g_video_fourcc; /* what the video S_FMT saw */
static int      g_qbuf, g_streamon, g_streamoff;
static int64_t  g_pixel_rate = 100000000;
static int64_t  g_hblank     = 400;
static int64_t  g_vblank     = 100;
static int      g_poll_ret;
static uint32_t g_dq_index;
static void    *g_maps[CAM_NBUF];
static unsigned g_nmap;
static int      g_munmap_calls;
static bool     g_sfmt_adjust;     /* subdev "adjusts" the requested size */
static bool     g_query_fail;      /* VBLANK query fails */
static int64_t  g_vb_step;         /* VBLANK step */
static uint32_t g_dq_flags;        /* flags on the dequeued buffer */
static uint32_t g_dq_bytesused;    /* bytesused on the dequeued buffer (0 = unreported) */
static int      g_qbuf_fail_after; /* QBUF fails once this many succeeded (-1 = never) */
static bool     g_streamon_fail;
static bool     g_qbuf_fail_once; /* the next QBUF fails, then they work again */
static bool     g_reqbufs_fail;
static int      g_hop_fd[3];

/* Cached (NON_COHERENT) buffers.  For them the fake keeps the "DRAM" the camera
 * writes apart from the mapping the CPU reads and copies one to the other where
 * the kernel has invalidated, unless QBUF opted out.  The kernel does that when
 * the driver completes the frame; the fake does it at DQBUF, the first moment
 * the backend can see the frame. */
static bool     g_hints;           /* the driver allows cache hints */
static bool     g_echo_flag;       /* a driver that ignores rb.flags and leaves it set */
static bool     g_reqbufs_no_hint; /* REQBUFS with the flag fails */
static bool     g_qbuf_no_cached;  /* QBUF of a cached buffer fails */
static bool     g_mmap_no_cached;  /* mmap of a cached buffer fails */
static bool     g_dqbuf_fail;      /* DQBUF fails */
static bool     g_alloc_cached;    /* what the last REQBUFS gave */
static int      g_reqbufs_calls;   /* REQBUFS with count != 0 */
static int      g_reqbufs_free;    /* REQBUFS with count == 0 */
static uint8_t  g_dram[CAM_NBUF][96u * 4u];
static uint32_t g_qbuf_flags; /* OR of every QBUF's flags */
static uint32_t g_qlog[32];   /* buffer index of each QBUF */
static unsigned g_nqlog;

static int fake_ioctl(int fd, unsigned long req, void *arg)
{
	switch (req) {
	case VIDIOC_SUBDEV_ENUM_MBUS_CODE: {
		struct v4l2_subdev_mbus_code_enum *e = arg;
		if (e->index >= g_nsensor_codes) {
			errno = EINVAL;
			return -1;
		}
		e->code = g_sensor_codes[e->index];
		return 0;
	}
	case VIDIOC_SUBDEV_ENUM_FRAME_SIZE: {
		struct v4l2_subdev_frame_size_enum *e = arg;
		if (e->index != 0u) {
			errno = EINVAL;
			return -1;
		}
		e->min_width  = 4;
		e->min_height = 4;
		e->max_width  = 1280;
		e->max_height = 800;
		return 0;
	}
	case VIDIOC_SUBDEV_S_FMT: {
		struct v4l2_subdev_format *f = arg;
		if (g_sfmt_calls < 8) {
			g_sfmt_fd[g_sfmt_calls]  = fd;
			g_sfmt_pad[g_sfmt_calls] = f->pad;
		}
		++g_sfmt_calls;
		if (g_sfmt_adjust) f->format.width -= 2u; /* silently adjusted */
		return 0;
	}
	case VIDIOC_S_FMT: {
		struct v4l2_format *f   = arg;
		g_video_fourcc          = f->fmt.pix.pixelformat;
		f->fmt.pix.bytesperline = f->fmt.pix.width * 8u; /* CRU reports width*8 */
		f->fmt.pix.sizeimage    = f->fmt.pix.bytesperline * f->fmt.pix.height;
		return 0;
	}
	case VIDIOC_G_EXT_CTRLS: {
		struct v4l2_ext_controls *cs = arg;
		struct v4l2_ext_control  *c  = cs->controls;
		if (c->id == V4L2_CID_PIXEL_RATE) {
			c->value64 = g_pixel_rate;
		} else if (c->id == V4L2_CID_HBLANK) {
			c->value = (int32_t)g_hblank;
		} else if (c->id == V4L2_CID_VBLANK) {
			c->value = (int32_t)g_vblank;
		} else {
			return -1;
		}
		return 0;
	}
	case VIDIOC_S_EXT_CTRLS: {
		struct v4l2_ext_controls *cs = arg;
		if (cs->controls->id == V4L2_CID_VBLANK) g_vblank = cs->controls->value;
		return 0;
	}
	case VIDIOC_QUERY_EXT_CTRL: {
		struct v4l2_query_ext_ctrl *q = arg;
		if (g_query_fail) {
			errno = EINVAL;
			return -1;
		}
		q->minimum = 10;
		q->maximum = 5000;
		q->step    = (uint64_t)g_vb_step;
		return 0;
	}
	case VIDIOC_REQBUFS: {
		struct v4l2_requestbuffers *r = arg;
		if (g_reqbufs_fail) {
			errno = ENOMEM;
			return -1;
		}
		if (r->count == 0u) {
			++g_reqbufs_free;
			g_nmap = 0;
			return 0;
		}
		++g_reqbufs_calls;
		bool want = (r->flags & V4L2_MEMORY_FLAG_NON_COHERENT) != 0u;
		if (want && g_reqbufs_no_hint) {
			errno = ENOMEM;
			return -1;
		}
		g_alloc_cached  = want && g_hints;
		r->capabilities = V4L2_BUF_CAP_SUPPORTS_MMAP;
		if (g_hints) r->capabilities |= V4L2_BUF_CAP_SUPPORTS_MMAP_CACHE_HINTS;
		if (!g_hints && !g_echo_flag) r->flags = 0; /* as vb2 validate_memory_flags() */
		r->count = CAM_NBUF;
		return 0;
	}
	case VIDIOC_QUERYBUF: {
		struct v4l2_buffer *b = arg;
		b->length             = 96u * 4u; /* stride 12*8 x height 4 */
		b->m.offset           = b->index * 4096u;
		return 0;
	}
	case VIDIOC_QBUF: {
		struct v4l2_buffer *b = arg;
		if (g_alloc_cached && g_qbuf_no_cached) {
			errno = EINVAL;
			return -1;
		}
		if (g_qbuf_fail_once) {
			g_qbuf_fail_once = false;
			errno            = EINVAL;
			return -1;
		}
		if (g_qbuf_fail_after >= 0 && g_qbuf >= g_qbuf_fail_after) {
			errno = EINVAL;
			return -1;
		}
		++g_qbuf;
		g_qbuf_flags |= b->flags;
		if (g_nqlog < 32u) g_qlog[g_nqlog++] = b->index;
		/* the camera owns the buffer now: a late read must see garbage */
		if (g_alloc_cached) memset(g_maps[b->index], 0xA5, sizeof(g_dram[0]));
		return 0;
	}
	case VIDIOC_DQBUF: {
		struct v4l2_buffer *b = arg;
		if (g_dqbuf_fail) {
			errno = EIO;
			return -1;
		}
		if (g_alloc_cached && (g_qbuf_flags & V4L2_BUF_FLAG_NO_CACHE_INVALIDATE) == 0u) {
			memcpy(g_maps[g_dq_index], g_dram[g_dq_index], sizeof(g_dram[0]));
		}
		b->index              = g_dq_index;
		b->timestamp.tv_sec   = 5;
		b->timestamp.tv_usec  = 250000;
		b->flags              = g_dq_flags;
		b->bytesused          = g_dq_bytesused;
		return 0;
	}
	case VIDIOC_STREAMON:
		if (g_streamon_fail) {
			errno = EIO;
			return -1;
		}
		++g_streamon;
		return 0;
	case VIDIOC_STREAMOFF:
		++g_streamoff;
		return 0;
	default:
		errno = ENOTTY;
		return -1;
	}
}

static int fake_poll(struct pollfd *p, int timeout_ms)
{
	(void)timeout_ms;
	/* p[1] is the cancel eventfd; it is genuinely pollable, so a cancel
	 * written before the call shows up as POLLIN exactly as in production. */
	if (p[1].fd >= 0 && poll(&p[1], 1, 0) > 0) return 1;
	p->revents = g_poll_ret > 0 ? POLLIN : 0;
	return g_poll_ret;
}

static void *fake_mmap(int fd, size_t len, off_t off)
{
	(void)fd;
	(void)off;
	if (g_alloc_cached && g_mmap_no_cached) return NULL;
	g_maps[g_nmap] = calloc(1, len);
	return g_maps[g_nmap++];
}

static void fake_munmap(void *p, size_t len)
{
	(void)len;
	++g_munmap_calls;
	free(p);
}

static void reset(void)
{
	g_nsensor_codes  = 0;
	g_qbuf_fail_once = false;
	g_reqbufs_fail   = false;
	g_cam_try_media  = NULL;
	g_sfmt_calls     = 0;
	g_video_fourcc   = 0;
	g_qbuf = g_streamon = g_streamoff = 0;
	g_pixel_rate                      = 100000000;
	g_hblank                          = 400;
	g_vblank                          = 100;
	g_nmap                            = 0;
	g_munmap_calls                    = 0;
	g_sfmt_adjust                     = false;
	g_query_fail                      = false;
	g_vb_step                         = 1;
	g_dq_flags                        = 0;
	g_dq_bytesused                    = 0;
	g_qbuf_fail_after                 = -1;
	g_streamon_fail                   = false;
	g_hints = g_echo_flag = g_reqbufs_no_hint = false;
	g_qbuf_no_cached = g_mmap_no_cached = g_dqbuf_fail = g_alloc_cached = false;
	g_reqbufs_calls = g_reqbufs_free = 0;
	g_qbuf_flags = g_nqlog = 0;
	memset(g_dram, 0, sizeof(g_dram));
	g_cam_discover                    = NULL;
	g_cam_ioctl                       = fake_ioctl;
	g_cam_poll                        = fake_poll;
	g_cam_mmap                        = fake_mmap;
	g_cam_munmap                      = fake_munmap;
}

static void make_chain(cam_t *c)
{
	memset(c, 0, sizeof(*c));
	c->cancel_fd       = -1;
	c->nhop            = 3;
	c->hop[0].fd       = FD_SENSOR;
	c->hop[0].src_pad  = 0;
	c->hop[1].fd       = FD_CSI;
	c->hop[1].sink_pad = 0;
	c->hop[1].src_pad  = 1;
	c->hop[2].fd       = FD_VIDEO;
	c->hop[2].function = MEDIA_ENT_F_IO_V4L;
}

/* Discovery seam: a three-hop chain on real (closable) /dev/null fds. */
static alp_status_t fake_discover(uint32_t camera_id, cam_t *c)
{
	(void)camera_id;
	make_chain(c);
	for (unsigned i = 0; i < 3u; ++i) {
		g_hop_fd[i]  = open("/dev/null", O_RDWR | O_CLOEXEC);
		c->hop[i].fd = g_hop_fd[i];
	}
	return ALP_OK;
}

static alp_camera_config_t cfg_of(alp_pixfmt_t f, uint16_t w, uint16_t h, uint8_t fps)
{
	alp_camera_config_t cfg = ALP_CAMERA_CONFIG_DEFAULT(0);
	cfg.width               = w;
	cfg.height              = h;
	cfg.fps                 = fps;
	cfg.format              = f;
	return cfg;
}

/* ---- tests -------------------------------------------------------- */

static void test_missing_alias_is_not_ready(void)
{
	reset();
	alp_camera_config_t        cfg = cfg_of(ALP_PIXFMT_GREY8, 12, 4, 0);
	alp_camera_backend_state_t st;
	memset(&st, 0, sizeof(st));
	cfg.camera_id = 987654u; /* no such DT alias */
	ALP_ASSERT_EQ_INT(y_open(&cfg, &st, NULL), ALP_ERR_NOT_READY);
	ALP_ASSERT_TRUE(st.be_data == NULL);
}

static void test_negotiation_y10_grey8(void)
{
	reset();
	g_sensor_codes[0] = MEDIA_BUS_FMT_Y10_1X10;
	g_nsensor_codes   = 1;
	cam_t c;
	make_chain(&c);

	alp_camera_config_t cfg = cfg_of(ALP_PIXFMT_GREY8, 12, 4, 0);
	ALP_ASSERT_EQ_INT(cam_configure(&c, &cfg), ALP_OK);
	ALP_ASSERT_EQ_INT(c.fourcc, CAM_FOURCC_CR10);
	ALP_ASSERT_EQ_INT(g_video_fourcc, CAM_FOURCC_CR10);
	ALP_ASSERT_TRUE(c.unpack);
	ALP_ASSERT_EQ_INT(c.out_bytes, 1);
	ALP_ASSERT_EQ_INT(c.shift, 2);
	ALP_ASSERT_EQ_INT(c.stride, 96);
	/* sensor src, csi sink, csi src -- in that order */
	ALP_ASSERT_EQ_INT(g_sfmt_calls, 3);
	ALP_ASSERT_EQ_INT(g_sfmt_fd[0], FD_SENSOR);
	ALP_ASSERT_EQ_INT(g_sfmt_fd[1], FD_CSI);
	ALP_ASSERT_EQ_INT(g_sfmt_pad[1], 0);
	ALP_ASSERT_EQ_INT(g_sfmt_pad[2], 1);
}

static void test_negotiation_other_pixfmts(void)
{
	reset();
	cam_t c;
	make_chain(&c);

	/* Y8 sensor: GREY8 goes straight through, no unpack. */
	g_sensor_codes[0]       = MEDIA_BUS_FMT_Y8_1X8;
	g_nsensor_codes         = 1;
	alp_camera_config_t cfg = cfg_of(ALP_PIXFMT_GREY8, 12, 4, 0);
	ALP_ASSERT_EQ_INT(cam_configure(&c, &cfg), ALP_OK);
	ALP_ASSERT_EQ_INT(c.fourcc, V4L2_PIX_FMT_GREY);
	ALP_ASSERT_TRUE(!c.unpack);

	/* Bayer10 sensor: RAW10 unpacks to uint16. */
	g_sensor_codes[0] = MEDIA_BUS_FMT_SGRBG10_1X10;
	cfg               = cfg_of(ALP_PIXFMT_RAW10, 12, 4, 0);
	ALP_ASSERT_EQ_INT(cam_configure(&c, &cfg), ALP_OK);
	ALP_ASSERT_TRUE(c.unpack);
	ALP_ASSERT_EQ_INT(c.out_bytes, 2);
	ALP_ASSERT_EQ_INT(c.shift, 0);

	/* A size the sensor does not produce is INVAL (no scaler). */
	cfg = cfg_of(ALP_PIXFMT_RAW10, 2000, 4, 0);
	ALP_ASSERT_EQ_INT(cam_configure(&c, &cfg), ALP_ERR_INVAL);

	/* Colour formats are not produced here. */
	cfg = cfg_of(ALP_PIXFMT_RGB565, 12, 4, 0);
	ALP_ASSERT_EQ_INT(cam_configure(&c, &cfg), ALP_ERR_NOSUPPORT);

	/* GREY8 against a Bayer-only sensor: nothing to offer. */
	cfg = cfg_of(ALP_PIXFMT_GREY8, 12, 4, 0);
	ALP_ASSERT_EQ_INT(cam_configure(&c, &cfg), ALP_ERR_NOSUPPORT);
}

/* Bench 2026-10-08 (IMX296LQ colour on CAM0): the sensor offers only
 * SBGGR10_1X10, the CRU capture is CR10.  RAW10 is served, every colour or
 * 8-bit request is NOSUPPORT, and a hand-packed CR10 word (6 px, LSB first,
 * 4 padding bits, little-endian) unpacks to the pixels it holds. */
static void test_bayer_colour_sensor_raw10_only(void)
{
	reset();
	g_sensor_codes[0] = MEDIA_BUS_FMT_SBGGR10_1X10;
	g_nsensor_codes   = 1;
	cam_t c;
	make_chain(&c);

	alp_camera_config_t cfg = cfg_of(ALP_PIXFMT_RAW10, 12, 4, 0);
	ALP_ASSERT_EQ_INT(cam_configure(&c, &cfg), ALP_OK);
	ALP_ASSERT_EQ_INT(c.fourcc, CAM_FOURCC_CR10);
	ALP_ASSERT_EQ_INT(c.out_bytes, 2);

	cfg = cfg_of(ALP_PIXFMT_RGB565, 12, 4, 0);
	ALP_ASSERT_EQ_INT(cam_configure(&c, &cfg), ALP_ERR_NOSUPPORT);
	cfg = cfg_of(ALP_PIXFMT_GREY8, 12, 4, 0);
	ALP_ASSERT_EQ_INT(cam_configure(&c, &cfg), ALP_ERR_NOSUPPORT);
	cfg = cfg_of(ALP_PIXFMT_RAW8, 12, 4, 0);
	ALP_ASSERT_EQ_INT(cam_configure(&c, &cfg), ALP_ERR_NOSUPPORT);

	/* pixels 1, 2, 3, 1023, 512, 5; the CRU pads each row to width*8 bytes */
	const uint8_t  src[16] = { 0x01, 0x08, 0x30, 0xC0, 0xFF, 0x00, 0x16, 0x00 };
	uint8_t        out[12] = { 0 };
	const uint16_t want[6] = { 1, 2, 3, 1023, 512, 5 };
	cam_cr10_unpack(src, 16, 6, 1, out, 2, 0);
	bool ok = true;
	for (unsigned i = 0; i < 6u; ++i)
		ok = ok && (uint16_t)(out[2 * i] | (out[2 * i + 1] << 8)) == want[i];
	ALP_ASSERT_TRUE(ok);
}

static void test_fps(void)
{
	reset();
	g_sensor_codes[0] = MEDIA_BUS_FMT_Y10_1X10;
	g_nsensor_codes   = 1;
	cam_t c;
	make_chain(&c);

	/* 10 MHz / ((12+400) * (4+vblank)) = 30 fps */
	alp_camera_config_t cfg = cfg_of(ALP_PIXFMT_GREY8, 12, 4, 30);
	g_pixel_rate            = 10000000;
	ALP_ASSERT_EQ_INT(cam_configure(&c, &cfg), ALP_OK);
	ALP_ASSERT_EQ_INT(g_vblank, 10000000 / (30 * 412) - 4);
	uint32_t fps = cam_read_fps_x1000(&c);
	ALP_ASSERT_TRUE(fps > 29900u && fps < 30300u);

	/* VBLANK step 8: rounded down onto min + n*step (10 + 8n). */
	g_vb_step = 8;
	ALP_ASSERT_EQ_INT(cam_configure(&c, &cfg), ALP_OK);
	ALP_ASSERT_EQ_INT(g_vblank, 802);
	g_vb_step = 1;

	/* 1 MHz pixel clock cannot reach 255 fps: vblank clamps up to the
	 * minimum (10) and open still succeeds at the nearest rate. */
	cfg          = cfg_of(ALP_PIXFMT_GREY8, 12, 4, 255);
	g_pixel_rate = 1000000;
	ALP_ASSERT_EQ_INT(cam_configure(&c, &cfg), ALP_OK);
	ALP_ASSERT_EQ_INT(g_vblank, 10);
	fps = cam_read_fps_x1000(&c); /* 1e6 / (412 * 14) */
	ALP_ASSERT_TRUE(fps > 173000u && fps < 173600u);

	/* 1 fps is below what the sensor can slow to: clamps to the maximum. */
	cfg          = cfg_of(ALP_PIXFMT_GREY8, 12, 4, 1);
	g_pixel_rate = 100000000;
	ALP_ASSERT_EQ_INT(cam_configure(&c, &cfg), ALP_OK);
	ALP_ASSERT_EQ_INT(g_vblank, 5000);

	/* No VBLANK range: request ignored (logged), open still OK. */
	g_query_fail = true;
	g_vblank     = 100;
	cfg          = cfg_of(ALP_PIXFMT_GREY8, 12, 4, 30);
	ALP_ASSERT_EQ_INT(cam_configure(&c, &cfg), ALP_OK);
	ALP_ASSERT_EQ_INT(g_vblank, 100);
}

/* A subdev that silently adjusts the format did not accept it. */
static void test_subdev_adjust_is_inval(void)
{
	reset();
	g_sensor_codes[0] = MEDIA_BUS_FMT_Y10_1X10;
	g_nsensor_codes   = 1;
	cam_t c;
	make_chain(&c);
	alp_camera_config_t cfg = cfg_of(ALP_PIXFMT_GREY8, 12, 4, 0);
	g_sfmt_adjust           = true;
	ALP_ASSERT_EQ_INT(cam_configure(&c, &cfg), ALP_ERR_INVAL);
	g_sfmt_adjust = false;
	ALP_ASSERT_EQ_INT(cam_configure(&c, &cfg), ALP_OK);
}

/* Pack @p v (10-bit) pixel x of a row into the 6-per-64-bit-word layout. */
static void pack_px(uint8_t *row, uint32_t x, uint32_t v)
{
	uint8_t *wp   = row + (x / 6u) * 8u;
	unsigned bit0 = (x % 6u) * 10u;
	for (unsigned b = 0; b < 10u; ++b) {
		if ((v >> b) & 1u) wp[(bit0 + b) / 8u] |= (uint8_t)(1u << ((bit0 + b) % 8u));
	}
}

static void test_cr10_unpack(void)
{
	enum { W = 13, H = 2, STRIDE = 24 }; /* 13 px -> 3 words per row */
	uint8_t  src[STRIDE * H];
	uint32_t val[W * H];
	memset(src, 0, sizeof(src));
	for (uint32_t y = 0; y < H; ++y) {
		for (uint32_t x = 0; x < W; ++x) {
			val[y * W + x] = (x * 83u + y * 301u + 5u) & 0x3FFu;
			pack_px(src + y * STRIDE, x, val[y * W + x]);
		}
	}

	uint8_t g8[W * H];
	cam_cr10_unpack(src, STRIDE, W, H, g8, 1, 2);
	bool ok8 = true;
	for (uint32_t i = 0; i < W * H; ++i)
		ok8 = ok8 && g8[i] == (val[i] >> 2);
	ALP_ASSERT_TRUE(ok8);

	uint8_t r10[W * H * 2];
	cam_cr10_unpack(src, STRIDE, W, H, r10, 2, 0);
	bool ok16 = true;
	for (uint32_t i = 0; i < W * H; ++i) {
		ok16 = ok16 && (uint32_t)(r10[2 * i] | (r10[2 * i + 1] << 8)) == val[i];
	}
	ALP_ASSERT_TRUE(ok16);
}

/* The V4L2 mapping is uncached, so the mapped unpack must (a) match the plain
 * unpack bit for bit and (b) read nothing but the ceil(w/6)*8 data bytes of each
 * row.  The source sits against a PROT_NONE page with a stride wider than the
 * data (the CRU pads rows to width*8): reading a padding byte of the last row
 * would fault. */
static void test_cr10_unpack_mapped_reads_only_row_data(void)
{
	enum { W = 13, H = 3, DATA = 24, STRIDE = 104 }; /* 13 px = 3 words, CRU pad to W*8 */
	long     pg  = sysconf(_SC_PAGESIZE);
	size_t   len = ((size_t)STRIDE * H + (size_t)pg - 1u) / (size_t)pg * (size_t)pg;
	uint8_t *m =
	    mmap(NULL, len + (size_t)pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	ALP_ASSERT_TRUE(m != MAP_FAILED);
	ALP_ASSERT_EQ_INT(mprotect(m + len, (size_t)pg, PROT_NONE), 0);
	/* last row's data ends exactly at the guard page */
	uint8_t *src = m + len - ((size_t)STRIDE * (H - 1u) + DATA);

	uint32_t val[W * H];
	memset(src, 0, (size_t)STRIDE * (H - 1u) + DATA);
	for (uint32_t y = 0; y < H; ++y) {
		for (uint32_t x = 0; x < W; ++x) {
			val[y * W + x] = (x * 59u + y * 211u + 7u) & 0x3FFu;
			pack_px(src + (size_t)y * STRIDE, x, val[y * W + x]);
		}
	}

	uint8_t scratch[DATA * CAM_CR10_BOUNCE_ROWS + 8], want[W * H * 2], got[W * H * 2];
	memset(scratch, 0xA5, sizeof(scratch));
	cam_cr10_unpack(src, STRIDE, W, H, want, 2, 0);
	cam_cr10_unpack_mapped(src, STRIDE, W, H, got, 2, 0, scratch);
	ALP_ASSERT_TRUE(memcmp(want, got, sizeof(want)) == 0);
	/* only the H rows actually bounced are written: the canary behind them is untouched */
	bool canary = true;
	for (unsigned i = DATA * H; i < sizeof(scratch); ++i)
		canary = canary && scratch[i] == 0xA5;
	ALP_ASSERT_TRUE(canary);
	ALP_ASSERT_EQ_INT(got[0] | (got[1] << 8), (int)val[0]);
	munmap(m, len + (size_t)pg);
}

/* fps=0 on a later open must not inherit the rate an earlier caller set. */
static void test_close_restores_vblank(void)
{
	reset();
	g_sensor_codes[0] = MEDIA_BUS_FMT_Y10_1X10;
	g_nsensor_codes   = 1;
	g_cam_discover    = fake_discover;
	g_pixel_rate      = 10000000;
	g_vblank          = 777;

	alp_camera_config_t        cfg = cfg_of(ALP_PIXFMT_GREY8, 12, 4, 30);
	alp_camera_backend_state_t st;
	memset(&st, 0, sizeof(st));
	ALP_ASSERT_EQ_INT(y_open(&cfg, &st, NULL), ALP_OK);
	ALP_ASSERT_TRUE(g_vblank != 777);
	y_close(&st);
	ALP_ASSERT_EQ_INT(g_vblank, 777);

	/* fps 0 never touches VBLANK, so close has nothing to restore */
	cfg = cfg_of(ALP_PIXFMT_GREY8, 12, 4, 0);
	memset(&st, 0, sizeof(st));
	g_vblank = 321;
	g_nmap   = 0; /* the fake mmap table holds one open's buffers */
	ALP_ASSERT_EQ_INT(y_open(&cfg, &st, NULL), ALP_OK);
	y_close(&st);
	ALP_ASSERT_EQ_INT(g_vblank, 321);
}

/* 8-bit node that pads its rows (bytesperline 96 > width 12): the frame is
 * repacked to width*height, never handed out stride-padded. */
static void test_8bit_padded_stride_is_repacked(void)
{
	reset();
	g_sensor_codes[0] = MEDIA_BUS_FMT_Y8_1X8;
	g_nsensor_codes   = 1;
	cam_t c;
	make_chain(&c);
	alp_camera_config_t cfg = cfg_of(ALP_PIXFMT_GREY8, 12, 4, 0);
	ALP_ASSERT_EQ_INT(cam_configure(&c, &cfg), ALP_OK);
	ALP_ASSERT_TRUE(!c.unpack && c.copy && c.stride == 96u);
	ALP_ASSERT_EQ_INT(cam_alloc_buffers(&c), ALP_OK);
	alp_camera_backend_state_t st;
	memset(&st, 0, sizeof(st));
	st.be_data = &c;
	ALP_ASSERT_EQ_INT(y_start(&st), ALP_OK);

	for (unsigned y = 0; y < 4u; ++y)
		for (unsigned x = 0; x < 96u; ++x)
			((uint8_t *)c.map[1])[y * 96u + x] = (uint8_t)(x < 12u ? 16u * y + x : 0xEEu);
	g_poll_ret     = 1;
	g_dq_index     = 1;
	g_dq_flags     = 0;
	g_dq_bytesused = 96u * 4u;
	alp_camera_frame_t fr;
	ALP_ASSERT_EQ_INT(y_capture(&st, &fr, 10), ALP_OK);
	ALP_ASSERT_EQ_INT(fr.size, 12 * 4);
	bool ok = true;
	for (unsigned i = 0; i < 48u; ++i)
		ok = ok && ((const uint8_t *)fr.data)[i] == (uint8_t)(16u * (i / 12u) + i % 12u);
	ALP_ASSERT_TRUE(ok);
	ALP_ASSERT_EQ_INT(y_release(&st, &fr), ALP_OK);
	c.streaming = false;
	cam_free_buffers(&c);
}

/* A failed requeue is retried once; two failures mark the handle dead so
 * capture() errors out cleanly instead of starving. */
static void test_requeue_failure(void)
{
	reset();
	g_sensor_codes[0] = MEDIA_BUS_FMT_Y10_1X10;
	g_nsensor_codes   = 1;
	cam_t c;
	make_chain(&c);
	alp_camera_config_t cfg = cfg_of(ALP_PIXFMT_GREY8, 12, 4, 0);
	ALP_ASSERT_EQ_INT(cam_configure(&c, &cfg), ALP_OK);
	ALP_ASSERT_EQ_INT(cam_alloc_buffers(&c), ALP_OK);
	alp_camera_backend_state_t st;
	memset(&st, 0, sizeof(st));
	st.be_data = &c;
	ALP_ASSERT_EQ_INT(y_start(&st), ALP_OK);
	g_poll_ret     = 1;
	g_dq_index     = 1;
	g_dq_flags     = 0;
	g_dq_bytesused = 96u * 4u;
	alp_camera_frame_t fr;

	/* one failure: the retry succeeds, the frame is delivered */
	g_qbuf_fail_once = true;
	ALP_ASSERT_EQ_INT(y_capture(&st, &fr, 10), ALP_OK);
	ALP_ASSERT_TRUE(!c.dead);
	ALP_ASSERT_EQ_INT(y_release(&st, &fr), ALP_OK);

	/* both attempts fail: IO, handle dead, nothing held, later captures IO */
	g_qbuf_fail_after = g_qbuf;
	ALP_ASSERT_EQ_INT(y_capture(&st, &fr, 10), ALP_ERR_IO);
	ALP_ASSERT_TRUE(c.dead);
	ALP_ASSERT_TRUE(!c.held[0] && !c.held[1]);
	g_qbuf_fail_after = -1;
	ALP_ASSERT_EQ_INT(y_capture(&st, &fr, 10), ALP_ERR_IO);

	c.streaming = false;
	cam_free_buffers(&c);
}

/* open() failing after the fps request still puts the sensor's VBLANK back. */
static void test_open_failure_after_fps_restores_vblank(void)
{
	reset();
	g_sensor_codes[0] = MEDIA_BUS_FMT_Y10_1X10;
	g_nsensor_codes   = 1;
	g_cam_discover    = fake_discover;
	g_pixel_rate      = 10000000;
	g_vblank          = 555;
	g_reqbufs_fail    = true;

	alp_camera_config_t        cfg = cfg_of(ALP_PIXFMT_GREY8, 12, 4, 30);
	alp_camera_backend_state_t st;
	memset(&st, 0, sizeof(st));
	ALP_ASSERT_EQ_INT(y_open(&cfg, &st, NULL), ALP_ERR_NOMEM);
	ALP_ASSERT_TRUE(st.be_data == NULL);
	ALP_ASSERT_EQ_INT(g_vblank, 555);
	g_reqbufs_fail = false;
}

static int g_try_calls[CAM_MAX_MEDIA];
static int g_try_ok_at = -1;

static alp_status_t fake_try_media(int m, const char *want, cam_t *c)
{
	(void)want;
	(void)c;
	++g_try_calls[m];
	return m == g_try_ok_at ? ALP_OK : ALP_ERR_NOT_READY;
}

/* A /dev/media* that fails must not stop the scan of the later ones. */
static void test_scan_continues_past_failed_media(void)
{
	reset();
	cam_t c;
	make_chain(&c);
	g_cam_try_media = fake_try_media;

	memset(g_try_calls, 0, sizeof(g_try_calls));
	g_try_ok_at = 2;
	ALP_ASSERT_EQ_INT(cam_scan_media("/x", &c), ALP_OK);
	ALP_ASSERT_TRUE(g_try_calls[0] == 1 && g_try_calls[1] == 1 && g_try_calls[2] == 1);
	ALP_ASSERT_EQ_INT(g_try_calls[3], 0); /* stops at the first success */

	memset(g_try_calls, 0, sizeof(g_try_calls));
	g_try_ok_at = -1;
	ALP_ASSERT_EQ_INT(cam_scan_media("/x", &c), ALP_ERR_NOT_READY);
	for (int m = 0; m < CAM_MAX_MEDIA; ++m)
		ALP_ASSERT_EQ_INT(g_try_calls[m], 1);
	g_cam_try_media = NULL;
}

/* cam_path_is: a sysfs-style link resolves to the wanted DT node, nothing else. */
static void test_path_is(void)
{
	char dir[] = "/tmp/alp_cam_pathXXXXXX";
	ALP_ASSERT_TRUE(mkdtemp(dir) != NULL);
	char node[PATH_MAX], other[PATH_MAX], link[PATH_MAX], want[PATH_MAX];
	(void)snprintf(node, sizeof(node), "%s/camera@1a", dir);
	(void)snprintf(other, sizeof(other), "%s/camera@1b", dir);
	(void)snprintf(link, sizeof(link), "%s/of_node", dir);
	ALP_ASSERT_EQ_INT(mkdir(node, 0700), 0);
	ALP_ASSERT_EQ_INT(mkdir(other, 0700), 0);
	ALP_ASSERT_EQ_INT(symlink("camera@1a", link), 0);
	ALP_ASSERT_TRUE(realpath(node, want) != NULL);
	ALP_ASSERT_TRUE(cam_path_is(link, want));
	ALP_ASSERT_TRUE(realpath(other, want) != NULL);
	ALP_ASSERT_TRUE(!cam_path_is(link, want));
	ALP_ASSERT_TRUE(!cam_path_is("/nonexistent/of_node", want));
	unlink(link);
	rmdir(node);
	rmdir(other);
	rmdir(dir);
}

static void test_capture_release_and_timeout(void)
{
	reset();
	g_sensor_codes[0] = MEDIA_BUS_FMT_Y10_1X10;
	g_nsensor_codes   = 1;
	cam_t c;
	make_chain(&c);
	alp_camera_config_t cfg = cfg_of(ALP_PIXFMT_GREY8, 12, 4, 0);
	ALP_ASSERT_EQ_INT(cam_configure(&c, &cfg), ALP_OK);
	ALP_ASSERT_EQ_INT(cam_alloc_buffers(&c), ALP_OK);
	ALP_ASSERT_EQ_INT(c.nbuf, CAM_NBUF);

	alp_camera_backend_state_t st;
	memset(&st, 0, sizeof(st));
	st.be_data = &c;
	alp_camera_frame_t fr;

	/* capture before start -> NOT_READY */
	ALP_ASSERT_EQ_INT(y_capture(&st, &fr, 10), ALP_ERR_NOT_READY);

	ALP_ASSERT_EQ_INT(y_start(&st), ALP_OK);
	ALP_ASSERT_EQ_INT(y_start(&st), ALP_OK); /* idempotent */
	ALP_ASSERT_EQ_INT(g_qbuf, CAM_NBUF);
	ALP_ASSERT_EQ_INT(g_streamon, 1);

	/* nothing arrives: TIMEOUT (first-frame hint goes to stderr) */
	g_poll_ret = 0;
	ALP_ASSERT_EQ_INT(y_capture(&st, &fr, 10), ALP_ERR_TIMEOUT);

	/* a frame in buffer 2: pixel 7 of row 1 = 0x3FF -> 255 after >>2 */
	pack_px((uint8_t *)g_maps[2] + 96, 7, 0x3FFu);
	g_poll_ret = 1;
	g_dq_index = 2;
	ALP_ASSERT_EQ_INT(y_capture(&st, &fr, 10), ALP_OK);
	ALP_ASSERT_EQ_INT(fr.size, 12 * 4);
	ALP_ASSERT_EQ_INT(((uint8_t *)fr.data)[12 + 7], 255);
	ALP_ASSERT_EQ_INT(fr.timestamp_us, 5250000);

	/* the unpacked frame's V4L2 buffer was requeued at capture time */
	int q = g_qbuf;
	ALP_ASSERT_EQ_INT(y_release(&st, &fr), ALP_OK);
	ALP_ASSERT_EQ_INT(g_qbuf, q);
	ALP_ASSERT_EQ_INT(y_release(&st, &fr), ALP_ERR_INVAL); /* double release */

	ALP_ASSERT_EQ_INT(y_stop(&st), ALP_OK);
	ALP_ASSERT_EQ_INT(y_stop(&st), ALP_OK); /* idempotent */
	ALP_ASSERT_EQ_INT(g_streamoff, 1);

	cam_free_buffers(&c);
}

/* Unpacked frames requeue the V4L2 buffer at capture; a held frame is
 * never overwritten; corrupt/short frames are requeued and rejected. */
static void test_capture_integrity(void)
{
	reset();
	g_sensor_codes[0] = MEDIA_BUS_FMT_Y10_1X10;
	g_nsensor_codes   = 1;
	cam_t c;
	make_chain(&c);
	alp_camera_config_t cfg = cfg_of(ALP_PIXFMT_GREY8, 12, 4, 0);
	ALP_ASSERT_EQ_INT(cam_configure(&c, &cfg), ALP_OK);
	ALP_ASSERT_EQ_INT(cam_alloc_buffers(&c), ALP_OK);
	alp_camera_backend_state_t st;
	memset(&st, 0, sizeof(st));
	st.be_data = &c;
	alp_camera_frame_t fr;
	ALP_ASSERT_EQ_INT(y_start(&st), ALP_OK);
	g_poll_ret = 1;
	g_dq_index = 1;

	/* corrupt frame: requeued, IO, nothing held */
	int q      = g_qbuf;
	g_dq_flags = V4L2_BUF_FLAG_ERROR;
	ALP_ASSERT_EQ_INT(y_capture(&st, &fr, 10), ALP_ERR_IO);
	ALP_ASSERT_EQ_INT(g_qbuf, q + 1);
	ALP_ASSERT_TRUE(!c.held[0] && !c.held[1]);

	/* short frame (bytesused < stride*height = 384) */
	g_dq_flags     = 0;
	g_dq_bytesused = 100;
	q              = g_qbuf;
	ALP_ASSERT_EQ_INT(y_capture(&st, &fr, 10), ALP_ERR_IO);
	ALP_ASSERT_EQ_INT(g_qbuf, q + 1);

	/* good frame: V4L2 buffer requeued right away, app holds slot 0 */
	g_dq_bytesused = 96u * 4u;
	q              = g_qbuf;
	ALP_ASSERT_EQ_INT(y_capture(&st, &fr, 10), ALP_OK);
	ALP_ASSERT_EQ_INT(g_qbuf, q + 1);
	void *first = fr.data;
	ALP_ASSERT_TRUE(first == c.out[0]);

	/* the same V4L2 index again must land in a different out[] slot */
	ALP_ASSERT_EQ_INT(y_capture(&st, &fr, 10), ALP_OK);
	ALP_ASSERT_TRUE(fr.data == c.out[1] && fr.data != first);

	/* release returns the slot without another QBUF */
	q = g_qbuf;
	ALP_ASSERT_EQ_INT(y_release(&st, &fr), ALP_OK);
	ALP_ASSERT_EQ_INT(g_qbuf, q);

	/* all slots held -> BUSY */
	c.held[1] = c.held[2] = c.held[3] = true;
	ALP_ASSERT_EQ_INT(y_capture(&st, &fr, 10), ALP_ERR_BUSY);

	c.streaming = false;
	cam_free_buffers(&c);
}

/* A failed start() leaves the queue empty so a retry works. */
static void test_start_failure_resets_queue(void)
{
	reset();
	g_sensor_codes[0] = MEDIA_BUS_FMT_Y10_1X10;
	g_nsensor_codes   = 1;
	cam_t c;
	make_chain(&c);
	alp_camera_config_t cfg = cfg_of(ALP_PIXFMT_GREY8, 12, 4, 0);
	ALP_ASSERT_EQ_INT(cam_configure(&c, &cfg), ALP_OK);
	ALP_ASSERT_EQ_INT(cam_alloc_buffers(&c), ALP_OK);
	alp_camera_backend_state_t st;
	memset(&st, 0, sizeof(st));
	st.be_data = &c;

	g_qbuf_fail_after = 2; /* third QBUF fails */
	ALP_ASSERT_EQ_INT(y_start(&st), ALP_ERR_IO);
	ALP_ASSERT_TRUE(!c.streaming);
	ALP_ASSERT_EQ_INT(g_streamoff, 1);

	g_qbuf_fail_after = -1;
	g_streamon_fail   = true;
	ALP_ASSERT_EQ_INT(y_start(&st), ALP_ERR_IO);
	ALP_ASSERT_EQ_INT(g_streamoff, 2);

	g_streamon_fail = false;
	ALP_ASSERT_EQ_INT(y_start(&st), ALP_OK);
	ALP_ASSERT_TRUE(c.streaming);

	c.streaming = false;
	cam_free_buffers(&c);
}

/* y_open -> start -> y_close through the discovery seam. */
static void test_open_close_lifecycle(void)
{
	reset();
	g_sensor_codes[0] = MEDIA_BUS_FMT_Y10_1X10;
	g_nsensor_codes   = 1;
	g_cam_discover    = fake_discover;

	alp_camera_config_t        cfg = cfg_of(ALP_PIXFMT_GREY8, 12, 4, 30);
	alp_camera_backend_state_t st;
	memset(&st, 0, sizeof(st));
	g_pixel_rate = 10000000;
	ALP_ASSERT_EQ_INT(y_open(&cfg, &st, NULL), ALP_OK);
	ALP_ASSERT_TRUE(st.be_data != NULL);
	ALP_ASSERT_TRUE(st.fps_x1000 > 29900u && st.fps_x1000 < 30300u);
	ALP_ASSERT_EQ_INT(g_nmap, CAM_NBUF);
	ALP_ASSERT_EQ_INT(y_start(&st), ALP_OK);

	y_close(&st); /* stops, unmaps, closes fds, frees */
	ALP_ASSERT_TRUE(st.be_data == NULL);
	ALP_ASSERT_EQ_INT(g_streamoff, 1);
	ALP_ASSERT_EQ_INT(g_munmap_calls, CAM_NBUF);
	for (unsigned i = 0; i < 3u; ++i) {
		ALP_ASSERT_TRUE(fcntl(g_hop_fd[i], F_GETFD) < 0); /* closed */
	}

	/* failure after discovery (no code for the format) cleans up too */
	g_nsensor_codes = 0;
	memset(&st, 0, sizeof(st));
	ALP_ASSERT_EQ_INT(y_open(&cfg, &st, NULL), ALP_ERR_NOSUPPORT);
	ALP_ASSERT_TRUE(st.be_data == NULL);
	for (unsigned i = 0; i < 3u; ++i) {
		ALP_ASSERT_TRUE(fcntl(g_hop_fd[i], F_GETFD) < 0);
	}
}

/* ---- media-graph walk -------------------------------------------- */

static void test_walk(void)
{
	struct media_v2_entity    ent[3] = { { .id = 1, .function = MEDIA_ENT_F_CAM_SENSOR },
		                                 { .id = 2, .function = MEDIA_ENT_F_VID_IF_BRIDGE },
		                                 { .id = 3, .function = MEDIA_ENT_F_IO_V4L } };
	struct media_v2_interface ifc[3];
	struct media_v2_pad       pad[4] = { { .id = 11, .entity_id = 1, .index = 0 },
		                                 { .id = 21, .entity_id = 2, .index = 0 },
		                                 { .id = 22, .entity_id = 2, .index = 1 },
		                                 { .id = 31, .entity_id = 3, .index = 0 } };
	struct media_v2_link      lnk[5];
	memset(ifc, 0, sizeof(ifc));
	memset(lnk, 0, sizeof(lnk));
	for (unsigned i = 0; i < 3; ++i) {
		ifc[i].id            = 201u + i;
		ifc[i].devnode.major = 81;
		ifc[i].devnode.minor = 40u + i;
		lnk[i].id            = 301u + i;
		lnk[i].source_id     = 201u + i;
		lnk[i].sink_id       = 1u + i;
		lnk[i].flags         = MEDIA_LNK_FL_INTERFACE_LINK;
	}
	lnk[3].id        = 101;
	lnk[3].source_id = 11;
	lnk[3].sink_id   = 21;
	lnk[3].flags     = MEDIA_LNK_FL_ENABLED | MEDIA_LNK_FL_IMMUTABLE;
	lnk[4].id        = 102;
	lnk[4].source_id = 22;
	lnk[4].sink_id   = 31;
	lnk[4].flags     = MEDIA_LNK_FL_ENABLED;

	cam_topo_t t = { ent, ifc, pad, lnk, 3, 3, 4, 5 };
	cam_t      c;
	memset(&c, 0, sizeof(c));
	ALP_ASSERT_EQ_INT(cam_walk(&t, 1, &c), ALP_OK);
	ALP_ASSERT_EQ_INT(c.nhop, 3);
	ALP_ASSERT_EQ_INT(c.hop[0].src_pad, 0);
	ALP_ASSERT_EQ_INT(c.hop[1].sink_pad, 0);
	ALP_ASSERT_EQ_INT(c.hop[1].src_pad, 1);
	ALP_ASSERT_EQ_INT(c.hop[1].minor, 41);
	ALP_ASSERT_EQ_INT(c.hop[2].function, MEDIA_ENT_F_IO_V4L);
	ALP_ASSERT_EQ_INT(c.hop[2].minor, 42);

	/* a disabled link leaves no path to the capture node */
	lnk[4].flags = 0;
	ALP_ASSERT_EQ_INT(cam_walk(&t, 1, &c), ALP_ERR_NOT_READY);
}

/* close() cancels a blocked capture: once y_cancel() has written the
 * eventfd, y_capture() returns NOT_READY instead of waiting (or reading a
 * frame), and the eventfd stays readable for later calls. */
static void test_cancel_wakes_capture_not_ready(void)
{
	reset();
	g_sensor_codes[0] = MEDIA_BUS_FMT_Y10_1X10;
	g_nsensor_codes   = 1;
	cam_t c;
	make_chain(&c);
	alp_camera_config_t cfg = cfg_of(ALP_PIXFMT_GREY8, 12, 4, 0);
	ALP_ASSERT_EQ_INT(cam_configure(&c, &cfg), ALP_OK);
	ALP_ASSERT_EQ_INT(cam_alloc_buffers(&c), ALP_OK);
	c.cancel_fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	ALP_ASSERT_TRUE(c.cancel_fd >= 0);

	alp_camera_backend_state_t st;
	memset(&st, 0, sizeof(st));
	st.be_data = &c;
	alp_camera_frame_t fr;
	ALP_ASSERT_EQ_INT(y_start(&st), ALP_OK);

	g_poll_ret = 1; /* a frame IS ready: the cancel still wins */
	y_cancel(&st);
	ALP_ASSERT_EQ_INT(y_capture(&st, &fr, 10), ALP_ERR_NOT_READY);
	ALP_ASSERT_EQ_INT(y_capture(&st, &fr, UINT32_MAX), ALP_ERR_NOT_READY);

	(void)y_stop(&st);
	close(c.cancel_fd);
	cam_free_buffers(&c);
	cam_close_hops(&c);
}

/* ---- cached capture buffers (#2792) ------------------------------- */

static void cached_open(cam_t *c, alp_camera_backend_state_t *st, uint32_t mbus)
{
	g_sensor_codes[0] = mbus;
	g_nsensor_codes   = 1;
	make_chain(c);
	alp_camera_config_t cfg = cfg_of(ALP_PIXFMT_GREY8, 12, 4, 0);
	ALP_ASSERT_EQ_INT(cam_configure(c, &cfg), ALP_OK);
	memset(st, 0, sizeof(*st));
	st->be_data = c;
	g_poll_ret  = 1;
}

/* Capture from V4L2 buffer @p idx holding value @p v (10 bit) in pixel 7 of
 * row 1, written by the "camera" into @p mem; the frame must show exactly it. */
static void expect_frame(alp_camera_backend_state_t *st, uint8_t *mem, uint32_t idx, uint32_t v)
{
	alp_camera_frame_t fr;
	memset(mem, 0, sizeof(g_dram[0]));
	pack_px(mem + 96, 7, v);
	g_dq_index = idx;
	ALP_ASSERT_EQ_INT(y_capture(st, &fr, 10), ALP_OK);
	ALP_ASSERT_EQ_INT(((uint8_t *)fr.data)[12 + 7], v >> 2);
	ALP_ASSERT_EQ_INT(((uint8_t *)fr.data)[0], 0);
	ALP_ASSERT_EQ_INT(y_release(st, &fr), ALP_OK);
}

/* Supported: one REQBUFS, no bounce buffer, fresh data each time a buffer comes
 * round again, buffers requeued in the order they came, no sync opt-out. */
static void test_cached_buffers(void)
{
	static const uint32_t      order[] = { 2, 0, 3, 1, 2, 2 };
	cam_t                      c;
	alp_camera_backend_state_t st;
	reset();
	g_hints = true;
	cached_open(&c, &st, MEDIA_BUS_FMT_Y10_1X10);
	ALP_ASSERT_EQ_INT(cam_alloc_buffers(&c), ALP_OK);
	ALP_ASSERT_TRUE(c.cached && c.scratch == NULL);
	ALP_ASSERT_EQ_INT(g_reqbufs_calls, 1);
	ALP_ASSERT_EQ_INT(y_start(&st), ALP_OK);
	g_nqlog = 0;
	for (unsigned i = 0; i < 6u; ++i)
		expect_frame(&st, g_dram[order[i]], order[i], 100u + 40u * i);
	ALP_ASSERT_EQ_INT(g_nqlog, 6);
	ALP_ASSERT_TRUE(memcmp(g_qlog, order, sizeof(order)) == 0);
	ALP_ASSERT_EQ_INT(
	    g_qbuf_flags & (V4L2_BUF_FLAG_NO_CACHE_CLEAN | V4L2_BUF_FLAG_NO_CACHE_INVALIDATE), 0);
	c.streaming = false;
	cam_free_buffers(&c);
}

/* Direct frames (no unpack) point into the cached buffer: it goes back to the
 * camera at release(), not before, in release order. */
static void test_cached_direct_frames(void)
{
	cam_t                      c;
	alp_camera_backend_state_t st;
	alp_camera_frame_t         a, b;
	reset();
	g_hints = true;
	cached_open(&c, &st, MEDIA_BUS_FMT_Y8_1X8);
	c.copy = false; /* as if bytesperline == width */
	ALP_ASSERT_EQ_INT(cam_alloc_buffers(&c), ALP_OK);
	ALP_ASSERT_EQ_INT(y_start(&st), ALP_OK);
	g_nqlog      = 0;
	g_dram[1][5] = 11;
	g_dram[3][5] = 33;
	g_dq_index   = 1;
	ALP_ASSERT_EQ_INT(y_capture(&st, &a, 10), ALP_OK);
	g_dq_index = 3;
	ALP_ASSERT_EQ_INT(y_capture(&st, &b, 10), ALP_OK);
	ALP_ASSERT_EQ_INT(g_nqlog, 0);
	ALP_ASSERT_EQ_INT(((uint8_t *)a.data)[5], 11);
	ALP_ASSERT_EQ_INT(((uint8_t *)b.data)[5], 33);
	ALP_ASSERT_EQ_INT(y_release(&st, &b), ALP_OK);
	ALP_ASSERT_EQ_INT(y_release(&st, &a), ALP_OK);
	ALP_ASSERT_TRUE(g_nqlog == 2u && g_qlog[0] == 3u && g_qlog[1] == 1u);
	c.streaming = false;
	cam_free_buffers(&c);
}

/* Not offered (flag cleared, or only echoed) or refused with an error at
 * REQBUFS: uncached buffers with the bounce copy, and no error. */
static void test_cached_refused_at_reqbufs(void)
{
	for (int mode = 0; mode < 3; ++mode) {
		cam_t                      c;
		alp_camera_backend_state_t st;
		reset();
		g_echo_flag       = mode == 1;
		g_hints           = mode == 2;
		g_reqbufs_no_hint = mode == 2;
		cached_open(&c, &st, MEDIA_BUS_FMT_Y10_1X10);
		ALP_ASSERT_EQ_INT(cam_alloc_buffers(&c), ALP_OK);
		ALP_ASSERT_TRUE(!c.cached && c.scratch != NULL);
		ALP_ASSERT_EQ_INT(g_reqbufs_calls, mode == 2 ? 2 : 1);
		ALP_ASSERT_EQ_INT(y_start(&st), ALP_OK);
		expect_frame(&st, g_maps[2], 2, 0x3FFu);
		c.streaming = false;
		cam_free_buffers(&c);
	}
}

/* Cached buffers that QBUF refuses are replaced once by uncached ones. */
static void test_cached_refused_at_qbuf(void)
{
	cam_t                      c;
	alp_camera_backend_state_t st;
	reset();
	g_hints          = true;
	g_qbuf_no_cached = true;
	cached_open(&c, &st, MEDIA_BUS_FMT_Y10_1X10);
	ALP_ASSERT_EQ_INT(cam_alloc_buffers(&c), ALP_OK);
	ALP_ASSERT_TRUE(c.cached);
	ALP_ASSERT_EQ_INT(y_start(&st), ALP_OK);
	ALP_ASSERT_TRUE(c.streaming && !c.cached && c.scratch != NULL);
	ALP_ASSERT_EQ_INT(g_munmap_calls, CAM_NBUF); /* the refused set is gone */
	ALP_ASSERT_EQ_INT(g_reqbufs_free, 1);
	ALP_ASSERT_EQ_INT(g_qbuf, CAM_NBUF);
	expect_frame(&st, g_maps[1], 1, 0x3FFu);

	/* a later start() does not ask for cached buffers again */
	ALP_ASSERT_EQ_INT(y_stop(&st), ALP_OK);
	ALP_ASSERT_EQ_INT(y_start(&st), ALP_OK);
	ALP_ASSERT_EQ_INT(g_reqbufs_calls, 2);
	c.streaming = false;
	cam_free_buffers(&c);

	/* a frame the app holds is never freed: the start() fails instead */
	reset();
	g_hints = true;
	cached_open(&c, &st, MEDIA_BUS_FMT_Y10_1X10);
	ALP_ASSERT_EQ_INT(cam_alloc_buffers(&c), ALP_OK);
	c.held[0]        = true;
	g_qbuf_no_cached = true;
	ALP_ASSERT_EQ_INT(y_start(&st), ALP_ERR_IO);
	ALP_ASSERT_EQ_INT(g_munmap_calls, 0);
	c.held[0] = false;
	/* released, but no memory for the new set: an error, then a retry works */
	g_reqbufs_fail = true;
	ALP_ASSERT_EQ_INT(y_start(&st), ALP_ERR_NOMEM);
	g_reqbufs_fail = false;
	g_nmap         = 0;
	ALP_ASSERT_EQ_INT(y_start(&st), ALP_OK);
	ALP_ASSERT_TRUE(!c.cached);
	c.streaming = false;
	cam_free_buffers(&c);
}

/* Cached buffers that cannot be mapped: open() still works, uncached. */
static void test_cached_refused_at_mmap(void)
{
	reset();
	g_hints                        = true;
	g_mmap_no_cached               = true;
	g_sensor_codes[0]              = MEDIA_BUS_FMT_Y10_1X10;
	g_nsensor_codes                = 1;
	g_cam_discover                 = fake_discover;
	alp_camera_config_t        cfg = cfg_of(ALP_PIXFMT_GREY8, 12, 4, 0);
	alp_camera_backend_state_t st;
	memset(&st, 0, sizeof(st));
	ALP_ASSERT_EQ_INT(y_open(&cfg, &st, NULL), ALP_OK);
	if (st.be_data != NULL) ALP_ASSERT_TRUE(!((cam_t *)st.be_data)->cached);
	y_close(&st);
}

/* The kernel reports no error for its cache sync; a failing DQBUF is the only
 * error the backend can see there, and it must hand out no frame. */
static void test_cached_dqbuf_failure_gives_no_frame(void)
{
	cam_t                      c;
	alp_camera_backend_state_t st;
	alp_camera_frame_t         fr = { 0 };
	reset();
	g_hints = true;
	cached_open(&c, &st, MEDIA_BUS_FMT_Y10_1X10);
	ALP_ASSERT_EQ_INT(cam_alloc_buffers(&c), ALP_OK);
	ALP_ASSERT_EQ_INT(y_start(&st), ALP_OK);
	g_dqbuf_fail = true;
	ALP_ASSERT_EQ_INT(y_capture(&st, &fr, 10), ALP_ERR_IO);
	ALP_ASSERT_TRUE(fr.data == NULL && !c.held[0]);
	g_dqbuf_fail = false;
	expect_frame(&st, g_dram[0], 0, 0x3FFu);
	c.streaming = false;
	cam_free_buffers(&c);
}

int main(void)
{
	test_cached_buffers();
	test_cached_direct_frames();
	test_cached_refused_at_reqbufs();
	test_cached_refused_at_qbuf();
	test_cached_refused_at_mmap();
	test_cached_dqbuf_failure_gives_no_frame();
	test_cancel_wakes_capture_not_ready();
	test_missing_alias_is_not_ready();
	test_negotiation_y10_grey8();
	test_negotiation_other_pixfmts();
	test_bayer_colour_sensor_raw10_only();
	test_fps();
	test_subdev_adjust_is_inval();
	test_cr10_unpack();
	test_cr10_unpack_mapped_reads_only_row_data();
	test_close_restores_vblank();
	test_open_failure_after_fps_restores_vblank();
	test_8bit_padded_stride_is_repacked();
	test_requeue_failure();
	test_scan_continues_past_failed_media();
	test_path_is();
	test_capture_release_and_timeout();
	test_capture_integrity();
	test_start_failure_resets_queue();
	test_open_close_lifecycle();
	test_walk();

	ALP_TEST_SUMMARY();
}
