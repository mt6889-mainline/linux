// SPDX-License-Identifier: GPL-2.0-only
/* V4L2 memory-to-memory adapter for the MT6885 intra-frame encoder. */
#include <linux/platform_device.h>
#include <media/v4l2-device.h>
#include <media/v4l2-event.h>
#include <media/v4l2-ioctl.h>
#include <media/v4l2-mem2mem.h>
#include <media/videobuf2-vmalloc.h>

#include "mt6885-venc.h"

#define VENC_NAME "mt6885-venc"

struct venc_device {
	struct v4l2_device v4l2;
	struct video_device video;
	struct v4l2_m2m_dev *m2m;
	struct mt6885_venc_hw *hw;
	struct mutex lock;
	struct mutex hw_lock;
};

struct venc_ctx {
	struct v4l2_fh fh;
	struct venc_device *enc;
	struct work_struct work;
	enum mt6885_venc_codec codec;
	u32 sequence[2];
};

static int venc_querycap(struct file *file, void *priv, struct v4l2_capability *cap)
{
	strscpy(cap->driver, VENC_NAME);
	strscpy(cap->card, "MT6885 video encoder");
	return 0;
}

static const u32 venc_formats[] = {
	[MT6885_VENC_H264] = V4L2_PIX_FMT_H264,
	[MT6885_VENC_HEVC] = V4L2_PIX_FMT_HEVC,
};

static struct venc_ctx *venc_file_ctx(struct file *file)
{
	return container_of(file_to_v4l2_fh(file), struct venc_ctx, fh);
}

static int venc_enum_format(struct file *file, void *priv, struct v4l2_fmtdesc *fmt)
{
	if (V4L2_TYPE_IS_OUTPUT(fmt->type)) {
		if (fmt->index)
			return -EINVAL;
		fmt->pixelformat = V4L2_PIX_FMT_NV12;
	} else {
		if (fmt->index >= ARRAY_SIZE(venc_formats))
			return -EINVAL;
		fmt->pixelformat = venc_formats[fmt->index];
	}
	return 0;
}

static int venc_enum_size(struct file *file, void *priv, struct v4l2_frmsizeenum *size)
{
	if (size->index || (size->pixel_format != V4L2_PIX_FMT_H264 &&
			    size->pixel_format != V4L2_PIX_FMT_HEVC &&
			    size->pixel_format != V4L2_PIX_FMT_NV12))
		return -EINVAL;
	size->type = V4L2_FRMSIZE_TYPE_DISCRETE;
	size->discrete.width = MT6885_VENC_WIDTH;
	size->discrete.height = MT6885_VENC_HEIGHT;
	return 0;
}

static unsigned int venc_size(enum v4l2_buf_type type)
{
	return V4L2_TYPE_IS_OUTPUT(type) ? MT6885_VENC_RAW_SIZE : MT6885_VENC_SIZE;
}

static int venc_format(struct file *file, void *priv, struct v4l2_format *f)
{
	bool raw = V4L2_TYPE_IS_OUTPUT(f->type);
	u32 format = f->fmt.pix_mp.pixelformat;

	if (format != V4L2_PIX_FMT_HEVC)
		format = V4L2_PIX_FMT_H264;

	f->fmt.pix_mp = (struct v4l2_pix_format_mplane) {
		.width = MT6885_VENC_WIDTH,
		.height = MT6885_VENC_HEIGHT,
		.pixelformat = raw ? V4L2_PIX_FMT_NV12 : format,
		.field = V4L2_FIELD_NONE,
		.colorspace = V4L2_COLORSPACE_SMPTE170M,
		.num_planes = 1,
		.plane_fmt[0].sizeimage = venc_size(f->type),
		.plane_fmt[0].bytesperline = raw ? MT6885_VENC_WIDTH : 0,
	};
	return 0;
}

static int venc_get_format(struct file *file, void *priv, struct v4l2_format *f)
{
	f->fmt.pix_mp.pixelformat = venc_formats[venc_file_ctx(file)->codec];
	return venc_format(file, priv, f);
}

static int venc_set_format(struct file *file, void *priv, struct v4l2_format *f)
{
	struct venc_ctx *ctx = venc_file_ctx(file);

	if (vb2_is_busy(v4l2_m2m_get_vq(ctx->fh.m2m_ctx, f->type)))
		return -EBUSY;
	venc_format(file, priv, f);
	if (V4L2_TYPE_IS_CAPTURE(f->type))
		ctx->codec = f->fmt.pix_mp.pixelformat == V4L2_PIX_FMT_HEVC ?
			     MT6885_VENC_HEVC : MT6885_VENC_H264;
	return 0;
}

static int venc_parm(struct file *file, void *priv, struct v4l2_streamparm *parm)
{
	if (!V4L2_TYPE_IS_OUTPUT(parm->type))
		return -EINVAL;
	parm->parm.output = (struct v4l2_outputparm) {
		.capability = V4L2_CAP_TIMEPERFRAME,
		.timeperframe = { 1, 30 },
	};
	return 0;
}

static void venc_eos(struct v4l2_fh *fh)
{
	const struct v4l2_event event = { .type = V4L2_EVENT_EOS };

	v4l2_event_queue_fh(fh, &event);
}

static int venc_subscribe(struct v4l2_fh *fh, const struct v4l2_event_subscription *sub)
{
	if (sub->type != V4L2_EVENT_EOS)
		return -EINVAL;
	return v4l2_event_subscribe(fh, sub, 1, NULL);
}

static int venc_command(struct file *file, void *priv, struct v4l2_encoder_cmd *cmd)
{
	struct v4l2_fh *fh = file_to_v4l2_fh(file);
	struct v4l2_m2m_ctx *m2m = fh->m2m_ctx;
	struct vb2_queue *dst = v4l2_m2m_get_dst_vq(m2m);
	int ret;

	ret = v4l2_m2m_ioctl_try_encoder_cmd(file, priv, cmd);
	if (ret || !vb2_is_streaming(dst) || !vb2_is_streaming(v4l2_m2m_get_src_vq(m2m)))
		return ret;
	ret = v4l2_m2m_ioctl_encoder_cmd(file, priv, cmd);
	if (ret)
		return ret;
	if (cmd->cmd == V4L2_ENC_CMD_START) {
		vb2_clear_last_buffer_dequeued(dst);
		v4l2_m2m_try_schedule(m2m);
	} else if (v4l2_m2m_has_stopped(m2m)) {
		venc_eos(fh);
	}
	return 0;
}

static const struct v4l2_ioctl_ops venc_ioctl_ops = {
	.vidioc_querycap = venc_querycap,
	.vidioc_enum_fmt_vid_out = venc_enum_format,
	.vidioc_enum_fmt_vid_cap = venc_enum_format,
	.vidioc_enum_framesizes = venc_enum_size,
	.vidioc_try_fmt_vid_out_mplane = venc_format,
	.vidioc_try_fmt_vid_cap_mplane = venc_format,
	.vidioc_g_fmt_vid_out_mplane = venc_get_format,
	.vidioc_g_fmt_vid_cap_mplane = venc_get_format,
	.vidioc_s_fmt_vid_out_mplane = venc_set_format,
	.vidioc_s_fmt_vid_cap_mplane = venc_set_format,
	.vidioc_g_parm = venc_parm,
	.vidioc_s_parm = venc_parm,
	.vidioc_reqbufs = v4l2_m2m_ioctl_reqbufs,
	.vidioc_querybuf = v4l2_m2m_ioctl_querybuf,
	.vidioc_create_bufs = v4l2_m2m_ioctl_create_bufs,
	.vidioc_prepare_buf = v4l2_m2m_ioctl_prepare_buf,
	.vidioc_qbuf = v4l2_m2m_ioctl_qbuf,
	.vidioc_dqbuf = v4l2_m2m_ioctl_dqbuf,
	.vidioc_streamon = v4l2_m2m_ioctl_streamon,
	.vidioc_streamoff = v4l2_m2m_ioctl_streamoff,
	.vidioc_try_encoder_cmd = v4l2_m2m_ioctl_try_encoder_cmd,
	.vidioc_encoder_cmd = venc_command,
	.vidioc_subscribe_event = venc_subscribe,
	.vidioc_unsubscribe_event = v4l2_event_unsubscribe,
};

static int venc_setup(struct vb2_queue *q, unsigned int *count, unsigned int *planes,
		      unsigned int sizes[], struct device *alloc_devs[])
{
	if (*planes)
		return *planes == 1 && sizes[0] >= venc_size(q->type) ? 0 : -EINVAL;
	*planes = 1;
	sizes[0] = venc_size(q->type);
	return 0;
}

static int venc_prepare(struct vb2_buffer *vb)
{
	struct vb2_v4l2_buffer *buf = to_vb2_v4l2_buffer(vb);

	if (vb2_plane_size(vb, 0) < venc_size(vb->type) || vb->planes[0].data_offset)
		return -EINVAL;
	if (V4L2_TYPE_IS_OUTPUT(vb->type)) {
		if (vb2_get_plane_payload(vb, 0) < MT6885_VENC_RAW_SIZE)
			return -EINVAL;
	} else {
		vb2_set_plane_payload(vb, 0, 0);
		buf->flags &= ~(V4L2_BUF_FLAG_KEYFRAME | V4L2_BUF_FLAG_LAST);
	}
	buf->field = V4L2_FIELD_NONE;
	return 0;
}

static void venc_queue(struct vb2_buffer *vb)
{
	struct venc_ctx *ctx = vb2_get_drv_priv(vb->vb2_queue);
	struct v4l2_m2m_ctx *m2m = ctx->fh.m2m_ctx;
	struct vb2_v4l2_buffer *buf = to_vb2_v4l2_buffer(vb);

	if (V4L2_TYPE_IS_CAPTURE(vb->type) && vb2_is_streaming(vb->vb2_queue) &&
	    v4l2_m2m_dst_buf_is_last(m2m)) {
		buf->sequence = ctx->sequence[0]++;
		v4l2_m2m_last_buffer_done(m2m, buf);
		venc_eos(&ctx->fh);
		return;
	}
	v4l2_m2m_buf_queue(m2m, buf);
}

static int venc_start(struct vb2_queue *q, unsigned int count)
{
	struct venc_ctx *ctx = vb2_get_drv_priv(q);

	ctx->sequence[!!V4L2_TYPE_IS_OUTPUT(q->type)] = 0;
	v4l2_m2m_update_start_streaming_state(ctx->fh.m2m_ctx, q);
	return 0;
}

static void venc_stop(struct vb2_queue *q)
{
	struct venc_ctx *ctx = vb2_get_drv_priv(q);
	struct v4l2_m2m_ctx *m2m = ctx->fh.m2m_ctx;
	struct vb2_v4l2_buffer *buf;

	for (;;) {
		buf = V4L2_TYPE_IS_OUTPUT(q->type) ? v4l2_m2m_src_buf_remove(m2m) :
						     v4l2_m2m_dst_buf_remove(m2m);
		if (!buf)
			break;
		v4l2_m2m_buf_done(buf, VB2_BUF_STATE_ERROR);
	}
	v4l2_m2m_update_stop_streaming_state(m2m, q);
}

static const struct vb2_ops venc_queue_ops = {
	.queue_setup = venc_setup,
	.buf_prepare = venc_prepare,
	.buf_queue = venc_queue,
	.start_streaming = venc_start,
	.stop_streaming = venc_stop,
};

static int venc_queue_init(void *priv, struct vb2_queue *src, struct vb2_queue *dst)
{
	struct venc_ctx *ctx = priv;
	struct vb2_queue *queues[] = { src, dst };
	int ret;

	src->type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
	dst->type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	for (unsigned int i = 0; i < ARRAY_SIZE(queues); i++) {
		struct vb2_queue *q = queues[i];

		q->drv_priv = ctx;
		q->io_modes = VB2_MMAP;
		q->buf_struct_size = sizeof(struct v4l2_m2m_buffer);
		q->ops = &venc_queue_ops;
		q->mem_ops = &vb2_vmalloc_memops;
		q->timestamp_flags = V4L2_BUF_FLAG_TIMESTAMP_COPY;
		q->lock = &ctx->enc->lock;
		q->dev = ctx->enc->v4l2.dev;
		ret = vb2_queue_init(q);
		if (ret)
			return ret;
	}
	return 0;
}

static void venc_worker(struct work_struct *work)
{
	struct venc_ctx *ctx = container_of(work, struct venc_ctx, work);
	struct venc_device *enc = ctx->enc;
	struct v4l2_m2m_ctx *m2m = ctx->fh.m2m_ctx;
	struct vb2_v4l2_buffer *src = v4l2_m2m_next_src_buf(m2m);
	struct vb2_v4l2_buffer *dst = v4l2_m2m_next_dst_buf(m2m);
	int bytes = -ENODEV;

	{
		guard(mutex)(&enc->hw_lock);
		if (enc->hw)
			bytes = mt6885_venc_encode(enc->hw, ctx->codec,
						    vb2_plane_vaddr(&src->vb2_buf, 0),
						    vb2_plane_vaddr(&dst->vb2_buf, 0));
	}
	v4l2_m2m_buf_copy_metadata(src, dst);
	src->sequence = ctx->sequence[1]++;
	dst->sequence = ctx->sequence[0]++;
	if (bytes > 0) {
		vb2_set_plane_payload(&dst->vb2_buf, 0, bytes);
		dst->flags |= V4L2_BUF_FLAG_KEYFRAME;
	}
	if (v4l2_m2m_is_last_draining_src_buf(m2m, src)) {
		dst->flags |= V4L2_BUF_FLAG_LAST;
		v4l2_m2m_mark_stopped(m2m);
		venc_eos(&ctx->fh);
	}
	v4l2_m2m_buf_done_and_job_finish(enc->m2m, m2m, bytes > 0 ? VB2_BUF_STATE_DONE :
								    VB2_BUF_STATE_ERROR);
}

static void venc_run(void *priv)
{
	struct venc_ctx *ctx = priv;

	schedule_work(&ctx->work);
}

static const struct v4l2_m2m_ops venc_m2m_ops = {
	.device_run = venc_run,
};

static int venc_open(struct file *file)
{
	struct venc_device *enc = video_drvdata(file);
	struct venc_ctx *ctx;
	int ret;

	guard(mutex)(&enc->lock);
	if (!video_is_registered(&enc->video))
		return -ENODEV;
	ctx = kzalloc_obj(*ctx);
	if (!ctx)
		return -ENOMEM;
	ctx->enc = enc;
	INIT_WORK(&ctx->work, venc_worker);
	v4l2_fh_init(&ctx->fh, &enc->video);
	ctx->fh.m2m_ctx = v4l2_m2m_ctx_init(enc->m2m, ctx, venc_queue_init);
	if (IS_ERR(ctx->fh.m2m_ctx)) {
		ret = PTR_ERR(ctx->fh.m2m_ctx);
		v4l2_fh_exit(&ctx->fh);
		kfree(ctx);
		return ret;
	}
	v4l2_fh_add(&ctx->fh, file);
	return 0;
}

static int venc_close(struct file *file)
{
	struct venc_ctx *ctx = venc_file_ctx(file);

	guard(mutex)(&ctx->enc->lock);
	v4l2_m2m_ctx_release(ctx->fh.m2m_ctx);
	flush_work(&ctx->work);
	v4l2_fh_del(&ctx->fh, file);
	v4l2_fh_exit(&ctx->fh);
	kfree(ctx);
	return 0;
}

static const struct v4l2_file_operations venc_fops = {
	.owner = THIS_MODULE,
	.open = venc_open,
	.release = venc_close,
	.poll = v4l2_m2m_fop_poll,
	.unlocked_ioctl = video_ioctl2,
	.mmap = v4l2_m2m_fop_mmap,
};

static void venc_release(struct video_device *video)
{
	struct venc_device *enc = container_of(video, struct venc_device, video);

	v4l2_m2m_release(enc->m2m);
	v4l2_device_unregister(&enc->v4l2);
	kfree(enc);
}

static void venc_unregister(void *data)
{
	struct venc_device *enc = data;

	/* Existing file handles may outlive the platform driver's resources. */
	{
		guard(mutex)(&enc->hw_lock);
		enc->hw = NULL;
	}
	video_unregister_device(&enc->video);
}

int mt6885_venc_register(struct platform_device *pdev)
{
	struct venc_device *enc;
	struct mt6885_venc_hw *hw;
	int ret;

	hw = mt6885_venc_hw_init(pdev);
	if (IS_ERR(hw))
		return dev_err_probe(&pdev->dev, PTR_ERR(hw), "VENC0 setup failed\n");
	enc = kzalloc_obj(*enc);
	if (!enc)
		return -ENOMEM;
	enc->hw = hw;
	mutex_init(&enc->lock);
	mutex_init(&enc->hw_lock);
	ret = v4l2_device_register(&pdev->dev, &enc->v4l2);
	if (ret)
		goto free_enc;
	enc->m2m = v4l2_m2m_init(&venc_m2m_ops);
	if (IS_ERR(enc->m2m)) {
		ret = PTR_ERR(enc->m2m);
		goto unregister;
	}
	strscpy(enc->video.name, VENC_NAME);
	enc->video.v4l2_dev = &enc->v4l2;
	enc->video.fops = &venc_fops;
	enc->video.ioctl_ops = &venc_ioctl_ops;
	enc->video.release = venc_release;
	enc->video.lock = &enc->lock;
	enc->video.vfl_dir = VFL_DIR_M2M;
	enc->video.device_caps = V4L2_CAP_VIDEO_M2M_MPLANE | V4L2_CAP_STREAMING;
	video_set_drvdata(&enc->video, enc);
	ret = video_register_device(&enc->video, VFL_TYPE_VIDEO, -1);
	if (ret) {
		venc_release(&enc->video);
		return ret;
	}
	return devm_add_action_or_reset(&pdev->dev, venc_unregister, enc);
unregister:
	v4l2_device_unregister(&enc->v4l2);
free_enc:
	kfree(enc);
	return ret;
}
