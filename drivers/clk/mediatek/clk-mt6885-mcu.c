// SPDX-License-Identifier: GPL-2.0-only
/* MT6885 CPU and CCI clock muxes. */
#include <linux/bitfield.h>
#include <linux/clk.h>
#include <linux/clk-provider.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <dt-bindings/clock/mediatek,mt6893-clk.h>

#define MCU_SRC		GENMASK(10, 9)
#define MCU_SRC_CLKSQ	0
#define MCU_SRC_PLL	1
#define MCU_DIV		GENMASK(21, 17)
#define MCU_DIV_ONE	8
#define MCU_BL_CORES	4
#define MCU_CLK26M	6

struct mt6885_mcu_clk {
	struct clk_hw hw;
	void __iomem *base;
	unsigned int count;
};

struct mt6885_bl_plls {
	struct clk_hw hw;
	struct clk_bulk_data *plls;
	void __iomem *base;
};

/* Each A77 has its own PLL, but all four CPUs share one voltage policy. */
static unsigned long mt6885_bl_rate(struct clk_hw *hw, unsigned long parent)
{
	struct mt6885_bl_plls *bl = container_of(hw, struct mt6885_bl_plls, hw);
	unsigned long rate = clk_get_rate(bl->plls[0].clk);
	int i;

	for (i = 1; i < MCU_BL_CORES; i++)
		if (clk_get_rate(bl->plls[i].clk) != rate)
			return 0;

	return rate;
}

static int mt6885_bl_determine_rate(struct clk_hw *hw, struct clk_rate_request *req)
{
	struct mt6885_bl_plls *bl = container_of(hw, struct mt6885_bl_plls, hw);
	long rate = clk_round_rate(bl->plls[0].clk, req->rate);

	if (rate < 0)
		return rate;
	if (!rate || rate < req->min_rate || rate > req->max_rate)
		return -EINVAL;

	req->rate = rate;
	return 0;
}

static int mt6885_bl_set_rate(struct clk_hw *hw, unsigned long rate, unsigned long parent)
{
	struct mt6885_bl_plls *bl = container_of(hw, struct mt6885_bl_plls, hw);
	unsigned long old_rate;
	int i, ret;

	/* Never touch a live PLL, even if another driver requests a rate. */
	for (i = 0; i < MCU_BL_CORES; i++)
		if (FIELD_GET(MCU_SRC, readl(bl->base + 4 * i)) != MCU_SRC_CLKSQ)
			return -EBUSY;

	old_rate = mt6885_bl_rate(hw, parent);
	if (!old_rate)
		return -EIO;

	/* Use the individual providers for PCW, post-divider and lock delay. */
	for (i = 0; i < MCU_BL_CORES; i++) {
		struct clk *pll = bl->plls[i].clk;

		ret = clk_set_rate(pll, rate);
		if (ret || clk_get_rate(pll) != rate)
			goto rollback;
	}
	return 0;

rollback:
	for (; i >= 0; i--)
		clk_set_rate(bl->plls[i].clk, old_rate);
	return ret ?: -EIO;
}

static const struct clk_ops mt6885_bl_ops = {
	.recalc_rate = mt6885_bl_rate,
	.determine_rate = mt6885_bl_determine_rate,
	.set_rate = mt6885_bl_set_rate,
};

static u8 mt6885_mcu_get_parent(struct clk_hw *hw)
{
	struct mt6885_mcu_clk *clk = container_of(hw, struct mt6885_mcu_clk, hw);

	return FIELD_GET(MCU_SRC, readl(clk->base));
}

static int mt6885_mcu_set_parent(struct clk_hw *hw, u8 index)
{
	struct mt6885_mcu_clk *clk = container_of(hw, struct mt6885_mcu_clk, hw);
	struct clk_hw *parent;
	u32 before[MCU_BL_CORES];
	int i;

	if (index != MCU_SRC_CLKSQ && index != MCU_SRC_PLL)
		return -EINVAL;
	parent = clk_hw_get_parent_by_index(hw, index);
	if (!parent || !clk_hw_get_rate(parent))
		return -EIO;

	for (i = 0; i < clk->count; i++) {
		before[i] = readl(clk->base + 4 * i);
		if (FIELD_GET(MCU_DIV, before[i]) != MCU_DIV_ONE ||
		    FIELD_GET(MCU_SRC, before[i]) != FIELD_GET(MCU_SRC, before[0]))
			return -EBUSY;
	}

	for (i = 0; i < clk->count; i++) {
		void __iomem *reg = clk->base + 4 * i;

		writel((before[i] & ~MCU_SRC) | FIELD_PREP(MCU_SRC, index), reg);
		if (FIELD_GET(MCU_SRC, readl(reg)) != index)
			goto rollback;
	}
	/* Flush all four writes before CPUFreq can reprogram the PLLs. */
	udelay(1);
	return 0;

rollback:
	for (; i >= 0; i--)
		writel(before[i], clk->base + 4 * i);
	readl(clk->base);
	udelay(1);
	return -EIO;
}

static const struct clk_ops mt6885_mcu_ops = {
	.get_parent = mt6885_mcu_get_parent,
	.set_parent = mt6885_mcu_set_parent,
	.determine_rate = clk_hw_determine_rate_no_reparent,
};

static int mt6885_mcu_probe(struct platform_device *pdev)
{
	static const struct {
		const char *name;
		u32 offset;
		u8 first;
		u8 count;
	} desc[] = {
		[CLK_MCU_ARMPLL_LL_SEL] = { "mcu_ll", 0x2a0, 0, 1 },
		[CLK_MCU_ARMPLL_BL_SEL] = { "mcu_bl", 0x2a4, 1, MCU_BL_CORES },
		[CLK_MCU_ARMPLL_BUS_SEL] = { "mcu_cci", 0x2e0, 5, 1 },
	};
	const struct clk_parent_data ref = { .index = MCU_CLK26M };
	const struct clk_init_data bl_init = {
		.name = "armpll_bl_gang",
		.ops = &mt6885_bl_ops,
		.flags = CLK_GET_RATE_NOCACHE,
		.parent_data = &ref,
		.num_parents = 1,
	};
	struct device *dev = &pdev->dev;
	struct clk_hw_onecell_data *data;
	struct clk_bulk_data *inputs;
	struct mt6885_bl_plls *bl;
	void __iomem *base;
	int i, j, ret;

	base = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(base))
		return PTR_ERR(base);
	ret = devm_clk_bulk_get_all(dev, &inputs);
	if (ret < 0)
		return ret;
	if (ret != MCU_CLK26M + 1 || clk_get_rate(inputs[MCU_CLK26M].clk) != 26000000)
		return -EINVAL;

	data = devm_kzalloc(dev, struct_size(data, hws, CLK_MCU_NR_CLK), GFP_KERNEL);
	if (!data)
		return -ENOMEM;
	data->num = CLK_MCU_NR_CLK;

	bl = devm_kzalloc_obj(dev, *bl);
	if (!bl)
		return -ENOMEM;
	bl->plls = &inputs[desc[CLK_MCU_ARMPLL_BL_SEL].first];
	bl->base = base + desc[CLK_MCU_ARMPLL_BL_SEL].offset;
	bl->hw.init = &bl_init;
	ret = devm_clk_hw_register(dev, &bl->hw);
	if (ret)
		return ret;
	data->hws[CLK_MCU_ARMPLL_BL_GANG] = &bl->hw;

	for (i = 0; i < ARRAY_SIZE(desc); i++) {
		struct clk_parent_data parents[] = { ref, { .index = desc[i].first } };
		struct clk_init_data init = {
			.name = desc[i].name,
			.ops = &mt6885_mcu_ops,
			.parent_data = parents,
			.num_parents = ARRAY_SIZE(parents),
			.flags = CLK_SET_RATE_NO_REPARENT | CLK_IS_CRITICAL,
		};
		struct mt6885_mcu_clk *clk;
		unsigned long rate;

		if (i == CLK_MCU_ARMPLL_BL_SEL)
			parents[MCU_SRC_PLL].hw = &bl->hw;
		clk = devm_kzalloc_obj(dev, *clk);
		if (!clk)
			return -ENOMEM;
		clk->base = base + desc[i].offset;
		clk->count = desc[i].count;
		clk->hw.init = &init;
		rate = clk_get_rate(inputs[desc[i].first].clk);
		for (j = 0; j < clk->count; j++) {
			u32 val = readl(clk->base + j * 4);
			unsigned long input = clk_get_rate(inputs[desc[i].first + j].clk);

			if (!rate || input != rate || FIELD_GET(MCU_SRC, val) != MCU_SRC_PLL ||
			    FIELD_GET(MCU_DIV, val) != MCU_DIV_ONE)
				return dev_err_probe(dev, -EINVAL, "unexpected %s[%d] handoff\n",
						     desc[i].name, j);
		}
		ret = devm_clk_hw_register(dev, &clk->hw);
		if (ret)
			return ret;
		data->hws[i] = &clk->hw;
	}

	return devm_of_clk_add_hw_provider(dev, of_clk_hw_onecell_get, data);
}

static const struct of_device_id mt6885_mcu_match[] = {
	{ .compatible = "mediatek,mt6885-mcucfg" },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6885_mcu_match);

static struct platform_driver mt6885_mcu_driver = {
	.probe = mt6885_mcu_probe,
	.driver = {
		.name = "clk-mt6885-mcu",
		.of_match_table = mt6885_mcu_match,
	},
};
module_platform_driver(mt6885_mcu_driver);

MODULE_DESCRIPTION("MediaTek MT6885 CPU and CCI clock controller");
MODULE_LICENSE("GPL");
