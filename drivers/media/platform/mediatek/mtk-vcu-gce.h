/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MTK_VCU_GCE_H
#define _MTK_VCU_GCE_H

#include <linux/types.h>
#include <uapi/linux/mtk-vcu-gce.h>

struct file;
struct vm_area_struct;

int mtk_vcu_gce_ioctl(struct file *file, unsigned int cmd, void __user *arg);
int mtk_vcu_gce_mmap(struct file *file, struct vm_area_struct *vma);
void mtk_vcu_gce_release(struct file *file);

#endif
