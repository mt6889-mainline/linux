// SPDX-License-Identifier: GPL-2.0
/*
 * MT6889 imp-iic-wrap clock gates
 *
 * Gate table derived from the MT6885/MT6889 vendor kernel
 * (Copyright (c) 2021 MediaTek Inc., Author: Owen Chen).
 */

#include <linux/clk-provider.h>
#include <linux/platform_device.h>

#include <dt-bindings/clock/mediatek,mt6889-clk.h>

#include "clk-gate.h"
#include "clk-mtk.h"

static const struct mtk_gate_regs impc_cg_regs = {
	.set_ofs = 0xe08,
	.clr_ofs = 0xe04,
	.sta_ofs = 0xe00,
};

static const struct mtk_gate_regs impe_cg_regs = {
	.set_ofs = 0xe08,
	.clr_ofs = 0xe04,
	.sta_ofs = 0xe00,
};

static const struct mtk_gate_regs impn_cg_regs = {
	.set_ofs = 0xe08,
	.clr_ofs = 0xe04,
	.sta_ofs = 0xe00,
};

static const struct mtk_gate_regs imps_cg_regs = {
	.set_ofs = 0xe08,
	.clr_ofs = 0xe04,
	.sta_ofs = 0xe00,
};

#define GATE_IMPC(_id, _name, _parent, _shift) {	\
		.id = _id,				\
		.name = _name,				\
		.parent_name = _parent,			\
		.regs = &impc_cg_regs,			\
		.shift = _shift,			\
		.ops = &mtk_clk_gate_ops_setclr,	\
	}

#define GATE_IMPE(_id, _name, _parent, _shift) {	\
		.id = _id,				\
		.name = _name,				\
		.parent_name = _parent,			\
		.regs = &impe_cg_regs,			\
		.shift = _shift,			\
		.ops = &mtk_clk_gate_ops_setclr,	\
	}

#define GATE_IMPN(_id, _name, _parent, _shift) {	\
		.id = _id,				\
		.name = _name,				\
		.parent_name = _parent,			\
		.regs = &impn_cg_regs,			\
		.shift = _shift,			\
		.ops = &mtk_clk_gate_ops_setclr,	\
	}

#define GATE_IMPS(_id, _name, _parent, _shift) {	\
		.id = _id,				\
		.name = _name,				\
		.parent_name = _parent,			\
		.regs = &imps_cg_regs,			\
		.shift = _shift,			\
		.ops = &mtk_clk_gate_ops_setclr,	\
	}

static const struct mtk_gate impc_clks[] = {
	GATE_IMPC(CLK_IMPC_AP_I2C0_RO, "impc_ap_i2c0_ro",
			"i2c_ck"/* parent */, 0),
	GATE_IMPC(CLK_IMPC_AP_I2C10_RO, "impc_ap_i2c10_ro",
			"i2c_ck"/* parent */, 1),
	GATE_IMPC(CLK_IMPC_AP_I2C11_RO, "impc_ap_i2c11_ro",
			"i2c_ck"/* parent */, 2),
	GATE_IMPC(CLK_IMPC_AP_I2C12_RO, "impc_ap_i2c12_ro",
			"i2c_ck"/* parent */, 3),
	GATE_IMPC(CLK_IMPC_AP_I2C13_RO, "impc_ap_i2c13_ro",
			"i2c_ck"/* parent */, 4),
};

static const struct mtk_gate impe_clks[] = {
	GATE_IMPE(CLK_IMPE_AP_I2C3_RO, "impe_ap_i2c3_ro",
			"i2c_ck"/* parent */, 0),
	GATE_IMPE(CLK_IMPE_AP_I2C9_RO, "impe_ap_i2c9_ro",
			"i2c_ck"/* parent */, 1),
};

static const struct mtk_gate impn_clks[] = {
	GATE_IMPN(CLK_IMPN_AP_I2C5_RO, "impn_ap_i2c5_ro",
			"i2c_ck"/* parent */, 0),
	GATE_IMPN(CLK_IMPN_AP_I2C6_RO, "impn_ap_i2c6_ro",
			"i2c_ck"/* parent */, 1),
};

static const struct mtk_gate imps_clks[] = {
	GATE_IMPS(CLK_IMPS_AP_I2C1_RO, "imps_ap_i2c1_ro",
			"i2c_ck"/* parent */, 0),
	GATE_IMPS(CLK_IMPS_AP_I2C2_RO, "imps_ap_i2c2_ro",
			"i2c_ck"/* parent */, 1),
	GATE_IMPS(CLK_IMPS_AP_I2C4_RO, "imps_ap_i2c4_ro",
			"i2c_ck"/* parent */, 2),
	GATE_IMPS(CLK_IMPS_AP_I2C7_RO, "imps_ap_i2c7_ro",
			"i2c_ck"/* parent */, 3),
	GATE_IMPS(CLK_IMPS_AP_I2C8_RO, "imps_ap_i2c8_ro",
			"i2c_ck"/* parent */, 4),
};

static const struct mtk_clk_desc impc_desc = {
	.clks = impc_clks,
	.num_clks = ARRAY_SIZE(impc_clks),
};

static const struct mtk_clk_desc impe_desc = {
	.clks = impe_clks,
	.num_clks = ARRAY_SIZE(impe_clks),
};

static const struct mtk_clk_desc impn_desc = {
	.clks = impn_clks,
	.num_clks = ARRAY_SIZE(impn_clks),
};

static const struct mtk_clk_desc imps_desc = {
	.clks = imps_clks,
	.num_clks = ARRAY_SIZE(imps_clks),
};

static const struct of_device_id of_match_clk_mt6889_imp_iic_wrap[] = {
	{ .compatible = "mediatek,mt6889-imp-iic-wrap-c", .data = &impc_desc },
	{ .compatible = "mediatek,mt6889-imp-iic-wrap-e", .data = &impe_desc },
	{ .compatible = "mediatek,mt6889-imp-iic-wrap-n", .data = &impn_desc },
	{ .compatible = "mediatek,mt6889-imp-iic-wrap-s", .data = &imps_desc },
	{ /* sentinel */ }
};

static struct platform_driver clk_mt6889_imp_iic_wrap_drv = {
	.probe = mtk_clk_simple_probe,
	.remove = mtk_clk_simple_remove,
	.driver = {
		.name = "clk-mt6889-imp-iic-wrap",
		.of_match_table = of_match_clk_mt6889_imp_iic_wrap,
	},
};
builtin_platform_driver(clk_mt6889_imp_iic_wrap_drv);
