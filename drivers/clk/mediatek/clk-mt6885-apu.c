// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2021 MediaTek Inc.
 * Based on the MT6885 APU clock tables by Owen Chen.
 */

#include <dt-bindings/clock/mediatek,mt6885-apu.h>
#include <linux/clk-provider.h>
#include <linux/module.h>
#include <linux/platform_device.h>

#include "clk-gate.h"
#include "clk-mtk.h"

static const struct mtk_gate_regs apu_cg_regs = {
	.sta_ofs = 0x0,
	.set_ofs = 0x4,
	.clr_ofs = 0x8,
};

static const struct mtk_gate_regs vpu_cg_regs = {
	.sta_ofs = 0x100,
	.set_ofs = 0x104,
	.clr_ofs = 0x108,
};

#define GATE_APU(_id, _name, _parent, _shift) \
	GATE_MTK(_id, _name, _parent, &apu_cg_regs, _shift, \
		 &mtk_clk_gate_ops_setclr)

#define GATE_VPU(_id, _name, _parent, _shift) \
	GATE_MTK(_id, _name, _parent, &vpu_cg_regs, _shift, \
		 &mtk_clk_gate_ops_setclr)

static const struct mtk_gate apuc_clks[] = {
	GATE_APU(CLK_APUC_AHB, "apuc_ahb", "dsp_sel", 1),
	GATE_APU(CLK_APUC_AXI, "apuc_axi", "dsp_sel", 2),
	GATE_APU(CLK_APUC_ISP, "apuc_isp", "dsp_sel", 3),
	GATE_APU(CLK_APUC_CAM_ADL, "apuc_cam_adl", "dsp_sel", 4),
	GATE_APU(CLK_APUC_IMG_ADL, "apuc_img_adl", "dsp_sel", 5),
	GATE_APU(CLK_APUC_EMI_26M, "apuc_emi_26m", "dsp_sel", 6),
	GATE_APU(CLK_APUC_VPU_UDI, "apuc_vpu_udi", "dsp_sel", 7),
	GATE_APU(CLK_APUC_EDMA_0, "apuc_edma_0", "dsp_sel", 8),
	GATE_APU(CLK_APUC_EDMA_1, "apuc_edma_1", "dsp_sel", 9),
	GATE_APU(CLK_APUC_EDMAL_0, "apuc_edmal_0", "dsp_sel", 10),
	GATE_APU(CLK_APUC_EDMAL_1, "apuc_edmal_1", "dsp_sel", 11),
	GATE_APU(CLK_APUC_MNOC, "apuc_mnoc", "dsp_sel", 12),
	GATE_APU(CLK_APUC_TCM, "apuc_tcm", "dsp_sel", 13),
	GATE_APU(CLK_APUC_MD32, "apuc_md32", "dsp_sel", 14),
	GATE_APU(CLK_APUC_IOMMU_0, "apuc_iommu_0", "dsp7_sel", 15),
	GATE_APU(CLK_APUC_IOMMU_1, "apuc_iommu_1", "dsp7_sel", 16),
	GATE_APU(CLK_APUC_MD32_32K, "apuc_md32_32k", "dsp_sel", 17),
};

static const struct mtk_gate apuv_clks[] = {
	GATE_APU(CLK_APUV_AHB, "apuv_ahb", "ipu_if_sel", 0),
	GATE_APU(CLK_APUV_AXI, "apuv_axi", "ipu_if_sel", 1),
	GATE_APU(CLK_APUV_ADL, "apuv_adl", "ipu_if_sel", 2),
	GATE_APU(CLK_APUV_QOS, "apuv_qos", "ipu_if_sel", 3),
};

static const struct mtk_gate apu0_clks[] = {
	GATE_VPU(CLK_APU_APU, "apu0_apu", "dsp1_sel", 0),
	GATE_VPU(CLK_APU_AXI_M, "apu0_axi_m", "dsp1_sel", 1),
	GATE_VPU(CLK_APU_JTAG, "apu0_jtag", "dsp1_sel", 2),
};

static const struct mtk_gate apu1_clks[] = {
	GATE_VPU(CLK_APU_APU, "apu1_apu", "dsp2_sel", 0),
	GATE_VPU(CLK_APU_AXI_M, "apu1_axi_m", "dsp2_sel", 1),
	GATE_VPU(CLK_APU_JTAG, "apu1_jtag", "dsp2_sel", 2),
};

static const struct mtk_gate apu2_clks[] = {
	GATE_VPU(CLK_APU_APU, "apu2_apu", "dsp3_sel", 0),
	GATE_VPU(CLK_APU_AXI_M, "apu2_axi_m", "dsp3_sel", 1),
	GATE_VPU(CLK_APU_JTAG, "apu2_jtag", "dsp3_sel", 2),
};

static const struct mtk_gate apum0_clks[] = {
	GATE_APU(CLK_APUM_MDLA_CG0, "apum0_mdla_cg0", "dsp6_sel", 0),
	GATE_APU(CLK_APUM_MDLA_CG1, "apum0_mdla_cg1", "dsp6_sel", 1),
	GATE_APU(CLK_APUM_MDLA_CG2, "apum0_mdla_cg2", "dsp6_sel", 2),
	GATE_APU(CLK_APUM_MDLA_CG3, "apum0_mdla_cg3", "dsp6_sel", 3),
	GATE_APU(CLK_APUM_MDLA_CG4, "apum0_mdla_cg4", "dsp6_sel", 4),
	GATE_APU(CLK_APUM_MDLA_CG5, "apum0_mdla_cg5", "dsp6_sel", 5),
	GATE_APU(CLK_APUM_MDLA_CG6, "apum0_mdla_cg6", "dsp6_sel", 6),
	GATE_APU(CLK_APUM_MDLA_CG7, "apum0_mdla_cg7", "dsp6_sel", 7),
	GATE_APU(CLK_APUM_MDLA_CG8, "apum0_mdla_cg8", "dsp6_sel", 8),
	GATE_APU(CLK_APUM_MDLA_CG9, "apum0_mdla_cg9", "dsp6_sel", 9),
	GATE_APU(CLK_APUM_MDLA_CG10, "apum0_mdla_cg10", "dsp6_sel", 10),
	GATE_APU(CLK_APUM_MDLA_CG11, "apum0_mdla_cg11", "dsp6_sel", 11),
	GATE_APU(CLK_APUM_MDLA_CG12, "apum0_mdla_cg12", "dsp6_sel", 12),
	GATE_APU(CLK_APUM_APB, "apum0_apb", "dsp6_sel", 13),
	GATE_APU(CLK_APUM_AXI_M, "apum0_axi_m", "dsp6_sel", 14),
};

static const struct mtk_gate apum1_clks[] = {
	GATE_APU(CLK_APUM_MDLA_CG0, "apum1_mdla_cg0", "dsp6_sel", 0),
	GATE_APU(CLK_APUM_MDLA_CG1, "apum1_mdla_cg1", "dsp6_sel", 1),
	GATE_APU(CLK_APUM_MDLA_CG2, "apum1_mdla_cg2", "dsp6_sel", 2),
	GATE_APU(CLK_APUM_MDLA_CG3, "apum1_mdla_cg3", "dsp6_sel", 3),
	GATE_APU(CLK_APUM_MDLA_CG4, "apum1_mdla_cg4", "dsp6_sel", 4),
	GATE_APU(CLK_APUM_MDLA_CG5, "apum1_mdla_cg5", "dsp6_sel", 5),
	GATE_APU(CLK_APUM_MDLA_CG6, "apum1_mdla_cg6", "dsp6_sel", 6),
	GATE_APU(CLK_APUM_MDLA_CG7, "apum1_mdla_cg7", "dsp6_sel", 7),
	GATE_APU(CLK_APUM_MDLA_CG8, "apum1_mdla_cg8", "dsp6_sel", 8),
	GATE_APU(CLK_APUM_MDLA_CG9, "apum1_mdla_cg9", "dsp6_sel", 9),
	GATE_APU(CLK_APUM_MDLA_CG10, "apum1_mdla_cg10", "dsp6_sel", 10),
	GATE_APU(CLK_APUM_MDLA_CG11, "apum1_mdla_cg11", "dsp6_sel", 11),
	GATE_APU(CLK_APUM_MDLA_CG12, "apum1_mdla_cg12", "dsp6_sel", 12),
	GATE_APU(CLK_APUM_APB, "apum1_apb", "dsp6_sel", 13),
	GATE_APU(CLK_APUM_AXI_M, "apum1_axi_m", "dsp6_sel", 14),
};

#define APU_CLK_DESC(_name) \
	static const struct mtk_clk_desc _name##_desc = { \
		.clks = _name##_clks, \
		.num_clks = ARRAY_SIZE(_name##_clks), \
		.need_runtime_pm = true, \
	}

APU_CLK_DESC(apuc);
APU_CLK_DESC(apuv);
APU_CLK_DESC(apu0);
APU_CLK_DESC(apu1);
APU_CLK_DESC(apu2);
APU_CLK_DESC(apum0);
APU_CLK_DESC(apum1);

static const struct of_device_id mt6885_apu_clk_of_match[] = {
	{ .compatible = "mediatek,mt6885-apu-conn", .data = &apuc_desc },
	{ .compatible = "mediatek,mt6885-apu-vcore", .data = &apuv_desc },
	{ .compatible = "mediatek,mt6885-apu0", .data = &apu0_desc },
	{ .compatible = "mediatek,mt6885-apu1", .data = &apu1_desc },
	{ .compatible = "mediatek,mt6885-apu2", .data = &apu2_desc },
	{ .compatible = "mediatek,mt6885-apu-mdla0", .data = &apum0_desc },
	{ .compatible = "mediatek,mt6885-apu-mdla1", .data = &apum1_desc },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6885_apu_clk_of_match);

static struct platform_driver mt6885_apu_clk_driver = {
	.probe = mtk_clk_simple_probe,
	.remove = mtk_clk_simple_remove,
	.driver = {
		.name = "clk-mt6885-apu",
		.of_match_table = mt6885_apu_clk_of_match,
	},
};
module_platform_driver(mt6885_apu_clk_driver);

MODULE_DESCRIPTION("MediaTek MT6885 APU clocks");
MODULE_LICENSE("GPL");
