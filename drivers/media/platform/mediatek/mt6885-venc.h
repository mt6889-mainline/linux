/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MT6885_VENC_H
#define _MT6885_VENC_H

#include <linux/sizes.h>
#include <linux/types.h>

struct mt6885_venc_hw;
struct platform_device;

enum mt6885_venc_codec {
	MT6885_VENC_H264,
	MT6885_VENC_HEVC,
	MT6885_VENC_NUM_CODECS,
};

#define MT6885_VENC_WIDTH	320
#define MT6885_VENC_HEIGHT	256
#define MT6885_VENC_PIXELS	(MT6885_VENC_WIDTH * MT6885_VENC_HEIGHT)
#define MT6885_VENC_RAW_SIZE	(MT6885_VENC_PIXELS * 3 / 2)
/* Room for a 64 KiB coded picture plus Annex B headers. */
#define MT6885_VENC_SIZE	(SZ_64K + 128)

int mt6885_venc_register(struct platform_device *pdev);
struct mt6885_venc_hw *mt6885_venc_hw_init(struct platform_device *pdev);
int mt6885_venc_encode(struct mt6885_venc_hw *hw, enum mt6885_venc_codec codec,
		       const u8 *nv12, u8 *out);

#endif
