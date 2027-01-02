// SPDX-License-Identifier: GPL-2.0-only
/*
 * MT6885 APU RPC power domains.
 * Register sequences derived from the MediaTek MT6885 power driver.
 * Copyright (c) 2020 MediaTek Inc.
 */

#include <dt-bindings/power/mediatek,mt6885-apu-power.h>
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_domain.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>

#define APU_RPC_TOP_CON		0x000
#define APU_RPC_TOP_SEL		0x004
#define APU_RPC_SW_FIFO			0x008
#define APU_RPC_PWR_READY		0x044
#define APU_RPC_PWR_CON(_bit)		(0x100 + (_bit) * 4)
#define APU_RPC_SW_TYPE(_bit)		(0x200 + (_bit) * 0x10)
#define APU_RPC_SLEEP_REQUEST		BIT(0)
#define APU_RPC_FIFO_FULL		BIT(31)
#define APU_RPC_POWER_ON			BIT(4)
#define APU_RPC_IRQ_MASK			0x9e
#define APU_RPC_BYPASS_WFI		BIT(10)
#define APU_RPC_DOMAIN_MASK		(BIT(0) | BIT(2) | BIT(3) | BIT(4) | \
					 BIT(6) | BIT(7))
#define APU_POLL_US			10
#define APU_TIMEOUT_US			10000
#define APU_BRINGUP_RATE			26000000
#define APU_LOW_RATE			208000000
#define APU_VCORE_LOW_RATE		136500000

#define SPM_OTHER_PWR_STATUS		0x178
#define SPM_BUCK_ISOLATION		0x39c
#define SPM_APU_WAKE_REQUEST		0x670
#define SPM_APU_POWER_ACK			BIT(5)
#define SPM_APU_BUCK_ISOLATION		(BIT(0) | BIT(5))

#define APU_CG_CLEAR			0x8
#define APU_CONN_GATES			GENMASK(17, 1)
#define APU_VCORE_GATES			GENMASK(3, 0)

struct mt6885_apu;

struct mt6885_apu_domain {
	struct generic_pm_domain genpd;
	struct mt6885_apu *apu;
	struct clk *clk;
	struct regmap *gates;
	u8 bit;
};

struct mt6885_apu {
	struct device *dev;
	/* Serialize the shared RPC FIFO and power-failure state. */
	struct mutex lock;
	void __iomem *rpc;
	struct regmap *spm;
	struct regmap *conn;
	struct regmap *vcore;
	struct clk_bulk_data clocks[3];
	struct regulator_bulk_data supplies[4];
	struct mt6885_apu_domain domains[6];
	struct generic_pm_domain *domain_ptrs[6];
	struct genpd_onecell_data data;
	bool faulted;
};

static int mt6885_apu_check_supplies(struct mt6885_apu *apu)
{
	static const int minimum_uv[] = { 750000, 575000, 575000, 575000 };
	int ret;

	for (unsigned int i = 0; i < ARRAY_SIZE(apu->supplies); i++) {
		ret = regulator_get_voltage(apu->supplies[i].consumer);
		if (ret < 0)
			return ret;
		if (ret < minimum_uv[i]) {
			dev_err(apu->dev, "%s voltage below startup floor\n",
				apu->supplies[i].supply);
			return -ERANGE;
		}
	}
	return 0;
}

static bool mt6885_apu_supported_rate(struct clk *clk, bool vcore)
{
	unsigned long rate = clk_get_rate(clk);

	return rate == APU_BRINGUP_RATE ||
	       rate == (vcore ? APU_VCORE_LOW_RATE : APU_LOW_RATE);
}

static int mt6885_apu_wait(struct mt6885_apu *apu, u32 mask, bool on)
{
	u32 value;

	return readl_poll_timeout(apu->rpc + APU_RPC_PWR_READY, value,
				  !!(value & mask) == on, APU_POLL_US,
				  APU_TIMEOUT_US);
}

static int mt6885_apu_core_on(struct generic_pm_domain *genpd)
{
	struct mt6885_apu_domain *pd =
		container_of(genpd, struct mt6885_apu_domain, genpd);
	struct mt6885_apu *apu = pd->apu;
	u32 value;
	int ret;

	guard(mutex)(&apu->lock);
	if (apu->faulted)
		return -EIO;

	ret = clk_prepare_enable(pd->clk);
	if (ret)
		return ret;

	ret = readl_poll_timeout(apu->rpc + APU_RPC_TOP_CON, value,
				 !(value & APU_RPC_FIFO_FULL),
				 APU_POLL_US, APU_TIMEOUT_US);
	if (ret) {
		clk_disable_unprepare(pd->clk);
		return ret;
	}

	writel(pd->bit | APU_RPC_POWER_ON, apu->rpc + APU_RPC_SW_FIFO);
	ret = mt6885_apu_wait(apu, BIT(pd->bit), true);
	if (ret) {
		/* Preserve the clock until the uncertain transition is recovered. */
		apu->faulted = true;
		dev_err(apu->dev, "%s power-on timed out, reboot required\n",
			genpd->name);
	}

	return ret;
}

static int mt6885_apu_core_off(struct generic_pm_domain *genpd)
{
	struct mt6885_apu_domain *pd =
		container_of(genpd, struct mt6885_apu_domain, genpd);
	struct mt6885_apu *apu = pd->apu;
	u32 value;
	int ret;

	guard(mutex)(&apu->lock);
	if (apu->faulted)
		return -EIO;

	/* RPC shutdown needs the engine clocks, including after driver suspend. */
	ret = regmap_write(pd->gates, pd->bit < 6 ? 0x108 : APU_CG_CLEAR,
			   pd->bit < 6 ? GENMASK(2, 0) : GENMASK(14, 0));
	if (ret)
		return ret;

	ret = readl_poll_timeout(apu->rpc + APU_RPC_TOP_CON, value,
				 !(value & APU_RPC_FIFO_FULL),
				 APU_POLL_US, APU_TIMEOUT_US);
	if (ret)
		return ret;

	writel(pd->bit, apu->rpc + APU_RPC_SW_FIFO);
	ret = mt6885_apu_wait(apu, BIT(pd->bit), false);
	if (ret) {
		apu->faulted = true;
		dev_err(apu->dev, "%s power-off timed out, ready=%#x control=%#x, reboot required\n",
			genpd->name, readl(apu->rpc + APU_RPC_PWR_READY),
			readl(apu->rpc + APU_RPC_TOP_CON));
		return ret;
	}

	clk_disable_unprepare(pd->clk);
	return 0;
}

static int mt6885_apu_top_off(struct generic_pm_domain *genpd)
{
	struct mt6885_apu_domain *pd =
		container_of(genpd, struct mt6885_apu_domain, genpd);
	struct mt6885_apu *apu = pd->apu;
	u32 value;
	int ret;

	guard(mutex)(&apu->lock);
	if (apu->faulted)
		return -EIO;
	value = readl(apu->rpc + APU_RPC_PWR_READY);
	if (value & (APU_RPC_DOMAIN_MASK & ~BIT(0)))
		return -EBUSY;

	ret = regmap_clear_bits(apu->spm, SPM_APU_WAKE_REQUEST, BIT(0));
	if (ret)
		return ret;

	value = readl(apu->rpc + APU_RPC_TOP_SEL);
	writel(value | APU_RPC_IRQ_MASK, apu->rpc + APU_RPC_TOP_SEL);
	value = readl(apu->rpc + APU_RPC_TOP_CON);
	/* Consecutive sleep requests can hang the controller. */
	if (!(value & APU_RPC_SLEEP_REQUEST))
		writel(value | APU_RPC_SLEEP_REQUEST,
		       apu->rpc + APU_RPC_TOP_CON);

	ret = mt6885_apu_wait(apu, BIT(0), false);
	if (ret) {
		apu->faulted = true;
		dev_err(apu->dev, "APU sleep timed out, reboot required\n");
		return ret;
	}

	ret = regmap_set_bits(apu->spm, SPM_BUCK_ISOLATION,
			      SPM_APU_BUCK_ISOLATION);
	if (ret) {
		apu->faulted = true;
		dev_err(apu->dev, "APU isolation failed %d, preserving supplies\n", ret);
		return 0;
	}
	clk_bulk_disable_unprepare(ARRAY_SIZE(apu->clocks), apu->clocks);
	ret = regulator_bulk_disable(ARRAY_SIZE(apu->supplies), apu->supplies);
	if (ret) {
		apu->faulted = true;
		dev_err(apu->dev, "APU supply release failed %d\n", ret);
	}

	/* The hardware is off even if a regulator failed to release its vote. */
	return 0;
}

static int mt6885_apu_top_on(struct generic_pm_domain *genpd)
{
	struct mt6885_apu_domain *pd =
		container_of(genpd, struct mt6885_apu_domain, genpd);
	struct mt6885_apu *apu = pd->apu;
	u32 value;
	int ret;

	guard(mutex)(&apu->lock);
	if (apu->faulted)
		return -EIO;

	ret = regulator_bulk_enable(ARRAY_SIZE(apu->supplies), apu->supplies);
	if (ret)
		return ret;
	ret = mt6885_apu_check_supplies(apu);
	if (ret) {
		regulator_bulk_disable(ARRAY_SIZE(apu->supplies), apu->supplies);
		return ret;
	}
	ret = clk_bulk_prepare_enable(ARRAY_SIZE(apu->clocks), apu->clocks);
	if (ret) {
		regulator_bulk_disable(ARRAY_SIZE(apu->supplies), apu->supplies);
		return ret;
	}

	writel(0xff, apu->rpc + APU_RPC_SW_TYPE(0));
	for (int i = 1; i < ARRAY_SIZE(apu->domains); i++) {
		u8 bit = apu->domains[i].bit;

		writel(bit < 6 ? 0x7 : 0x3, apu->rpc + APU_RPC_SW_TYPE(bit));
		value = readl(apu->rpc + APU_RPC_PWR_CON(bit));
		writel(value | BIT(1), apu->rpc + APU_RPC_PWR_CON(bit));
	}
	value = readl(apu->rpc + APU_RPC_TOP_SEL);
	writel(value | APU_RPC_IRQ_MASK | APU_RPC_BYPASS_WFI,
	       apu->rpc + APU_RPC_TOP_SEL);
	usleep_range(100, 150);

	ret = regmap_clear_bits(apu->spm, SPM_BUCK_ISOLATION,
				SPM_APU_BUCK_ISOLATION);
	if (!ret)
		ret = regmap_set_bits(apu->spm, SPM_APU_WAKE_REQUEST, BIT(0));
	if (!ret)
		ret = regmap_read_poll_timeout(apu->spm, SPM_OTHER_PWR_STATUS,
					       value, value & SPM_APU_POWER_ACK,
					       APU_POLL_US, APU_TIMEOUT_US);
	if (!ret)
		ret = mt6885_apu_wait(apu, BIT(0), true);
	if (!ret)
		ret = regmap_write(apu->vcore, APU_CG_CLEAR, APU_VCORE_GATES);
	if (!ret)
		ret = regmap_write(apu->conn, APU_CG_CLEAR, APU_CONN_GATES);
	if (ret) {
		/* Keep supplies stable after an uncertain power transition. */
		apu->faulted = true;
		dev_err(apu->dev, "APU wake failed %d, reboot required\n", ret);
	}

	return ret;
}

static const struct {
	const char *name;
	const char *clock;
	u8 bit;
} mt6885_apu_domains[] = {
	{ "apu-conn", NULL, 0 },
	{ "apu-vpu0", "vpu0", 2 },
	{ "apu-vpu1", "vpu1", 3 },
	{ "apu-vpu2", "vpu2", 4 },
	{ "apu-mdla0", "mdla", 6 },
	{ "apu-mdla1", "mdla", 7 },
};

static int mt6885_apu_probe(struct platform_device *pdev)
{
	static const char * const supplies[] = { "vsram", "vvpu", "vmdla", "vcore" };
	static const char * const clocks[] = { "vcore", "conn", "iommu" };
	struct device *dev = &pdev->dev;
	struct mt6885_apu *apu;
	unsigned int i;
	int ret;

	apu = devm_kzalloc_obj(dev, *apu);
	if (!apu)
		return -ENOMEM;
	apu->dev = dev;
	mutex_init(&apu->lock);
	apu->rpc = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(apu->rpc))
		return PTR_ERR(apu->rpc);
	apu->spm = syscon_regmap_lookup_by_phandle(dev->of_node, "mediatek,spm");
	if (IS_ERR(apu->spm))
		return PTR_ERR(apu->spm);
	apu->conn = syscon_regmap_lookup_by_phandle(dev->of_node, "mediatek,apu-conn");
	if (IS_ERR(apu->conn))
		return PTR_ERR(apu->conn);
	apu->vcore = syscon_regmap_lookup_by_phandle(dev->of_node, "mediatek,apu-vcore");
	if (IS_ERR(apu->vcore))
		return PTR_ERR(apu->vcore);

	for (i = 0; i < ARRAY_SIZE(supplies); i++)
		apu->supplies[i].supply = supplies[i];
	ret = devm_regulator_bulk_get(dev, ARRAY_SIZE(apu->supplies), apu->supplies);
	if (ret)
		return dev_err_probe(dev, ret, "Cannot get APU supplies\n");
	/* Both supported clock profiles use the vendor's lowest supply floors. */
	ret = mt6885_apu_check_supplies(apu);
	if (ret)
		return ret;
	for (i = 0; i < ARRAY_SIZE(clocks); i++)
		apu->clocks[i].id = clocks[i];
	ret = devm_clk_bulk_get(dev, ARRAY_SIZE(apu->clocks), apu->clocks);
	if (ret)
		return dev_err_probe(dev, ret, "Cannot get APU bus clocks\n");
	for (i = 0; i < ARRAY_SIZE(apu->clocks); i++)
		if (!mt6885_apu_supported_rate(apu->clocks[i].clk, !i))
			return dev_err_probe(dev, -EINVAL, "Unsupported APU bus clock rate\n");
	ret = clk_bulk_prepare_enable(ARRAY_SIZE(apu->clocks), apu->clocks);
	if (ret)
		return ret;
	/* Leave firmware-owned active engines alone. */
	ret = readl(apu->rpc + APU_RPC_PWR_READY) & APU_RPC_DOMAIN_MASK;
	clk_bulk_disable_unprepare(ARRAY_SIZE(apu->clocks), apu->clocks);
	if (ret)
		return dev_err_probe(dev, -EBUSY, "APU already powered by firmware\n");

	for (i = 0; i < ARRAY_SIZE(mt6885_apu_domains); i++) {
		struct mt6885_apu_domain *pd = &apu->domains[i];

		pd->apu = apu;
		pd->bit = mt6885_apu_domains[i].bit;
		pd->genpd.name = mt6885_apu_domains[i].name;
		pd->genpd.power_on = i ? mt6885_apu_core_on : mt6885_apu_top_on;
		pd->genpd.power_off = i ? mt6885_apu_core_off : mt6885_apu_top_off;
		if (i) {
			struct device_node *node;

			node = of_parse_phandle(dev->of_node, "mediatek,apu-engines", i - 1);
			if (!node) {
				ret = -ENOENT;
				goto remove_domains;
			}
			pd->gates = syscon_node_to_regmap(node);
			of_node_put(node);
			if (IS_ERR(pd->gates)) {
				ret = PTR_ERR(pd->gates);
				goto remove_domains;
			}
			pd->clk = devm_clk_get(dev, mt6885_apu_domains[i].clock);
			if (IS_ERR(pd->clk)) {
				ret = PTR_ERR(pd->clk);
				goto remove_domains;
			}
			if (!mt6885_apu_supported_rate(pd->clk, false)) {
				ret = -EINVAL;
				goto remove_domains;
			}
		}
		ret = pm_genpd_init(&pd->genpd, NULL, true);
		if (ret)
			goto remove_domains;
		apu->domain_ptrs[i] = &pd->genpd;
	}
	for (i = 1; i < ARRAY_SIZE(apu->domains); i++) {
		ret = pm_genpd_add_subdomain(&apu->domains[0].genpd,
					     &apu->domains[i].genpd);
		if (ret)
			goto remove_links;
	}
	apu->data.domains = apu->domain_ptrs;
	apu->data.num_domains = ARRAY_SIZE(apu->domains);
	ret = of_genpd_add_provider_onecell(dev->of_node, &apu->data);
	if (!ret)
		return 0;

remove_links:
	while (--i) {
		struct generic_pm_domain *child = &apu->domains[i].genpd;

		pm_genpd_remove_subdomain(&apu->domains[0].genpd, child);
	}
	i = ARRAY_SIZE(apu->domains);
remove_domains:
	while (i--)
		pm_genpd_remove(&apu->domains[i].genpd);
	return ret;
}

static const struct of_device_id mt6885_apu_of_match[] = {
	{ .compatible = "mediatek,mt6885-apu-power-controller" },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6885_apu_of_match);

static struct platform_driver mt6885_apu_driver = {
	.probe = mt6885_apu_probe,
	.driver = {
		.name = "mt6885-apu-pmdomain",
		.of_match_table = mt6885_apu_of_match,
		.suppress_bind_attrs = true,
	},
};
builtin_platform_driver(mt6885_apu_driver);

MODULE_DESCRIPTION("MediaTek MT6885 APU RPC power domains");
MODULE_LICENSE("GPL");
