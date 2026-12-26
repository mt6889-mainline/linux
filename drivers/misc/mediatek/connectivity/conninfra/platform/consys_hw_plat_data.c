// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2019 MediaTek Inc.
 */
/*******************************************************************************
*                    E X T E R N A L   R E F E R E N C E S
********************************************************************************
*/
#include <linux/of_device.h>
#include <linux/mod_devicetable.h>
#include <linux/platform_device.h>

#include "consys_hw.h"

/*******************************************************************************
*                            P U B L I C   D A T A
********************************************************************************
*/

extern const struct conninfra_plat_data mt6885_plat_data;

const struct of_device_id apconninfra_of_ids[] = {
	{ .compatible = "mediatek,mt6885-consys", .data = &mt6885_plat_data },
	{}
};
