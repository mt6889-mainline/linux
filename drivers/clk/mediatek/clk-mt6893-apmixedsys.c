// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2025 Collabora Ltd
 *                    AngeloGioacchino Del Regno <angelogioacchino.delregno@collabora.com>
 */

#include <linux/clk-provider.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/platform_device.h>
#include <dt-bindings/clock/mediatek,mt6893-clk.h>

#include "clk-mt6885-mcu.h"
#include "clk-mtk.h"
#include "clk-pll.h"

#define MT6893_PLL_FMAX		(3800UL * MHZ)
#define MT6893_PLL_FMIN		(1500UL * MHZ)
#define MT6893_INTEGER_BITS	(8)

struct mt6885_pll_ops {
	const struct clk_ops ops;
	void __iomem *mcucfg;
};

static void __iomem *mt6885_pll_mux(struct clk_hw *hw)
{
	const struct mtk_pll_data *data = to_mtk_clk_pll(hw)->data;
	const struct mt6885_pll_ops *ops;

	ops = container_of_const(data->ops, struct mt6885_pll_ops, ops);

	if (data->id == CLK_APMIXED_CCIPLL)
		return ops->mcucfg + MT6885_BUS_DIV_CFG;

	return ops->mcucfg + MT6885_CPU_DIV_CFG(data->id);
}

static unsigned long mt6885_pll_recalc_rate(struct clk_hw *hw, unsigned long parent)
{
	u32 cfg = readl(mt6885_pll_mux(hw));

	/* Report a failed handoff to the CPU and CCI rate checks. */
	if (!mt6885_mcu_on_pll(cfg))
		return 0;
	return mtk_pll_ops.recalc_rate(hw, parent);
}

/*
 * Interrupts servicing UFS at 26 MHz can delay the return to the PLL by
 * seconds. Park only the mux fed by this PLL, for the register writes and
 * lock delay alone. The clock prepare lock serializes the providers. No
 * clock framework, regulator or sleeping calls belong in the bypass window.
 */
static int mt6885_pll_set_rate(struct clk_hw *hw, unsigned long rate, unsigned long parent)
{
	void __iomem *mux = mt6885_pll_mux(hw);
	u32 cfg = readl(mux), parked;
	unsigned long old;
	int ret;

	if (!mt6885_mcu_on_pll(cfg) || parent != 26 * MHZ)
		return -EINVAL;
	old = mtk_pll_ops.recalc_rate(hw, parent);
	if (!old)
		return -EIO;

	guard(irqsave)();
	writel(cfg & ~MT6885_MCU_SRC, mux);
	/* Bit 16 changes on handoff. Check only the source and divider. */
	parked = readl(mux);
	if (FIELD_GET(MT6885_MCU_SRC, parked) ||
	    FIELD_GET(MT6885_MCU_DIV, parked) != MT6885_MCU_DIV_ONE) {
		ret = -EIO;
		goto restore;
	}
	udelay(1);
	ret = mtk_pll_ops.set_rate(hw, rate, parent);
	if (ret || mtk_pll_ops.recalc_rate(hw, parent) != rate) {
		/* Stay on the reference if neither rate could be verified. */
		if (mtk_pll_ops.set_rate(hw, old, parent) ||
		    mtk_pll_ops.recalc_rate(hw, parent) != old)
			return -EIO;
		ret = -EIO;
	}
restore:
	writel(cfg, mux);
	if (!mt6885_mcu_on_pll(readl(mux)))
		return -EIO;
	udelay(1);
	return ret;
}

static const struct clk_ops *mt6885_mcu_pll_ops(struct device *dev)
{
	struct device_node *node __free(device_node) = NULL;
	struct mt6885_pll_ops template = {
		.ops = {
			.is_prepared = mtk_pll_ops.is_prepared,
			.prepare = mtk_pll_ops.prepare,
			.unprepare = mtk_pll_ops.unprepare,
			.determine_rate = mtk_pll_ops.determine_rate,
			.set_rate = mt6885_pll_set_rate,
			.recalc_rate = mt6885_pll_recalc_rate,
		},
	};
	const struct mt6885_pll_ops *ops;
	struct resource res;

	if (of_property_present(dev->of_node, "mediatek,mcucfg"))
		node = of_parse_phandle(dev->of_node, "mediatek,mcucfg", 0);
	else /* Older DTs have a single MCU clock controller and no phandle. */
		node = of_find_compatible_node(NULL, NULL, "mediatek,mt6885-mcucfg");
	if (!of_device_is_compatible(node, "mediatek,mt6885-mcucfg") ||
	    of_address_to_resource(node, 0, &res) ||
	    resource_size(&res) < MT6885_BUS_DIV_CFG + sizeof(u32))
		return ERR_PTR(-EINVAL);

	/* Shared with the read-only MCU clock provider. */
	template.mcucfg = devm_ioremap(dev, res.start, resource_size(&res));
	if (!template.mcucfg)
		return ERR_PTR(-ENOMEM);
	ops = devm_kmemdup(dev, &template, sizeof(template), GFP_KERNEL);
	return ops ? &ops->ops : ERR_PTR(-ENOMEM);
}

#define PLL(_id, _name, _reg, _pwr_reg, _en_mask, _flags,		\
	     _rst_bar_mask, _pcwbits, _pd_reg,				\
	     _tuner_reg, _tuner_en_reg, _tuner_en_bit, _pcw_reg) {	\
		.id = _id,						\
		.name = _name,						\
		.reg = _reg,						\
		.pwr_reg = _pwr_reg,					\
		.en_mask = _en_mask,					\
		.flags = _flags,					\
		.rst_bar_mask = _rst_bar_mask,				\
		.fmax = MT6893_PLL_FMAX,				\
		.fmin = MT6893_PLL_FMIN,				\
		.pcwbits = _pcwbits,					\
		.pcwibits = MT6893_INTEGER_BITS,			\
		.pd_reg = _pd_reg,					\
		.pd_shift = 24,						\
		.tuner_reg = _tuner_reg,				\
		.tuner_en_reg = _tuner_en_reg,				\
		.tuner_en_bit = _tuner_en_bit,				\
		.pcw_reg = _pcw_reg,					\
		.pcw_shift = 0,						\
		.pcw_chg_reg = 0,					\
		.en_reg = 0,						\
		.pll_en_bit = 0,					\
	}

/* MT6885 uses /2 for the 1500, 1526 and 1540 MHz OPPs and /4 below 750 MHz. */
static const struct mtk_pll_div_table mt6885_mcu_divs[] = {
	{ .div = 0, .freq = MT6893_PLL_FMAX },
	{ .div = 1, .freq = 1540 * MHZ },
	{ .div = 2, .freq = 750 * MHZ },
	{ .div = 3, .freq = 375 * MHZ },
	{ .div = 4, .freq = 187500000 },
	{ }
};

static const struct mtk_pll_data plls[] = {
	/*
	 * armpll_ll/armpll_bl(x)/ccipll are main clock source of AP MCU,
	 * should not be closed in Linux world.
	 */
	PLL(CLK_APMIXED_ARMPLL_LL, "armpll_ll", 0x208, 0x214, 0,
	    PLL_AO, BIT(0), 22, 0x020c, 0, 0, 0, 0x20c),
	PLL(CLK_APMIXED_ARMPLL_BL0, "armpll_bl0", 0x218, 0x224, 0,
	    PLL_AO, BIT(0), 22, 0x021c, 0, 0, 0, 0x21c),
	PLL(CLK_APMIXED_ARMPLL_BL1, "armpll_bl1", 0x228, 0x234, 0,
	    PLL_AO, BIT(0), 22, 0x022c, 0, 0, 0, 0x22c),
	PLL(CLK_APMIXED_ARMPLL_BL2, "armpll_bl2", 0x238, 0x244, 0,
	    PLL_AO, BIT(0), 22, 0x023c, 0, 0, 0, 0x23c),
	PLL(CLK_APMIXED_ARMPLL_BL3, "armpll_bl3", 0x248, 0x254, 0,
	    PLL_AO, BIT(0), 22, 0x024c, 0, 0, 0, 0x24c),
	PLL(CLK_APMIXED_CCIPLL, "ccipll", 0x258, 0x264, 0,
	    PLL_AO, BIT(0), 22, 0x025c, 0, 0, 0, 0x25c),
	PLL(CLK_APMIXED_MAINPLL, "mainpll", 0x340, 0x34c, GENMASK(31, 24),
	    HAVE_RST_BAR | PLL_AO, BIT(23), 22, 0x0344, 0, 0, 0, 0x344),
	PLL(CLK_APMIXED_UNIVPLL, "univpll", 0x308, 0x314, GENMASK(31, 24),
	    HAVE_RST_BAR, BIT(23), 22, 0x030c, 0, 0, 0, 0x30c),
	PLL(CLK_APMIXED_MSDCPLL, "msdcpll", 0x350, 0x35c, 0,
	    0, BIT(0), 22, 0x354, 0, 0, 0, 0x354),
	PLL(CLK_APMIXED_MMPLL, "mmpll", 0x360, 0x36c, GENMASK(31, 24),
	    HAVE_RST_BAR, BIT(23), 22, 0x364, 0, 0, 0, 0x364),
	PLL(CLK_APMIXED_ADSPPLL, "adsppll", 0x370, 0x37c, 0,
	    0, BIT(0), 22, 0x374, 0, 0, 0, 0x374),
	PLL(CLK_APMIXED_MFGPLL, "mfgpll", 0x268, 0x274, 0,
	    0, BIT(0), 22, 0x26c, 0, 0, 0, 0x26c),
	PLL(CLK_APMIXED_TVDPLL, "tvdpll", 0x380, 0x38c, 0,
	    0, BIT(0), 22, 0x384, 0, 0, 0, 0x384),
	PLL(CLK_APMIXED_APLL1, "apll1", 0x318, 0x328, 0,
	    0, BIT(0), 32, 0x31c, 0x040, 0x00c, 0, 0x320),
	PLL(CLK_APMIXED_APLL2, "apll2", 0x32c, 0x33c, 0,
	    0, BIT(0), 32, 0x330, 0x044, 0x00c, 5, 0x334),
	PLL(CLK_APMIXED_MPLL, "mpll", 0x390, 0x39c, 0,
	    PLL_AO, BIT(0), 22, 0x394, 0, 0, 0, 0x394),
	PLL(CLK_APMIXED_APUPLL, "apupll", 0x3a0, 0x3ac, 0,
	    0, BIT(0), 22, 0x3a4, 0, 0, 0, 0x3a4),
};

static const struct of_device_id of_match_clk_mt6893_apmixed[] = {
	{ .compatible = "mediatek,mt6893-apmixedsys", },
	{}
};
MODULE_DEVICE_TABLE(of, of_match_clk_mt6893_apmixed);

static int clk_mt6893_apmixed_probe(struct platform_device *pdev)
{
	struct clk_hw_onecell_data *clk_data;
	struct device_node *node = pdev->dev.of_node;
	const struct mtk_pll_data *pll_data = plls;
	int ret;

	if (of_device_is_compatible(node, "mediatek,mt6885-apmixedsys")) {
		const struct clk_ops *ops = mt6885_mcu_pll_ops(&pdev->dev);
		struct mtk_pll_data *mt6885;
		int i;

		if (IS_ERR(ops))
			return dev_err_probe(&pdev->dev, PTR_ERR(ops), "missing CPU clock muxes\n");
		mt6885 = devm_kmemdup(&pdev->dev, plls, sizeof(plls), GFP_KERNEL);
		if (!mt6885)
			return -ENOMEM;
		/* Verify PCW and post-divider before leaving the 26 MHz bypass. */
		for (i = 0; i < ARRAY_SIZE(plls); i++) {
			if (mt6885[i].id > CLK_APMIXED_CCIPLL)
				continue;
			mt6885[i].div_table = mt6885_mcu_divs;
			mt6885[i].ops = ops;
			mt6885[i].flags |= PLL_READBACK;
		}
		pll_data = mt6885;
	}

	clk_data = mtk_devm_alloc_clk_data(&pdev->dev, ARRAY_SIZE(plls));
	if (!clk_data)
		return -ENOMEM;

	ret = mtk_clk_register_plls(&pdev->dev, pll_data, ARRAY_SIZE(plls), clk_data);
	if (ret)
		return ret;

	ret = of_clk_add_hw_provider(node, of_clk_hw_onecell_get, clk_data);
	if (ret) {
		mtk_clk_unregister_plls(plls, ARRAY_SIZE(plls), clk_data);
		return ret;
	}

	platform_set_drvdata(pdev, clk_data);

	return 0;
}

static void clk_mt6893_apmixed_remove(struct platform_device *pdev)
{
	struct device_node *node = pdev->dev.of_node;
	struct clk_hw_onecell_data *clk_data = platform_get_drvdata(pdev);

	of_clk_del_provider(node);
	mtk_clk_unregister_plls(plls, ARRAY_SIZE(plls), clk_data);
}

static struct platform_driver clk_mt6893_apmixed_drv = {
	.probe = clk_mt6893_apmixed_probe,
	.remove = clk_mt6893_apmixed_remove,
	.driver = {
		.name = "clk-mt6893-apmixed",
		.of_match_table = of_match_clk_mt6893_apmixed,
	},
};
module_platform_driver(clk_mt6893_apmixed_drv);

MODULE_AUTHOR("AngeloGioacchino Del Regno <angelogioacchino.delregno@collabora.com>");
MODULE_DESCRIPTION("MediaTek MT6893 apmixedsys clocks driver");
MODULE_LICENSE("GPL");
