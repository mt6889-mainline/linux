// SPDX-License-Identifier: GPL-2.0-only
/* Test session setup and teardown on the MT6885 video codec daemon. */
#define pr_fmt(fmt) "mtk-vcu-test: " fmt

#include <linux/err.h>
#include <linux/printk.h>
#include <linux/videodev2.h>
#include <media/mediatek/mtk-vcu.h>

#include "mtk-vcu-test.h"

static void vcu_test_session(bool encoder, u32 format)
{
	const char *codec = format == V4L2_PIX_FMT_HEVC ? "HEVC" :
			    format == V4L2_PIX_FMT_VP9 ? "VP9" : "H264";
	const char *name = encoder ? "encoder" : "decoder";
	struct mtk_vcu_ctx *ctx;
	int ret;

	ctx = mtk_vcu_session_open(encoder, format);
	if (IS_ERR(ctx)) {
		pr_err("%s %s open failed: %pe\n", codec, name, ctx);
		return;
	}
	if (IS_ENABLED(CONFIG_VIDEO_MEDIATEK_VCU_DMA)) {
		ret = mtk_vcu_session_configure(ctx, 320, 256);
		if (ret)
			pr_err("%s %s configure failed: %pe\n", codec, name, ERR_PTR(ret));
		else {
			pr_info("%s %s configured for 320x256\n", codec, name);
			ret = mtk_vcu_test_header(ctx);
			if (ret && ret != -ENODATA)
				pr_err("%s %s header failed: %pe\n", codec, name, ERR_PTR(ret));
			if (!ret && encoder && format == V4L2_PIX_FMT_H264 &&
			    IS_ENABLED(CONFIG_VIDEO_MEDIATEK_VCU_GCE)) {
				ret = mtk_vcu_test_encoder_job(ctx);
				if (ret && ret != -ENODATA)
					pr_err("H264 job inspection failed: %pe\n", ERR_PTR(ret));
			}
		}
	}
	ret = mtk_vcu_session_close(ctx);
	if (ret)
		pr_err("%s %s close failed: %pe\n", codec, name, ERR_PTR(ret));
	else
		pr_info("%s %s session opened and closed\n", codec, name);
}

static void vcu_test_sessions(struct work_struct *work)
{
	u32 format = V4L2_PIX_FMT_H264;

	if (IS_ENABLED(CONFIG_VIDEO_MEDIATEK_VCU_DMA))
		format = mtk_vcu_test_format();
	vcu_test_session(false, format);
	if (format != V4L2_PIX_FMT_VP9)
		vcu_test_session(true, format);
}

DECLARE_WORK(mtk_vcu_test_work, vcu_test_sessions);
