/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MEDIA_MEDIATEK_MTK_VCU_H
#define _MEDIA_MEDIATEK_MTK_VCU_H

#include <linux/types.h>

#define MTK_VCU_MAX_DEC_FORMATS 128
#define MTK_VCU_MAX_ENC_FORMATS 64

enum mtk_vcu_format_type {
	MTK_VCU_FMT_DEC,
	MTK_VCU_FMT_ENC,
	MTK_VCU_FMT_FRAME,
};

struct mtk_vcu_format {
	u32 fourcc;
	u32 type;
	u32 num_planes;
};

struct mtk_vcu_ctx;

struct mtk_vcu_ctx *mtk_vcu_session_open(bool encoder, u32 fourcc);
int mtk_vcu_session_configure(struct mtk_vcu_ctx *ctx, u32 width, u32 height);
int mtk_vcu_session_close(struct mtk_vcu_ctx *ctx);
int mtk_vcu_get_formats(bool encoder, struct mtk_vcu_format *formats, unsigned int capacity);

#endif
