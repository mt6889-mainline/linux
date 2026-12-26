/*
 * Copyright (C) 2016 MediaTek Inc.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See http://www.gnu.org/licenses/gpl-2.0.html for more details.
 */
/*! \file
*    \brief  Declaration of library functions
*
*    Any definitions in this file will be shared among GLUE Layer and internal Driver Stack.
*/

#include <linux/platform_device.h>
#include <linux/cdev.h>
#include <linux/module.h>
#include <linux/version.h>
#if (LINUX_VERSION_CODE >= KERNEL_VERSION(5, 10, 0))
#include <linux/mm.h>
#include "mtk_disp_notify.h"
#else
#include <linux/fb.h>
#endif
#include <linux/workqueue.h>
#include "conninfra.h"
#include "conninfra_conf.h"
#include "conninfra_core.h"
#include "consys_hw.h"
#include "connsys_debug_utility.h"
#include "wmt_build_in_adapter.h"
#include "emi_mng.h"

#ifdef MTK_WCN_REMOVE_KERNEL_MODULE
#include "conn_drv_init.h"
#endif
#ifdef CFG_CONNINFRA_UT_SUPPORT
#include "conninfra_test.h"
#endif

#if IS_ENABLED(CONFIG_MTK_DEVAPC)
#include <devapc_public.h>
#endif

#include <linux/of.h>
#include <linux/thermal.h>
#include "conn_power_throttling.h"


#if (LINUX_VERSION_CODE >= KERNEL_VERSION(4, 14, 0) \
	&& LINUX_VERSION_CODE < KERNEL_VERSION(4, 15, 0))
#define SSPM_DEBUG_DUMP
#endif

/*******************************************************************************
*                    E X T E R N A L   R E F E R E N C E S
********************************************************************************
*/
#include <linux/delay.h>

/*******************************************************************************
*                             D A T A   T Y P E S
********************************************************************************
*/
struct conninfra_pmic_work {
	unsigned int id;
	unsigned int event;
	struct work_struct pmic_work;
};

/*******************************************************************************
*                  F U N C T I O N   D E C L A R A T I O N S
********************************************************************************
*/

static int conninfra_dev_fb_notifier_callback(struct notifier_block *self,
				unsigned long event, void *data);

static int conninfra_thermal_query_cb(void);
static void conninfra_clock_fail_dump_cb(void);

static int conninfra_conn_reg_readable(void);
static int conninfra_conn_is_bus_hang(void);

#ifdef SSPM_DEBUG_DUMP
static int conninfra_conn_bus_dump(void);
#endif

#if IS_ENABLED(CONFIG_MTK_DEVAPC)
static void conninfra_devapc_violation_cb(void);
static void conninfra_register_devapc_callback(void);
#endif

static int conninfra_dev_suspend_cb(void);
static int conninfra_dev_resume_cb(void);
static int conninfra_dev_pmic_event_cb(unsigned int, unsigned int);

struct wmt_platform_bridge g_plat_bridge = {
	.thermal_query_cb = conninfra_thermal_query_cb,
	.clock_fail_dump_cb  = conninfra_clock_fail_dump_cb,
	.conninfra_reg_readable_cb = conninfra_conn_reg_readable,
#ifdef SSPM_DEBUG_DUMP
	.conninfra_reg_is_bus_hang_cb = conninfra_conn_is_bus_hang,
	.conninfra_reg_is_bus_hang_no_lock_cb = conninfra_conn_bus_dump,
#else
	.conninfra_reg_is_bus_hang_cb = conninfra_conn_is_bus_hang,
#endif
};


/* screen on/off notification */
static struct notifier_block conninfra_fb_notifier;
static struct work_struct gPwrOnOffWork;
static atomic_t g_es_lr_flag_for_blank = ATOMIC_INIT(0); /* for ctrl blank flag */
static int last_thermal_value;
static int g_temp_thermal_value;
#if IS_ENABLED(CONFIG_MTK_DEVAPC)
/* For DEVAPC callback */
static struct work_struct g_conninfra_devapc_work;
static struct devapc_vio_callbacks conninfra_devapc_handle = {
	.id = INFRA_SUBSYS_CONN,
	.debug_dump = conninfra_devapc_violation_cb,
};
#endif
/* For PMIC callback */
static struct conninfra_pmic_work g_conninfra_pmic_work;

static struct conninfra_dev_cb g_conninfra_dev_cb = {
	.conninfra_suspend_cb = conninfra_dev_suspend_cb,
	.conninfra_resume_cb = conninfra_dev_resume_cb,
	.conninfra_pmic_event_notifier = conninfra_dev_pmic_event_cb,
};

static int conninfra_thermal_get_temp_cb(struct thermal_zone_device *tz, int *temp);
static const struct thermal_zone_device_ops tz_conninfra_thermal_ops = {
	.get_temp = conninfra_thermal_get_temp_cb,
};


/*******************************************************************************
*                              F U N C T I O N S
********************************************************************************
*/

static int conninfra_dev_get_blank_state(void)
{
	return atomic_read(&g_es_lr_flag_for_blank);
}

#if (LINUX_VERSION_CODE >= KERNEL_VERSION(5, 10, 0))
int conninfra_dev_fb_notifier_callback(struct notifier_block *self, unsigned long event, void *v)
{
	int *data = (int *)v;

	if (event != MTK_DISP_EVENT_BLANK) {
		return 0;
	}

	pr_debug("%s+\n", __func__);

	if (*data == MTK_DISP_BLANK_UNBLANK) {
		atomic_set(&g_es_lr_flag_for_blank, 1);
		pr_debug("@@@@@@@@@@ Conninfra enter UNBLANK @@@@@@@@@@@@@@\n");
		schedule_work(&gPwrOnOffWork);
	} else if (*data == MTK_DISP_BLANK_POWERDOWN) {
		atomic_set(&g_es_lr_flag_for_blank, 0);
		pr_debug("@@@@@@@@@@ Conninfra enter early POWERDOWN @@@@@@@@@@@@@@\n");
		schedule_work(&gPwrOnOffWork);
	}

	pr_debug("%s-\n", __func__);

	return 0;
}
#else
int conninfra_dev_fb_notifier_callback(struct notifier_block *self,
				unsigned long event, void *data)
{
	struct fb_event *evdata = data;
	int blank;

	/* If we aren't interested in this event, skip it immediately ... */
	if (event != FB_EVENT_BLANK)
		return 0;

	blank = *(int *)evdata->data;

	switch (blank) {
	case FB_BLANK_UNBLANK:
		atomic_set(&g_es_lr_flag_for_blank, 1);
		pr_debug("@@@@@@@@@@ Conninfra enter UNBLANK @@@@@@@@@@@@@@\n");
		schedule_work(&gPwrOnOffWork);
		break;
	case FB_BLANK_POWERDOWN:
		atomic_set(&g_es_lr_flag_for_blank, 0);
		pr_debug("@@@@@@@@@@ Conninfra enter early POWERDOWN @@@@@@@@@@@@@@\n");
		schedule_work(&gPwrOnOffWork);
		break;
	default:
		break;
	}
	return 0;
}
#endif

static void conninfra_dev_pwr_on_off_handler(struct work_struct *work)
{
	/* Update blank on status after wmt power on */
	if (conninfra_dev_get_blank_state() == 1) {
		conninfra_core_screen_on();
	} else {
		conninfra_core_screen_off();
	}
}

static int conninfra_thermal_query_cb(void)
{
	int ret;

	/* if rst is ongoing, return thermal val got from last time */
	if (conninfra_core_is_rst_locking()) {
		pr_debug("[%s] rst is locking, return last temp ", __func__);
		return last_thermal_value;
	}
	pr_debug("[%s] query thermal", __func__);
	ret = conninfra_core_thermal_query(&g_temp_thermal_value);
	if (ret == 0)
		last_thermal_value = g_temp_thermal_value;
	else if (ret == CONNINFRA_ERR_WAKEUP_FAIL)
		conninfra_trigger_whole_chip_rst(CONNDRV_TYPE_CONNINFRA, "Query thermal wakeup fail");

	return last_thermal_value;
}

/* for Linux thermal framework */
static int conninfra_thermal_get_temp_cb(struct thermal_zone_device *tz, int *temp)
{
	(void)tz;
	int ret;

	if (!temp)
		return 0;

	/* if rst is ongoing, return THERMAL_TEMP_INVALID */
	if (conninfra_core_is_rst_locking()) {
		pr_debug("[%s] rst is locking, return invalid value ", __func__);
		*temp = THERMAL_TEMP_INVALID;
		return 0;
	}

	ret = conninfra_core_thermal_query(&g_temp_thermal_value);
	if (ret == 0)
		*temp = g_temp_thermal_value * 1000;
	else if (ret == CONNINFRA_ERR_WAKEUP_FAIL) {
		conninfra_trigger_whole_chip_rst(CONNDRV_TYPE_CONNINFRA, "Query thermal wakeup fail");
		*temp = THERMAL_TEMP_INVALID;
	} else
		*temp = THERMAL_TEMP_INVALID;

	return 0;
}

static void conninfra_register_thermal_callback(void)
{
	struct thermal_zone_device *tz;
	struct platform_device *pdev = get_consys_device();
	int ret;

	if (!pdev) {
		pr_debug("get_consys_device return NULL\n");
		return;
	}

	/* register thermal zone */
	tz = devm_thermal_of_zone_register(
		&pdev->dev, 0, NULL, &tz_conninfra_thermal_ops);

	if (IS_ERR(tz)) {
		ret = PTR_ERR(tz);
		pr_debug("Failed to register thermal zone device %d\n", ret);
		return;
	}
	pr_debug("Register thermal zone device.\n");
}

static void conninfra_clock_fail_dump_cb(void)
{
	conninfra_core_clock_fail_dump_cb();
}


/* !!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!! */
/*  THIS FUNCTION IS ONLY FOR AUDIO DRIVER                 */
/* this function go through consys_hw, skip conninfra_core */
/* there is no lock and skip consys power on check         */
/* !!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!! */
static int conninfra_conn_reg_readable(void)
{
	return consys_hw_reg_readable();
	/*return conninfra_core_reg_readable(); */
}

static int conninfra_conn_is_bus_hang(void)
{
	/* if rst is ongoing, don't dump */
	if (conninfra_core_is_rst_locking()) {
		pr_debug("[%s] rst is locking, skip dump", __func__);
		return CONNINFRA_ERR_RST_ONGOING;
	}
	return conninfra_core_is_bus_hang();
}

/* For sspm debug dump
 * To dump connsys bus status when sspm ipi timeout
 */
#ifdef SSPM_DEBUG_DUMP
static int conninfra_conn_bus_dump(void)
{
	return conninfra_core_conn_bus_dump();
}
#endif

#if IS_ENABLED(CONFIG_MTK_DEVAPC)
static void conninfra_devapc_violation_cb(void)
{
	schedule_work(&g_conninfra_devapc_work);
}

static void conninfra_devapc_handler(struct work_struct *work)
{
	conninfra_trigger_whole_chip_rst(CONNDRV_TYPE_CONNINFRA, "CONNSYS DEVAPC");
}

static void conninfra_register_devapc_callback(void)
{
	INIT_WORK(&g_conninfra_devapc_work, conninfra_devapc_handler);
	register_devapc_vio_callback(&conninfra_devapc_handle);
}
#endif

static int conninfra_dev_suspend_cb(void)
{
	connsys_dedicated_log_set_ap_state(0);
	conninfra_core_reset_power_state();
	return 0;
}

static int conninfra_dev_resume_cb(void)
{
	conninfra_core_dump_power_state(NULL, 0);
	connsys_dedicated_log_set_ap_state(1);
	return 0;
}

static int conninfra_dev_pmic_event_cb(unsigned int id, unsigned int event)
{
	g_conninfra_pmic_work.id = id;
	g_conninfra_pmic_work.event = event;
	schedule_work(&g_conninfra_pmic_work.pmic_work);

	return 0;
}

static void conninfra_dev_pmic_event_handler(struct work_struct *work)
{
	unsigned int id, event;
	struct conninfra_pmic_work *pmic_work =
		container_of(work, struct conninfra_pmic_work, pmic_work);

	if (pmic_work) {
		id = pmic_work->id;
		event = pmic_work->event;
		conninfra_core_pmic_event_cb(id, event);
	} else
		pr_debug("[%s] pmic_work is null", __func__);

}

static void conninfra_register_pmic_callback(void)
{
	INIT_WORK(&g_conninfra_pmic_work.pmic_work, conninfra_dev_pmic_event_handler);
}

static void conninfra_register_power_throttling_callback(void)
{
	struct conn_pwr_plat_info pwr_info;
	int ret;

	pwr_info.chip_id = consys_hw_chipid_get();
	pwr_info.adie_id = consys_hw_detect_adie_chipid();
	pwr_info.get_temp = conninfra_core_thermal_query;
	ret = conn_pwr_init(&pwr_info);
	if (ret < 0)
		pr_debug("conn_pwr_init is failed %d.", ret);
}

/************************************************************************/
static int conninfra_start(void)
{
	int iret;

#ifdef CFG_CONNINFRA_UT_SUPPORT
	iret = conninfra_test_setup();
	if (iret)
		pr_err("init conninfra_test fail, ret = %d\n", iret);
#endif

	iret = conninfra_conf_init();
	if (iret)
		return iret;

	iret = consys_hw_init(&g_conninfra_dev_cb);
	if (iret) {
		pr_err("init consys_hw fail, ret = %d\n", iret);
		return -2;
	}

	iret = conninfra_core_init();
	if (iret) {
		pr_err("conninfra init fail");
		return -3;
	}


	wmt_export_platform_bridge_register(&g_plat_bridge);

	/* init power on off handler */
	INIT_WORK(&gPwrOnOffWork, conninfra_dev_pwr_on_off_handler);
	conninfra_fb_notifier.notifier_call
				= conninfra_dev_fb_notifier_callback;

#if (LINUX_VERSION_CODE >= KERNEL_VERSION(5, 10, 0))
#if IS_ENABLED(CONFIG_DRM_MEDIATEK_V2)
	iret = mtk_disp_notifier_register("conninfra_driver", &conninfra_fb_notifier);
#endif
#else
	iret = fb_register_client(&conninfra_fb_notifier);
#endif
	if (iret)
		pr_debug("register fb_notifier fail");
	else
		pr_debug("register fb_notifier success");

#if IS_ENABLED(CONFIG_MTK_DEVAPC)
	conninfra_register_devapc_callback();
#endif
	conninfra_register_pmic_callback();
	conninfra_register_thermal_callback();
	conninfra_register_power_throttling_callback();

	pr_debug("ConnInfra Dev: init (%d)\n", iret);

#ifdef MTK_WCN_REMOVE_KERNEL_MODULE
	iret = (int)consys_hw_chipid_get();
	iret = do_connectivity_driver_init(iret);
	if (iret)
		pr_err("Sub driver init fail, iret=%d", iret);
#endif

	return 0;

}



/* Firmware discovery and radio setup must not hold up initramfs startup. */
static void conninfra_work(struct work_struct *work)
{
	int ret = conninfra_start();

	if (ret)
		pr_err("MT6885 connectivity initialization failed (%d)\n", ret);
}
static DECLARE_WORK(conninfra_init_work, conninfra_work);

static int __init conninfra_dev_init(void)
{
	struct device_node *np;

	np = of_find_compatible_node(NULL, NULL, "mediatek,mt6885-consys");
	if (of_device_is_available(np))
		schedule_work(&conninfra_init_work);
	of_node_put(np);
	return 0;
}
late_initcall(conninfra_dev_init);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Willy.Yu @ CTD/SE5/CS5");
