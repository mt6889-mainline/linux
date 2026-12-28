/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MTK_VCU_DMA_H
#define _MTK_VCU_DMA_H

#include <linux/types.h>

struct file;
struct mtk_vcu_memory;
struct vm_area_struct;

int mtk_vcu_dma_ioctl(struct file *file, unsigned int cmd, void __user *arg);
int mtk_vcu_dma_mmap(struct file *file, struct vm_area_struct *vma);
int mtk_vcu_dma_check(struct file *file, const struct mtk_vcu_memory *mem,
		      void *prefix, size_t len);
void mtk_vcu_dma_release(struct file *file);

#endif
