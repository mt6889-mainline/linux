/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (c) 2019 MediaTek Inc.
 */

#include <linux/kthread.h>
#include <linux/of_irq.h>
#include <linux/of_address.h>
#include <linux/of.h>
#include <linux/notifier.h>
#include <linux/fb.h>
#include <linux/timer.h>
#include <linux/suspend.h>
#include <linux/module.h>

#include <net/bluetooth/hci_h4.h>
#include "bluetooth_drv_init.h"
#include "btmtk_define.h"
#include "btmtk_chip_if.h"
#include "conninfra.h"
#include "mtk_btif_exp.h"
#include "connectivity_build_in_adapter.h"
#include "connsys_debug_utility.h"
#include "mtk_disp_notify.h"

/*******************************************************************************
*                              C O N S T A N T S
********************************************************************************
*/
#define LOG TRUE
#define MTKBT_BTIF_NAME			"mtkbt_btif"
#define BTIF_OWNER_NAME		"CONSYS_BT"

#define LPCR_POLLING_RTY_LMT		4096 /* 16*n */
#define LPCR_MASS_DUMP_LMT		4000
#define BTIF_IDLE_WAIT_TIME		32 /* ms */

#define MAX_RESET_COUNT			(3)
/*******************************************************************************
*                             D A T A   T Y P E S
********************************************************************************
*/

/*******************************************************************************
*                            P U B L I C   D A T A
********************************************************************************
*/

/*******************************************************************************
*                           P R I V A T E   D A T A
********************************************************************************
*/
uint8_t *p_conn_infra_base_addr;
uint8_t *p_bgfsys_base_addr;
static struct btmtk_dev btdev;
struct btmtk_dev *g_sbdev = &btdev;
static int btmtk_recv(struct hci_dev *hdev, const u8 *data, int count);

static unsigned long g_btif_id; /* The user identifier to operate btif */
struct task_struct *g_btif_rxd_thread;
struct btmtk_btif_dev g_btif_dev;
static struct work_struct internal_trx_work;

static int bt_reg_init(struct platform_device *pdev)
{
	int i;

	/* These register windows are shared with the conninfra controller. */
	for (i = 0; i < CONSYS_BASE_ADDR_MAX; i++) {
		struct consys_reg_base_addr *reg = &bt_reg.reg_base_addr[i];
		struct resource *res = platform_get_resource(pdev, IORESOURCE_MEM, i);
		void __iomem *base;

		if (!res)
			return -EINVAL;
		base = devm_ioremap(&pdev->dev, res->start, resource_size(res));
		if (!base)
			return -ENOMEM;
		reg->phy_addr = res->start;
		reg->vir_addr = (unsigned long)base;
		reg->size = resource_size(res);
	}
	return 0;
}

static int btmtk_disp_notify_cb(struct notifier_block *nb, unsigned long value, void *v)
{
	int *data = (int *)v;
	int32_t new_state = 0;
	struct btmtk_btif_dev *cif_dev = (struct btmtk_btif_dev *)g_sbdev->cif_dev;
	/*
		MTK_DISP_EARLY_EVENT_BLANK: This event will happen before lcm suspend/resume
		MTK_DISP_EVENT_BLANK: This event will happen after lcm suspend/resume
		MTK_DISP_BLANK_UNBLANK: which means display resume (power on), 0x0
		MTK_DISP_BLANK_POWERDOWN: which mean display suspend (power off), 0x1
	*/

	if (!data)
		return NOTIFY_DONE;
	if (value == MTK_DISP_EARLY_EVENT_BLANK) {
		switch (*data) {
			case MTK_DISP_BLANK_UNBLANK:
				new_state = WMT_PARA_SCREEN_ON;
				break;
			case MTK_DISP_BLANK_POWERDOWN:
				new_state = WMT_PARA_SCREEN_OFF;
				break;
			default:
				goto end;
		}

		if(cif_dev->bt_state == FUNC_ON) {
			BTMTK_INFO("%s: blank state [%d]->[%d], and send cmd", __func__, cif_dev->blank_state, new_state);
			cif_dev->blank_state = new_state;
			btmtk_intcmd_wmt_blank_status(g_sbdev->hdev, cif_dev->blank_state);
		} else {
			BTMTK_INFO("%s: blank state [%d]->[%d]", __func__, cif_dev->blank_state, new_state);
			cif_dev->blank_state = new_state;
		}
	}
end:
	BTMTK_DBG("%s: end", __func__);
	return 0;
}

static struct notifier_block btmtk_disp_notifier = {
	.notifier_call = btmtk_disp_notify_cb,
};

static struct notifier_block bt_pm_notifier;
static int btmtk_pm_notifier_callback(struct notifier_block *nb,
		unsigned long event, void *dummy)
{
	struct btmtk_btif_dev *cif_dev = (struct btmtk_btif_dev *)g_sbdev->cif_dev;

	switch (event) {
		case PM_SUSPEND_PREPARE:
			if(cif_dev->bt_state != FUNC_ON) {
				BTMTK_INFO("%s: bt_state[%d], event[%ld]",
						__func__, cif_dev->bt_state, event);
			}
			fallthrough;
		case PM_POST_SUSPEND:
			if(cif_dev->bt_state == FUNC_ON) {
				bt_dump_bgfsys_suspend_wakeup_debug();
				/* bt_dump_bgfsys_top_common_flag(); */
			}
			break;
		default:
			break;
	}
	return 0;
}

static int btmtk_pm_notify_register(void)
{
	int32_t ret;

	bt_pm_notifier.notifier_call = btmtk_pm_notifier_callback;

	ret = register_pm_notifier(&bt_pm_notifier);
	if (ret)
		BTMTK_ERR("register bt_pm_notifier failed:%d", ret);
	else
		BTMTK_DBG("register bt_pm_notifier succeed");

	return ret;
}

static void btmtk_pm_notify_unregister(void)
{
	unregister_pm_notifier(&bt_pm_notifier);
}

/* btmtk_cif_dump_fw_no_rsp
 *
 *    Dump fw/driver own cr and btif cr if
 *    fw response timeout
 *
 * Arguments:
 *
 *
 * Return Value:
 *     N/A
 *
 */
void btmtk_cif_dump_fw_no_rsp(unsigned int flag)
{
	BTMTK_WARN("%s! [%u]", __func__, flag);
	if (!g_btif_id) {
		BTMTK_ERR("NULL BTIF ID reference!");
	} else {
		if (flag & BT_BTIF_DUMP_OWN_CR)
			bt_dump_cif_own_cr();

		if (flag & BT_BTIF_DUMP_REG)
			mtk_wcn_btif_dbg_ctrl(g_btif_id, BTIF_DUMP_BTIF_REG);

		if (flag & BT_BTIF_DUMP_LOG)
			mtk_wcn_btif_dbg_ctrl(g_btif_id, BTIF_DUMP_LOG);

		if (flag & BT_BTIF_DUMP_DMA)
			mtk_wcn_btif_dbg_ctrl(g_btif_id, BTIF_DUMP_DMA_VFIFO);
	}
}

void btmtk_cif_dump_rxd_backtrace(void)
{
	if (!g_btif_rxd_thread)
		BTMTK_ERR("g_btif_rxd_thread == NULL");
	else
		KERNEL_show_stack(g_btif_rxd_thread, NULL);
}

/* btmtk_cif_dump_btif_tx_no_rsp
 *
 *    Dump btif cr if fw no response yet
 *
 * Arguments:
 *     N/A
 *
 * Return Value:
 *     N/A
 *
 */
void btmtk_cif_dump_btif_tx_no_rsp(void);

void btmtk_cif_dump_btif_tx_no_rsp(void)
{
	BTMTK_INFO("%s", __func__);
	if (!g_btif_id) {
		BTMTK_ERR("NULL BTIF ID reference!");
	} else {
		mtk_wcn_btif_dbg_ctrl(g_btif_id, BTIF_DUMP_BTIF_IRQ);
	}
}

/*
Sample Code to get time diff:

	struct timeval time_cur, time_pre;
	unsigned long time_ms_val;
	do_gettimeofday(&time_pre);

	...do the task you want to calculate time diff...

	do_gettimeofday(&time_cur);
	time_ms_val = (time_cur.tv_sec - time_pre.tv_sec) * 1000;
	time_ms_val += ((time_cur.tv_usec - time_pre.tv_usec) / 1000);
	BTMTK_DBG("time_ms_val[%ld]", time_ms_val);
*/

/* btmtk_cif_fw_own_clr()
 *
 *    Ask FW to wakeup from sleep state, driver should invoke this function
 *    before communitcate with FW/HW
 *
 * Arguments:
 *     N/A
 *
 * Return Value:
 *     0 if success, otherwise error code
 */
static int32_t btmtk_cif_fw_own_clr(void)
{
	uint32_t lpctl_cr;
	int32_t retry = LPCR_POLLING_RTY_LMT;

	do {
		/* assume wait interval 0.5ms each time,
		 * wait maximum total 7ms to query status
		 */
		if ((retry & 0xF) == 0) { /* retry % 16 == 0 */
			if (((retry < LPCR_POLLING_RTY_LMT && retry >= LPCR_MASS_DUMP_LMT) || (retry == 2048) || (retry == 32)) &&
				((retry & 0x1F) == 0)) {
				BTMTK_WARN("failed in %d ms, retry[%d]", (LPCR_POLLING_RTY_LMT - retry) / 2, retry);
				bt_dump_cif_own_cr();
				REG_WRITEL(BGF_LPCTL, BGF_HOST_CLR_FW_OWN_B);
				BTMTK_WARN("dump after write:");
				bt_dump_cif_own_cr();
			} else
				REG_WRITEL(BGF_LPCTL, BGF_HOST_CLR_FW_OWN_B);
		}

		lpctl_cr = REG_READL(BGF_LPCTL);
		if (!(lpctl_cr & BGF_OWNER_STATE_SYNC_B)) {
			REG_WRITEL(BGF_IRQ_STAT, BGF_IRQ_FW_OWN_CLR_B);
			break;
		}

		usleep_range(500, 550);
		retry --;
	} while (retry > 0);

	if (retry == 0) {
		BTMTK_ERR("(wakeup) failed!");
		bt_dump_cif_own_cr();

		/* dump cpupcr, 10 times with 1ms interval */
		bt_dump_cpupcr(10 , 5);
		return -1;
	}

	BTMTK_DBG("(wakeup) success, retry[%d]", retry);
	return 0;
}

/* btmtk_cif_fw_own_set()
 *
 *    Ask FW to sleep for power saving
 *
 * Arguments:
 *     N/A
 *
 * Return Value:
 *     0 if success, otherwise error code
 *
 */
static int32_t btmtk_cif_fw_own_set(void)
{
	uint32_t irqstat_cr;
	int32_t retry = LPCR_POLLING_RTY_LMT;

	do {
		if ((retry & 0xF) == 0) { /* retry % 16 == 0 */
			if (((retry < LPCR_POLLING_RTY_LMT && retry >= LPCR_MASS_DUMP_LMT) || (retry == 2048) || (retry == 32)) &&
				((retry & 0x1F) == 0)) {
				BTMTK_WARN("failed in %d ms, retry[%d]", (LPCR_POLLING_RTY_LMT - retry) / 2, retry);
				bt_dump_cif_own_cr();
				REG_WRITEL(BGF_LPCTL, BGF_HOST_SET_FW_OWN_B);
				BTMTK_WARN("dump after write:");
				bt_dump_cif_own_cr();
			} else
				REG_WRITEL(BGF_LPCTL, BGF_HOST_SET_FW_OWN_B);
		}

		/*
		 * As current H/W design, BGF_LPCTL.OWNER_STATE_SYNC bit will be automatically
		 * asserted by H/W once driver set FW own, not waiting for F/W's ack,
		 * which means F/W may still transmit data to host at that time.
		 * So we cannot check this bit for FW own done identity, use BGF_IRQ_FW_OWN_SET
		 * bit for instead, even on polling mode and the interrupt is masked.
		 *
		 * This is a work-around, H/W will change design on ECO.
		 */
		irqstat_cr = REG_READL(BGF_IRQ_STAT2);
		if (irqstat_cr & BGF_IRQ_FW_OWN_SET_B) {
			/* Write 1 to clear IRQ */
			REG_WRITEL(BGF_IRQ_STAT2, BGF_IRQ_FW_OWN_SET_B);
			break;
		}

		usleep_range(500, 550);
		retry --;
	} while (retry > 0);

	if (retry == 0) {
		BTMTK_ERR("(sleep) failed!");
		bt_dump_cif_own_cr();

		/* dump cpupcr, 10 times with 1ms interval */
		bt_dump_cpupcr(10 , 5);
		return -1;
	}

	BTMTK_DBG("(sleep) success, retry[%d]", retry);
	return 0;
}

void bt_notify_state(void)
{
	struct btmtk_btif_dev *cif_dev = (struct btmtk_btif_dev *)g_sbdev->cif_dev;
	int32_t i = 0;

	for(i = 0; i < MAX_STATE_MONITORS; i++)
		if (cif_dev->state_change_cb[i])
			cif_dev->state_change_cb[i](cif_dev->bt_state);
}

/* bt_report_hw_error()
 *
 *    Insert an event to stack to report error while recovering from chip reset
 *
 * Arguments:
 *     N/A
 *
 * Return Value:
 *     0 if success, otherwise error code
 *
 */
void bt_report_hw_error(void);

void bt_report_hw_error(void)
{

	hci_reset_dev(g_sbdev->hdev);
}

int bt_chip_reset_flow(enum bt_reset_level rst_level,
			     enum consys_drv_type drv,
			     char *reason)
{
	u_int8_t is_1st_reset = 0;
	uint8_t retry = 15;
	int32_t dump_property = 0; /* default = 0 */
	int32_t ret = 0;
	struct btmtk_btif_dev *cif_dev = (struct btmtk_btif_dev *)g_sbdev->cif_dev;

	/* dump debug message */
	btmtk_cif_dump_fw_no_rsp(BT_BTIF_DUMP_ALL);

	is_1st_reset = (cif_dev->rst_count == 0) ? TRUE : FALSE;
	cif_dev->rst_count++;
	while (cif_dev->rst_level != RESET_LEVEL_NONE && retry > 0) {
		msleep(200);
		retry--;
	}

	if (retry == 0) {
		BTMTK_ERR("unable to trigger pre_chip_rst due to unfinish previous reset");
		return -1;
	}

	cif_dev->rst_level = rst_level;
	cif_dev->rst_flag = TRUE;

	if (is_1st_reset) {
		/*
		 * 1. Trigger BT PAD_EINT to force FW coredump,
		 *    trigger coredump only if the first time reset
		 *    (compare with the case of subsys reset fail)
		 */
		CLR_BIT(BGF_PAD_EINT, BIT(9));
		bt_enable_irq(BGF2AP_SW_IRQ);

		/* 2. Wait for IRQ */
		if (!wait_for_completion_timeout(&cif_dev->rst_comp, msecs_to_jiffies(2000))) {
			dump_property = CONNSYS_DUMP_PROPERTY_NO_WAIT;
			BTMTK_ERR("uanble to get reset IRQ in 2000ms");
		}

		/* 3. Reset PAD_INT CR */
		SET_BIT(BGF_PAD_EINT, BIT(9));
		/* 4. Do coredump, only do this while BT is on */
		down(&cif_dev->halt_sem);
		if (cif_dev->bt_state != RESET_START && cif_dev->bt_state != FUNC_OFF) {
			bt_dump_bgfsys_debug_cr();
			connsys_coredump_start(cif_dev->coredump_handle, dump_property, drv, reason);
		} else
			BTMTK_WARN("BT state [%d], skip coredump", cif_dev->bt_state);
		up(&cif_dev->halt_sem);
	}

	/* Dump assert reason, only for subsys reset */
	if (rst_level == RESET_LEVEL_0_5) {
		phys_addr_t emi_ap_phy_base;
		uint8_t *dump_msg_addr;
		uint8_t msg[256] = {0};

		conninfra_get_phy_addr(&emi_ap_phy_base, NULL);

		dump_msg_addr = ioremap(emi_ap_phy_base + 0x3B000, 0x100);
		if (dump_msg_addr) {
			memcpy(msg, dump_msg_addr, 0xFF);
			iounmap(dump_msg_addr);
			msg[0xFF] = 0;
			BTMTK_INFO("FW Coredump Msg: [%s]", msg);
		} else {
			BTMTK_ERR("uanble to remap dump msg addr");
		}
	}

	/* set flag for reset during bt on/off */
	cif_dev->rst_flag = FALSE;
	wake_up_interruptible(&cif_dev->rst_onoff_waitq);

	/* directly return if following cases
	 * 1. BT is already off
	 * 2. another reset is already done whole procdure and back to normal
	 */
	if (cif_dev->bt_state == FUNC_OFF || cif_dev->rst_level == RESET_LEVEL_NONE) {
		BTMTK_INFO("BT is already off or reset success, skip power off [%d, %d]",
			cif_dev->bt_state, cif_dev->rst_level);
		return 0;
	}

	cif_dev->bt_state = RESET_START;
	bt_notify_state();

	/* 5. Turn off BT */
	ret = g_sbdev->hdev->close(g_sbdev->hdev);
	bt_report_hw_error();
	return ret;
}

/*******************************************************************************
*                   C A L L   B A C K   F U N C T I O N S
********************************************************************************
*/
/* bt_pre_chip_rst_handler()
 *
 *    Pre-action of chip reset (before HW power off), driver should ask
 *    conninfra to do coredump and then turn off bt driver
 *
 * Arguments:
 *     N/A
 *
 * Return Value:
 *     0 if success, otherwise error code
 *
 */
static int bt_pre_chip_rst_handler(enum consys_drv_type drv, char *reason)
{
	struct btmtk_btif_dev *cif_dev = (struct btmtk_btif_dev *)g_sbdev->cif_dev;

	// skip reset flow if bt is not on
	if (cif_dev->bt_state == FUNC_OFF)
		return 0;
	else
		return bt_chip_reset_flow(RESET_LEVEL_0, drv, reason);
}

/* bt_post_chip_rst_handler()
 *
 *    Post-action of chip reset (after HW power on), turn on BT
 *
 * Arguments:
 *     N/A
 *
 * Return Value:
 *     0 if success, otherwise error code
 *
 */
static int bt_post_chip_rst_handler(void)
{
	bt_notify_state();
	return 0;
}

/* bt_do_pre_power_on()
 *
 * Only set the flag to pre-calibration mode here
 *
 * Arguments:
 *     N/A
 *
 * Return Value:
 *     0 always (for success)
 *
 */
static int bt_do_pre_power_on(void)
{
	return btmtk_set_power_on(g_sbdev->hdev, TRUE);
}

/* bt_do_calibration()
 *
 *    calibration flow is control by conninfra driver, driver should implement
 *    the function of calibration callback, here what driver do is send cmd to
 *    FW to get calibration data (BT calibration is done in BT func on) and
 *    backup the calibration data
 *
 * Arguments:
 *     N/A
 *
 * Return Value:
 *     0 if success, otherwise error code
 *
 */
static int32_t bt_do_calibration(void)
{
	int32_t ret = 0;
	struct btmtk_btif_dev *cif_dev = (struct btmtk_btif_dev *)g_sbdev->cif_dev;

	if(cif_dev->bt_state != FUNC_ON) {
		BTMTK_ERR("%s: bt is not on, skip calibration", __func__);
		return CONNINFRA_CB_RET_CAL_FAIL_POWER_OFF;
	}

	ret = btmtk_intcmd_wmt_calibration(g_sbdev->hdev);
	/* return -1 means driver unable to recv calibration event and reseting
	 * In such case, we don't have to turn off bt, it will be handled by
	 * reset thread */
	if (ret != -1 && cif_dev->bt_precal_state == FUNC_OFF)
		btmtk_set_power_off(g_sbdev->hdev, TRUE);

	if (ret == -1) {
		BTMTK_ERR("%s: error return in recving calibration event, reset", __func__);
		return CONNINFRA_CB_RET_CAL_FAIL_POWER_ON;
	} else if (ret) {
		BTMTK_ERR("%s: error return in sent calibration cmd", __func__);
		return (cif_dev->bt_precal_state) ? CONNINFRA_CB_RET_CAL_FAIL_POWER_ON :
						   CONNINFRA_CB_RET_CAL_FAIL_POWER_OFF;
	} else
		return (cif_dev->bt_precal_state) ? CONNINFRA_CB_RET_CAL_PASS_POWER_ON :
						   CONNINFRA_CB_RET_CAL_PASS_POWER_OFF;

}

void btmtk_time_change_notify(void);

void btmtk_time_change_notify(void)
{
	struct btmtk_btif_dev *cif_dev = (struct btmtk_btif_dev *)g_sbdev->cif_dev;

	if(cif_dev->bt_state == FUNC_ON)
		btmtk_intcmd_wmt_utc_sync();
}

/* sub_drv_ops_cb
 *
 *    All callbacks needs by conninfra driver, 3 types of callback functions
 *    1. Chip reset functions
 *    2. Calibration functions
 *    3. Thermal query functions (todo)
 *
 */
static struct sub_drv_ops_cb bt_drv_cbs =
{
	.rst_cb.pre_whole_chip_rst = bt_pre_chip_rst_handler,
	.rst_cb.post_whole_chip_rst = bt_post_chip_rst_handler,
	.pre_cal_cb.pwr_on_cb = bt_do_pre_power_on,
	.pre_cal_cb.do_cal_cb = bt_do_calibration,
	.thermal_qry = btmtk_intcmd_query_thermal,
	.time_change_notify = btmtk_time_change_notify,
};

/* bt_receive_data_cb
 *
 *    Callback function register to BTIF while BTIF receiving data from FW
 *
 * Arguments:
 *     [IN] buf    pointer to incoming data buffer
 *     [IN] count  length of incoming data
 *
 * Return Value:
 *     0 if success, otherwise error code
 *
 */
static int32_t bt_receive_data_cb(uint8_t *buf, uint32_t count)
{
	struct btmtk_btif_dev *cif_dev = (struct btmtk_btif_dev *)g_sbdev->cif_dev;

	cif_dev->psm.sleep_flag = FALSE;
	return btmtk_recv(g_sbdev->hdev, buf, count);
}

/* bt_coredump_cb
 *
 *    coredump API to check bt cr status
 *    Access bgf bus won't hang, so checking conninfra bus
 *
 */
static struct coredump_event_cb bt_coredump_cb =
{
	.reg_readable = conninfra_reg_readable_for_coredump,
	.poll_cpupcr = bt_dump_cpupcr,
};

/*******************************************************************************
*                        bt power throttling feature
********************************************************************************
*/
bool bt_pwrctrl_support(void)
{
	return TRUE;
}

int bt_pwrctrl_level_change_cb(enum conn_pwr_event_type type, void *data);

int bt_pwrctrl_level_change_cb(enum conn_pwr_event_type type, void *data)
{
	struct btmtk_btif_dev *cif_dev = (struct btmtk_btif_dev *)g_sbdev->cif_dev;
	int8_t set_val = cif_dev->dy_pwr.dy_max_dbm;

	BTMTK_INFO("%s", __func__);
	switch(type) {
	case CONN_PWR_EVENT_LEVEL:
		cif_dev->dy_pwr.lp_cur_lv = *((int *) data);
		BTMTK_INFO("%s: lp_cur_bat_lv = %d", __func__, cif_dev->dy_pwr.lp_cur_lv);
		btmtk_inttrx_DynamicAdjustTxPower(HCI_CMD_DY_ADJ_PWR_SET, set_val, NULL, FALSE);
		break;
	case CONN_PWR_EVENT_MAX_TEMP:
		BTMTK_ERR("unsupport now");
		break;
	default:
		BTMTK_ERR("uknown type for power throttling callback");
		break;
	}

	return 0;
}

void bt_pwrctrl_pre_on(void)
{
	struct btmtk_btif_dev *cif_dev = (struct btmtk_btif_dev *)g_sbdev->cif_dev;

	if (!bt_pwrctrl_support())
		return;

	memset(&cif_dev->dy_pwr, 0x00, sizeof(cif_dev->dy_pwr));
	cif_dev->dy_pwr.lp_cur_lv = CONN_PWR_THR_LV_0;
	conn_pwr_drv_pre_on(CONN_PWR_DRV_BT, &cif_dev->dy_pwr.lp_cur_lv);
	BTMTK_INFO("%s: lp_cur_bat_lv = %d", __func__, cif_dev->dy_pwr.lp_cur_lv);
}

void bt_pwrctrl_post_off(void)
{
	if (!bt_pwrctrl_support())
		return;

	conn_pwr_drv_post_off(CONN_PWR_DRV_BT);
}

void bt_pwrctrl_register_evt(void);

void bt_pwrctrl_register_evt(void)
{
	if (!bt_pwrctrl_support())
		return;

	BTMTK_INFO("%s", __func__);
	/* Register callbacks for power throttling feature */
	conn_pwr_register_event_cb(CONN_PWR_DRV_BT, (CONN_PWR_EVENT_CB)bt_pwrctrl_level_change_cb);
}

/*******************************************************************************
*                        B T I F  F U N C T I O N S
********************************************************************************
*/
static void btmtk_btif_enter_deep_idle(struct work_struct *pwork)
{
	int32_t ret = 0;
	struct btmtk_btif_dev *cif_dev = (struct btmtk_btif_dev *)g_sbdev->cif_dev;
	struct btif_deepidle_ctrl *idle_ctrl = &cif_dev->btif_dpidle_ctrl;

	down(&idle_ctrl->sem);
	BTMTK_DBG("idle = [%d]", idle_ctrl->is_dpidle);
	if (idle_ctrl->is_dpidle) {
		ret = mtk_wcn_btif_dpidle_ctrl(g_btif_id, BTIF_DPIDLE_ENABLE);
		bt_release_wake_lock(&cif_dev->psm.wake_lock);
		idle_ctrl->is_dpidle = (ret) ? FALSE : TRUE;

		if (ret)
			BTMTK_ERR("BTIF enter dpidle failed(%d)", ret);
		else
			BTMTK_DBG("BTIF enter dpidle success");
	} else
		BTMTK_DBG("idle is set to false, skip this time");
	up(&idle_ctrl->sem);
}

/* btmtk_btif_dpidle_ctrl
 *
 *
 *     Ask btif to wakeup / sleep
 *
 * Arguments:
 *     enable    0 to wakeup BTIF, sleep otherwise
 *
 * Return Value:
 *     0 if success, otherwise error code
 */
static int32_t btmtk_btif_dpidle_ctrl(u_int8_t enable)
{
	int32_t ret = 0;
	struct btmtk_btif_dev *cif_dev = (struct btmtk_btif_dev *)g_sbdev->cif_dev;
	struct btif_deepidle_ctrl *idle_ctrl = &cif_dev->btif_dpidle_ctrl;
	down(&idle_ctrl->sem);

	if (!g_btif_id) {
		BTMTK_ERR("NULL BTIF ID reference!");
		return -1;
	}

	if(idle_ctrl->task != NULL) {
		BTMTK_DBG("enable = %d", enable);
		/* 1. Remove active timer, and remove a unschedule timer does no harm */
		cancel_delayed_work(&idle_ctrl->work);

		/* 2. Check enable or disable */
		if (!enable) {
			/* disable deep idle, call BTIF api directly */
			bt_hold_wake_lock(&cif_dev->psm.wake_lock);
			ret = mtk_wcn_btif_dpidle_ctrl(g_btif_id, BTIF_DPIDLE_DISABLE);
			idle_ctrl->is_dpidle = (ret) ? TRUE : FALSE;

			if (ret)
				BTMTK_ERR("BTIF exit dpidle failed(%d)", ret);
			else
				BTMTK_DBG("BTIF exit dpidle success");
		} else {
			BTMTK_DBG("create timer for enable deep idle");
			idle_ctrl->is_dpidle = TRUE;
			/* enable deep idle, schedule a timer */
			queue_delayed_work(idle_ctrl->task, &idle_ctrl->work,
						(BTIF_IDLE_WAIT_TIME * HZ) >> 10);
		}
	} else {
		BTMTK_INFO("idle_ctrl->task already cancelled!");
	}

	up(&idle_ctrl->sem);
	return ret;
}

int btmtk_cif_rx_packet_handler(struct hci_dev *hdev, struct sk_buff *skb);

int btmtk_cif_rx_packet_handler(struct hci_dev *hdev, struct sk_buff *skb)
{
	int err = 0;
	err = hci_recv_frame(hdev, skb);
	return err;
}

/* _check_wmt_evt_over_hci
 *
 *    Check incoming event (RX data) if it's a WMT(vendor) event
 *    (won't send to stack)
 *
 * Arguments:
 *    [IN] buffer   - event buffer
 *    [IN] len      - event length
 *    [IN] expected_op - OPCODE that driver is waiting for (calle assigned)
 *    [IN] p_evt_params - event parameter
 *
 * Return Value:
 *    return check
 *    WMT_EVT_SUCCESS - get expected event
 *    WMT_EVT_FAIL    - otherwise
 */
static int32_t _check_wmt_evt_over_hci(
		uint8_t *buffer,
		uint16_t len,
		uint8_t  expected_op,
		struct wmt_pkt_param *p_evt_params)
{
	struct wmt_pkt *p_wmt_evt;
	uint8_t opcode, sub_opcode;
	uint8_t status = 0xFF; /* reserved value for check error */
	uint16_t param_len = 0;

	/* Sanity check */
	if (len < (HCI_EVT_HDR_LEN + WMT_EVT_HDR_LEN)) {
		BTMTK_ERR("incomplete packet len %d for WMT event!", len);
		goto check_error;
	}

	p_wmt_evt = (struct wmt_pkt *)&buffer[WMT_EVT_OFFSET];
	if (p_wmt_evt->hdr.dir != WMT_PKT_DIR_CHIP_TO_HOST) {
		BTMTK_ERR("WMT direction %x error!", p_wmt_evt->hdr.dir);
		goto check_error;
	}

	opcode = p_wmt_evt->hdr.opcode;
	if (opcode != expected_op) {
		BTMTK_ERR("WMT OpCode is unexpected! opcode[0x%02X], expect[0x%02X]", opcode, expected_op);
		goto check_error;
	}

	param_len = (p_wmt_evt->hdr.param_len[1] << 8) | (p_wmt_evt->hdr.param_len[0]);
	/* Sanity check */
	if (!param_len || param_len > sizeof(*p_evt_params) ||
	    len < (HCI_EVT_HDR_LEN + WMT_EVT_HDR_LEN + param_len)) {
		BTMTK_ERR("incomplete packet len %d for WMT event!", len);
		goto check_error;
	}

	switch (opcode) {
	case WMT_OPCODE_FUNC_CTRL:
		if (param_len != sizeof(p_wmt_evt->params.u.func_ctrl_evt)) {
			BTMTK_ERR("unexpected event param len %d for WMT OpCode 0x%x!",
				      param_len, opcode);
			break;
		}
		status = p_wmt_evt->params.u.func_ctrl_evt.status;
		break;

	case WMT_OPCODE_RF_CAL:
		sub_opcode = p_wmt_evt->params.u.rf_cal_evt.subop;

		if (sub_opcode != 0x03) {
			BTMTK_ERR("unexpected subop 0x%x for WMT OpCode 0x%x!",
				      sub_opcode, opcode);
			break;
		}

		if (param_len != sizeof(p_wmt_evt->params.u.rf_cal_evt)) {
			BTMTK_ERR("unexpected event param len %d for WMT OpCode 0x%x!",
				      param_len, opcode);
			break;
		}
		status = p_wmt_evt->params.u.rf_cal_evt.status;
		break;
	case WMT_OPCODE_0XF0:
	case WMT_OPCODE_ANT_EFEM:
		status = 0x00; // todo: need more check?
		break;
	default:
		BTMTK_ERR("unknown WMT OpCode 0x%x!", opcode);
		break;
	}

	if (status != 0xFF) {
		memcpy(p_evt_params, &p_wmt_evt->params, param_len);
		return (status == 0) ? WMT_EVT_SUCCESS : WMT_EVT_FAIL;
	}

check_error:
	return WMT_EVT_INVALID;
}

/* btmtk_dispatch_event
 *
 *    Handler of vendor event
 *
 * Arguments:
 *    [IN] hdev     - hci_device as control structure during BT life cycle
 *    [IN] skb      - packet that carries vendor event
 *
 * Return Value:
 *    return check  - 0 for checking success, -1 otherwise
 *
 */

static int btmtk_dispatch_event(struct sk_buff *skb)
{
	struct btmtk_btif_dev *cif_dev = (struct btmtk_btif_dev *)g_sbdev->cif_dev;
	struct bt_internal_cmd *p_inter_cmd = &cif_dev->internal_cmd;
	uint8_t event_code = skb->data[0];

	BTMTK_DBG("%s: event code=[0x%02x], length = %d", __func__, event_code, skb->len);

	if (event_code == 0xE4) {
		/* WMT event */
		p_inter_cmd->result = _check_wmt_evt_over_hci(skb->data,
					      skb->len,
					      p_inter_cmd->wmt_opcode,
					      &p_inter_cmd->wmt_event_params);

		//p_inter_cmd->result = (ret == WMT_EVT_SUCCESS) ? 1: 0;
	} else if(event_code == 0x0E && skb->len == 10 &&
		  skb->data[3] == 0x91 && skb->data[4] == 0xFD) {
		/* Sepcial case for thermal event, currently FW thermal event
		 * is not a typical WMT event, we have to do it separately
		 */
		if (skb->len > sizeof(p_inter_cmd->wmt_event_params.u))
			return WMT_EVT_INVALID;
		memcpy(&p_inter_cmd->wmt_event_params.u, skb->data, skb->len);
		p_inter_cmd->result = WMT_EVT_SUCCESS;
	} else {
		/* Not WMT event */
		p_inter_cmd->result = WMT_EVT_SKIP;
	}

	//return (p_inter_cmd->result == 1) ? 0 : -1;
	return p_inter_cmd->result;
}

static int btmtk_send_data(struct hci_dev *hdev, const u8 *buf, unsigned int count)
{
	struct sk_buff *skb = NULL;
	struct btmtk_dev *bdev = hci_get_drvdata(hdev);
	struct btmtk_btif_dev *cif_dev = bdev->cif_dev;

	skb = bt_skb_alloc(count, GFP_KERNEL);
	if (!skb)
		return -ENOMEM;
	hci_skb_pkt_type(skb) = buf[0];
	skb_put_data(skb, buf, count);

	skb_queue_tail(&cif_dev->tx_queue, skb);
	wake_up_interruptible(&cif_dev->tx_waitq);

	return count;
}

/* btmtk_wcn_btif_open

 *
 *     Called when line discipline changed to HCI_UART.
 *
 * Arguments:
 *     tty    pointer to tty info structure
 * Return Value:
 *     0 if success, otherwise error code
 */
int32_t btmtk_wcn_btif_open(void)
{
	int32_t ret = 0;
	struct btmtk_btif_dev *cif_dev = (struct btmtk_btif_dev *)g_sbdev->cif_dev;
	struct btif_deepidle_ctrl *idle_ctrl = &cif_dev->btif_dpidle_ctrl;

	/* 1. Open BTIF */
	ret = mtk_wcn_btif_open(BTIF_OWNER_NAME, &g_btif_id);
	if (ret) {
		BTMTK_ERR("BT open BTIF failed(%d)", ret);
		return -1;
	}

	idle_ctrl->is_dpidle = FALSE;
	idle_ctrl->task = create_singlethread_workqueue("dpidle_task");
	if (!idle_ctrl->task){
		btmtk_wcn_btif_close();
		return -ENOMEM;
	}
	INIT_DELAYED_WORK(&idle_ctrl->work, btmtk_btif_enter_deep_idle);

	/* 2. Register rx callback */
	ret = mtk_wcn_btif_rx_cb_register(g_btif_id, bt_receive_data_cb);
	if (ret) {
		BTMTK_ERR("register rx cb to BTIF failed(%d)", ret);
		btmtk_wcn_btif_close();
		return ret;
	}

	g_btif_rxd_thread = mtk_btif_exp_rx_thread_get(g_btif_id);

	/* 3. Enter deeple idle */
	ret = mtk_wcn_btif_dpidle_ctrl(g_btif_id, TRUE);
	if (ret) {
		BTMTK_ERR("BTIF enter dpidle failed(%d)", ret);
		btmtk_wcn_btif_close();
		return ret;
	}

	BTMTK_DBG("BT open BTIF OK");
	return 0;
}

/* btmtk_wcn_btif_close()
 *
 *    Close btif
 *
 * Arguments:
 *     N/A
 *
 * Return Value:
 *     0 if success, otherwise error code
 */
int32_t btmtk_wcn_btif_close(void)
{
	int32_t ret = 0;
	struct btmtk_btif_dev *cif_dev = (struct btmtk_btif_dev *)g_sbdev->cif_dev;

	if (!g_btif_id) {
		BTMTK_ERR("NULL BTIF ID reference!");
		return 0;
	}

	if(cif_dev->btif_dpidle_ctrl.task != NULL) {
		cancel_delayed_work(&cif_dev->btif_dpidle_ctrl.work);
		flush_workqueue(cif_dev->btif_dpidle_ctrl.task);
		down(&cif_dev->btif_dpidle_ctrl.sem);
		destroy_workqueue(cif_dev->btif_dpidle_ctrl.task);
		up(&cif_dev->btif_dpidle_ctrl.sem);
		cif_dev->btif_dpidle_ctrl.task = NULL;
	}

	ret = mtk_wcn_btif_close(g_btif_id);
	g_btif_rxd_thread = NULL;
	kfree_skb(g_sbdev->rx_skb);
	g_sbdev->rx_skb = NULL;
	g_btif_id = 0;
	bt_release_wake_lock(&cif_dev->psm.wake_lock);

	if (ret) {
		BTMTK_ERR("BT close BTIF failed(%d)", ret);
		return -1;
	}
	BTMTK_DBG("BT close BTIF OK");
	return 0;

}

static int btmtk_btif_open(struct hci_dev *hdev)
{
	int ret = 0;
	struct btmtk_btif_dev *cif_dev = (struct btmtk_btif_dev *)g_sbdev->cif_dev;

	bt_hold_wake_lock(&cif_dev->psm.wake_lock);
	ret = btmtk_set_power_on(hdev, FALSE);
	bt_release_wake_lock(&cif_dev->psm.wake_lock);
	return ret;
}

static int btmtk_btif_close(struct hci_dev *hdev)
{
	int ret = 0;
	struct btmtk_btif_dev *cif_dev = (struct btmtk_btif_dev *)g_sbdev->cif_dev;

	bt_hold_wake_lock(&cif_dev->psm.wake_lock);
	ret = btmtk_set_power_off(hdev, FALSE);
	bt_release_wake_lock(&cif_dev->psm.wake_lock);
	return ret;
}

int btmtk_wmt_cmd(struct btmtk_dev *bdev, const u8 *cmd, unsigned int cmd_len)
{
	int ret;

	/* The caller holds internal_cmd_sem and supplies a complete H:4 frame. */
	reinit_completion(&bdev->wmt_done);
	smp_store_release(&bdev->wmt_pending, true);
	ret = btmtk_send_data(bdev->hdev, cmd, cmd_len);
	if (ret >= 0)
		ret = wait_for_completion_timeout(&bdev->wmt_done, 2 * HZ);
	WRITE_ONCE(bdev->wmt_pending, false);
	return ret;
}

static int mt6885_write(struct btmtk_dev *bdev, const struct sk_buff *skb)
{
	struct hci_dev *hdev = bdev->hdev;
	unsigned int sent = 0;
	int ret, retry;

	if (!g_btif_id)
		return -ENODEV;
	for (retry = 0; sent < skb->len && retry < 5; retry++) {
		if (retry)
			usleep_range(USLEEP_5MS_L, USLEEP_5MS_H);
		ret = mtk_wcn_btif_write(g_btif_id, skb->data + sent, skb->len - sent);
		if (ret < 0)
			return ret;
		sent += ret;
	}
	hdev->stat.byte_tx += sent;
	if (sent != skb->len) {
		hdev->stat.err_tx++;
		return -EIO;
	}
	return sent;
}

static void btmtk_btif_internal_trx_work(struct work_struct *work)
{
	struct btmtk_btif_dev *cif_dev = (struct btmtk_btif_dev *)g_sbdev->cif_dev;

	btmtk_send_data(g_sbdev->hdev, cif_dev->internal_trx.buf, cif_dev->internal_trx.buf_len);
	if (!wait_for_completion_timeout(&cif_dev->internal_trx.comp, msecs_to_jiffies(2000)))
		BTMTK_ERR("wait event timeout!");
	BTMTK_INFO("complete");
	WRITE_ONCE(cif_dev->internal_trx.cb, NULL);
}

int btmtk_btif_internal_trx (uint8_t *buf, uint32_t count,
									BT_RX_EVT_HANDLER_CB cb,
									bool send_to_stack,
									bool is_blocking)
{
	struct btmtk_btif_dev *cif_dev = (struct btmtk_btif_dev *)g_sbdev->cif_dev;

	unsigned long flags;

	if (count < HCI_CMD_HDR_LEN || count > sizeof(cif_dev->internal_trx.buf))
		return -EINVAL;
	spin_lock_irqsave(&cif_dev->internal_trx.lock, flags);
	if (cif_dev->internal_trx.cb) {
		spin_unlock_irqrestore(&cif_dev->internal_trx.lock, flags);
		return -EBUSY;
	}
	reinit_completion(&cif_dev->internal_trx.comp);
	cif_dev->internal_trx.opcode = get_unaligned_le16(buf + 1);
	cif_dev->internal_trx.send_to_stack = send_to_stack;
	memcpy(cif_dev->internal_trx.buf, buf, count);
	cif_dev->internal_trx.buf_len = count;
	smp_store_release(&cif_dev->internal_trx.cb, cb);
	spin_unlock_irqrestore(&cif_dev->internal_trx.lock, flags);
	if (is_blocking) {
		btmtk_send_data(g_sbdev->hdev, cif_dev->internal_trx.buf, cif_dev->internal_trx.buf_len);
		if (!wait_for_completion_timeout(&cif_dev->internal_trx.comp, msecs_to_jiffies(2000)))
			BTMTK_ERR("wait event timeout!");
		BTMTK_INFO("complete");
		WRITE_ONCE(cif_dev->internal_trx.cb, NULL);
	} else
		schedule_work(&internal_trx_work);
	return 0;
}

static int btmtk_btif_event_filter(struct btmtk_dev *bdev, struct sk_buff *skb)
{
	struct btmtk_btif_dev *cif_dev = (struct btmtk_btif_dev *)g_sbdev->cif_dev;
	BT_RX_EVT_HANDLER_CB cb;

	if (smp_load_acquire(&bdev->wmt_pending) &&
	    btmtk_dispatch_event(skb) != WMT_EVT_SKIP) {
		complete(&bdev->wmt_done);
		return 1;
	}

	/* handle command complete evt if callback is registered */
	cb = smp_load_acquire(&cif_dev->internal_trx.cb);
	if (cb) {
		if (skb->len >= 5 && skb->data[0] == HCI_EVT_COMPLETE_EVT && \
			cif_dev->internal_trx.opcode == skb->data[3] + (skb->data[4] << 8)) {
			cb(skb->data, (int)skb->len);
			complete(&cif_dev->internal_trx.comp);
			if (!cif_dev->internal_trx.send_to_stack)
				return -1; // do not send to stack
		}
	}

	return 0;
}

/* WMT and HCI share the BTIF H:4 stream, including during precalibration. */
static int mt6885_rx_frame(struct hci_dev *hdev, struct sk_buff *skb)
{
	struct btmtk_dev *bdev = hci_get_drvdata(hdev);

	if (bdev->cif_dev->bt_state == FUNC_ON)
		btmtk_set_sleep(hdev, false);
	if (hci_skb_pkt_type(skb) == HCI_EVENT_PKT &&
	    btmtk_btif_event_filter(bdev, skb)) {
		kfree_skb(skb);
		return 0;
	}
	return hci_recv_frame(hdev, skb);
}

static const struct h4_recv_pkt mt6885_pkts[] = {
	{ H4_RECV_EVENT, .recv = mt6885_rx_frame },
	{ H4_RECV_ACL, .recv = mt6885_rx_frame },
	{ H4_RECV_SCO, .recv = mt6885_rx_frame },
	{ H4_RECV_ISO, .recv = mt6885_rx_frame },
};

static int btmtk_recv(struct hci_dev *hdev, const u8 *data, int count)
{
	struct btmtk_dev *bdev = hci_get_drvdata(hdev);
	struct sk_buff *skb;

	skb = h4_recv_skb(hdev, NULL, NULL, bdev->rx_skb, data, count,
			  mt6885_pkts, ARRAY_SIZE(mt6885_pkts));
	if (IS_ERR(skb)) {
		bdev->rx_skb = NULL;
		hdev->stat.err_rx++;
		return PTR_ERR(skb);
	}
	bdev->rx_skb = skb;
	hdev->stat.byte_rx += count;
	return 0;
}

static int mt6885_send(struct hci_dev *hdev, struct sk_buff *skb)
{
	if (skb_linearize(skb) || skb_cow_head(skb, 1))
		return -ENOMEM;
	*(u8 *)skb_push(skb, 1) = hci_skb_pkt_type(skb);
	skb_queue_tail(&g_btif_dev.tx_queue, skb);
	wake_up_interruptible(&g_btif_dev.tx_waitq);
	return 0;
}

static int mt6885_flush(struct hci_dev *hdev)
{
	skb_queue_purge(&g_btif_dev.tx_queue);
	return 0;
}

/* The OPPO factory record stores the public address in display order. */
static int mt6885_setup(struct hci_dev *hdev)
{
	const struct firmware *fw;
	bdaddr_t addr;
	int ret, i;

	ret = request_firmware_direct(&fw, "mediatek/mt6885/BT_Addr", &hdev->dev);
	if (ret)
		return ret;
	if (fw->size != sizeof(addr)) {
		release_firmware(fw);
		return -EINVAL;
	}
	for (i = 0; i < sizeof(addr); i++)
		addr.b[i] = fw->data[sizeof(addr) - 1 - i];
	release_firmware(fw);
	if (!bacmp(&addr, BDADDR_ANY) || !bacmp(&addr, BDADDR_NONE))
		return -EINVAL;

	ret = __hci_cmd_sync_status(hdev, 0xfc1a, sizeof(addr), &addr, HCI_INIT_TIMEOUT);
	return ret > 0 ? -bt_to_errno(ret) : ret;
}

static void mt6885_release(struct btmtk_btif_dev *cif_dev)
{
	mtk_disp_notifier_unregister(&btmtk_disp_notifier);
	btmtk_pm_notify_unregister();
	cancel_work_sync(&internal_trx_work);
	if (cif_dev->coredump_handle)
		connsys_coredump_deinit(cif_dev->coredump_handle);
	connsys_log_deinit(CONN_DEBUG_TYPE_BT);
	kfree(cif_dev->cal_data.p_cache_buf);
	cif_dev->cal_data.p_cache_buf = NULL;
	bt_psm_deinit(&cif_dev->psm);
	hci_free_dev(g_sbdev->hdev);
	g_sbdev->hdev = NULL;
}

static int btmtk_cif_probe(struct platform_device *pdev)
{
	struct btmtk_btif_dev *cif_dev = &g_btif_dev;
	struct hci_dev *hdev;
	int ret;

	if (!mtk_btif_is_ready())
		return -EPROBE_DEFER;
	if (g_sbdev->hdev)
		return -EBUSY;
	ret = bt_reg_init(pdev);
	if (ret)
		return ret;
	hdev = hci_alloc_dev();
	if (!hdev)
		return -ENOMEM;
	g_sbdev->cif_dev = cif_dev;
	g_sbdev->hdev = hdev;
	cif_dev->pdev = pdev;
	init_completion(&g_sbdev->wmt_done);
	hci_set_drvdata(hdev, g_sbdev);
	SET_HCIDEV_DEV(hdev, &pdev->dev);
	hdev->bus = HCI_UART;
	hdev->open = btmtk_btif_open;
	hdev->close = btmtk_btif_close;
	hdev->flush = mt6885_flush;
	hdev->send = mt6885_send;
	hdev->setup = mt6885_setup;
	hci_set_quirk(hdev, HCI_QUIRK_BROKEN_READ_SYNC_TRAIN_PARAMS);
	hci_set_quirk(hdev, HCI_QUIRK_NON_PERSISTENT_SETUP);

	bt_psm_init(&cif_dev->psm);
	btmtk_reset_init();
	init_waitqueue_head(&cif_dev->tx_waitq);
	connsys_log_init(CONN_DEBUG_TYPE_BT);
	init_completion(&cif_dev->rst_comp);
	init_completion(&cif_dev->internal_trx.comp);
	spin_lock_init(&cif_dev->internal_trx.lock);
	sema_init(&cif_dev->halt_sem, 1);
	sema_init(&cif_dev->internal_cmd_sem, 1);
	sema_init(&cif_dev->btif_dpidle_ctrl.sem, 1);
	skb_queue_head_init(&cif_dev->tx_queue);
	init_waitqueue_head(&cif_dev->rst_onoff_waitq);
	INIT_WORK(&internal_trx_work, btmtk_btif_internal_trx_work);
	cif_dev->coredump_handle = connsys_coredump_init(CONN_DEBUG_TYPE_BT, &bt_coredump_cb);
	cif_dev->blank_state = WMT_PARA_SCREEN_ON;
	mtk_disp_notifier_register("btmtk_disp_notifier", &btmtk_disp_notifier);
	btmtk_pm_notify_register();
	fwp_get_patch_names();
	bt_pwrctrl_register_evt();

	/* Conninfra can initiate calibration as soon as these callbacks exist. */
	ret = conninfra_sub_drv_ops_register(CONNDRV_TYPE_BT, &bt_drv_cbs);
	if (ret)
		goto release;
	ret = hci_register_dev(hdev);
	if (ret < 0) {
		conninfra_sub_drv_ops_unregister(CONNDRV_TYPE_BT);
		goto release;
	}
	dev_info(&pdev->dev, "MT6885 Bluetooth registered as %s\n", hdev->name);
	return 0;
release:
	mt6885_release(cif_dev);
	return ret;
}

static void btmtk_cif_remove(struct platform_device *pdev)
{
	hci_unregister_dev(g_sbdev->hdev);
	conninfra_sub_drv_ops_unregister(CONNDRV_TYPE_BT);
	mt6885_release(g_sbdev->cif_dev);
}

static const struct of_device_id mt6885_bt_match[] = {
	{ .compatible = "mediatek,bt" },
	{}
};

static struct platform_driver mtkbt_btif_driver = {
	.probe = btmtk_cif_probe,
	.remove = btmtk_cif_remove,
	.driver = {
		.name = MTKBT_BTIF_NAME,
		.of_match_table = mt6885_bt_match,
		.suppress_bind_attrs = true,
	},
};

/* Called by the conninfra bring-up worker after its platform probe. */
int mtk_wcn_stpbt_drv_init(void)
{
	return platform_driver_register(&mtkbt_btif_driver);
}

/* bt_tx_wait_for_msg
 *
 *    Check needing action of current bt status to wake up bt thread
 *
 * Arguments:
 *    [IN] bdev     - bt driver control strcuture
 *
 * Return Value:
 *    return check  - 1 for waking up bt thread, 0 otherwise
 *
 */
static u_int8_t bt_tx_wait_for_msg(struct btmtk_dev *bdev)
{
	struct btmtk_btif_dev *cif_dev = (struct btmtk_btif_dev *)g_sbdev->cif_dev;

	/* Ignore other cases for reset situation, and wait for close */
	if (cif_dev->bt_state == RESET_START)
		return kthread_should_stop();
	else {
		BTMTK_DBG("skb [%d], rx_ind [%d], bgf2ap_ind [%d], bt_conn2ap_ind [%d], sleep_flag [%d], wakeup_flag [%d], force_on [%d]",
				skb_queue_empty(&cif_dev->tx_queue), cif_dev->rx_ind,
				cif_dev->bgf2ap_ind, cif_dev->bt_conn2ap_ind,
				cif_dev->psm.sleep_flag,
				cif_dev->psm.wakeup_flag,
				cif_dev->psm.force_on);
		return (!skb_queue_empty(&cif_dev->tx_queue)
			|| cif_dev->rx_ind
			|| cif_dev->bgf2ap_ind
			|| cif_dev->bt_conn2ap_ind
			|| (!cif_dev->psm.force_on && cif_dev->psm.sleep_flag) // only check sleep_flag if force_on is FALSE
			|| cif_dev->psm.wakeup_flag
			|| kthread_should_stop());
	}
}

/* btmtk_tx_thread
 *
 *    Internal bt thread handles driver's TX / wakeup / sleep flow
 *
 * Arguments:
 *    [IN] arg
 *
 * Return Value:
 *    N/A
 *
 */
int32_t btmtk_tx_thread(void * arg)
{
	struct btmtk_dev *bdev = (struct btmtk_dev *)arg;
	struct btmtk_btif_dev *cif_dev = (struct btmtk_btif_dev *)g_sbdev->cif_dev;
	struct bt_psm_ctrl *psm = &cif_dev->psm;
	int32_t sleep_ret = 0, wakeup_ret = 0, ret, ii;
	struct sk_buff *skb;
	int skb_len;
	char state_tag[20] = "";

	BTMTK_INFO("%s start running...", __func__);
	do {
		strscpy(state_tag, (psm->state == PSM_ST_SLEEP ? "[ST_SLEEP]" : "[ST_NORMAL]"), sizeof(state_tag));
		BTMTK_DBG("%s -- wait_event_interruptible", state_tag);
		wait_event_interruptible(cif_dev->tx_waitq, bt_tx_wait_for_msg(bdev));
		BTMTK_DBG("%s -- wakeup", state_tag);
		if (kthread_should_stop()) {
			BTMTK_INFO("%s %s should stop now...", state_tag, __func__);
			if (psm->state == PSM_ST_NORMAL_TR)
				bt_release_wake_lock(&psm->wake_lock);
			break;
		}

		/* handling BUS SW IRQ */
		if (cif_dev->bt_conn2ap_ind && BT_SSPM_TIMER != 0) {
			bt_conn2ap_irq_handler();
			continue;
		}

		/* handling SW IRQ */
		if (cif_dev->bgf2ap_ind) {
			bt_bgf2ap_irq_handler();
			/* reset bgf2ap_ind flag move into bt_bgf2ap_irq_handler */
			continue;
		}

		switch (psm->state) {
		case PSM_ST_SLEEP:
			if (psm->sleep_flag) {
				psm->sleep_flag = FALSE;
				complete(&psm->comp);
				psm->result = sleep_ret;
				continue;
			}
			/*
			 *  TX queue has pending data to send,
			 *    or F/W pull interrupt to indicate there's data to host,
			 *    or there's a explicit wakeup request.
			 *
			 *  All need to execute the Wakeup procedure.
			 */
			btmtk_btif_dpidle_ctrl(FALSE);

			bt_disable_irq(BGF2AP_BTIF_WAKEUP_IRQ);
			wakeup_ret = btmtk_cif_fw_own_clr();
			if (wakeup_ret) {
				/*
				 * Special case handling:
				 * if FW is asserted, FW OWN clr must fail,
				 * so we can assume that FW is asserted from driver view
				 * and trigger reset directly
				 */
				bt_enable_irq(BGF2AP_BTIF_WAKEUP_IRQ);
				btmtk_btif_dpidle_ctrl(TRUE);
				/* check current bt_state to prevent from conflict
				 * resetting b/w subsys reset & whole chip reset
				 */
				if (cif_dev->bt_state == FUNC_ON) {
					BTMTK_ERR("%s FATAL: btmtk_cif_fw_own_clr error!! going to reset", state_tag);
					bt_trigger_reset();
				} else
					BTMTK_WARN("%s bt_state[%d] is not FUNC_ON, skip reset", state_tag, cif_dev->bt_state);
				break;
			} else {
				/* BGFSYS is awake and ready for data transmission */
				psm->state = PSM_ST_NORMAL_TR;
			}
			break;

		case PSM_ST_NORMAL_TR:
			if (psm->wakeup_flag) {
				psm->wakeup_flag = FALSE;
				complete(&psm->comp);
				psm->result = wakeup_ret;
			}

			if (cif_dev->rx_ind) {
				BTMTK_DBG("%s wakeup by BTIF_WAKEUP_IRQ", state_tag);
				/* Just reset the flag, F/W will send data to host after FW own clear */
				cif_dev->rx_ind = FALSE;
			}

			/*
			 *  Dequeue and send TX pending packets to bus
			 */
			 while(!skb_queue_empty(&cif_dev->tx_queue)) {
				skb = skb_dequeue(&cif_dev->tx_queue);
				if(skb == NULL)
					continue;

				/*
				 * make a copy of skb->len ot prevent skb being
				 * free after sending and recv event from FW
				 */
				skb_len = skb->len;
				ret = mt6885_write(bdev, skb);
				kfree_skb(skb);
				if ((ret < 0) || (ret != skb_len)) {
					BTMTK_ERR("%s FATAL: TX packet error!! (%u/%d)", state_tag, skb_len, ret);
					break;
				}

				if (psm->sleep_flag) {
					BTMTK_DBG("%s more data to send and wait for event, ignore sleep", state_tag);
					psm->sleep_flag = FALSE;
				}
			}

			/*
			 *  If Quick PS mode is enabled,
			 *    or there's a explicit sleep request.
			 *
			 *  We need to excecute the Sleep procedure.
			 *
			 *  For performance consideration, donot try to enter sleep during BT func on.
			 *
			 *  [20191108]
			 *  - do not sleep if there's pending cmd waiting for event
			 *  [20191119]
			 *  - add check if btif has pending data
			 */
			if (cif_dev->bt_state == FUNC_ON &&
			   psm->sleep_flag && !psm->force_on) {

				// wait if btif tx is not finish yet
				for (ii = 0; ii < 5; ii++) {
					if (mtk_btif_is_tx_complete(g_btif_id) > 0)
						break;
					else
						usleep_range(USLEEP_1MS_L, USLEEP_1MS_H);
					if (ii == 4)
						BTMTK_INFO("%s mtk_btif_is_tx_complete run 5 times", state_tag);
				}
				// re-run while loop
				if (ii == 5) {
					BTMTK_INFO("%s mtk_btif_is_tx_complete run 5 times", state_tag);
					break;
				}

				sleep_ret = btmtk_cif_fw_own_set();
				if (sleep_ret) {
					if (cif_dev->bt_state == FUNC_ON) {
						BTMTK_ERR("%s FATAL: btmtk_cif_fw_own_set error!! going to reset", state_tag);
						bt_trigger_reset();
					} else
						BTMTK_WARN("%s bt_state [%d] is not FUNC_ON, skip reset", state_tag, cif_dev->bt_state);
					break;
				} else {
					bt_enable_irq(BGF2AP_BTIF_WAKEUP_IRQ);
					btmtk_btif_dpidle_ctrl(TRUE);
					psm->state = PSM_ST_SLEEP;
				}
			}
			break;

		default:
			BTMTK_ERR("FATAL: Unknown state %d!!", psm->state);
			break;
		}
	} while(1);

	return 0;
}
