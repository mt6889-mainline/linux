// SPDX-License-Identifier: GPL-2.0-only
/*
 * MT6885 LPDDR4X scaling through the SPM VCOREFS service.
 *
 * Register programming and voltage bins based on MediaTek's MT6885
 * helio-dvfsrc-v3 and DDR PHY frequency meter.
 * Copyright (c) 2019 MediaTek Inc.
 */
#include <linux/arm-smccc.h>
#include <linux/bitfield.h>
#include <linux/devfreq.h>
#include <linux/iopoll.h>
#include <linux/mfd/mt6359p/registers.h>
#include <linux/mfd/syscon.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <linux/soc/mediatek/mtk_sip_svc.h>
#include <linux/units.h>

#include "mtk-dvfsrc.h"

#define SPM_VCOREFS_INIT	0
#define SPM_VCOREFS_START	1
#define SPM_VCOREFS_PMIC	3
#define SPM_VCOREFS_STATUS	5
#define SPM_VCOREFS_TYPE	6
#define SPM_RUN_COMMON		BIT(10)
#define SPM_DVFS_CMD(n)		(0x710 + 4 * (n))

#define BASIC_CONTROL		0x000
#define CONTROL_RESET		0x00000008
#define CONTROL_INIT		0x66b8404b
#define CONTROL_RUN		0x66b8014b
#define SW_REQ3			0x00c
#define SW_VCORE		GENMASK(6, 4)
#define SW_DDR			GENMASK(14, 12)
#define IRQ_STATUS		0x0c4
#define IRQ_TIMEOUT		BIT(1)
#define CURRENT_LEVEL		0xd44
#define TARGET_LEVEL		0xd48
#define CURRENT_FORCE		0xd6c
#define DDRPHY_STATUS		0x50c
#define DDRPHY_SHUFFLE		GENMASK(17, 16)
#define DDRPHY_PLL		BIT(8)
#define DDRPHY_SHUFFLE_SIZE	0x700
#define DDRPHY_PLL_SIZE		0x20
#define TRANSITION_TIMEOUT_US	1000

/* LK reports rates in descending order. Hardware gear 6 is the fastest. */
static const u32 mt6885_rates[] = { 3733, 3068, 2366, 1866, 1534, 1200, 800 };
#define MAX_GEAR		(ARRAY_SIZE(mt6885_rates) - 1)
/* The stock level mask excludes the slow 800 and 1200 MT/s operating points. */
#define MIN_GEAR		2

struct mt6885_dram {
	struct devfreq_dev_profile profile;
	void __iomem *phy_nao;
	void __iomem *phy_ao;
	struct regmap *spm;
	struct regulator *vcore;
};

/*
 * MT6885 common scenario. Each level label combines the SPM voltage and
 * shuffle selection with the corresponding VCORE and DRAM request gears.
 * The upper eight labels live in a non-contiguous extension on this IP.
 */
static const struct reg_sequence mt6885_policy[] = {
	/* HRT unit, debounce, next-request timeout, disabled levels */
	{ 0xa60, 30 }, { 0x314, 0x1965 }, { 0x0f8, 0x15 }, { 0x318, 0x001dc000 },
	/* Aggregate bandwidth thresholds, in 100 MB/s */
	{ 0xa34, 51 }, { 0xa38, 76 }, { 0xa3c, 98 }, { 0xa40, 119 },
	{ 0xa44, 153 }, { 0xd18, 204 }, { 0xd1c, 204 },
	/* Levels 0 .. 21, two per word */
	{ 0x100, 0x50436053 }, { 0x104, 0x40335042 }, { 0x108, 0x40314032 },
	{ 0x10c, 0x30223023 }, { 0x110, 0x30203021 }, { 0x114, 0x20122013 },
	{ 0x118, 0x20102011 }, { 0x11c, 0x10021003 }, { 0xd4c, 0x10001001 },
	{ 0xd50, 0x00120013 }, { 0xd54, 0x00100011 },
	/* Modem latency, urgent requests and both HRT bandwidth tables */
	{ 0x30c, 0x40 }, { 0xa64, 0x001aa1aa },
	{ 0xa68, 0x00200802 }, { 0xa6c, 0x00200802 }, { 0xa70, 0x00200800 },
	{ 0xa74, 0x00400802 }, { 0xa78, 0x00601404 }, { 0xa7c, 0x00d02c09 },
	{ 0xa80, 0x12 }, { 0xa84, 0x24 }, { 0xaa8, 0 }, { 0xaac, 0 },
	{ 0xab0, 0x0006a800 },
	{ 0xa88, 0x04b12c4b }, { 0xa8c, 0x04b12c4b }, { 0xa90, 0x04b12c00 },
	{ 0xa94, 0x04b12c4b }, { 0xa98, 0x04b12c4b }, { 0xa9c, 0x04b12c4b },
	{ 0xaa0, 0x4b }, { 0xaa4, 0x5c }, { 0xab4, 0 }, { 0xab8, 0 },
	{ 0xabc, 0x0006a800 },
	/* Turbo and normal modem bandwidth maps */
	{ 0x534, 0x40444440 }, { 0x538, 0x44444444 }, { 0x53c, 0x00400444 },
	{ 0x540, 0x60000000 }, { 0x524, 0x20222220 }, { 0x528, 0x22222222 },
	{ 0x52c, 0x00200222 }, { 0x530, 0x60000000 }, { 0x544, 6 },
	/* DDR, EMI, HRT and VCORE request maps */
	{ 0xa00, 0x4321 }, { 0xa08, 0x65 }, { 0xae0, 0x66543210 },
	{ 0xd74, 0x55543210 }, { 0xac4, 0x66654321 }, { 0xa10, 0x54321000 },
	{ 0xa18, 0x66000000 }, { 0x308, 0x4c2d0000 }, { 0x078, 0x21110000 },
	/* HRT rising and falling thresholds */
	{ 0xd38, 0x314c314c }, { 0xac8, 0x314c2306 }, { 0xacc, 0x1ad21700 },
	{ 0xad0, 0x0e100960 }, { 0xd3c, 0x314b314b }, { 0xad4, 0x314b2305 },
	{ 0xad8, 0x1ad116ff }, { 0xadc, 0x0e0f095f },
	/* Latency control and QoS. Leave timeout interrupts masked. */
	{ 0x310, 6 }, { 0x280, 0x407c },
};

static long mt6885_spm(unsigned int cmd, unsigned int arg1, unsigned int arg2)
{
	struct arm_smccc_res res;

	arm_smccc_smc(MTK_SIP_SPM_VCOREFS_ARGS, cmd, arg1, arg2, 0, 0, 0, 0, &res);
	return res.a0;
}

/* Read the active shuffle's PLL, never the software request register. */
static u32 mt6885_phy_rate(struct mt6885_dram *dram)
{
	u32 state, pll, pcw, div, rate;
	void __iomem *bank;

	state = readl(dram->phy_nao + DDRPHY_STATUS);
	bank = dram->phy_ao + FIELD_GET(DDRPHY_SHUFFLE, state) * DDRPHY_SHUFFLE_SIZE;
	pll = FIELD_GET(DDRPHY_PLL, state) * DDRPHY_PLL_SIZE;
	pcw = FIELD_GET(GENMASK(31, 24), readl(bank + 0x704 + pll));
	div = readl(bank + 0x708 + pll);
	rate = (52 >> FIELD_GET(GENMASK(19, 18), div)) * pcw;
	rate >>= FIELD_GET(GENMASK(2, 0), div);
	rate >>= FIELD_GET(BIT(2), readl(bank + 0x874));
	rate >>= FIELD_GET(BIT(8), readl(bank + 0x744));
	rate >>= FIELD_GET(BIT(1), readl(bank + 0x8b4));
	rate <<= FIELD_GET(BIT(6), readl(bank + 0x70c));
	rate >>= 2 * FIELD_GET(BIT(21), readl(bank + 0x870));
	if ((state ^ readl(dram->phy_nao + DDRPHY_STATUS)) & (DDRPHY_PLL | DDRPHY_SHUFFLE))
		return 0;

	/* The frequency meter truncates the fractional part of the PCW. */
	switch (rate) {
	case 3718:
		return 3733;
	case 3094:
		return 3068;
	case 2392:
		return 2366;
	case 1859:
		return 1866;
	default:
		return rate;
	}
}

static u32 mt6885_current_rate(struct mtk_dvfsrc *dvfs)
{
	static const u8 gear[] = { 6, 5, 5, 4, 4, 4, 3, 3, 3, 3, 2, 2, 2, 2 };
	u32 level, rate;

	if (readl(dvfs->regs + TARGET_LEVEL))
		return 0;
	level = readl(dvfs->regs + CURRENT_LEVEL);
	if (!is_power_of_2(level) || __ffs(level) >= ARRAY_SIZE(gear))
		return 0;
	rate = mt6885_phy_rate(dvfs->dram);
	if (rate != mt6885_rates[MAX_GEAR - gear[__ffs(level)]] ||
	    level != readl(dvfs->regs + CURRENT_LEVEL) || readl(dvfs->regs + TARGET_LEVEL))
		return 0;
	return rate;
}

static int mt6885_get_freq(struct device *dev, unsigned long *freq)
{
	struct mtk_dvfsrc *dvfs = dev_get_drvdata(dev);
	u32 rate;
	int ret;

	ret = read_poll_timeout(mt6885_current_rate, rate, rate, 5,
				TRANSITION_TIMEOUT_US, false, dvfs);
	*freq = rate * HZ_PER_MHZ;
	return ret;
}

static int mt6885_target(struct device *dev, unsigned long *freq, u32 flags)
{
	struct mtk_dvfsrc *dvfs = dev_get_drvdata(dev);
	struct dev_pm_opp *opp;
	u32 req, gear, rate;
	int ret;

	opp = devfreq_recommended_opp(dev, freq, flags);
	if (IS_ERR(opp))
		return PTR_ERR(opp);
	gear = dev_pm_opp_get_level(opp);
	dev_pm_opp_put(opp);
	if (gear < MIN_GEAR || gear > MAX_GEAR)
		return -EINVAL;

	req = readl(dvfs->regs + SW_REQ3);
	writel((req & ~SW_DDR) | FIELD_PREP(SW_DDR, gear), dvfs->regs + SW_REQ3);
	/* Other requesters can keep the memory faster than this floor. */
	ret = read_poll_timeout(mt6885_current_rate, rate, rate >= mt6885_rates[MAX_GEAR - gear],
				5, TRANSITION_TIMEOUT_US, true, dvfs);
	if (ret || (readl(dvfs->regs + IRQ_STATUS) & IRQ_TIMEOUT)) {
		writel(req, dvfs->regs + SW_REQ3);
		dev_err_ratelimited(dev, "DDR gear %u failed, level %#x target %#x PHY %u\n",
				    gear, readl(dvfs->regs + CURRENT_LEVEL),
				    readl(dvfs->regs + TARGET_LEVEL), mt6885_phy_rate(dvfs->dram));
		return ret ?: -EIO;
	}
	*freq = rate * HZ_PER_MHZ;
	return 0;
}

static int mt6885_prepare_spm(struct mtk_dvfsrc *dvfs, u32 bin)
{
	static const u32 base_uv[] = { 725000, 650000, 600000, 575000 };
	u32 selectors[ARRAY_SIZE(base_uv)];
	u32 cmd, i;
	int ret;

	/* MT6359P VGPU11 supplies VCORE. SPM sequences it around DRAM DFS. */
	for (i = 0; i < ARRAY_SIZE(base_uv); i++) {
		u32 uv = base_uv[i] + (i ? min(bin, 2U) * 25000 : 0);

		selectors[i] = (uv - 400000) / 6250;
		if (mt6885_spm(SPM_VCOREFS_PMIC, i, selectors[i]))
			return -EIO;
	}
	if (mt6885_spm(SPM_VCOREFS_INIT, 0, 0) ||
	    mt6885_spm(SPM_VCOREFS_START, SPM_RUN_COMMON, 0))
		return -EIO;

	/* Check the actual PMIC destinations and selectors before enabling output. */
	for (i = 0; i < ARRAY_SIZE(base_uv); i++) {
		ret = regmap_read(dvfs->dram->spm, SPM_DVFS_CMD(i), &cmd);
		if (ret)
			return ret;
		if (cmd != ((MT6359P_BUCK_VGPU11_ELR0 << 16) | selectors[i])) {
			dev_err(dvfs->dev, "unexpected SPM VCORE slot %u: %#x\n", i, cmd);
			return -EINVAL;
		}
	}
	return 0;
}

static void mt6885_remove_opps(void *data)
{
	dev_pm_opp_remove_all_dynamic(data);
}

static void mt6885_restore_boot_rate(void *data)
{
	struct mtk_dvfsrc *dvfs = data;
	u32 req = readl(dvfs->regs + SW_REQ3);
	u32 rate;

	writel((req & ~(SW_DDR | SW_VCORE)) | FIELD_PREP(SW_DDR, MAX_GEAR) |
	       FIELD_PREP(SW_VCORE, 3), dvfs->regs + SW_REQ3);
	if (read_poll_timeout(mt6885_current_rate, rate, rate == mt6885_rates[0],
			      5, TRANSITION_TIMEOUT_US, true, dvfs))
		dev_warn(dvfs->dev, "failed to restore boot DRAM rate\n");
}

int mt6885_dvfsrc_start(struct platform_device *pdev)
{
	struct mtk_dvfsrc *dvfs = platform_get_drvdata(pdev);
	struct device *dev = &pdev->dev;
	u32 rates[ARRAY_SIZE(mt6885_rates)];
	struct mt6885_dram *dram;
	struct devfreq *df;
	u32 req, bin, i;
	int ret;

	/* Only take over an idle, unconfigured controller with the known ABI. */
	if (mt6885_spm(SPM_VCOREFS_STATUS, 0, 0) != 2 ||
	    mt6885_spm(SPM_VCOREFS_TYPE, 0, 0) ||
	    readl(dvfs->regs + BASIC_CONTROL) != CONTROL_RESET ||
	    readl(dvfs->regs + CURRENT_LEVEL) || readl(dvfs->regs + TARGET_LEVEL))
		return -EOPNOTSUPP;
	if (of_property_read_u32(dev->of_node, "mediatek,vcore-bin", &bin) || bin > 7 ||
	    of_property_read_u32_array(dev->of_node, "mediatek,dram-rates",
				       rates, ARRAY_SIZE(rates)) ||
	    memcmp(rates, mt6885_rates, sizeof(rates)))
		return -EINVAL;

	dram = devm_kzalloc_obj(dev, *dram);
	if (!dram)
		return -ENOMEM;
	dvfs->dram = dram;
	dram->vcore = devm_regulator_get(dev, "vcore");
	if (IS_ERR(dram->vcore))
		return PTR_ERR(dram->vcore);
	dram->spm = syscon_regmap_lookup_by_phandle(dev->of_node, "mediatek,spm");
	if (IS_ERR(dram->spm))
		return PTR_ERR(dram->spm);
	dram->phy_nao = devm_platform_ioremap_resource_byname(pdev, "ddrphy-nao");
	if (IS_ERR(dram->phy_nao))
		return PTR_ERR(dram->phy_nao);
	dram->phy_ao = devm_platform_ioremap_resource_byname(pdev, "ddrphy-ao");
	if (IS_ERR(dram->phy_ao))
		return PTR_ERR(dram->phy_ao);

	ret = regulator_get_voltage(dram->vcore);
	i = mt6885_phy_rate(dram);
	if (ret != 725000 || i != rates[0]) {
		dev_warn(dev, "unexpected boot VCORE %d uV, DDR PHY %u MT/s\n", ret, i);
		return -EINVAL;
	}
	ret = devm_add_action_or_reset(dev, mt6885_remove_opps, dev);
	if (ret)
		return ret;
	for (i = 0; i <= MAX_GEAR - MIN_GEAR; i++) {
		struct dev_pm_opp_data opp = {
			.freq = rates[i] * HZ_PER_MHZ,
			.level = MAX_GEAR - i,
		};

		ret = dev_pm_opp_add_dynamic(dev, &opp);
		if (ret)
			return ret;
	}

	ret = mt6885_prepare_spm(dvfs, bin);
	if (ret)
		return ret;
	/* Start at the verified boot OPP and preserve unrelated AP requests. */
	req = readl(dvfs->regs + SW_REQ3);
	req &= ~(SW_DDR | SW_VCORE);
	req |= FIELD_PREP(SW_DDR, MAX_GEAR) | FIELD_PREP(SW_VCORE, 3);
	writel(req, dvfs->regs + SW_REQ3);
	for (i = 0; i < ARRAY_SIZE(mt6885_policy); i++)
		writel(mt6885_policy[i].def, dvfs->regs + mt6885_policy[i].reg);
	writel(BIT(0), dvfs->regs + CURRENT_FORCE);
	writel(CONTROL_INIT, dvfs->regs + BASIC_CONTROL);
	writel(CONTROL_RUN, dvfs->regs + BASIC_CONTROL);
	writel(0, dvfs->regs + CURRENT_FORCE);
	ret = mt6885_get_freq(dev, &dram->profile.initial_freq);
	if (ret || dram->profile.initial_freq != rates[0] * HZ_PER_MHZ) {
		dev_err(dev, "DDR start failed, level %#x target %#x PHY %u\n",
			readl(dvfs->regs + CURRENT_LEVEL), readl(dvfs->regs + TARGET_LEVEL),
			mt6885_phy_rate(dram));
		return -EIO;
	}
	ret = devm_add_action_or_reset(dev, mt6885_restore_boot_rate, dvfs);
	if (ret)
		return ret;
	dram->profile.target = mt6885_target;
	dram->profile.get_cur_freq = mt6885_get_freq;
	df = devm_devfreq_add_device(dev, &dram->profile, DEVFREQ_GOV_PERFORMANCE, NULL);
	if (IS_ERR(df)) {
		mt6885_restore_boot_rate(dvfs);
		return PTR_ERR(df);
	}
	dev_info(dev, "SPM DRAM scaling enabled, level %#x PHY %u MT/s VCORE %d uV\n",
		 readl(dvfs->regs + CURRENT_LEVEL), mt6885_phy_rate(dram),
		 regulator_get_voltage(dram->vcore));
	return 0;
}
