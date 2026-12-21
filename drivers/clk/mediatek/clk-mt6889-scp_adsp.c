// SPDX-License-Identifier: GPL-2.0
/*
 * MT6889 scp-adsp clock gates
 *
 * Gate table derived from the MT6885/MT6889 vendor kernel
 * (Copyright (c) 2021 MediaTek Inc., Author: Owen Chen).
 */

#include <linux/clk-provider.h>
#include <linux/platform_device.h>

#include <dt-bindings/clock/mediatek,mt6889-clk.h>

#include "clk-gate.h"
#include "clk-mtk.h"

static const struct mtk_gate_regs scp_adsp_cg_regs = {
	.set_ofs = 0x180,
	.clr_ofs = 0x180,
	.sta_ofs = 0x180,
};

#define GATE_SCP_ADSP(_id, _name, _parent, _shift) {	\
		.id = _id,				\
		.name = _name,				\
		.parent_name = _parent,			\
		.regs = &scp_adsp_cg_regs,			\
		.shift = _shift,			\
		.ops = &mtk_clk_gate_ops_no_setclr,	\
		.flags = CLK_IGNORE_UNUSED,		\
	}

static const struct mtk_gate scp_adsp_clks[] = {
	GATE_SCP_ADSP(CLK_SCP_ADSP_RG_AUDIODSP, "scp_adsp_audiodsp",
			"adsp_ck"/* parent */, 0),
};

static const struct mtk_clk_desc scp_adsp_desc = {
	.clks = scp_adsp_clks,
	.num_clks = ARRAY_SIZE(scp_adsp_clks),
};

static const struct of_device_id of_match_clk_mt6889_scp_adsp[] = {
	{ .compatible = "mediatek,mt6889-scp-adsp", .data = &scp_adsp_desc },
	{ /* sentinel */ }
};

static struct platform_driver clk_mt6889_scp_adsp_drv = {
	.probe = mtk_clk_simple_probe,
	.remove = mtk_clk_simple_remove,
	.driver = {
		.name = "clk-mt6889-scp-adsp",
		.of_match_table = of_match_clk_mt6889_scp_adsp,
	},
};
builtin_platform_driver(clk_mt6889_scp_adsp_drv);
