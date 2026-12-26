// SPDX-License-Identifier: GPL-2.0-only
/* MT6885 MCU clock dividers. Keep the PLL rates set by LK. */
#include <linux/bitfield.h>
#include <linux/clk.h>
#include <linux/clk-provider.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <dt-bindings/clock/mediatek,mt6893-clk.h>

#define MCU_SRC		GENMASK(10, 9)
#define MCU_SRC_PLL	1
#define MCU_DIV		GENMASK(21, 17)
#define MCU_DIV_ONE	8
#define MCU_DIV_HALF	10
#define MCU_MAX_CORES	4

struct mt6885_mcu_clk {
	struct clk_hw hw;
	void __iomem *base;
	unsigned int count;
};

static unsigned long mt6885_mcu_rate(struct clk_hw *hw, unsigned long parent)
{
	struct mt6885_mcu_clk *clk = container_of(hw, struct mt6885_mcu_clk, hw);
	u32 val = readl(clk->base);
	u32 div = FIELD_GET(MCU_DIV, val);

	if (FIELD_GET(MCU_SRC, val) != MCU_SRC_PLL)
		return 0;
	if (div >= 8 && div <= 11)
		return parent * (12 - div) / 4;
	if (div >= 16 && div <= 20)
		return parent * (21 - div) / 5;
	if (div >= 24 && div <= 29)
		return parent * (30 - div) / 6;
	return 0;
}

/* Only the post-PLL dividers change. OPP consumers manage the supplies. */
static int mt6885_cpu_determine_rate(struct clk_hw *hw, struct clk_rate_request *req)
{
	unsigned long parent = req->best_parent_rate;
	unsigned long best = 0;
	int div;

	for (div = MCU_DIV_HALF; div >= MCU_DIV_ONE; div--) {
		unsigned long rate = parent * (12 - div) / 4;

		if (rate < req->min_rate || rate > req->max_rate)
			continue;
		best = rate;
		if (best >= req->rate)
			break;
	}
	if (!best)
		return -EINVAL;
	req->rate = best;
	return 0;
}

static int mt6885_cpu_set_rate(struct clk_hw *hw, unsigned long rate, unsigned long parent)
{
	struct mt6885_mcu_clk *clk = container_of(hw, struct mt6885_mcu_clk, hw);
	u32 before[MCU_MAX_CORES], div;
	int i;

	for (div = MCU_DIV_ONE; div <= MCU_DIV_HALF; div++)
		if (rate == parent * (12 - div) / 4)
			break;
	if (div > MCU_DIV_HALF)
		return -EINVAL;

	for (i = 0; i < clk->count; i++) {
		before[i] = readl(clk->base + 4 * i);
		if (FIELD_GET(MCU_SRC, before[i]) != MCU_SRC_PLL ||
		    FIELD_GET(MCU_DIV, before[i]) != FIELD_GET(MCU_DIV, before[0]))
			return -EBUSY;
	}

	/* The four big cores have individual dividers but share a policy. */
	for (i = 0; i < clk->count; i++) {
		void __iomem *reg = clk->base + 4 * i;

		writel((before[i] & ~MCU_DIV) | FIELD_PREP(MCU_DIV, div), reg);
		if (FIELD_GET(MCU_DIV, readl(reg)) != div)
			goto rollback;
	}
	return 0;

rollback:
	for (; i >= 0; i--)
		writel(before[i], clk->base + 4 * i);
	return -EIO;
}

static const struct clk_ops mt6885_cpu_ops = {
	.recalc_rate = mt6885_mcu_rate,
	.determine_rate = mt6885_cpu_determine_rate,
	.set_rate = mt6885_cpu_set_rate,
};

static const struct clk_ops mt6885_mcu_ops = {
	.recalc_rate = mt6885_mcu_rate,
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
		[CLK_MCU_ARMPLL_BL_SEL] = { "mcu_bl", 0x2a4, 1, 4 },
		[CLK_MCU_ARMPLL_BUS_SEL] = { "mcu_cci", 0x2e0, 5, 1 },
	};
	struct device *dev = &pdev->dev;
	struct clk_hw_onecell_data *data;
	struct clk_bulk_data *inputs;
	void __iomem *base;
	int i, j, ret;

	base = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(base))
		return PTR_ERR(base);
	ret = devm_clk_bulk_get_all(dev, &inputs);
	if (ret < 0)
		return ret;
	if (ret != 6)
		return -EINVAL;
	data = devm_kzalloc(dev, struct_size(data, hws, ARRAY_SIZE(desc)), GFP_KERNEL);
	if (!data)
		return -ENOMEM;
	data->num = ARRAY_SIZE(desc);

	for (i = 0; i < ARRAY_SIZE(desc); i++) {
		struct clk_parent_data parent = { .index = desc[i].first };
		struct clk_init_data init = {
			.name = desc[i].name,
			.ops = &mt6885_mcu_ops,
			.parent_data = &parent,
			.num_parents = 1,
			.flags = CLK_GET_RATE_NOCACHE,
		};
		struct mt6885_mcu_clk *clk;
		unsigned long rate;

		clk = devm_kzalloc(dev, sizeof(*clk), GFP_KERNEL);
		if (!clk)
			return -ENOMEM;
		clk->base = base + desc[i].offset;
		clk->count = desc[i].count;
		/* Never run faster than a divided clock inherited from LK. */
		if (i != CLK_MCU_ARMPLL_BUS_SEL &&
		    FIELD_GET(MCU_DIV, readl(clk->base)) == MCU_DIV_ONE)
			init.ops = &mt6885_cpu_ops;
		clk->hw.init = &init;
		rate = clk_get_rate(inputs[desc[i].first].clk);
		for (j = 0; j < clk->count; j++) {
			u32 val = readl(clk->base + j * 4);
			unsigned long input = clk_get_rate(inputs[desc[i].first + j].clk);

			dev_info(dev, "%s[%d] parent %lu Hz mux %lu divider %lu\n",
				 desc[i].name, j, input, FIELD_GET(MCU_SRC, val),
				 FIELD_GET(MCU_DIV, val));
			if (!rate || input != rate || FIELD_GET(MCU_SRC, val) != MCU_SRC_PLL ||
			    FIELD_GET(MCU_DIV, val) != FIELD_GET(MCU_DIV, readl(clk->base)))
				return -EINVAL;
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

MODULE_DESCRIPTION("MediaTek MT6885 MCU clock dividers");
MODULE_LICENSE("GPL");
