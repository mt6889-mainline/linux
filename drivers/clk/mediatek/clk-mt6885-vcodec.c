// SPDX-License-Identifier: GPL-2.0-only
/*
 * MediaTek MT6885 video clock gates. Register layout from the OPPO
 * clk-mt6885-vde and clk-mt6885-ven drivers.
 * Copyright (c) 2021 MediaTek Inc.
 */
#include <linux/clk-provider.h>
#include <linux/mfd/syscon.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/regmap.h>
#include <dt-bindings/clock/mediatek,mt6893-clk.h>

#include "clk-gate.h"
#include "clk-mtk.h"

static const struct mtk_gate_regs vdec_cg = {
	.set_ofs = 0, .clr_ofs = 0x4, .sta_ofs = 0,
};

static const struct mtk_gate_regs lat_cg = {
	.set_ofs = 0x200, .clr_ofs = 0x204, .sta_ofs = 0x200,
};

static const struct mtk_gate_regs larb_cg = {
	.set_ofs = 0x8, .clr_ofs = 0xc, .sta_ofs = 0x8,
};

static const struct mtk_gate_regs venc_cg = {
	.set_ofs = 0x4, .clr_ofs = 0x8, .sta_ofs = 0,
};

#define GATE_DEC(_id, _name, _regs, _bit) \
	GATE_MTK(_id, _name, "vdec_sel", &_regs, _bit, &mtk_clk_gate_ops_setclr_inv)
#define GATE_ENC(_id, _name, _bit) \
	GATE_MTK(_id, _name, "venc_sel", &venc_cg, _bit, &mtk_clk_gate_ops_setclr_inv)

static const struct mtk_gate vdec_soc_clks[] = {
	GATE_DEC(CLK_VDEC_SOC_LARB1, "vdec_soc_larb1", larb_cg, 0),
	GATE_DEC(CLK_VDEC_SOC_LAT, "vdec_soc_lat", lat_cg, 0),
	GATE_DEC(CLK_VDEC_SOC_LAT_ACTIVE, "vdec_soc_lat_active", lat_cg, 4),
	GATE_DEC(CLK_VDEC_SOC_LAT_ENG, "vdec_soc_lat_eng", lat_cg, 8),
	GATE_DEC(CLK_VDEC_SOC_VDEC, "vdec_soc_vdec", vdec_cg, 0),
	GATE_DEC(CLK_VDEC_SOC_VDEC_ACTIVE, "vdec_soc_vdec_active", vdec_cg, 4),
	GATE_DEC(CLK_VDEC_SOC_VDEC_ENG, "vdec_soc_vdec_eng", vdec_cg, 8),
};

static const struct mtk_clk_desc vdec_soc_desc = {
	.clks = vdec_soc_clks,
	.num_clks = ARRAY_SIZE(vdec_soc_clks),
	.need_runtime_pm = true,
};

static const struct mtk_gate vdec_clks[] = {
	GATE_DEC(CLK_VDEC_LARB1, "vdec_larb1", larb_cg, 0),
	GATE_DEC(CLK_VDEC_LAT, "vdec_lat", lat_cg, 0),
	GATE_DEC(CLK_VDEC_LAT_ACTIVE, "vdec_lat_active", lat_cg, 4),
	GATE_DEC(CLK_VDEC_LAT_ENG, "vdec_lat_eng", lat_cg, 8),
	GATE_DEC(CLK_VDEC_VDEC, "vdec_vdec", vdec_cg, 0),
	GATE_DEC(CLK_VDEC_ACTIVE, "vdec_active", vdec_cg, 4),
	GATE_DEC(CLK_VDEC_VDEC_ENG, "vdec_vdec_eng", vdec_cg, 8),
};

static const struct mtk_clk_desc vdec_desc = {
	.clks = vdec_clks,
	.num_clks = ARRAY_SIZE(vdec_clks),
	.need_runtime_pm = true,
};

static const struct mtk_gate venc0_clks[] = {
	GATE_ENC(CLK_VENC0_SET0_LARB, "venc0_larb", 0),
	GATE_ENC(CLK_VENC0_SET1_VENC, "venc0_venc", 4),
	GATE_ENC(CLK_VENC0_SET2_JPGENC, "venc0_jpgenc", 8),
	GATE_ENC(CLK_VENC0_SET3_JPGDEC, "venc0_jpgdec", 12),
	GATE_ENC(CLK_VENC0_SET4_JPGDEC_C1, "venc0_jpgdec_c1", 16),
	GATE_ENC(CLK_VENC0_SET5_GALS, "venc0_gals", 28),
};

static const struct mtk_clk_desc venc0_desc = {
	.clks = venc0_clks,
	.num_clks = ARRAY_SIZE(venc0_clks),
	.need_runtime_pm = true,
};

static const struct mtk_gate venc1_clks[] = {
	GATE_ENC(CLK_VENC1_SET0_LARB, "venc1_larb", 0),
	GATE_ENC(CLK_VENC1_SET1_VENC, "venc1_venc", 4),
	GATE_ENC(CLK_VENC1_SET2_JPGENC, "venc1_jpgenc", 8),
	GATE_ENC(CLK_VENC1_SET3_JPGDEC, "venc1_jpgdec", 12),
	GATE_ENC(CLK_VENC1_SET4_JPGDEC_C1, "venc1_jpgdec_c1", 16),
	GATE_ENC(CLK_VENC1_SET5_GALS, "venc1_gals", 28),
};

static const struct mtk_clk_desc venc1_desc = {
	.clks = venc1_clks,
	.num_clks = ARRAY_SIZE(venc1_clks),
	.need_runtime_pm = true,
};

static const struct of_device_id mt6885_vcodec_ids[] = {
	{ .compatible = "mediatek,mt6885-vdecsys-soc", .data = &vdec_soc_desc },
	{ .compatible = "mediatek,mt6885-vdecsys", .data = &vdec_desc },
	{ .compatible = "mediatek,mt6885-vencsys", .data = &venc0_desc },
	{ .compatible = "mediatek,mt6885-vencsys-c1", .data = &venc1_desc },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6885_vcodec_ids);

/*
 * The local handshake clocks must run until SPM has isolated the ports.
 * Restore the MT6885 power gate defaults after the last clock user exits.
 * The domain loses the gate state when the SRAM powers down.
 */
static int mt6885_vcodec_runtime_suspend(struct device *dev)
{
	const struct mtk_clk_desc *desc = device_get_match_data(dev);
	struct regmap *map = device_node_to_regmap(dev->of_node);
	int ret;

	if (IS_ERR(map))
		return PTR_ERR(map);
	if (desc == &venc0_desc || desc == &venc1_desc)
		return regmap_write(map, venc_cg.set_ofs, BIT(28) | BIT(4) | BIT(0));

	ret = regmap_write(map, vdec_cg.set_ofs, BIT(0));
	if (ret)
		return ret;
	ret = regmap_write(map, lat_cg.set_ofs, BIT(0));
	if (ret)
		return ret;
	return regmap_write(map, larb_cg.set_ofs, BIT(0));
}

static const struct dev_pm_ops mt6885_vcodec_pm = {
	RUNTIME_PM_OPS(mt6885_vcodec_runtime_suspend, NULL, NULL)
};

static struct platform_driver mt6885_vcodec_driver = {
	.probe = mtk_clk_simple_probe,
	.remove = mtk_clk_simple_remove,
	.driver = {
		.name = "clk-mt6885-vcodec",
		.of_match_table = mt6885_vcodec_ids,
		.pm = pm_ptr(&mt6885_vcodec_pm),
	},
};
module_platform_driver(mt6885_vcodec_driver);

MODULE_DESCRIPTION("MediaTek MT6885 video codec clocks");
MODULE_LICENSE("GPL");
