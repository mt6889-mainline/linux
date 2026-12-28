/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __DRV_CLK_MT6885_MCU_H
#define __DRV_CLK_MT6885_MCU_H

#include <linux/bitfield.h>

#define MT6885_MCU_SRC		GENMASK(10, 9)
#define MT6885_MCU_PLL		1
#define MT6885_MCU_DIV		GENMASK(21, 17)
#define MT6885_MCU_DIV_ONE	8
#define MT6885_CPU_DIV_CFG(n)	(0x2a0 + 4 * (n))
#define MT6885_BUS_DIV_CFG	0x2e0

static inline bool mt6885_mcu_on_pll(u32 cfg)
{
	return FIELD_GET(MT6885_MCU_SRC, cfg) == MT6885_MCU_PLL &&
	       FIELD_GET(MT6885_MCU_DIV, cfg) == MT6885_MCU_DIV_ONE;
}

#endif
