// SPDX-License-Identifier: GPL-2.0-only
/*
 * MediaTek MT6885 userspace video codec communication service.
 *
 * The original MT6885 VCU ABI is implemented by an ARM daemon. It has two
 * receiver threads, one for each codec direction, and a shared data area.
 * No MMIO, physical addresses, command queues or arbitrary DMA mappings
 * are delegated to the daemon.
 */
#define pr_fmt(fmt) "mtk-vcu: " fmt

#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/pid.h>
#include <linux/sched/signal.h>
#include <linux/sizes.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/videodev2.h>
#include <linux/vmalloc.h>
#include <linux/wait.h>
#include <media/mediatek/mtk-vcu.h>
#include <uapi/linux/mtk-vcu.h>

#include "mtk-vcu-dma.h"
#include "mtk-vcu-gce.h"
#include "mtk-vcu-test.h"

#define VCU_INIT		0
#define VCU_DEC_COMMON		1
#define VCU_DEC_H264		2
#define VCU_DEC_HEVC		3
#define VCU_DEC_VP9		6
#define VCU_ENC_COMMON		14
#define VCU_ENC_H264		15
#define VCU_ENC_HEVC		16
/* Legacy format codes used by the CPH2201 service. */
#define VCU_FMT_MT21S		v4l2_fourcc('M', '2', '1', 'S')
#define VCU_FMT_HEVC		v4l2_fourcc('H', '2', '6', '5')
#define VCU_HEVC_MAIN		2
#define VCU_HEVC_MAIN_3_1	8
#define VCU_IPI_MAX		50
#define VCU_DEC_OPEN		0xa000
#define VCU_DEC_START		0xa001
#define VCU_DEC_CLOSE		0xa003
#define VCU_DEC_SET_PARAM	0xa005
#define VCU_DEC_QUERY		0xa006
#define VCU_DEC_QUERY_ACK	0xb006
#define VCU_ENC_OPEN		0xc000
#define VCU_ENC_SET_PARAM	0xc001
#define VCU_ENC_ENCODE		0xc002
#define VCU_ENC_ENCODE_ACK	0xd005
#define VCU_ENC_PUT_BUFFER	0xe003
#define VCU_ENC_CLOSE		0xc003
#define VCU_ENC_QUERY		0xc004
#define VCU_ENC_QUERY_ACK	0xd004
#define VCU_DEC_GET_FORMATS	8
#define VCU_ENC_GET_FORMATS	0

#define VCU_DEC_FRAME_SIZE	1
#define VCU_ENC_NV12		6
#define VCU_ACK_OFFSET		0x1000
#define VCU_TIMEOUT_MS		1500

/* The MT6885 firmware ABI has 64 frame slots, independent of VIDEO_MAX_FRAME. */
#define VCU_DEC_VSI_SIZE	13752
#define VCU_ENC_VSI_SIZE	2016

struct vcu_init {
	u32 running;
	u8 version[16];
	u32 dec_caps;
	u32 enc_caps;
};

/* The service echoes these two tokens unchanged. Never pass pointers. */
struct vcu_query {
	u32 cmd;
	u32 param;
	u64 instance;
	u64 token;
};

struct vcu_ack {
	u32 cmd;
	s32 status;
	u64 instance;
	u32 param;
	u32 reserved;
	u64 token;
	u32 address;
	u32 padding;
};

struct vcu_open_msg {
	u32 cmd;
	u32 reserved;
	u64 instance;
};

struct vcu_close_msg {
	u32 cmd;
	u32 address;
};

struct vcu_dec_param {
	u32 cmd;
	u32 address;
	u32 id;
	u32 data[8];
};

struct vcu_enc_param {
	u32 cmd;
	u32 address;
	u32 id;
	u32 count;
	u32 data[8];
};

/* Prefix of the MT6885 venc_vsi. All optional modes default to zero. */
struct vcu_enc_config {
	u32 format;
	u32 bitrate;
	u32 width;
	u32 height;
	u32 stride;
	u32 coded_height;
	u32 gop_size;
	u32 intra_period;
	u32 fps;
	u32 profile;
	u32 level;
	u32 wfd;
	u32 operation_rate;
	u32 scenario;
	u32 prepend_header;
	u32 bitrate_mode;
	u32 roi_rc_qp;
	u32 roi_enabled;
	u32 heif_grid_size;
	u32 color[17];
	u32 resolution_change;
	u32 max_width;
	u32 max_height;
	u32 b_frames;
	u32 slbc_ready;
	u32 i_qp;
	u32 p_qp;
	u32 b_qp;
	u32 svp_mode;
	u32 secure_handle;
	u32 tsvc;
	u32 max_qp;
	u32 min_qp;
	u32 qp_delta;
	u32 qp_mode;
	u32 frame_qp;
	u32 max_ref_p;
	u32 max_ref_buf;
	u32 dummy_nal;
};

struct vcu_session_ack {
	u32 cmd;
	s32 status;
	u64 instance;
	u32 address;
	u32 reserved;
};

static_assert(sizeof(struct vcu_dec_param) == 44);
static_assert(sizeof(struct vcu_enc_param) == 48);
static_assert(sizeof(struct vcu_enc_config) == 220);
static_assert(sizeof(struct vcu_open_msg) == 16);
static_assert(sizeof(struct vcu_close_msg) == 8);
static_assert(sizeof(struct vcu_session_ack) == 24);
static_assert(sizeof(struct mtk_vcu_message) == 88);
static_assert(sizeof(struct mtk_vcu_format) == 12);
static_assert(sizeof(struct vcu_query) == 24);
static_assert(sizeof(struct vcu_ack) == 40);

struct mtk_vcu_ctx {
	u64 instance;
	u32 ipi;
	bool configured;
	u32 address;
	bool encoder;
};

struct vcu_transaction {
	struct mtk_vcu_message request;
	struct completion done;
	u32 expected;
	int result;
};

struct vcu_channel {
	struct mtk_vcu_ctx *ctx;
	struct vcu_transaction *active;
	u64 serial;
	bool seen_get;
	struct mtk_vcu_format formats[MTK_VCU_MAX_DEC_FORMATS];
	unsigned int count;
	bool pending;
	bool dispatched;
};

struct vcu_test_slot {
	struct file *owner;
	struct mtk_vcu_test_buffer buf;
};

struct vcu_session {
	struct pid *owner;
	unsigned int opens;
	void *shmem;
	unsigned long base;
	unsigned long size;
	bool running;
	bool stopped;
	u64 generation;
	struct vcu_channel channels[2];
	struct vcu_test_slot tests[4];
	bool inspecting;
	bool inspected;
};

/* All descriptors and mappings of the daemon belong to one session. */
static struct vcu_session vcu;
/* Never reuse tokens across daemon exits. Protected by vcu_lock. */
static u64 vcu_serial;
static DEFINE_MUTEX(vcu_lock);
static DECLARE_WAIT_QUEUE_HEAD(vcu_wait);

/**
 * mtk_vcu_get_formats() - snapshot a validated codec format table
 * @encoder: true for encoding, false for decoding
 * @formats: caller-provided array
 * @capacity: number of array entries
 *
 * Return: table length, -ENODEV if offline, -EAGAIN during discovery,
 * -ENOSPC for a short array or -EINVAL for an invalid destination.
 */
int mtk_vcu_get_formats(bool encoder, struct mtk_vcu_format *formats, unsigned int capacity)
{
	const struct vcu_channel *chan = &vcu.channels[encoder];

	if (!formats)
		return -EINVAL;

	guard(mutex)(&vcu_lock);
	if (!vcu.running)
		return -ENODEV;
	if (!chan->count)
		return -EAGAIN;
	if (chan->count > capacity)
		return -ENOSPC;
	memcpy(formats, chan->formats, chan->count * sizeof(*formats));
	return chan->count;
}
EXPORT_SYMBOL_GPL(mtk_vcu_get_formats);

static void vcu_finish(struct vcu_channel *chan, int result)
{
	struct vcu_transaction *txn = chan->active;

	lockdep_assert_held(&vcu_lock);
	chan->active = NULL;
	WRITE_ONCE(chan->pending, false);
	chan->dispatched = false;
	txn->result = result;
	complete(&txn->done);
}

static void vcu_disconnect(void)
{
	unsigned int i;

	lockdep_assert_held(&vcu_lock);
	for (i = 0; i < ARRAY_SIZE(vcu.channels); i++) {
		struct vcu_channel *chan = &vcu.channels[i];

		if (chan->active)
			vcu_finish(chan, -ESHUTDOWN);
		chan->ctx = NULL;
		chan->count = 0;
		chan->dispatched = false;
		WRITE_ONCE(chan->pending, false);
	}
	vcu.inspecting = false;
	vcu.inspected = false;
	vcu.running = false;
	WRITE_ONCE(vcu.stopped, true);
	wake_up_all(&vcu_wait);
}

static int vcu_call(struct mtk_vcu_ctx *ctx, u32 cmd, const void *data, size_t size)
{
	struct vcu_channel *chan = &vcu.channels[ctx->encoder];
	struct vcu_transaction txn = {
		.request.id = ctx->ipi,
		.request.len = size,
		.expected = cmd == VCU_ENC_ENCODE ? VCU_ENC_ENCODE_ACK : cmd + VCU_ACK_OFFSET,
	};

	if (size > sizeof(txn.request.data))
		return -EMSGSIZE;
	memcpy(txn.request.data, data, size);
	init_completion(&txn.done);
	{
		guard(mutex)(&vcu_lock);
		if (chan->ctx != ctx)
			return -ESHUTDOWN;
		if (chan->active)
			return -EBUSY;
		chan->active = &txn;
		chan->serial = ++vcu_serial;
		WRITE_ONCE(chan->pending, true);
		wake_up_all(&vcu_wait);
	}

	/* Detach the stack transaction before returning, even on timeout. */
	wait_for_completion_timeout(&txn.done, msecs_to_jiffies(VCU_TIMEOUT_MS));
	guard(mutex)(&vcu_lock);
	if (chan->active == &txn)
		vcu_finish(chan, -ETIMEDOUT);
	return txn.result;
}

/**
 * mtk_vcu_session_open() - acquire a daemon video session
 * @encoder: true for encoding, false for decoding
 * @fourcc: V4L2 compressed format
 *
 * Only one session per direction is supported. The caller must serialize
 * operations on each session and release it with mtk_vcu_session_close().
 *
 * Return: an opaque session handle or an error pointer.
 */
struct mtk_vcu_ctx *mtk_vcu_session_open(bool encoder, u32 fourcc)
{
	struct vcu_channel *chan = &vcu.channels[encoder];
	struct mtk_vcu_ctx *ctx __free(kfree) = kzalloc_obj(*ctx);
	struct vcu_open_msg msg = { .cmd = encoder ? VCU_ENC_OPEN : VCU_DEC_OPEN };
	int ret;

	if (!ctx)
		return ERR_PTR(-ENOMEM);
	switch (fourcc) {
	case V4L2_PIX_FMT_H264:
		ctx->ipi = encoder ? VCU_ENC_H264 : VCU_DEC_H264;
		break;
	case V4L2_PIX_FMT_HEVC:
		ctx->ipi = encoder ? VCU_ENC_HEVC : VCU_DEC_HEVC;
		fourcc = VCU_FMT_HEVC;
		break;
	case V4L2_PIX_FMT_VP9:
		if (encoder)
			return ERR_PTR(-EOPNOTSUPP);
		ctx->ipi = VCU_DEC_VP9;
		break;
	default:
		return ERR_PTR(-EOPNOTSUPP);
	}
	{
		unsigned int i;

		guard(mutex)(&vcu_lock);
		if (!vcu.running)
			return ERR_PTR(-ENODEV);
		if (!chan->count)
			return ERR_PTR(-EAGAIN);
		for (i = 0; i < chan->count; i++)
			if (chan->formats[i].type == encoder && chan->formats[i].fourcc == fourcc)
				break;
		if (i == chan->count)
			return ERR_PTR(-EOPNOTSUPP);
		if (chan->ctx)
			return ERR_PTR(-EBUSY);
		ctx->encoder = encoder;
		ctx->instance = ++vcu_serial;
		msg.instance = ctx->instance;
		chan->ctx = ctx;
		if (encoder)
			vcu.inspected = false;
	}
	ret = vcu_call(ctx, msg.cmd, &msg, sizeof(msg));
	if (ret) {
		guard(mutex)(&vcu_lock);
		if (chan->ctx == ctx)
			chan->ctx = NULL;
		return ERR_PTR(ret);
	}
	return_ptr(ctx);
}
EXPORT_SYMBOL_GPL(mtk_vcu_session_open);

/**
 * mtk_vcu_session_close() - release a video session, including on daemon failure
 * @ctx: session returned by mtk_vcu_session_open()
 *
 * Return: 0 on success or a negative error code.
 */
int mtk_vcu_session_close(struct mtk_vcu_ctx *ctx)
{
	struct vcu_channel *chan = &vcu.channels[ctx->encoder];
	struct vcu_close_msg msg = {
		.cmd = ctx->encoder ? VCU_ENC_CLOSE : VCU_DEC_CLOSE,
		.address = ctx->address,
	};
	int ret;

	ret = vcu_call(ctx, msg.cmd, &msg, sizeof(msg));
	guard(mutex)(&vcu_lock);
	if (chan->ctx == ctx)
		chan->ctx = NULL;
	kfree(ctx);
	return ret;
}
EXPORT_SYMBOL_GPL(mtk_vcu_session_close);

static int vcu_init_service(const struct mtk_vcu_message *msg)
{
	struct vcu_init init;

	if (msg->len < sizeof(init))
		return -EINVAL;
	memcpy(&init, msg->data, sizeof(init));
	if (init.running > 1)
		return -EINVAL;

	guard(mutex)(&vcu_lock);
	if (init.running && vcu.running)
		return -EALREADY;
	if (!init.running) {
		vcu_disconnect();
	} else {
		vcu.generation = ++vcu_serial;
		vcu.channels[0].serial = vcu.generation;
		vcu.channels[1].serial = vcu.generation;
		vcu.running = true;
		WRITE_ONCE(vcu.stopped, false);
		WRITE_ONCE(vcu.channels[0].pending, true);
		WRITE_ONCE(vcu.channels[1].pending, true);
		wake_up_all(&vcu_wait);
	}
	pr_info("daemon %s\n", vcu.running ? "online" : "offline");
	return 0;
}

static void vcu_format_query(struct mtk_vcu_message *msg, bool encoder)
{
	struct vcu_query query = {
		.cmd = encoder ? VCU_ENC_QUERY : VCU_DEC_QUERY,
		.param = encoder ? VCU_ENC_GET_FORMATS : VCU_DEC_GET_FORMATS,
		.instance = encoder ? VCU_ENC_COMMON : VCU_DEC_COMMON,
		.token = vcu.generation,
	};

	msg->id = query.instance;
	msg->len = sizeof(query);
	memcpy(msg->data, &query, sizeof(query));
}

static int vcu_get_message(struct mtk_vcu_message __user *out)
{
	struct mtk_vcu_message msg = {};
	u64 serial;
	struct vcu_channel *chan;
	bool encoder;
	s32 id;
	int ret;

	if (get_user(id, &out->id))
		return -EFAULT;
	/* GET uses the id only as a mailbox selector, including IPI_MAX. */
	if (id < -1 || id > VCU_IPI_MAX) {
		pr_warn_ratelimited("%s invalid receiver id %d\n", current->comm, id);
		return -EINVAL;
	}
	encoder = id < 0 || id >= VCU_ENC_COMMON;
	chan = &vcu.channels[encoder];
	{
		guard(mutex)(&vcu_lock);
		if (!chan->seen_get) {
			pr_info("%s receiver id %d\n", current->comm, id);
			chan->seen_get = true;
		}
	}
	for (;;) {
		ret = wait_event_freezable(vcu_wait, READ_ONCE(chan->pending) ||
					   READ_ONCE(vcu.stopped));
		if (ret)
			return ret;

		guard(mutex)(&vcu_lock);
		if (!vcu.running)
			return -ESHUTDOWN;
		if (!chan->pending)
			continue;
		serial = chan->serial;
		if (chan->active)
			msg = chan->active->request;
		else
			vcu_format_query(&msg, encoder);
		WRITE_ONCE(chan->pending, false);
		chan->dispatched = true;
		break;
	}

	if (copy_to_user(out, &msg, sizeof(msg))) {
		guard(mutex)(&vcu_lock);
		if (serial == chan->serial && chan->dispatched) {
			chan->dispatched = false;
			WRITE_ONCE(chan->pending, true);
			wake_up_all(&vcu_wait);
		}
		return -EFAULT;
	}
	return 0;
}

static bool vcu_valid_address(u32 address, size_t size)
{
	lockdep_assert_held(&vcu_lock);
	return vcu.base && address >= vcu.base && size <= vcu.size &&
	       address - vcu.base <= vcu.size - size;
}

static int vcu_set_encode_params(struct mtk_vcu_ctx *ctx, u32 width, u32 height)
{
	struct vcu_enc_param msg = {
		.cmd = VCU_ENC_SET_PARAM,
		.address = ctx->address,
	};
	struct vcu_enc_config config = {
		.format = VCU_ENC_NV12,
		.bitrate = 1000000,
		.width = width,
		.height = height,
		.stride = width,
		.coded_height = height,
		.gop_size = 30,
		.intra_period = 30,
		.fps = 30,
		.profile = V4L2_MPEG_VIDEO_H264_PROFILE_BASELINE,
		.level = V4L2_MPEG_VIDEO_H264_LEVEL_3_1,
		.max_qp = 51,
	};
	struct vcu_channel *chan = &vcu.channels[1];
	unsigned int i;

	{
		guard(mutex)(&vcu_lock);
		if (ctx->ipi == VCU_ENC_HEVC) {
			config.profile = VCU_HEVC_MAIN;
			config.level = VCU_HEVC_MAIN_3_1;
		}
		if (chan->ctx != ctx || !vcu_valid_address(ctx->address, VCU_ENC_VSI_SIZE))
			return -ESHUTDOWN;
		for (i = 0; i < chan->count; i++) {
			const struct mtk_vcu_format *fmt = &chan->formats[i];

			if (fmt->type == MTK_VCU_FMT_FRAME && fmt->num_planes == 2 &&
			    fmt->fourcc == V4L2_PIX_FMT_NV12M)
				break;
		}
		if (i == chan->count)
			return -EOPNOTSUPP;
		memcpy(vcu.shmem + (ctx->address - vcu.base), &config, sizeof(config));
	}
	return vcu_call(ctx, msg.cmd, &msg, sizeof(msg));
}

/**
 * mtk_vcu_session_configure() - set coded size for a new video session
 * @ctx: session returned by mtk_vcu_session_open()
 * @width: frame width, multiple of 16
 * @height: frame height, multiple of 32
 *
 * Encoder sessions use two-plane NV12 and level 3.1, 1 Mbps at
 * 30 fps. Decoder sessions receive the initial container dimensions.
 *
 * Return: 0 on a successful daemon reply or a negative error code.
 */
int mtk_vcu_session_configure(struct mtk_vcu_ctx *ctx, u32 width, u32 height)
{
	struct vcu_dec_param msg = {
		.cmd = VCU_DEC_SET_PARAM,
		.address = ctx->address,
		.id = VCU_DEC_FRAME_SIZE,
		.data = { width, height },
	};
	int ret;

	if (ctx->configured)
		return -EALREADY;
	if (width < 160 || width > 1280 || height < 128 || height > 720 ||
	    !IS_ALIGNED(width, 16) || !IS_ALIGNED(height, 32))
		return -EINVAL;
	if (ctx->encoder)
		ret = vcu_set_encode_params(ctx, width, height);
	else
		ret = vcu_call(ctx, msg.cmd, &msg, sizeof(msg));
	if (!ret)
		ctx->configured = true;
	return ret;
}
EXPORT_SYMBOL_GPL(mtk_vcu_session_configure);

#if IS_ENABLED(CONFIG_VIDEO_MEDIATEK_VCU_TEST) && IS_ENABLED(CONFIG_VIDEO_MEDIATEK_VCU_DMA)
/* Firmware layout, including the 64-entry rings in the CPH2201 service. */
struct vcu_dec_probe {
	u8 rings[6704];
	u32 dpb_size, changes;
	u64 bs_dma, bs_fd;
	u64 fb_dma[8], fb_fd[8];
	u64 bs_token, fb_token;
	u32 planes, index, wait_key_frame, error_map;
	u64 timestamp;
	u32 queued, padding;
	u32 width, height, coded_width, coded_height, sizes[8];
	u32 depth, layout, fourcc;
};

struct vcu_enc_probe {
	u8 config[256];
	u64 bs_tokens[64], fb_tokens[64];
	u32 sizes[64], keyframes[64];
	u32 read_idx, write_idx, count, reserved;
	u64 bs_dma, bs_fd;
	u64 fb_dma[8], fb_fd[8];
	u64 bs_token, fb_token;
};

struct vcu_dec_start {
	u32 cmd, address, used, length, flags, reserved;
};

struct vcu_enc_start {
	u32 cmd, address, input[3], size[3], bs_addr, bs_size, offset[3];
	s16 input_fd[3], bs_fd;
	u8 planes, mode;
	u16 pad;
	u32 meta_size;
	s16 meta_fd;
	u16 reserved;
	u32 qpmap;
};

static_assert(offsetof(struct vcu_dec_probe, width) == 6904);
static_assert(offsetof(struct vcu_enc_probe, bs_token) == 1952);
static_assert(sizeof(struct vcu_dec_start) == 24);
static_assert(sizeof(struct vcu_enc_start) == 76);
static_assert(sizeof(struct mtk_vcu_test_buffer) == 48);

static int vcu_register_test_buffer(struct file *file, void __user *ptr)
{
	struct mtk_vcu_test_buffer buf;
	struct vcu_test_slot *slot;
	int ret;

	if (copy_from_user(&buf, ptr, sizeof(buf)))
		return -EFAULT;
	if (buf.fourcc && (buf.role != MTK_VCU_TEST_INPUT ||
			   (buf.fourcc != V4L2_PIX_FMT_H264 && buf.fourcc != V4L2_PIX_FMT_HEVC &&
			    buf.fourcc != V4L2_PIX_FMT_VP9)))
		return -EINVAL;
	if (buf.fd < 0 || buf.fd > S16_MAX || buf.bytesused > buf.mem.len)
		return -EINVAL;
	switch (buf.role) {
	case MTK_VCU_TEST_INPUT:
	case MTK_VCU_TEST_OUTPUT:
		if (buf.mem.len != SZ_64K || (buf.role == MTK_VCU_TEST_INPUT) != !!buf.bytesused)
			return -EINVAL;
		break;
	case MTK_VCU_TEST_LUMA:
	case MTK_VCU_TEST_CHROMA:
		if (!IS_ENABLED(CONFIG_VIDEO_MEDIATEK_VCU_GCE) || buf.bytesused != buf.mem.len ||
		    buf.mem.len != (buf.role == MTK_VCU_TEST_LUMA ? 320 * 256 : 320 * 128))
			return -EINVAL;
		break;
	default:
		return -EINVAL;
	}
	CLASS(fd, f)(buf.fd);
	if (fd_empty(f) || fd_file(f) != file)
		return -EBADF;

	guard(mutex)(&vcu_lock);
	slot = &vcu.tests[buf.role];
	if (vcu.running || slot->owner)
		return -EBUSY;
	ret = mtk_vcu_dma_check(file, &buf.mem, NULL, 0);
	if (ret)
		return ret;
	for (unsigned int i = 0; i < ARRAY_SIZE(vcu.tests); i++)
		if (vcu.tests[i].owner && vcu.tests[i].buf.mem.tag == buf.mem.tag)
			return -EEXIST;
	slot->owner = file;
	slot->buf = buf;
	return 0;
}

u32 mtk_vcu_test_format(void)
{
	guard(mutex)(&vcu_lock);
	return vcu.tests[MTK_VCU_TEST_INPUT].buf.fourcc ?: V4L2_PIX_FMT_H264;
}

/* Check all parameter sets in order within the private byte snapshot. */
static bool vcu_header_valid(const u8 *data, u32 size, bool hevc)
{
	unsigned int expected = hevc ? 32 : 7;
	unsigned int last = hevc ? 34 : 8;
	unsigned int i = 0;

	while (i + 5 < size) {
		if (memcmp(data + i, "\0\0\0\1", 4)) {
			if (!i)
				return false;
			i++;
			continue;
		}
		i += 4;
		if (data[i] & 0x80 || (hevc && !(data[i + 1] & 7)))
			return false;
		if ((hevc ? data[i] >> 1 : data[i] & 0x1f) != expected)
			return false;
		if (expected++ == last)
			return true;
		i += hevc ? 2 : 1;
	}
	return false;
}

/* The protocol test consumes one input access unit or generates SPS/PPS.
 * The daemon performs both operations before any frame is submitted to GCE.
 */
int mtk_vcu_test_header(struct mtk_vcu_ctx *ctx)
{
	struct vcu_test_slot *slot = &vcu.tests[ctx->encoder];
	struct vcu_dec_start dec = { .cmd = VCU_DEC_START, .address = ctx->address };
	struct vcu_enc_start enc = { .cmd = VCU_ENC_ENCODE, .address = ctx->address, .mode = 2 };
	struct vcu_channel *chan = &vcu.channels[ctx->encoder];
	struct mtk_vcu_test_buffer buf;
	u64 token;
	int ret;

	{
		guard(mutex)(&vcu_lock);
		if (chan->ctx != ctx || !ctx->configured)
			return -ESHUTDOWN;
		if (!slot->owner)
			return -ENODATA;
		buf = slot->buf;
		ret = mtk_vcu_dma_check(slot->owner, &buf.mem, NULL, 0);
		if (ret)
			return ret;
		token = ++vcu_serial;
		if (ctx->encoder) {
			struct vcu_enc_probe *vsi = vcu.shmem + (ctx->address - vcu.base);

			vsi->bs_token = token;
			vsi->fb_token = 0;
			enc.bs_addr = buf.mem.iova;
			enc.bs_size = buf.mem.len;
			enc.bs_fd = buf.fd;
		} else {
			struct vcu_dec_probe *vsi = vcu.shmem + (ctx->address - vcu.base);

			vsi->bs_dma = SZ_4G | buf.mem.iova;
			vsi->bs_fd = buf.fd;
			vsi->bs_token = token;
			vsi->fb_token = 0;
			dec.used = buf.bytesused;
			dec.length = buf.mem.len;
		}
	}
	if (ctx->encoder)
		ret = vcu_call(ctx, enc.cmd, &enc, sizeof(enc));
	else
		ret = vcu_call(ctx, dec.cmd, &dec, sizeof(dec));
	if (ret)
		return ret;

	guard(mutex)(&vcu_lock);
	if (chan->ctx != ctx || !slot->owner || slot->buf.mem.tag != buf.mem.tag)
		return -ESHUTDOWN;
	if (ctx->encoder) {
		const struct vcu_enc_probe *vsi = vcu.shmem + (ctx->address - vcu.base);
		u32 size = READ_ONCE(vsi->sizes[0]);
		u8 data[256];
		bool hevc = ctx->ipi == VCU_ENC_HEVC;

		if (READ_ONCE(vsi->count) != 1 || READ_ONCE(vsi->bs_tokens[0]) != token ||
		    size < 10 || size > sizeof(data))
			return -EPROTO;
		ret = mtk_vcu_dma_check(slot->owner, &buf.mem, data, size);
		if (ret)
			return ret;
		if (!vcu_header_valid(data, size, hevc))
			return -EPROTO;
		pr_info("%s encoder %s: %u bytes\n", hevc ? "HEVC" : "H264",
			hevc ? "VPS, SPS and PPS" : "SPS and PPS", size);
	} else {
		const struct vcu_dec_probe *vsi = vcu.shmem + (ctx->address - vcu.base);
		u32 changes = READ_ONCE(vsi->changes);
		u32 dpb = READ_ONCE(vsi->dpb_size);
		u32 bytes = READ_ONCE(vsi->sizes[0]);

		/* The 8-bit fixtures use a single tiled MT21S allocation. */
		if (!(changes & BIT(0)) || (changes & (BIT(2) | BIT(3))) ||
		    READ_ONCE(vsi->width) != 320 || READ_ONCE(vsi->height) != 256 ||
		    READ_ONCE(vsi->coded_width) != 320 || READ_ONCE(vsi->coded_height) != 256 ||
		    READ_ONCE(vsi->depth) != 8 || READ_ONCE(vsi->fourcc) != VCU_FMT_MT21S ||
		    READ_ONCE(vsi->planes) != 1 || bytes != 320 * 256 * 3 / 2 ||
		    !dpb || dpb > 64)
			return -EPROTO;
		pr_info("%s decoder parsed 320x256 8-bit sequence header, MT21S %u bytes, DPB %u\n",
			ctx->ipi == VCU_DEC_HEVC ? "HEVC" :
			ctx->ipi == VCU_DEC_VP9 ? "VP9" : "H264", bytes, dpb);
	}
	return 0;
}

/* Exercise the service's NV12 frame path only with the inspection backend.
 * The firmware acknowledges even rejected jobs. Require a checked list.
 */
int mtk_vcu_test_encoder_job(struct mtk_vcu_ctx *ctx)
{
	struct vcu_enc_start enc = {
		.cmd = VCU_ENC_ENCODE, .address = ctx->address, .mode = 3, .planes = 2,
	};
	struct vcu_test_slot *output = &vcu.tests[MTK_VCU_TEST_OUTPUT];
	struct vcu_enc_probe *vsi;
	int ret;

	{
		guard(mutex)(&vcu_lock);
		if (vcu.channels[1].ctx != ctx || !ctx->configured)
			return -ESHUTDOWN;
		for (unsigned int i = MTK_VCU_TEST_OUTPUT; i < ARRAY_SIZE(vcu.tests); i++) {
			struct vcu_test_slot *slot = &vcu.tests[i];

			if (!slot->owner)
				return -ENODATA;
			ret = mtk_vcu_dma_check(slot->owner, &slot->buf.mem, NULL, 0);
			if (ret)
				return ret;
		}
		for (unsigned int i = 0; i < enc.planes; i++) {
			const struct mtk_vcu_test_buffer *plane;

			plane = &vcu.tests[MTK_VCU_TEST_LUMA + i].buf;

			enc.input[i] = plane->mem.iova;
			enc.input_fd[i] = plane->fd;
			enc.size[i] = plane->mem.len;
		}
		enc.bs_addr = output->buf.mem.iova;
		enc.bs_fd = output->buf.fd;
		enc.bs_size = output->buf.mem.len;
		vsi = vcu.shmem + (ctx->address - vcu.base);
		/* Consume the sequence header before issuing the first frame. */
		if (READ_ONCE(vsi->write_idx) != 1 || READ_ONCE(vsi->count) != 1)
			return -EPROTO;
		vsi->read_idx = 1;
		vsi->count = 0;
		vsi->bs_token = ++vcu_serial;
		vsi->fb_token = ++vcu_serial;
		vcu.inspecting = true;
		vcu.inspected = false;
	}
	ret = vcu_call(ctx, enc.cmd, &enc, sizeof(enc));
	guard(mutex)(&vcu_lock);
	if (vcu.channels[1].ctx != ctx)
		return -ESHUTDOWN;
	vcu.inspecting = false;
	if (ret)
		return ret;
	if (!vcu.inspected)
		return -EPROTO;
	pr_info("%s encoder inspected NV12 job, hardware execution disabled\n",
		ctx->ipi == VCU_ENC_HEVC ? "HEVC" : "H264");
	return 0;
}

/* Only recognize the test job when its three buffer registers reference
 * exactly the registered allocations. The MT6885 encoder uses 16-byte units.
 */
void mtk_vcu_test_check_job(const struct mtk_vcu_gce_cmds *cmds)
{
	static const struct {
		u32 address;
		u32 role;
	} regs[] = {
		{ 0x17020064, MTK_VCU_TEST_OUTPUT },
		{ 0x1702006c, MTK_VCU_TEST_LUMA },
		{ 0x17020070, MTK_VCU_TEST_CHROMA },
	};
	unsigned int seen = 0;

	guard(mutex)(&vcu_lock);
	if (!vcu.inspecting || !vcu.channels[1].active || !vcu.channels[1].dispatched)
		return;
	for (unsigned int i = 0; i < cmds->count; i++) {
		if (cmds->cmd[i] != VCU_WRITE)
			continue;
		for (unsigned int j = 0; j < ARRAY_SIZE(regs); j++) {
			const struct vcu_test_slot *slot = &vcu.tests[regs[j].role];

			if (cmds->addr[i] != regs[j].address)
				continue;
			if ((seen & BIT(j)) || !slot->owner || cmds->mask[i] != U32_MAX ||
			    cmds->data[i] != slot->buf.mem.iova >> 4 ||
			    mtk_vcu_dma_check(slot->owner, &slot->buf.mem, NULL, 0))
				return;
			seen |= BIT(j);
		}
	}
	vcu.inspected = seen == GENMASK(ARRAY_SIZE(regs) - 1, 0);
}
#endif

static int vcu_session_ack(const struct mtk_vcu_message *msg)
{
	bool encoder = msg->id == VCU_ENC_H264 || msg->id == VCU_ENC_HEVC;
	struct vcu_channel *chan = &vcu.channels[encoder];
	struct vcu_session_ack ack;
	int ret = 0;

	if (msg->len < offsetofend(struct vcu_session_ack, instance))
		return -EINVAL;
	memcpy(&ack, msg->data, sizeof(ack));
	guard(mutex)(&vcu_lock);
	if (!chan->ctx || msg->id != chan->ctx->ipi)
		return -ESTALE;
	/* A buffer notification is asynchronous and must never complete an IPI. */
	if (encoder && ack.cmd == VCU_ENC_PUT_BUFFER &&
	    ack.instance == chan->ctx->instance && vcu.inspected && msg->len == 16)
		return 0;
	if (!chan->active || !chan->dispatched || ack.instance != chan->ctx->instance)
		return -ESTALE;
	if (ack.cmd != chan->active->expected) {
		pr_warn_ratelimited("received %#x while waiting for %#x\n",
				    ack.cmd, chan->active->expected);
		return -EPROTO;
	}
	if (ack.cmd == VCU_ENC_ENCODE_ACK && msg->len != 32) {
		vcu_finish(chan, -EPROTO);
		return -EPROTO;
	}
	if (ack.status) {
		pr_warn_ratelimited("command %#x status %d\n", ack.cmd, ack.status);
		vcu_finish(chan, -EIO);
		return 0;
	}
	if (ack.cmd == VCU_ENC_OPEN + VCU_ACK_OFFSET ||
	    ack.cmd == VCU_DEC_OPEN + VCU_ACK_OFFSET) {
		size_t size = encoder ? VCU_ENC_VSI_SIZE : VCU_DEC_VSI_SIZE;

		if (msg->len < offsetofend(struct vcu_session_ack, address))
			ret = -EPROTO;
		else if (!IS_ALIGNED(ack.address, sizeof(u64)) ||
			 !vcu_valid_address(ack.address, size))
			ret = -ERANGE;
		else
			chan->ctx->address = ack.address;
	}
	vcu_finish(chan, ret);
	return ret;
}

static int vcu_format_ack(const struct mtk_vcu_message *msg)
{
	bool encoder = msg->id == VCU_ENC_COMMON;
	struct vcu_channel *chan = &vcu.channels[encoder];
	unsigned int limit = encoder ? MTK_VCU_MAX_ENC_FORMATS : MTK_VCU_MAX_DEC_FORMATS;
	size_t bytes = limit * sizeof(*chan->formats);
	unsigned long offset;
	struct vcu_ack ack;
	unsigned int i;
	bool h264 = false, hevc = false, vp9 = false;

	if (msg->id != VCU_ENC_COMMON && msg->id != VCU_DEC_COMMON)
		return -EOPNOTSUPP;
	if (msg->len < offsetofend(struct vcu_ack, address))
		return -EINVAL;
	memcpy(&ack, msg->data, sizeof(ack));
	if (ack.cmd != (encoder ? VCU_ENC_QUERY_ACK : VCU_DEC_QUERY_ACK) ||
	    ack.param != (encoder ? VCU_ENC_GET_FORMATS : VCU_DEC_GET_FORMATS) ||
	    ack.instance != msg->id)
		return -EPROTO;

	guard(mutex)(&vcu_lock);
	if (chan->active || !chan->dispatched || ack.token != vcu.generation)
		return -ESTALE;
	if (ack.status)
		return -EIO;

	/* Only the relocated DMEM area can supply capability tables. */
	if (!vcu_valid_address(ack.address, bytes))
		return -ERANGE;
	offset = ack.address - vcu.base;

	/* Validate a private snapshot, never the writable shared mapping. */
	memcpy(chan->formats, vcu.shmem + offset, bytes);
	for (i = 0; i < limit && chan->formats[i].fourcc; i++) {
		const struct mtk_vcu_format *fmt = &chan->formats[i];

		if ((fmt->type != MTK_VCU_FMT_FRAME && fmt->type != encoder) ||
		    !fmt->num_planes || fmt->num_planes > VIDEO_MAX_PLANES)
			return -EPROTO;
		if (fmt->type == encoder) {
			h264 |= fmt->fourcc == V4L2_PIX_FMT_H264;
			hevc |= fmt->fourcc == VCU_FMT_HEVC;
			vp9 |= fmt->fourcc == V4L2_PIX_FMT_VP9;
		}
	}
	if (!i)
		return -ENODATA;
	chan->count = i;
	chan->dispatched = false;
	pr_info("%s formats %u H264 %d HEVC %d VP9 %d\n", encoder ? "encoder" : "decoder",
		i, h264, hevc, vp9);
	if (IS_ENABLED(CONFIG_VIDEO_MEDIATEK_VCU_TEST) && vcu.channels[!encoder].count)
		schedule_work(&mtk_vcu_test_work);
	return 0;
}

static long vcu_handle_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct mtk_vcu_message __user *ptr = (void __user *)arg;
	struct mtk_vcu_message msg;
	int ret;

	if (task_tgid(current) != vcu.owner)
		return -EPERM;
	switch (cmd) {
#if IS_ENABLED(CONFIG_VIDEO_MEDIATEK_VCU_TEST) && IS_ENABLED(CONFIG_VIDEO_MEDIATEK_VCU_DMA)
	case MTK_VCU_TEST_BUFFER:
		return vcu_register_test_buffer(file, ptr);
#endif
	case MTK_VCU_PA_ALLOC:
	case MTK_VCU_PA_FREE:
	case MTK_VCU_GCE_FLUSH:
	case MTK_VCU_GCE_WAIT:
		if (!IS_ENABLED(CONFIG_VIDEO_MEDIATEK_VCU_GCE))
			return -ENOTTY;
		return mtk_vcu_gce_ioctl(file, cmd, ptr);
	case MTK_VCU_MVA_ALLOC:
	case MTK_VCU_MVA_FREE:
	case MTK_VCU_CACHE_FLUSH_ALL:
	case MTK_VCU_CACHE_FLUSH:
	case MTK_VCU_CACHE_INVALIDATE:
		if (!IS_ENABLED(CONFIG_VIDEO_MEDIATEK_VCU_DMA))
			return -ENOTTY;
		ret = mtk_vcu_dma_ioctl(file, cmd, ptr);
		if (ret && ret != -EBUSY && ret != -ENOENT)
			pr_warn_ratelimited("buffer ioctl %#x failed: %d\n", cmd, ret);
		return ret;
	case MTK_VCU_GET_OBJECT:
		return vcu_get_message(ptr);
	case MTK_VCU_SET_OBJECT:
		if (copy_from_user(&msg, ptr, sizeof(msg)))
			return -EFAULT;
		if (msg.len > sizeof(msg.data))
			return -EMSGSIZE;
		if (msg.id == VCU_INIT)
			ret = vcu_init_service(&msg);
		else if (msg.id == VCU_DEC_H264 || msg.id == VCU_DEC_HEVC ||
			 msg.id == VCU_DEC_VP9 || msg.id == VCU_ENC_H264 || msg.id == VCU_ENC_HEVC)
			ret = vcu_session_ack(&msg);
		else
			ret = vcu_format_ack(&msg);
		if (ret)
			pr_warn_ratelimited("%s IPI %d length %u rejected: %d\n",
					    current->comm, msg.id, msg.len, ret);
		return ret;
	case MTK_VCU_GET_LOG_OBJECT:
		/* This service has no logging requests for the daemon. */
		ret = wait_event_freezable(vcu_wait, READ_ONCE(vcu.stopped));
		return ret ?: -ESHUTDOWN;
	default:
		pr_warn_ratelimited("unsupported ioctl %#x\n", cmd);
		return -ENOTTY;
	}
}

static long vcu_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	long ret = vcu_handle_ioctl(file, cmd, arg);

	/* The original daemon immediately retries failed ioctls indefinitely. */
	if (ret < 0 && ret != -ERESTARTSYS && !signal_pending(current))
		msleep_interruptible(100);
	return ret;
}

/*
 * The GCE path represents registers as offsets from three virtual bases.
 * Reserve their address space for pointer arithmetic only. Even a correct
 * address must never turn a direct CPU load or store into hardware access.
 */
static vm_fault_t vcu_window_fault(struct vm_fault *vmf)
{
	pr_warn_ratelimited("unsupported direct codec access at page %#lx\n", vmf->pgoff);
	return VM_FAULT_SIGBUS;
}

static const struct vm_operations_struct vcu_window_ops = {
	.fault = vcu_window_fault,
};

static bool vcu_is_window(struct vm_area_struct *vma)
{
	unsigned long len = vma->vm_end - vma->vm_start;

	switch (vma->vm_pgoff) {
	case 0x16000000 >> PAGE_SHIFT:
		return len == SZ_256K;
	case 0x17020000 >> PAGE_SHIFT:
	case 0x17820000 >> PAGE_SHIFT:
		/* The CPH2201 service reserves three pages per encoder core. */
		return len == 3 * SZ_4K || len == SZ_64K;
	default:
		return false;
	}
}

static int vcu_mmap(struct file *file, struct vm_area_struct *vma)
{
	unsigned long len = vma->vm_end - vma->vm_start;
	int ret;

	if (task_tgid(current) != vcu.owner)
		return -EPERM;
	if (!(vma->vm_flags & VM_SHARED) || vma->vm_flags & VM_EXEC)
		return -EINVAL;
	vm_flags_clear(vma, VM_MAYEXEC);
	vm_flags_set(vma, VM_DONTCOPY | VM_DONTDUMP | VM_DONTEXPAND);
	if (vcu_is_window(vma)) {
		vma->vm_ops = &vcu_window_ops;
		return 0;
	}
	if (IS_ENABLED(CONFIG_VIDEO_MEDIATEK_VCU_GCE) &&
	    (vma->vm_pgoff >= MTK_VCU_PA_BASE >> PAGE_SHIFT ||
	     (vma->vm_pgoff >= MTK_VCU_SCRATCH_BASE >> PAGE_SHIFT &&
	      vma->vm_pgoff < MTK_VCU_SCRATCH_END >> PAGE_SHIFT)))
		return mtk_vcu_gce_mmap(file, vma);
	if (IS_ENABLED(CONFIG_VIDEO_MEDIATEK_VCU_DMA) &&
	    vma->vm_pgoff >= MTK_VCU_MVA_BASE >> PAGE_SHIFT)
		return mtk_vcu_dma_mmap(file, vma);
	if (len > MTK_VCU_SHMEM_SIZE ||
	    (vma->vm_pgoff != MTK_VCU_SHMEM_ALLOC >> PAGE_SHIFT &&
	     vma->vm_pgoff != MTK_VCU_SHMEM_COMMIT >> PAGE_SHIFT)) {
		pr_warn_ratelimited("unsupported mmap offset %#lx length %lu\n",
				    vma->vm_pgoff, len);
		return -EINVAL;
	}
	ret = remap_vmalloc_range(vma, vcu.shmem, 0);
	if (!ret && vma->vm_pgoff == MTK_VCU_SHMEM_COMMIT >> PAGE_SHIFT) {
		guard(mutex)(&vcu_lock);
		if (vcu.running && (vcu.base != vma->vm_start || vcu.size != len))
			return -EBUSY;
		vcu.base = vma->vm_start;
		vcu.size = len;
	}
	return ret;
}

static int vcu_open(struct inode *inode, struct file *file)
{
	guard(mutex)(&vcu_lock);
	if (!vcu.opens) {
		vcu.shmem = vmalloc_user(MTK_VCU_SHMEM_SIZE);
		if (!vcu.shmem)
			return -ENOMEM;
		vcu.owner = get_pid(task_tgid(current));
	} else if (vcu.owner != task_tgid(current)) {
		return -EBUSY;
	}
	vcu.opens++;
	return stream_open(inode, file);
}

static int vcu_release(struct inode *inode, struct file *file)
{
	unsigned int i;

	guard(mutex)(&vcu_lock);
	for (i = 0; i < ARRAY_SIZE(vcu.tests); i++)
		if (vcu.tests[i].owner == file)
			vcu.tests[i].owner = NULL;
	if (IS_ENABLED(CONFIG_VIDEO_MEDIATEK_VCU_GCE))
		mtk_vcu_gce_release(file);
	if (IS_ENABLED(CONFIG_VIDEO_MEDIATEK_VCU_DMA))
		mtk_vcu_dma_release(file);
	if (!--vcu.opens) {
		vcu_disconnect();
		put_pid(vcu.owner);
		vfree(vcu.shmem);
		memset(&vcu, 0, sizeof(vcu));
	}
	return 0;
}

static const struct file_operations vcu_fops = {
	.owner = THIS_MODULE,
	.open = vcu_open,
	.release = vcu_release,
	.mmap = vcu_mmap,
	.unlocked_ioctl = vcu_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
};

static struct miscdevice vcu_device = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "vcu",
	.fops = &vcu_fops,
	.mode = 0600,
};
module_misc_device(vcu_device);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("MediaTek MT6885 video codec daemon transport");
