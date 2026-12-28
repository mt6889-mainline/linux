// SPDX-License-Identifier: GPL-2.0-only
/* Test session setup and teardown on the MT6885 video codec daemon. */
#define pr_fmt(fmt) "mtk-vcu-test: " fmt

#include <linux/err.h>
#include <linux/printk.h>
#include <media/mediatek/mtk-vcu.h>

#include "mtk-vcu-test.h"

static void vcu_test_session(bool encoder)
{
	const char *name = encoder ? "encoder" : "decoder";
	struct mtk_vcu_ctx *ctx;
	int ret;

	ctx = mtk_vcu_h264_open(encoder);
	if (IS_ERR(ctx)) {
		pr_err("H264 %s open failed: %pe\n", name, ctx);
		return;
	}
	if (IS_ENABLED(CONFIG_VIDEO_MEDIATEK_VCU_DMA)) {
		ret = mtk_vcu_h264_configure(ctx, 320, 256);
		if (ret)
			pr_err("H264 %s configure failed: %pe\n", name, ERR_PTR(ret));
		else {
			pr_info("H264 %s configured for 320x256\n", name);
			ret = mtk_vcu_test_header(ctx);
			if (ret && ret != -ENODATA)
				pr_err("H264 %s header failed: %pe\n", name, ERR_PTR(ret));
			if (!ret && encoder && IS_ENABLED(CONFIG_VIDEO_MEDIATEK_VCU_GCE)) {
				ret = mtk_vcu_test_encoder_job(ctx);
				if (ret && ret != -ENODATA)
					pr_err("H264 job inspection failed: %pe\n", ERR_PTR(ret));
			}
		}
	}
	ret = mtk_vcu_h264_close(ctx);
	if (ret)
		pr_err("H264 %s close failed: %pe\n", name, ERR_PTR(ret));
	else
		pr_info("H264 %s session opened and closed\n", name);
}

static void vcu_test_sessions(struct work_struct *work)
{
	vcu_test_session(false);
	vcu_test_session(true);
}

DECLARE_WORK(mtk_vcu_test_work, vcu_test_sessions);
