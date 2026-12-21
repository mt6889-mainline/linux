// SPDX-License-Identifier: GPL-2.0
/*
 * MT6889 ven clock gates
 *
 * Gate table derived from the MT6885/MT6889 vendor kernel
 * (Copyright (c) 2021 MediaTek Inc., Author: Owen Chen).
 */

#include <linux/clk-provider.h>
#include <linux/platform_device.h>

#include <dt-bindings/clock/mediatek,mt6889-clk.h>

#include "clk-gate.h"
#include "clk-mtk.h"

static const struct mtk_gate_regs venc_c1_cg_regs = {
	.set_ofs = 0x4,
	.clr_ofs = 0x8,
	.sta_ofs = 0x0,
};

static const struct mtk_gate_regs ven1_cg_regs = {
	.set_ofs = 0x4,
	.clr_ofs = 0x8,
	.sta_ofs = 0x0,
};

#define GATE_VENC_C1(_id, _name, _parent, _shift) {	\
		.id = _id,				\
		.name = _name,				\
		.parent_name = _parent,			\
		.regs = &venc_c1_cg_regs,			\
		.shift = _shift,			\
		.ops = &mtk_clk_gate_ops_setclr_inv,	\
	}

#define GATE_INV_DUMMY2(_id, _name, _parent, _shift) {\
		.id = _id,					\
		.name = _name,					\
		.parent_name = _parent,				\
		.regs = &venc_c1_cg_regs,					\
		.shift = _shift,				\
		.ops = &mtk_clk_gate_ops_setclr_inv, .flags = CLK_IS_CRITICAL,	\
	}

#define GATE_VEN1(_id, _name, _parent, _shift) {	\
		.id = _id,				\
		.name = _name,				\
		.parent_name = _parent,			\
		.regs = &ven1_cg_regs,			\
		.shift = _shift,			\
		.ops = &mtk_clk_gate_ops_setclr_inv,	\
	}

#define GATE_INV_DUMMY1(_id, _name, _parent, _shift) {\
		.id = _id,					\
		.name = _name,					\
		.parent_name = _parent,				\
		.regs = &ven1_cg_regs,					\
		.shift = _shift,				\
		.ops = &mtk_clk_gate_ops_setclr_inv, .flags = CLK_IS_CRITICAL,	\
	}

static const struct mtk_gate ven1_clks[] = {
	GATE_VEN1(CLK_VEN1_CKE0_LARB, "ven1_cke0_larb",
			"venc_ck"/* parent */, 0),
	GATE_INV_DUMMY1(CLK_VEN1_CKE1_VENC, "ven1_cke1_venc",
			"venc_ck"/* parent */, 4),
	GATE_VEN1(CLK_VEN1_CKE2_JPGENC, "ven1_cke2_jpgenc",
			"venc_ck"/* parent */, 8),
	GATE_VEN1(CLK_VEN1_CKE3_JPGDEC, "ven1_cke3_jpgdec",
			"venc_ck"/* parent */, 12),
	GATE_VEN1(CLK_VEN1_CKE4_JPGDEC_C1, "ven1_cke4_jpgdec_c1",
			"venc_ck"/* parent */, 16),
	GATE_VEN1(CLK_VEN1_CKE5_GALS, "ven1_cke5_gals",
			"venc_ck"/* parent */, 28),
};

static const struct mtk_gate ven2_clks[] = {
	GATE_VENC_C1(CLK_VEN2_CKE0_LARB, "ven2_cke0_larb",
			"venc_ck"/* parent */, 0),
	GATE_INV_DUMMY2(CLK_VEN2_CKE1_VENC, "ven2_cke1_venc",
			"venc_ck"/* parent */, 4),
	GATE_VENC_C1(CLK_VEN2_CKE2_JPGENC, "ven2_cke2_jpgenc",
			"venc_ck"/* parent */, 8),
	GATE_VENC_C1(CLK_VEN2_CKE3_JPGDEC, "ven2_cke3_jpgdec",
			"venc_ck"/* parent */, 12),
	GATE_VENC_C1(CLK_VEN2_CKE4_JPGDEC_C1, "ven2_cke4_jpgdec_c1",
			"venc_ck"/* parent */, 16),
	GATE_VENC_C1(CLK_VEN2_CKE5_GALS, "ven2_cke5_gals",
			"venc_ck"/* parent */, 28),
};

static const struct mtk_clk_desc ven1_desc = {
	.clks = ven1_clks,
	.num_clks = ARRAY_SIZE(ven1_clks),
};

static const struct mtk_clk_desc ven2_desc = {
	.clks = ven2_clks,
	.num_clks = ARRAY_SIZE(ven2_clks),
};

static const struct of_device_id of_match_clk_mt6889_ven[] = {
	{ .compatible = "mediatek,mt6889-vencsys-c0", .data = &ven1_desc },
	{ .compatible = "mediatek,mt6889-vencsys-c1", .data = &ven2_desc },
	{ /* sentinel */ }
};

static struct platform_driver clk_mt6889_ven_drv = {
	.probe = mtk_clk_simple_probe,
	.remove = mtk_clk_simple_remove,
	.driver = {
		.name = "clk-mt6889-ven",
		.of_match_table = of_match_clk_mt6889_ven,
	},
};
builtin_platform_driver(clk_mt6889_ven_drv);
