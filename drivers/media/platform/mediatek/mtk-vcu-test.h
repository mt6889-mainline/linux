/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MTK_VCU_TEST_H
#define _MTK_VCU_TEST_H

#include <linux/workqueue.h>

struct mtk_vcu_ctx;
struct mtk_vcu_gce_cmds;
void mtk_vcu_test_check_job(const struct mtk_vcu_gce_cmds *cmds);
int mtk_vcu_test_encoder_job(struct mtk_vcu_ctx *ctx);
u32 mtk_vcu_test_format(void);
int mtk_vcu_test_header(struct mtk_vcu_ctx *ctx);

extern struct work_struct mtk_vcu_test_work;

#endif
