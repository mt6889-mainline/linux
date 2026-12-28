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
#include <linux/clk.h>
#include <linux/devfreq.h>
#include <linux/iopoll.h>
#include <linux/mfd/mt6359p/registers.h>
#include <linux/mfd/syscon.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/reboot.h>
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

#define VCORE_MAX_GEAR		3

/* MT6885 multimedia limits in whole MHz, in ascending VCORE gear order. */
static const struct {
	const char *name;
	const char *parent;
	u16 max_mhz[VCORE_MAX_GEAR];
} mt6885_mm_clks[] = {
	{ "disp", "univpll-d6", { 249, 312, 416 } },
	{ "mdp", "univpll-d6", { 273, 312, 416 } },
	{ "cam", "univpll-d5", { 312, 392, 499 } },
	{ "img1", "univpll-d6", { 273, 343, 416 } },
	{ "img2", "univpll-d6", { 273, 343, 416 } },
	{ "venc", "univpll-d6", { 273, 312, 416 } },
	{ "vdec", "univpll-d6", { 249, 312, 416 } },
	{ "dpe", "mmpll-d6", { 312, 364, 458 } },
	{ "ipe", "univpll-d6", { 273, 312, 416 } },
	{ "ccu", "mmpll-d7", { 312, 364, 392 } },
};

struct mt6885_mm_vote {
	struct notifier_block nb;
	struct clk *clk;
	struct clk *balanced;
	struct clk *saved;
	struct mtk_dvfsrc *dvfs;
	u32 index;
	u32 gear;
};

struct mt6885_dram {
	struct devfreq_dev_profile profile;
	void __iomem *phy_nao;
	void __iomem *phy_ao;
	struct regmap *spm;
	struct regulator *vcore;
	/* Serializes SW_REQ3 across devfreq, rate notifiers and manual votes. */
	struct mutex lock;
	/* Never take the common clock prepare lock while holding lock. */
	struct mutex policy_lock;
	struct notifier_block reboot;
	struct mt6885_mm_vote mm[ARRAY_SIZE(mt6885_mm_clks)];
	u32 vcore_uv[VCORE_MAX_GEAR + 1];
	u32 floor;
	bool fault;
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

/* Sample the PMIC selector between two matching, idle DVFSRC levels. */
static bool mt6885_vcore_ready(struct mtk_dvfsrc *dvfs, u32 floor)
{
	static const u8 gears[] = { 3, 3, 2, 3, 2, 1, 3, 2, 1, 0, 3, 2, 1, 0 };
	u32 level = readl(dvfs->regs + CURRENT_LEVEL);
	u32 gear;
	int uv;

	if (!is_power_of_2(level) || __ffs(level) >= ARRAY_SIZE(gears) ||
	    readl(dvfs->regs + TARGET_LEVEL))
		return false;
	gear = gears[__ffs(level)];
	if (gear < floor)
		return false;
	uv = regulator_get_voltage(dvfs->dram->vcore);
	return uv == dvfs->dram->vcore_uv[gear] &&
	       readl(dvfs->regs + CURRENT_LEVEL) == level && !readl(dvfs->regs + TARGET_LEVEL);
}

static u32 mt6885_vcore_floor(struct mt6885_dram *dram, u32 ddr)
{
	u32 gear = max(dram->floor, ddr > 3 ? ddr - 3 : 0);
	int i;

	for (i = 0; i < ARRAY_SIZE(dram->mm); i++)
		gear = max(gear, dram->mm[i].gear);
	return gear;
}

static int mt6885_request(struct mtk_dvfsrc *dvfs, u32 gear, unsigned long *freq)
{
	struct mt6885_dram *dram = dvfs->dram;
	u32 req, vcore, rate, val;
	bool ready;
	int ret;

	lockdep_assert_held(&dram->lock);
	if (gear < MIN_GEAR || gear > MAX_GEAR)
		return -EINVAL;

	vcore = mt6885_vcore_floor(dram, gear);
	req = readl(dvfs->regs + SW_REQ3);
	val = (req & ~(SW_DDR | SW_VCORE)) | FIELD_PREP(SW_DDR, gear) |
	      FIELD_PREP(SW_VCORE, vcore);
	/* SPM sequences both changes. Other requesters can hold a faster OPP. */
	writel(val, dvfs->regs + SW_REQ3);
	ret = read_poll_timeout(mt6885_current_rate, rate, rate >= mt6885_rates[MAX_GEAR - gear],
				5, TRANSITION_TIMEOUT_US, true, dvfs);
	if (!ret && ((val ^ req) & SW_VCORE))
		ret = read_poll_timeout(mt6885_vcore_ready, ready, ready, 10,
					TRANSITION_TIMEOUT_US, false, dvfs, vcore);
	if (ret || (readl(dvfs->regs + IRQ_STATUS) & IRQ_TIMEOUT)) {
		dram->floor = VCORE_MAX_GEAR;
		dram->fault = true;
		writel((req & ~SW_VCORE) | FIELD_PREP(SW_VCORE, VCORE_MAX_GEAR),
		       dvfs->regs + SW_REQ3);
		dev_err_ratelimited(dvfs->dev, "DDR/VCORE gear %u/%u failed, level %#x target %#x\n",
				    gear, vcore, readl(dvfs->regs + CURRENT_LEVEL),
				    readl(dvfs->regs + TARGET_LEVEL));
		if (read_poll_timeout(mt6885_vcore_ready, ready, ready, 10,
				      TRANSITION_TIMEOUT_US, true, dvfs, VCORE_MAX_GEAR))
			dev_err_ratelimited(dvfs->dev, "VCORE recovery failed\n");
		return ret ?: -EIO;
	}
	if (freq)
		*freq = rate * HZ_PER_MHZ;
	return 0;
}

static int mt6885_target(struct device *dev, unsigned long *freq, u32 flags)
{
	struct mtk_dvfsrc *dvfs = dev_get_drvdata(dev);
	struct dev_pm_opp *opp;
	u32 gear;

	opp = devfreq_recommended_opp(dev, freq, flags);
	if (IS_ERR(opp))
		return PTR_ERR(opp);
	gear = dev_pm_opp_get_level(opp);
	dev_pm_opp_put(opp);

	guard(mutex)(&dvfs->dram->lock);
	return mt6885_request(dvfs, gear, freq);
}

static int mt6885_revote(struct mtk_dvfsrc *dvfs)
{
	u32 req = readl(dvfs->regs + SW_REQ3);
	u32 gear = FIELD_GET(SW_DDR, req);

	if (mt6885_vcore_floor(dvfs->dram, gear) == FIELD_GET(SW_VCORE, req))
		return 0;
	return mt6885_request(dvfs, gear, NULL);
}

static u32 mt6885_mm_gear(u32 index, unsigned long rate)
{
	u32 i;

	if (!rate)
		return VCORE_MAX_GEAR;
	for (i = 0; i < VCORE_MAX_GEAR; i++)
		if (rate / HZ_PER_MHZ <= mt6885_mm_clks[index].max_mhz[i])
			return i;
	return VCORE_MAX_GEAR;
}

static int mt6885_mm_notify(struct notifier_block *nb, unsigned long event, void *data)
{
	struct mt6885_mm_vote *vote = container_of(nb, struct mt6885_mm_vote, nb);
	struct clk_notifier_data *change = data;
	unsigned long rate;
	int ret;

	/* Raise before an increase. Keep the old vote until a decrease completes. */
	switch (event) {
	case PRE_RATE_CHANGE:
		rate = max(change->old_rate, change->new_rate);
		break;
	case POST_RATE_CHANGE:
		rate = change->new_rate;
		break;
	case ABORT_RATE_CHANGE:
		rate = change->old_rate;
		break;
	default:
		return NOTIFY_DONE;
	}
	guard(mutex)(&vote->dvfs->dram->lock);
	vote->gear = mt6885_mm_gear(vote->index, rate);
	ret = mt6885_revote(vote->dvfs);
	return notifier_from_errno(ret);
}

/*
 * LK leaves every multimedia mux at the highest step, even when gated.
 * Switch to the next complete board step before relaxing the SPM vote.
 * A concurrent client can still raise the floor through its rate notifier.
 */
static int mt6885_balance_mux(struct mt6885_mm_vote *vote)
{
	struct clk *parent = clk_get_parent(vote->clk);
	unsigned long rate = clk_get_rate(vote->balanced);
	int ret;

	if (!parent || !rate || mt6885_mm_gear(vote->index, rate) != 2)
		return -EINVAL;
	if (clk_get_rate(vote->clk) <= rate)
		return 0;
	ret = clk_set_parent(vote->clk, vote->balanced);
	if (ret)
		return ret;
	vote->saved = parent;
	return clk_get_rate(vote->clk) == rate ? 0 : -EIO;
}

static int mt6885_balance_clks(struct mt6885_dram *dram)
{
	int i, ret;

	lockdep_assert_held(&dram->policy_lock);
	for (i = 0; i < ARRAY_SIZE(dram->mm); i++) {
		struct mt6885_mm_vote *vote = &dram->mm[i];

		/* Protect the saved parent against a concurrent reparent. */
		ret = clk_rate_exclusive_get(vote->clk);
		if (ret)
			return ret;
		ret = mt6885_balance_mux(vote);
		clk_rate_exclusive_put(vote->clk);
		if (ret)
			return ret;
	}
	return 0;
}

static int mt6885_restore_clks(struct mt6885_dram *dram)
{
	int i, ret, err = 0;

	lockdep_assert_held(&dram->policy_lock);
	for (i = ARRAY_SIZE(dram->mm) - 1; i >= 0; i--) {
		struct mt6885_mm_vote *vote = &dram->mm[i];

		if (!vote->saved)
			continue;
		ret = clk_rate_exclusive_get(vote->clk);
		if (!ret) {
			/* Keep independent parent changes made by consumers. */
			if (clk_is_match(clk_get_parent(vote->clk), vote->balanced))
				ret = clk_set_parent(vote->clk, vote->saved);
			clk_rate_exclusive_put(vote->clk);
		}
		if (ret)
			err = ret;
		else
			vote->saved = NULL;
	}
	return err;
}

static int mt6885_set_floor(struct mtk_dvfsrc *dvfs, u32 floor)
{
	struct mt6885_dram *dram = dvfs->dram;
	bool ready;
	int ret;

	guard(mutex)(&dram->policy_lock);
	if (floor < VCORE_MAX_GEAR) {
		scoped_guard(mutex, &dram->lock) {
			if (dram->fault)
				return -EIO;
			if (dram->floor == floor)
				return 0;
		}
		ret = mt6885_balance_clks(dram);
		if (ret) {
			mt6885_restore_clks(dram);
			return ret;
		}
	}

	scoped_guard(mutex, &dram->lock) {
		/* A devfreq request can fail while we are switching muxes. */
		dram->floor = dram->fault ? VCORE_MAX_GEAR : floor;
		ret = mt6885_revote(dvfs);
		if (!ret && dram->floor != floor)
			ret = -EIO;
		if (!ret && floor < VCORE_MAX_GEAR)
			return 0;
		/* Including after a failed downshift, confirm the rail first. */
		if (read_poll_timeout(mt6885_vcore_ready, ready, ready, 10,
				      TRANSITION_TIMEOUT_US, false, dvfs, VCORE_MAX_GEAR))
			return -EIO;
	}
	return mt6885_restore_clks(dram) ?: ret;
}

static int mt6885_reboot(struct notifier_block *nb, unsigned long event, void *data)
{
	struct mt6885_dram *dram = container_of(nb, struct mt6885_dram, reboot);

	mt6885_set_floor(dram->mm[0].dvfs, VCORE_MAX_GEAR);
	return NOTIFY_DONE;
}

static void mt6885_exit_mm(void *data)
{
	mt6885_set_floor(data, VCORE_MAX_GEAR);
}

static ssize_t vcore_min_gear_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mtk_dvfsrc *dvfs = dev_get_drvdata(dev);

	guard(mutex)(&dvfs->dram->lock);
	return sysfs_emit(buf, "%u\n", dvfs->dram->floor);
}

static ssize_t vcore_min_gear_store(struct device *dev, struct device_attribute *attr,
				    const char *buf, size_t count)
{
	struct mtk_dvfsrc *dvfs = dev_get_drvdata(dev);
	u32 floor;
	int ret;

	ret = kstrtou32(buf, 10, &floor);
	if (ret)
		return ret;
	/* Keep at least the second-highest gear until all clients vote. */
	if (floor < 2 || floor > VCORE_MAX_GEAR)
		return -ERANGE;
	ret = mt6885_set_floor(dvfs, floor);
	if (ret)
		return ret;
	return count;
}
static DEVICE_ATTR_RW(vcore_min_gear);

static ssize_t vcore_now_uv_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mtk_dvfsrc *dvfs = dev_get_drvdata(dev);
	int uv;

	guard(mutex)(&dvfs->dram->lock);
	uv = regulator_get_voltage(dvfs->dram->vcore);
	if (uv < 0)
		return uv;
	return sysfs_emit(buf, "%d\n", uv);
}
static DEVICE_ATTR_RO(vcore_now_uv);

static struct attribute *mt6885_vcore_attrs[] = {
	&dev_attr_vcore_min_gear.attr,
	&dev_attr_vcore_now_uv.attr,
	NULL,
};

static const struct attribute_group mt6885_vcore_group = {
	.attrs = mt6885_vcore_attrs,
};

static int mt6885_track_mm(struct mtk_dvfsrc *dvfs)
{
	struct mt6885_dram *dram = dvfs->dram;
	int i, ret;

	for (i = 0; i < ARRAY_SIZE(dram->mm); i++) {
		struct mt6885_mm_vote *vote = &dram->mm[i];
		struct clk *clk = devm_clk_get(dvfs->dev, mt6885_mm_clks[i].name);
		u32 gear;

		if (IS_ERR(clk))
			return PTR_ERR(clk);
		vote->clk = clk;
		vote->balanced = devm_clk_get(dvfs->dev, mt6885_mm_clks[i].parent);
		if (IS_ERR(vote->balanced))
			return PTR_ERR(vote->balanced);
		vote->dvfs = dvfs;
		vote->index = i;
		vote->nb.notifier_call = mt6885_mm_notify;
		ret = clk_rate_exclusive_get(clk);
		if (ret)
			return ret;
		gear = mt6885_mm_gear(i, clk_get_rate(clk));

		scoped_guard(mutex, &dram->lock)
			vote->gear = gear;
		ret = devm_clk_notifier_register(dvfs->dev, clk, &vote->nb);
		clk_rate_exclusive_put(clk);
		if (ret)
			return ret;
	}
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

		dvfs->dram->vcore_uv[VCORE_MAX_GEAR - i] = uv;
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
	mutex_init(&dram->lock);
	mutex_init(&dram->policy_lock);
	dram->floor = VCORE_MAX_GEAR;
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
	df = devm_devfreq_add_device(dev, &dram->profile, DEVFREQ_GOV_POWERSAVE, NULL);
	if (IS_ERR(df)) {
		mt6885_restore_boot_rate(dvfs);
		return PTR_ERR(df);
	}
	dram->reboot.notifier_call = mt6885_reboot;
	ret = mt6885_track_mm(dvfs);
	if (!ret)
		ret = devm_add_action_or_reset(dev, mt6885_exit_mm, dvfs);
	if (!ret)
		ret = devm_register_reboot_notifier(dev, &dram->reboot);
	if (!ret)
		ret = devm_device_add_group(dev, &mt6885_vcore_group);
	if (ret)
		dev_warn(dev, "keeping boot VCORE, cannot track multimedia clocks: %d\n", ret);
	dev_info(dev, "SPM DRAM scaling enabled, level %#x PHY %u MT/s VCORE %d uV\n",
		 readl(dvfs->regs + CURRENT_LEVEL), mt6885_phy_rate(dram),
		 regulator_get_voltage(dram->vcore));
	return 0;
}
