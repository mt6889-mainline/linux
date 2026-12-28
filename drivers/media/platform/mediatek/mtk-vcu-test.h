/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MTK_VCU_TEST_H
#define _MTK_VCU_TEST_H

#include <linux/workqueue.h>

struct mtk_vcu_ctx;
int mtk_vcu_test_header(struct mtk_vcu_ctx *ctx);

extern struct work_struct mtk_vcu_test_work;

#endif
