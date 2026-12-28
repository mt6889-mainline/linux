/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __SOC_MEDIATEK_MT6885_VOLTAGE_H
#define __SOC_MEDIATEK_MT6885_VOLTAGE_H

#include <linux/errno.h>
#include <linux/kstrtox.h>
#include <linux/minmax.h>

/* MT6315 selectors are 6.25 mV apart. Limit manual trims to four steps. */
static inline int mt6885_parse_offset(const char *buf, int *offset)
{
	int ret = kstrtoint(buf, 10, offset);

	if (ret)
		return ret;
	if (*offset > 0 || *offset < -25000 || *offset % 6250)
		return -ERANGE;
	return 0;
}

/* Never lift a calibrated OPP that is already below the manual trim floor. */
static inline int mt6885_trim_voltage(int uv, int offset, int floor_uv)
{
	return max(uv + offset, min(uv, floor_uv));
}

#endif
