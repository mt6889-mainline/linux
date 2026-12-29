/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __SOC_MEDIATEK_MTK_CPU_DVFS_H
#define __SOC_MEDIATEK_MTK_CPU_DVFS_H

#include <linux/clk.h>
#include <linux/errno.h>
#include <linux/kconfig.h>
#include <linux/units.h>

/* 26 MHz reference with 14 fractional bits, rounded up to whole Hz. */
#define MT6885_PLL_STEP_HZ	1587

struct device;
struct regulator;

#if IS_REACHABLE(CONFIG_ARM_MEDIATEK_CPUFREQ)
int mt6885_dvfs_set_voltage(struct device *dev, struct regulator *proc,
			    struct regulator *sram, int uv);
#else
static inline int mt6885_dvfs_set_voltage(struct device *dev, struct regulator *proc,
					  struct regulator *sram, int uv)
{
	return -ENODEV;
}
#endif

/*
 * The MCU mux caches its parent's rate. Read the PLL itself so its
 * uncached provider checks the mux and divider, including all four A77
 * PLLs, before we use the result for a voltage change or rollback.
 */
static inline unsigned long mt6885_dvfs_get_rate(struct clk *mux)
{
	return clk_get_rate(clk_get_parent(mux));
}

/* Verify the rate after the provider has reconnected the CPU or CCI. */
static inline int mt6885_dvfs_set_rate(struct clk *pll, unsigned long rate)
{
	long rounded = clk_round_rate(pll, rate);
	int ret;

	if (rounded < 0)
		return rounded;
	if (!rounded || rounded > rate || rate - rounded > MT6885_PLL_STEP_HZ)
		return -ERANGE;
	ret = clk_set_rate(pll, rate);
	if (ret)
		return ret;

	return clk_get_rate(pll) == rounded ? 0 : -EIO;
}

#endif
