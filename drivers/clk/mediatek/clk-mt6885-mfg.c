// SPDX-License-Identifier: GPL-2.0-only
/* MT6885 graphics clock gate and AXI clock control. */
#include <linux/clk-provider.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/platform_device.h>

#define MFG_CG_SET		0x04
#define MFG_CG_CLR		0x08
#define MFG_BG3D		BIT(0)
#define MFG_ASYNC_CON		0x20
#define MFG_MEM_CG		GENMASK(25, 22)
#define MFG_ASYNC_CON_1		0x24
#define MFG_AXI_SOC_IN_EN	BIT(0)
#define MFG_ASYNC_CON_3		0x2c
#define MFG_MEM_1_CG		GENMASK(15, 12)
#define MFG_GLOBAL_CON		0xb0
#define MFG_FREE_RUN		(GENMASK(10, 8) | BIT(19))
#define MFG_QCHANNEL_CON	0xb4
#define MFG_QCHANNEL_EN		BIT(4)
#define MFG_TIMESTAMP		0x130
#define MFG_TIMESTAMP_EN	BIT(0)
#define MFG_TIMESTAMP_SOC	BIT(1)

struct mt6885_mfg {
	struct clk_hw hw;
	void __iomem *base;
};

static int mt6885_mfg_enable(struct clk_hw *hw)
{
	struct mt6885_mfg *mfg = container_of(hw, struct mt6885_mfg, hw);
	void __iomem *base = mfg->base;
	u32 val;

	/* MFG loses its AXI clock configuration on each domain power-off. */
	writel(MFG_BG3D, base + MFG_CG_CLR);
	val = readl(base + MFG_ASYNC_CON);
	writel(val | MFG_MEM_CG, base + MFG_ASYNC_CON);
	val = readl(base + MFG_ASYNC_CON_3);
	writel(val | MFG_MEM_1_CG, base + MFG_ASYNC_CON_3);
	val = readl(base + MFG_GLOBAL_CON);
	writel(val & ~MFG_FREE_RUN, base + MFG_GLOBAL_CON);
	val = readl(base + MFG_QCHANNEL_CON);
	writel(val | MFG_QCHANNEL_EN, base + MFG_QCHANNEL_CON);
	val = readl(base + MFG_ASYNC_CON_1);
	writel(val | MFG_AXI_SOC_IN_EN, base + MFG_ASYNC_CON_1);
	writel(MFG_TIMESTAMP_SOC | MFG_TIMESTAMP_EN, base + MFG_TIMESTAMP);

	return 0;
}

static void mt6885_mfg_disable(struct clk_hw *hw)
{
	struct mt6885_mfg *mfg = container_of(hw, struct mt6885_mfg, hw);

	writel(MFG_BG3D, mfg->base + MFG_CG_SET);
}

/* No is_enabled callback: register reads require live MFG domains. */
static const struct clk_ops mt6885_mfg_ops = {
	.enable = mt6885_mfg_enable,
	.disable = mt6885_mfg_disable,
};

static int mt6885_mfg_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct clk_parent_data parent = { .index = 0 };
	struct clk_init_data init = {
		.name = "mfg_bg3d",
		.ops = &mt6885_mfg_ops,
		.parent_data = &parent,
		.num_parents = 1,
		.flags = CLK_SET_RATE_PARENT,
	};
	struct mt6885_mfg *mfg;
	int ret;

	mfg = devm_kzalloc(dev, sizeof(*mfg), GFP_KERNEL);
	if (!mfg)
		return -ENOMEM;
	mfg->base = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(mfg->base))
		return PTR_ERR(mfg->base);

	mfg->hw.init = &init;
	ret = devm_clk_hw_register(dev, &mfg->hw);
	if (ret)
		return ret;

	return devm_of_clk_add_hw_provider(dev, of_clk_hw_simple_get, &mfg->hw);
}

static const struct of_device_id mt6885_mfg_match[] = {
	{ .compatible = "mediatek,mt6885-mfgcfg" },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6885_mfg_match);

static struct platform_driver mt6885_mfg_driver = {
	.probe = mt6885_mfg_probe,
	.driver = {
		.name = "clk-mt6885-mfg",
		.of_match_table = mt6885_mfg_match,
	},
};
module_platform_driver(mt6885_mfg_driver);

MODULE_DESCRIPTION("MediaTek MT6885 graphics clock controller");
MODULE_LICENSE("GPL");
