// SPDX-License-Identifier: GPL-2.0
/*
 * MT6889 AP mixed PLLs
 *
 * PLL table derived from the MT6885/MT6889 vendor kernel
 * (Copyright (c) 2021 MediaTek Inc., Author: Owen Chen).
 */

#include <linux/clk-provider.h>
#include <linux/of.h>
#include <linux/platform_device.h>

#include <dt-bindings/clock/mediatek,mt6889-clk.h>

#include "clk-mtk.h"
#include "clk-pll.h"

#define MT6889_PLL_FMAX		(3800UL * MHZ)
#define MT6889_PLL_FMIN		(1500UL * MHZ)
#define MT6889_INTEGER_BITS	8

#define ARMPLL_LL_CON0	0x208
#define ARMPLL_LL_CON3	0x214
#define ARMPLL_LL_CON1	0x20C
#define ARMPLL_BL0_CON0	0x218
#define ARMPLL_BL0_CON3	0x224
#define ARMPLL_BL0_CON1	0x21C
#define ARMPLL_BL1_CON0	0x228
#define ARMPLL_BL1_CON3	0x234
#define ARMPLL_BL1_CON1	0x22C
#define ARMPLL_BL2_CON0	0x238
#define ARMPLL_BL2_CON3	0x244
#define ARMPLL_BL2_CON1	0x23C
#define ARMPLL_BL3_CON0	0x248
#define ARMPLL_BL3_CON3	0x254
#define ARMPLL_BL3_CON1	0x24C
#define CCIPLL_CON0	0x258
#define CCIPLL_CON3	0x264
#define CCIPLL_CON1	0x25C
#define MAINPLL_CON0	0x340
#define MAINPLL_CON3	0x34C
#define MAINPLL_CON1	0x344
#define UNIVPLL_CON0	0x308
#define UNIVPLL_CON3	0x314
#define UNIVPLL_CON1	0x30C
#define MSDCPLL_CON0	0x350
#define MSDCPLL_CON3	0x35C
#define MSDCPLL_CON1	0x354
#define MMPLL_CON0	0x360
#define MMPLL_CON3	0x36C
#define MMPLL_CON1	0x364
#define ADSPPLL_CON0	0x370
#define ADSPPLL_CON3	0x37C
#define ADSPPLL_CON1	0x374
#define MFGPLL_CON0	0x268
#define MFGPLL_CON3	0x274
#define MFGPLL_CON1	0x26C
#define TVDPLL_CON0	0x380
#define TVDPLL_CON3	0x38C
#define TVDPLL_CON1	0x384
#define APLL1_CON0	0x318
#define APLL1_CON4	0x328
#define APLL1_TUNER_CON0	0x040
#define AP_PLL_CON3	0x00C
#define APLL1_CON2	0x320
#define APLL2_CON0	0x32C
#define APLL2_CON4	0x33C
#define APLL2_TUNER_CON0	0x044
#define APLL2_CON2	0x334
#define MPLL_CON0	0x390
#define MPLL_CON3	0x39C
#define MPLL_CON1	0x394
#define APUPLL_CON0	0x3A0
#define APUPLL_CON3	0x3AC
#define APUPLL_CON1	0x3A4

#define PLL(_id, _name, _reg, _en_reg, _en_mask, _pll_en_bit,			\
	    _pwr_reg, _flags, _rst_bar_mask,				\
	    _pd_reg, _pd_shift, _tuner_reg,				\
	    _tuner_en_reg, _tuner_en_bit,				\
	    _pcw_reg, _pcw_shift, _pcwbits) {				\
	.id = _id,							\
	.name = _name,							\
	.reg = _reg,							\
	.en_reg = _en_reg,						\
	.en_mask = _en_mask,						\
	.pll_en_bit = _pll_en_bit,					\
	.pwr_reg = _pwr_reg,						\
	.flags = _flags,						\
	.rst_bar_mask = _rst_bar_mask,					\
	.fmax = MT6889_PLL_FMAX,						\
	.fmin = MT6889_PLL_FMIN,						\
	.pcwbits = _pcwbits,						\
	.pcwibits = MT6889_INTEGER_BITS,					\
	.pd_reg = _pd_reg,						\
	.pd_shift = _pd_shift,						\
	.tuner_reg = _tuner_reg,						\
	.tuner_en_reg = _tuner_en_reg,					\
	.tuner_en_bit = _tuner_en_bit,					\
	.pcw_reg = _pcw_reg,						\
	.pcw_shift = _pcw_shift,						\
	.ops = &mtk_pll_ops,						\
}

static const struct mtk_pll_data apmixed_plls[] = {
	PLL(CLK_APMIXED_ARMPLL_LL, "armpll_ll", ARMPLL_LL_CON0/*base*/,
		ARMPLL_LL_CON0, 0, 0/*en*/,
		ARMPLL_LL_CON3/*pwr*/, PLL_AO, BIT(0)/*rstb*/,
		0x020c, 24/*pd*/,
		0, 0, 0/*tuner*/,
		ARMPLL_LL_CON1, 0, 22/*pcw*/),
	PLL(CLK_APMIXED_ARMPLL_BL0, "armpll_bl0", ARMPLL_BL0_CON0/*base*/,
		ARMPLL_BL0_CON0, 0, 0/*en*/,
		ARMPLL_BL0_CON3/*pwr*/, PLL_AO, BIT(0)/*rstb*/,
		0x021c, 24/*pd*/,
		0, 0, 0/*tuner*/,
		ARMPLL_BL0_CON1, 0, 22/*pcw*/),
	PLL(CLK_APMIXED_ARMPLL_BL1, "armpll_bl1", ARMPLL_BL1_CON0/*base*/,
		ARMPLL_BL1_CON0, 0, 0/*en*/,
		ARMPLL_BL1_CON3/*pwr*/, PLL_AO, BIT(0)/*rstb*/,
		0x022c, 24/*pd*/,
		0, 0, 0/*tuner*/,
		ARMPLL_BL1_CON1, 0, 22/*pcw*/),
	PLL(CLK_APMIXED_ARMPLL_BL2, "armpll_bl2", ARMPLL_BL2_CON0/*base*/,
		ARMPLL_BL2_CON0, 0, 0/*en*/,
		ARMPLL_BL2_CON3/*pwr*/, PLL_AO, BIT(0)/*rstb*/,
		0x023c, 24/*pd*/,
		0, 0, 0/*tuner*/,
		ARMPLL_BL2_CON1, 0, 22/*pcw*/),
	PLL(CLK_APMIXED_ARMPLL_BL3, "armpll_bl3", ARMPLL_BL3_CON0/*base*/,
		ARMPLL_BL3_CON0, 0, 0/*en*/,
		ARMPLL_BL3_CON3/*pwr*/, PLL_AO, BIT(0)/*rstb*/,
		0x024c, 24/*pd*/,
		0, 0, 0/*tuner*/,
		ARMPLL_BL3_CON1, 0, 22/*pcw*/),
	PLL(CLK_APMIXED_CCIPLL, "ccipll", CCIPLL_CON0/*base*/,
		CCIPLL_CON0, 0, 0/*en*/,
		CCIPLL_CON3/*pwr*/, PLL_AO, BIT(0)/*rstb*/,
		0x025c, 24/*pd*/,
		0, 0, 0/*tuner*/,
		CCIPLL_CON1, 0, 22/*pcw*/),
	PLL(CLK_APMIXED_MAINPLL, "mainpll", MAINPLL_CON0/*base*/,
		MAINPLL_CON0, 0xff000000, 0/*en*/,
		MAINPLL_CON3/*pwr*/, HAVE_RST_BAR | PLL_AO, BIT(23)/*rstb*/,
		0x0344, 24/*pd*/,
		0, 0, 0/*tuner*/,
		MAINPLL_CON1, 0, 22/*pcw*/),
	PLL(CLK_APMIXED_UNIVPLL, "univpll", UNIVPLL_CON0/*base*/,
		UNIVPLL_CON0, 0xff000000, 0/*en*/,
		UNIVPLL_CON3/*pwr*/, HAVE_RST_BAR, BIT(23)/*rstb*/,
		0x030c, 24/*pd*/,
		0, 0, 0/*tuner*/,
		UNIVPLL_CON1, 0, 22/*pcw*/),
	PLL(CLK_APMIXED_MSDCPLL, "msdcpll", MSDCPLL_CON0/*base*/,
		MSDCPLL_CON0, 0, 0/*en*/,
		MSDCPLL_CON3/*pwr*/, 0, BIT(0)/*rstb*/,
		0x0354, 24/*pd*/,
		0, 0, 0/*tuner*/,
		MSDCPLL_CON1, 0, 22/*pcw*/),
	PLL(CLK_APMIXED_MMPLL, "mmpll", MMPLL_CON0/*base*/,
		MMPLL_CON0, 0xff000000, 0/*en*/,
		MMPLL_CON3/*pwr*/, HAVE_RST_BAR, BIT(23)/*rstb*/,
		0x0364, 24/*pd*/,
		0, 0, 0/*tuner*/,
		MMPLL_CON1, 0, 22/*pcw*/),
	PLL(CLK_APMIXED_ADSPPLL, "adsppll", ADSPPLL_CON0/*base*/,
		ADSPPLL_CON0, 0, 0/*en*/,
		ADSPPLL_CON3/*pwr*/, 0, BIT(0)/*rstb*/,
		0x0374, 24/*pd*/,
		0, 0, 0/*tuner*/,
		ADSPPLL_CON1, 0, 22/*pcw*/),
	PLL(CLK_APMIXED_MFGPLL, "mfgpll", MFGPLL_CON0/*base*/,
		MFGPLL_CON0, 0, 0/*en*/,
		MFGPLL_CON3/*pwr*/, 0, BIT(0)/*rstb*/,
		0x026c, 24/*pd*/,
		0, 0, 0/*tuner*/,
		MFGPLL_CON1, 0, 22/*pcw*/),
	PLL(CLK_APMIXED_TVDPLL, "tvdpll", TVDPLL_CON0/*base*/,
		TVDPLL_CON0, 0, 0/*en*/,
		TVDPLL_CON3/*pwr*/, 0, BIT(0)/*rstb*/,
		0x0384, 24/*pd*/,
		0, 0, 0/*tuner*/,
		TVDPLL_CON1, 0, 22/*pcw*/),
	PLL(CLK_APMIXED_APLL1, "apll1", APLL1_CON0/*base*/,
		APLL1_CON0, 0, 0/*en*/,
		APLL1_CON4/*pwr*/, 0, BIT(0)/*rstb*/,
		0x031c, 24/*pd*/,
		APLL1_TUNER_CON0, AP_PLL_CON3, 0/*tuner*/,
		APLL1_CON2, 0, 32/*pcw*/),
	PLL(CLK_APMIXED_APLL2, "apll2", APLL2_CON0/*base*/,
		APLL2_CON0, 0, 0/*en*/,
		APLL2_CON4/*pwr*/, 0, BIT(0)/*rstb*/,
		0x0330, 24/*pd*/,
		APLL2_TUNER_CON0, AP_PLL_CON3, 5/*tuner*/,
		APLL2_CON2, 0, 32/*pcw*/),
	PLL(CLK_APMIXED_MPLL, "mpll", MPLL_CON0/*base*/,
		MPLL_CON0, 0, 0/*en*/,
		MPLL_CON3/*pwr*/, PLL_AO, BIT(0)/*rstb*/,
		0x0394, 24/*pd*/,
		0, 0, 0/*tuner*/,
		MPLL_CON1, 0, 22/*pcw*/),
	PLL(CLK_APMIXED_APUPLL, "apupll", APUPLL_CON0/*base*/,
		APUPLL_CON0, 0, 0/*en*/,
		APUPLL_CON3/*pwr*/, 0, BIT(0)/*rstb*/,
		0x03a4, 24/*pd*/,
		0, 0, 0/*tuner*/,
		APUPLL_CON1, 0, 22/*pcw*/),
};

static const struct of_device_id of_match_clk_mt6889_apmixed[] = {
	{ .compatible = "mediatek,mt6889-apmixedsys" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, of_match_clk_mt6889_apmixed);

static int clk_mt6889_apmixed_probe(struct platform_device *pdev)
{
	struct clk_hw_onecell_data *clk_data;
	int r;

	clk_data = mtk_alloc_clk_data(CLK_APMIXED_NR_CLK);
	if (!clk_data)
		return -ENOMEM;

	r = mtk_clk_register_plls(&pdev->dev, apmixed_plls,
				 ARRAY_SIZE(apmixed_plls), clk_data);
	if (r)
		goto free_apmixed_data;

	r = of_clk_add_hw_provider(pdev->dev.of_node, of_clk_hw_onecell_get,
				  clk_data);
	if (r)
		goto unregister_plls;

	platform_set_drvdata(pdev, clk_data);
	return 0;

unregister_plls:
	mtk_clk_unregister_plls(apmixed_plls, ARRAY_SIZE(apmixed_plls), clk_data);
free_apmixed_data:
	mtk_free_clk_data(clk_data);
	return r;
}

static void clk_mt6889_apmixed_remove(struct platform_device *pdev)
{
	struct clk_hw_onecell_data *clk_data = platform_get_drvdata(pdev);

	of_clk_del_provider(pdev->dev.of_node);
	mtk_clk_unregister_plls(apmixed_plls, ARRAY_SIZE(apmixed_plls), clk_data);
	mtk_free_clk_data(clk_data);
}

static struct platform_driver clk_mt6889_apmixed_drv = {
	.probe = clk_mt6889_apmixed_probe,
	.remove = clk_mt6889_apmixed_remove,
	.driver = {
		.name = "clk-mt6889-apmixed",
		.of_match_table = of_match_clk_mt6889_apmixed,
	},
};
builtin_platform_driver(clk_mt6889_apmixed_drv);
