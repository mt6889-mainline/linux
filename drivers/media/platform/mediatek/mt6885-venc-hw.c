// SPDX-License-Identifier: GPL-2.0-only
/* MT6885 VENC0, single-core intra pictures with no reference history. */
#include <crypto/sha2.h>
#include <linux/clk.h>
#include <linux/dma-mapping.h>
#include <linux/firmware.h>
#include <linux/iopoll.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>

#include "mt6885-venc.h"

#define VENC_COMMAND		0x058
#define VENC_STATUS		0x05c
#define VENC_ACK		0x060
#define VENC_FRAME		BIT(2)
#define VENC_DRAM_ERROR		BIT(3)
#define VENC_BS_BASE		0x064
#define VENC_BS_LIMIT		0x068
#define VENC_BS_BYTES		0x098
#define VENC_RESET_N		0x0a8
#define VENC_ENABLE		0x0ec

/*
 * Both profiles take 320x256 NV12 pictures.
 * These are the invariant non-address writes observed for the first IDR
 * from the CPH2201 encoder. Only the driver can select register values.
 * In particular the VCU command inspection interface stays read-only.
 */
struct venc_reg {
	u16 offset;
	u32 value;
};

static const struct venc_reg h264_config[] = {
	{ 0x004, 0x5807801e }, { 0x008, 0x626e5faf }, { 0x00c, 0x102f8000 },
	{ 0x024, 0x00100014 }, { 0x028, 0x0140a000 }, { 0x02c, MT6885_VENC_WIDTH },
	{ 0x030, 0x07c00000 }, { 0x048, 0x000403e8 }, { 0x04c, 0x001e0503 },
	{ 0x050, 0x03003300 }, { 0x11c8, 6 }, { 0x054, 0x808 },
	{ 0x12c, 0x200 }, { 0x1c0, 0x11 }, { 0x1c4, 0x003e002e },
	{ 0x1168, 0 }, { 0x13c, 0 }, { 0x1204, 0 }, { 0x1268, 0 },
	{ 0x010, 0x0332b406 }, { 0x16c, 0 }, { 0x014, 0 }, { 0x018, 0 },
	{ 0x01c, 0 }, { 0x020, 0xff }, { 0x11b4, 0x26f }, { 0x124, 0 }, { 0x128, 0 },
};

static const struct venc_reg h264_picture[] = {
	{ 0x1030, 0 }, { 0x130, 0xf }, { 0x0a4, 0 },
	{ 0x000, 0x0f60bf70 }, { 0x12b0, 0x1ff },
};

/* Annex B SPS and PPS paired with the above profile (Baseline, level 3.1). */
static const u8 h264_headers[] = {
	0, 0, 0, 1, 0x67, 0x42, 0, 0x1f, 0x8d, 0x8d, 0x40, 0xa0, 0x43, 0x4d, 0x41,
	0x41, 0x81, 0x41, 0xe1, 0x10, 0x8d, 0x40, 0, 0, 0, 1, 0x68, 0xca, 0x43, 0xc8,
};

/* HEVC Main, first IDR. Preserve the order of the two setup phases. */
static const struct venc_reg hevc_config[] = {
	{ 0x1168, 0x00000000 }, { 0x13c, 0x00000000 }, { 0x004, 0x7007801e },
	{ 0x008, 0x000073a0 }, { 0x11b4, 0x000073a0 }, { 0x00c, 0x00000000 },
	{ 0x020, 0x200100ff }, { 0x024, 0x00100014 }, { 0x028, 0x0140a000 },
	{ 0x1154, 0x00140014 }, { 0x02c, 0x80000050 }, { 0x114c, 0x01000140 },
	{ 0x1150, 0x00000000 }, { 0x115c, 0x00010014 }, { 0x030, 0x45400000 },
	{ 0x038, 0x00002123 }, { 0x128, 0x00000000 }, { 0x048, 0x010403e8 },
	{ 0x04c, 0x001e0503 }, { 0x050, 0x02002b00 }, { 0x054, 0x00000808 },
	{ 0x1c0, 0x00000011 }, { 0x1c4, 0x003e002e }, { 0x12b0, 0x000001ff },
	{ 0x12c, 0x00000600 }, { 0x180, 0x80000040 }, { 0x184, 0x00000001 },
	{ 0x190, 0x0000001e }, { 0x194, 0x00000001 }, { 0x1240, 0x00000000 },
	{ 0x1268, 0x00000000 }, { 0x008, 0x000073a0 }, { 0x11b4, 0x000073a0 },
	{ 0x00c, 0x00000000 }, { 0x010, 0x0000800e }, { 0x014, 0x00000000 },
	{ 0x018, 0x00000000 }, { 0x01c, 0x00000000 }, { 0x020, 0x200100ff },
	{ 0x1244, 0x00000000 }, { 0x1248, 0x00000000 }, { 0x038, 0x000021bb },
	{ 0x048, 0x010403e8 }, { 0x04c, 0x001e0503 }, { 0x050, 0x02002b00 },
	{ 0x054, 0x00000808 }, { 0x0e4, 0x00000000 }, { 0x1250, 0x00000000 },
	{ 0x11c8, 0x00000000 },
};

static const struct venc_reg hevc_picture[] = {
	{ 0x0a4, 0x00000000 }, { 0x000, 0x0f68fff5 }, { 0x130, 0x0000000f },
	{ 0x1030, 0x00000000 },
};

/* Annex B VPS, SPS and PPS for this HEVC configuration. */
static const u8 hevc_headers[] = {
	0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0x0c, 0x01, 0xff, 0xff, 0x01, 0x60,
	0x00, 0x00, 0x03, 0x00, 0xb0, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00,
	0x3c, 0xac, 0x09, 0x00, 0x00, 0x00, 0x01, 0x42, 0x01, 0x01, 0x01, 0x60,
	0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03,
	0x00, 0x3c, 0xa0, 0x0a, 0x08, 0x04, 0x07, 0xf9, 0x6b, 0x49, 0x25, 0x24,
	0xbb, 0xc0, 0x1a, 0x82, 0x83, 0x02, 0x80, 0x40, 0x00, 0x00, 0x00, 0x01,
	0x44, 0x01, 0xc1, 0x73, 0xc0, 0xec, 0x21,
};

/* Keep all DMA in a private coherent arena, including across a timeout.
 * Offsets are page aligned. The largest reference luma area is 0x1f200.
 */
#define VENC_STREAM	0x00000
#define VENC_INPUT_Y	0x10000
#define VENC_INPUT_UV	(VENC_INPUT_Y + MT6885_VENC_PIXELS)
#define VENC_REC_Y	0x30000
#define VENC_REC_UV	0x50000
#define VENC_REF_Y	0x60000
#define VENC_REF_UV	0x80000
#define VENC_MV0	0x90000
#define VENC_MV1	0x91000
#define VENC_RC_CODE	0x92000
#define VENC_RC_DATA	0x9b000
#define VENC_RC_SIZE	0x8040
#define VENC_RC_AUX	0x9c000
#define VENC_H264_FW	"mediatek/mt6885/venc-h264-rc.bin"
#define VENC_HEVC_FW	"mediatek/mt6885/venc-hevc-rc.bin"
#define VENC_ARENA_SIZE	0xa0000

static_assert(VENC_RC_CODE + VENC_RC_SIZE <= VENC_RC_DATA);
static_assert(VENC_RC_DATA + 0x800 <= VENC_RC_AUX);
static_assert(VENC_RC_AUX + 0x800 <= VENC_ARENA_SIZE);
static_assert(VENC_INPUT_UV + MT6885_VENC_PIXELS / 2 <= VENC_REC_Y);
static_assert(sizeof(h264_headers) + SZ_64K <= MT6885_VENC_SIZE);

static_assert(sizeof(hevc_headers) + SZ_64K <= MT6885_VENC_SIZE);

struct venc_profile {
	const char *firmware;
	u8 digest[SHA256_DIGEST_SIZE];
	const u8 *headers;
	size_t header_size;
};

static const struct venc_profile venc_profiles[] = {
	[MT6885_VENC_H264] = {
		.firmware = VENC_H264_FW,
		.digest = {
			0x43, 0x66, 0xf2, 0x4e, 0x0f, 0x46, 0x45, 0xb7,
			0x4a, 0x9e, 0x2b, 0x32, 0xcf, 0x8a, 0x35, 0x14,
			0xdd, 0x8f, 0x73, 0x2e, 0xc5, 0x59, 0x11, 0x47,
			0x7e, 0x00, 0xaa, 0x9e, 0xee, 0x62, 0x31, 0xb6,
		},
		.headers = h264_headers,
		.header_size = sizeof(h264_headers),
	},
	[MT6885_VENC_HEVC] = {
		.firmware = VENC_HEVC_FW,
		.digest = {
			0xc2, 0x4b, 0x6c, 0x10, 0x86, 0xeb, 0xa7, 0x9b,
			0x4a, 0xa1, 0x75, 0xc3, 0x86, 0xc3, 0xaf, 0xe2,
			0x30, 0xc4, 0x2f, 0xd4, 0xf9, 0xaf, 0x81, 0xd5,
			0xb9, 0xe8, 0xed, 0x96, 0x12, 0x6b, 0xfe, 0xe5,
		},
		.headers = hevc_headers,
		.header_size = sizeof(hevc_headers),
	},
};

struct mt6885_venc_hw {
	struct device *dev;
	struct clk *clk;
	void __iomem *base;
	u8 *arena;
	const u8 *rc_code[MT6885_VENC_NUM_CODECS];
	dma_addr_t dma;
	bool failed;
};

struct mt6885_venc_hw *mt6885_venc_hw_init(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct mt6885_venc_hw *hw;
	struct resource *res;
	int ret;

	hw = devm_kzalloc(dev, sizeof(*hw), GFP_KERNEL);
	if (!hw)
		return ERR_PTR(-ENOMEM);
	hw->dev = dev;
	hw->base = devm_platform_get_and_ioremap_resource(pdev, 0, &res);
	if (IS_ERR(hw->base))
		return ERR_CAST(hw->base);
	if (resource_size(res) < SZ_8K)
		return ERR_PTR(-EINVAL);
	hw->clk = devm_clk_get(dev, "venc");
	if (IS_ERR(hw->clk))
		return ERR_CAST(hw->clk);
	hw->arena = dmam_alloc_coherent(dev, VENC_ARENA_SIZE, &hw->dma, GFP_KERNEL);
	if (!hw->arena)
		return ERR_PTR(-ENOMEM);
	if (upper_32_bits(hw->dma) != 1 || upper_32_bits(hw->dma + VENC_ARENA_SIZE - 1) != 1 ||
	    !IS_ALIGNED(hw->dma, SZ_4K))
		return ERR_PTR(-ERANGE);
	ret = devm_pm_runtime_enable(dev);
	return ret ? ERR_PTR(ret) : hw;
}

/* The first 64 bytes are part of the image that VENC_RCPU fetches. */
static int venc_load_rc(struct mt6885_venc_hw *hw, enum mt6885_venc_codec codec)
{
	const struct venc_profile *profile = &venc_profiles[codec];
	u8 digest[SHA256_DIGEST_SIZE];
	const struct firmware *fw;
	int ret;

	if (hw->rc_code[codec])
		return 0;

	/* The firmware filesystem may not be mounted when the device probes. */
	ret = request_firmware_direct(&fw, profile->firmware, hw->dev);
	if (ret) {
		dev_err_ratelimited(hw->dev, "cannot load %s: %d\n",
				    profile->firmware, ret);
		return ret;
	}
	ret = -EBADMSG;
	if (fw->size == VENC_RC_SIZE) {
		sha256(fw->data, fw->size, digest);
		if (!memcmp(digest, profile->digest, sizeof(digest))) {
			hw->rc_code[codec] = devm_kmemdup(hw->dev, fw->data, fw->size, GFP_KERNEL);
			ret = hw->rc_code[codec] ? 0 : -ENOMEM;
		}
	}
	release_firmware(fw);
	if (ret == -EBADMSG)
		dev_err_ratelimited(hw->dev, "unexpected VENC rate-control firmware\n");
	return ret;
}

static void venc_write_table(void __iomem *base, const struct venc_reg *table, size_t count)
{
	for (size_t i = 0; i < count; i++)
		writel(table[i].value, base + table[i].offset);
}

static void venc_address(struct mt6885_venc_hw *hw, u32 reg, u32 offset)
{
	/* LARB7 supplies bit 32. The register counts units of 16 bytes. */
	writel(lower_32_bits(hw->dma + offset) >> 4, hw->base + reg);
}

static int venc_run(struct mt6885_venc_hw *hw, bool hevc)
{
	void __iomem *base = hw->base;
	u32 status, size;
	int ret;

	writel(0, base + VENC_RESET_N);
	readl(base + VENC_RESET_N);
	writel(1, base + VENC_RESET_N);
	readl(base + VENC_RESET_N);
	if (readl(base + VENC_STATUS))
		return -EBUSY;
	if (hevc) {
		venc_write_table(base, hevc_config, ARRAY_SIZE(hevc_config));
	} else {
		venc_write_table(base, h264_config, ARRAY_SIZE(h264_config));
		venc_address(hw, 0x08c, VENC_RC_CODE);
		venc_address(hw, 0x090, VENC_RC_DATA);
	}
	writel(SZ_64K / 128, base + VENC_BS_LIMIT);
	venc_address(hw, VENC_BS_BASE, VENC_STREAM);
	venc_address(hw, 0x06c, VENC_INPUT_Y);
	venc_address(hw, 0x070, VENC_INPUT_UV);
	writel(0, base + 0x094);
	venc_address(hw, 0x074, VENC_REC_Y);
	venc_address(hw, 0x078, VENC_REC_UV);
	venc_address(hw, 0x07c, VENC_REF_Y);
	venc_address(hw, 0x080, VENC_REF_UV);
	venc_address(hw, 0x084, VENC_MV0);
	venc_address(hw, 0x088, VENC_MV1);
	if (hevc) {
		venc_address(hw, 0x08c, VENC_RC_CODE);
		venc_address(hw, 0x090, VENC_RC_DATA);
		venc_address(hw, 0x1170, VENC_RC_AUX);
		venc_write_table(base, hevc_picture, ARRAY_SIZE(hevc_picture));
	} else {
		venc_write_table(base, h264_picture, ARRAY_SIZE(h264_picture));
	}
	writel(1, base + VENC_ENABLE);
	writel(VENC_FRAME, base + VENC_COMMAND);
	ret = readl_poll_timeout(base + VENC_STATUS, status,
				 status & (VENC_FRAME | VENC_DRAM_ERROR), 50, 250000);
	if (!hevc)
		size = readl(base + VENC_BS_BYTES);
	if (status & VENC_FRAME)
		writel(VENC_FRAME, base + VENC_ACK);
	if (status & VENC_DRAM_ERROR)
		writel(VENC_DRAM_ERROR, base + VENC_ACK);
	if (hevc) {
		size = readl(base + VENC_BS_BYTES);
		writel(0, base + 0x038);
	}
	writel(0, base + VENC_ENABLE);
	readl(base + VENC_ENABLE);
	if (ret || status != VENC_FRAME || size < 5 || size > SZ_64K) {
		dev_err(hw->dev, "VENC0 status %#x, bytes %u, poll %d, DMA base %pad\n",
			status, size, ret, &hw->dma);
		return ret ?: -EIO;
	}
	return size;
}

static bool venc_is_idr(const u8 *bs, int size, bool hevc)
{
	int start = bs[2] == 1 ? 3 : 4;
	u8 nal;

	if (bs[0] || bs[1] || (start == 4 && (bs[2] || bs[3] != 1)))
		return false;
	if (!hevc)
		return (bs[start] & 0x9f) == 5;
	/* HEVC IDR_W_RADL or IDR_N_LP, layer zero and a nonzero temporal ID. */
	nal = bs[start];
	return size > start + 2 && (nal == 0x26 || nal == 0x28) &&
	       bs[start + 1] && bs[start + 1] <= 7;
}

/* Called by the single mem2mem worker with both buffers held. */
int mt6885_venc_encode(struct mt6885_venc_hw *hw, enum mt6885_venc_codec codec,
		       const u8 *nv12, u8 *out)
{
	const u8 *bs = hw->arena + VENC_STREAM;
	const struct venc_profile *profile;
	bool hevc = codec == MT6885_VENC_HEVC;
	int ret;

	if ((unsigned int)codec >= ARRAY_SIZE(venc_profiles))
		return -EINVAL;
	profile = &venc_profiles[codec];

	if (hw->failed)
		return -EIO;
	ret = venc_load_rc(hw, codec);
	if (ret)
		return ret;
	memset(hw->arena, 0, VENC_ARENA_SIZE);
	memcpy(hw->arena + VENC_RC_CODE, hw->rc_code[codec], VENC_RC_SIZE);
	memcpy(hw->arena + VENC_INPUT_Y, nv12, MT6885_VENC_RAW_SIZE);
	dma_wmb();
	ret = pm_runtime_resume_and_get(hw->dev);
	if (ret < 0)
		return ret;
	ret = clk_prepare_enable(hw->clk);
	if (ret)
		goto power_off;
	ret = venc_run(hw, hevc);
	if (ret < 0) {
		/* Do not recycle DMA storage if the engine failed to finish. */
		writel(0, hw->base + VENC_RESET_N);
		readl(hw->base + VENC_RESET_N);
		hw->failed = true;
	}
	clk_disable_unprepare(hw->clk);
power_off:
	pm_runtime_put_sync(hw->dev);
	if (ret < 0)
		return ret;
	dma_rmb();
	if (!venc_is_idr(bs, ret, hevc)) {
		dev_err_ratelimited(hw->dev, "expected IDR, %d bytes, prefix %5ph\n", ret, bs);
		return -EBADMSG;
	}
	memcpy(out, profile->headers, profile->header_size);
	memcpy(out + profile->header_size, bs, ret);
	return ret + profile->header_size;
}

MODULE_FIRMWARE(VENC_H264_FW);
MODULE_FIRMWARE(VENC_HEVC_FW);
