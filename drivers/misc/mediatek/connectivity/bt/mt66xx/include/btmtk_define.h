/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (c) 2019 MediaTek Inc.
 */

#ifndef __BTMTK_DEFINE_H__
#define __BTMTK_DEFINE_H__

#include <linux/version.h>
#include <linux/firmware.h>
#include <linux/slab.h>
#include <linux/module.h>

#include <net/bluetooth/bluetooth.h>
#include <net/bluetooth/hci_core.h>

#include <linux/unaligned.h>

#ifndef TRUE
#define TRUE true
#define FALSE false
#endif

#define BTMTK_ERR(fmt, ...) pr_err("mt6885-bt: " fmt "\n", ##__VA_ARGS__)
#define BTMTK_WARN(fmt, ...) pr_warn("mt6885-bt: " fmt "\n", ##__VA_ARGS__)
#define BTMTK_INFO(fmt, ...) pr_debug("mt6885-bt: " fmt "\n", ##__VA_ARGS__)
#define BTMTK_DBG(fmt, ...) pr_debug("mt6885-bt: " fmt "\n", ##__VA_ARGS__)

#endif
