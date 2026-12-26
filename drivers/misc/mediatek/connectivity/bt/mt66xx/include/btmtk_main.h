/* SPDX-License-Identifier: GPL-2.0 */
#ifndef __BTMTK_MAIN_H__
#define __BTMTK_MAIN_H__

#include "btmtk_define.h"

enum bt_state {
	FUNC_OFF,
	TURNING_ON,
	PRE_ON_AFTER_CAL,
	FUNC_ON,
	RESET_START,
	RESET_END,
};

struct btmtk_dev {
	struct hci_dev *hdev;
	struct btmtk_btif_dev *cif_dev;
	struct sk_buff *rx_skb;
	struct completion wmt_done;
	bool wmt_pending;
};

int btmtk_wmt_cmd(struct btmtk_dev *bdev, const u8 *cmd, unsigned int cmd_len);
int btmtk_set_sleep(struct hci_dev *hdev, u8 need_wait);
int bgfsys_bt_patch_dl(void);
#endif
