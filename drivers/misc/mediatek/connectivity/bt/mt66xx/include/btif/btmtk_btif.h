/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (c) 2019 MediaTek Inc.
 */

#ifndef _BTMTK_BTIF_H_
#define _BTMTK_BTIF_H_

#include <net/bluetooth/bluetooth.h>
#include <linux/suspend.h>
#include <linux/platform_device.h>
#include <linux/interrupt.h>
#include <linux/irqreturn.h>
#include <linux/workqueue.h>
#include <linux/pm_qos.h>

#include "conninfra.h"
#include "conn_power_throttling.h"
#include <linux/string.h>
#include "btmtk_define.h"
#include "btmtk_main.h"

/*******************************************************************************
*                              C O N S T A N T S
********************************************************************************
*/
/* Preamble length for HCI Command:
**      2-bytes for opcode and 1 byte for length
*/
#define HCI_CMD_PREAMBLE_SIZE   3

/* Preamble length for ACL Data:
**      2-byte for Handle and 2 byte for length
*/
#define HCI_ACL_PREAMBLE_SIZE   4

/* Preamble length for SCO Data:
**      2-byte for Handle and 1 byte for length
*/
#define HCI_SCO_PREAMBLE_SIZE   3

/* Preamble length for HCI Event:
**      1-byte for opcode and 1 byte for length
*/
#define HCI_EVT_PREAMBLE_SIZE   2

#define HCI_CMD_HDR_LEN			(HCI_CMD_PREAMBLE_SIZE + 1)
#define HCI_EVT_HDR_LEN			(HCI_EVT_PREAMBLE_SIZE)

/* WMT Event */
#define WMT_EVT_OFFSET			(HCI_EVT_HDR_LEN)
#define WMT_EVT_HDR_LEN			(4)

#define WAKE_LOCK_NAME_SIZE		(16)

#define MT_BGF2AP_BTIF_WAKEUP_IRQ_ID	312 /* temp */
#define MT_BGF2AP_SW_IRQ_ID	271 /* temp */

#define IRQ_NAME_SIZE			(20)
#define MAX_STATE_MONITORS		(2)
#define RING_BUFFER_SIZE		(16384)

/* BT HCI Cmd/Evt */
#define HCI_EVT_COMPLETE_EVT		0x0E
#define HCI_EVT_STATUS_EVT			0x0F
#define HCI_EVT_CC_STATUS_SUCCESS	0x00
#define HCI_CMD_DY_ADJ_PWR_QUERY	0x01
#define HCI_CMD_DY_ADJ_PWR_SET		0x02

/* sleep parameter */
#define USLEEP_1MS_L			(1000)
#define USLEEP_1MS_H			(1100)
#define USLEEP_5MS_L			(5000)
#define USLEEP_5MS_H			(5200)

/* function return value*/
#define RET_PWRON_WHOLE_CHIP_RESET	(99)
#define RET_SWIRQ_ST_FAIL			(-98)

typedef void (*BT_RX_EVENT_CB) (void);
typedef int (*BT_RX_EVT_HANDLER_CB) (uint8_t *buf, int len);

enum wmt_evt_result {
	WMT_EVT_SUCCESS,
	WMT_EVT_FAIL,
	WMT_EVT_INVALID,
	WMT_EVT_SKIP // normal packet, not for wmt cmd
};

typedef enum wmt_pkt_dir {
	WMT_PKT_DIR_HOST_TO_CHIP = 1, /* command */
	WMT_PKT_DIR_CHIP_TO_HOST = 2  /* event */
} WMT_PKT_DIR_T;

typedef enum wmt_opcode {
	WMT_OPCODE_FUNC_CTRL = 0x06,
	WMT_OPCODE_RF_CAL = 0x14,
	WMT_OPCODE_0XF0 = 0xF0,
	WMT_OPCODE_ANT_EFEM = 0x55,
	WMT_OPCODE_MAX
} WMT_OPCODE_T;

enum wmt_blank_state {
	// wmt parameter: 0(screen off) / 1(screen on)
	WMT_PARA_SCREEN_OFF = 0,
	WMT_PARA_SCREEN_ON = 1
};

enum bt_irq_type {
	BGF2AP_BTIF_WAKEUP_IRQ,
	BGF2AP_SW_IRQ,
	BT_CONN2AP_SW_IRQ,
	BGF2AP_IRQ_MAX
};

struct bt_irq_ctrl {
	uint32_t irq_num;
	uint8_t name[IRQ_NAME_SIZE];
	u_int8_t active;
	spinlock_t lock;
	bool wake_enabled;
};

struct btif_deepidle_ctrl {
	struct semaphore sem;
	struct workqueue_struct *task;
	struct delayed_work work;
	u_int8_t is_dpidle;
};

enum bt_reset_level {
	RESET_LEVEL_NONE,
	RESET_LEVEL_0_5,	/* subsys reset */
	RESET_LEVEL_0,		/* whole chip reset */
	RESET_LEVEL_MAX
};

struct bt_wake_lock {
	struct wakeup_source *ws;
	uint8_t name[WAKE_LOCK_NAME_SIZE];
};

enum bt_psm_state {
	PSM_ST_SLEEP,
	PSM_ST_NORMAL_TR,
	PSM_ST_MAX
};

struct bt_psm_ctrl {
	enum bt_psm_state state;
	u_int8_t sleep_flag;  /* sleep notify */
	u_int8_t wakeup_flag; /* wakeup notify */
	struct completion comp; /* request completion */
	u_int8_t result; /* request result */
	struct bt_wake_lock wake_lock;
	u_int8_t force_on;
};

#define BT_BTIF_DUMP_OWN_CR		0x01
#define BT_BTIF_DUMP_REG		0x02
#define BT_BTIF_DUMP_LOG		0x04
#define BT_BTIF_DUMP_DMA		0x08
#define BT_BTIF_DUMP_ALL		0x0F

typedef void (*BT_STATE_CHANGE_CB) (uint8_t state);

struct wmt_pkt_param {
	/* Extensible union */
	union {
		struct {
			uint8_t subsys; /* subsys type:
					 00 - BT
					 01 - FM (obsolete)
					 02 - GPS (obsolete)
					 03 - WIFI (obsolete) */
			uint8_t on; /* 00 - off, 01 - on */
		} func_ctrl_cmd;

		struct {
			uint8_t status;
		} func_ctrl_evt;

		struct {
			uint8_t subop; /* sub operation:
					01 - calibration start (obsolete)
					02 - restore indication (obsolete)
					03 - backup */
		} rf_cal_cmd;

		struct {
			uint8_t status;
			uint8_t subop;
			uint8_t start_addr[4]; /* start address of cal data, little endian */
			uint8_t data_len[2];   /* cal data length, little endian */
			uint8_t ready_addr[4]; /* ready bit address, little endian */
		} rf_cal_evt;

		uint8_t evt_buf[16];
	} u;
};

struct bt_rf_cal_data_backup {
	uint32_t start_addr; /* calibration data start address on sysram */
	uint32_t ready_addr; /* ready bit address on sysram to mark calibration data is ready */
	uint8_t *p_cache_buf; /* buffer to cache the calibration data */
	uint16_t cache_len; /* cached data length */
};

struct bt_ring_buffer_mgmt {
	uint8_t buf[RING_BUFFER_SIZE];
	uint32_t write_idx;
	uint32_t read_idx;
	spinlock_t lock;
};

/*
 * WMT Packet Format
 *
 * NOTICE:
 *   It is recommanded to define each field in bytes, otherwise we should consider the
 *   memory alignment by compiler and use __attribute__((__packed__)) if needed.
 */
struct wmt_pkt_hdr {
	uint8_t dir;
	uint8_t opcode;
	uint8_t param_len[2]; /* 2 bytes length, little endian */
};

struct wmt_pkt {
	struct wmt_pkt_hdr hdr;
	struct wmt_pkt_param params;
};

struct bt_internal_cmd {
	uint8_t waiting_event;
	uint16_t pending_cmd_opcode;
	uint8_t wmt_opcode;
	struct completion comp; /* command completion */
	u_int8_t result; /* command result */
	struct wmt_pkt_param wmt_event_params;
};

struct bt_DyPwr_st {
	int8_t dy_max_dbm;
	int8_t dy_min_dbm;
	int8_t lp_bdy_dbm;
	int8_t fw_sel_dbm;
	BT_RX_EVT_HANDLER_CB cb;
	/* Power Throttling Feature */
	enum conn_pwr_low_battery_level lp_cur_lv;
};

struct internal_trx_st {
	spinlock_t lock;

	BT_RX_EVT_HANDLER_CB cb;
	uint16_t opcode;
	bool send_to_stack;
	uint16_t buf_len;
	uint8_t buf[256];
	struct completion comp;
};

struct btmtk_btif_dev {
	/* BT state machine */
	u_int8_t			bt_state;

	/* Power state */
	struct bt_psm_ctrl	psm;

	/* Reset relative */
	struct completion	rst_comp;
	enum bt_reset_level	rst_level;
	u_int8_t		rst_count;
	u_int8_t		rst_flag;
	wait_queue_head_t	rst_onoff_waitq;

	u_int8_t		do_recal;
	u_int8_t		bt_precal_state;
	struct bt_rf_cal_data_backup cal_data;

	/* thread */
	struct task_struct	*tx_thread;
	wait_queue_head_t	tx_waitq;

	/* Tx quque */
	struct sk_buff_head	tx_queue;

	u_int8_t		rx_ind; /* RX indication from Firmware */
	u_int8_t		bgf2ap_ind; /* FW log / reset indication */
	u_int8_t		bt_conn2ap_ind; /* BGF bus hang indication */

	/* context for current pending command */
	struct bt_internal_cmd	internal_cmd;
	/* For internal command (generated in driver) handling */
	u_int8_t		event_intercept;

	/* cif info */
	struct platform_device	*pdev;

	/* coredump handle */
	void			*coredump_handle;

	/* state change callback */
	BT_STATE_CHANGE_CB	state_change_cb[MAX_STATE_MONITORS];

	/* call back to notify upper layer RX data is available */
	BT_RX_EVENT_CB		rx_event_cb;

	/* initernal trx function: send particular command,
	get command complete event and run callback function */
	struct internal_trx_st internal_trx;

	/* DynamicAdjustTxPower function*/
	struct bt_DyPwr_st dy_pwr;

	/* sempaphore to control close */
	struct semaphore halt_sem;
	struct semaphore internal_cmd_sem;

	/* blank status */
	int32_t		blank_state;

	/* btif deep idle ctrl */
	struct btif_deepidle_ctrl btif_dpidle_ctrl;

};

#define BTMTK_GET_DEV(bdev) (&bdev->pdev->dev)

/* IRQ APIs */
int bt_request_irq(enum bt_irq_type irq_type);
void bt_enable_irq(enum bt_irq_type irq_type);
void bt_disable_irq(enum bt_irq_type irq_type);
void bt_free_irq(enum bt_irq_type irq_type);
void bt_trigger_reset(void);
int bt_chip_reset_flow(enum bt_reset_level rst_level,
			     enum consys_drv_type drv,
			     char *reason);
void bt_bgf2ap_irq_handler(void);
void bt_conn2ap_irq_handler(void);

/* external functions */
int BT_init(void);
void BT_exit(void);
int32_t btmtk_wcn_btif_open(void);
int32_t btmtk_wcn_btif_close(void);
int32_t btmtk_tx_thread(void * arg);
void btmtk_cif_dump_fw_no_rsp(unsigned int flag);
void btmtk_cif_dump_rxd_backtrace(void);
void btmtk_reset_init(void);
void bt_notify_state(void);
int32_t btmtk_intcmd_query_thermal(void);

static inline void bt_wake_lock_init(struct bt_wake_lock *plock)
{
	if (plock) {
		plock->ws = wakeup_source_register(NULL, plock->name);
		if (!plock->ws)
			BTMTK_ERR("ERROR NO MEM");
	}
}

static inline void bt_wake_lock_deinit(struct bt_wake_lock *plock)
{
	if (plock && plock->ws) {
		wakeup_source_unregister(plock->ws);
	}
}

static inline void bt_hold_wake_lock(struct bt_wake_lock *plock)
{
	/* Bluetooth: see osal_wake_lock() - stay quiet while the system suspends */
	if (pm_suspend_target_state != PM_SUSPEND_ON)
		return;
	if (plock && plock->ws) {
		__pm_stay_awake(plock->ws);
	}
}

static inline void bt_hold_wake_lock_timeout(struct bt_wake_lock *plock, uint32_t ms)
{
	/* Bluetooth: see osal_wake_lock() - stay quiet while the system suspends */
	if (pm_suspend_target_state != PM_SUSPEND_ON)
		return;
	if (plock && plock->ws) {
		__pm_wakeup_event(plock->ws, ms);
	}
}

static inline void bt_release_wake_lock(struct bt_wake_lock *plock)
{
	if (plock && plock->ws) {
		__pm_relax(plock->ws);
	}
}

static inline void bt_psm_init(struct bt_psm_ctrl *psm)
{
	init_completion(&psm->comp);
	memcpy(psm->wake_lock.name, "bt_psm", 6);
	psm->wake_lock.name[6] = '\0';
	bt_wake_lock_init(&psm->wake_lock);
}

static inline void bt_psm_deinit(struct bt_psm_ctrl *psm)
{
	bt_wake_lock_deinit(&psm->wake_lock);
}

/**
 * Send cmd dispatch evt
 */
#define HCI_EV_VENDOR			0xff

int32_t btmtk_set_power_on(struct hci_dev *hdev, u_int8_t for_precal);
int32_t btmtk_set_power_off(struct hci_dev *hdev, u_int8_t for_precal);
int btmtk_btif_internal_trx (uint8_t *buf, uint32_t count, BT_RX_EVT_HANDLER_CB cb, bool send_to_stack, bool is_blocking);
int btmtk_inttrx_DynamicAdjustTxPower_cb(uint8_t *buf, int len);
int btmtk_inttrx_DynamicAdjustTxPower(uint8_t mode, int8_t set_val, BT_RX_EVT_HANDLER_CB cb, bool is_blocking);
int32_t btmtk_intcmd_wmt_calibration(struct hci_dev *hdev);
int32_t btmtk_intcmd_wmt_blank_status(struct hci_dev *hdev, int32_t blank);
int32_t btmtk_intcmd_wmt_utc_sync(void);
bool bt_pwrctrl_support(void);
void bt_pwrctrl_pre_on(void);
void bt_pwrctrl_post_off(void);
#endif
