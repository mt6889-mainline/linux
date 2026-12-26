/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
/* Based on MediaTek's MT6885 mtk_vcu_controls.h, Copyright (c) 2019 MediaTek Inc. */
#ifndef _UAPI_LINUX_MTK_VCU_GCE_H
#define _UAPI_LINUX_MTK_VCU_GCE_H

#include <linux/mtk-vcu.h>

/* Fixed ARM32 daemon ABI. The commands are requests, never raw GCE instructions. */
#define MTK_VCU_GCE_MAX_CMDS 2048

struct mtk_vcu_gce_cmds {
	__u8 cmd[MTK_VCU_GCE_MAX_CMDS];
	__aligned_u64 addr[MTK_VCU_GCE_MAX_CMDS];
	__aligned_u64 data[MTK_VCU_GCE_MAX_CMDS];
	__u32 mask[MTK_VCU_GCE_MAX_CMDS];
	__u32 dma_offset[MTK_VCU_GCE_MAX_CMDS];
	__u32 dma_size[MTK_VCU_GCE_MAX_CMDS];
	__u32 count;
	__u32 reserved;
};

struct mtk_vcu_gce_submit {
	__aligned_u64 commands;
	__aligned_u64 handle;
	__u32 order;
	__u32 codec;
	__u32 core;
	__u32 secure;
};

struct mtk_vcu_gce_wait {
	__aligned_u64 handle;
	__u32 order;
	__u32 codec;
};

/* The legacy pa field now selects an owner-scoped scratch page. */
#define MTK_VCU_SCRATCH_BASE	0x40000000ULL
#define MTK_VCU_SCRATCH_END	0x50000000ULL
#define MTK_VCU_PA_BASE		0x800000000ULL

#define MTK_VCU_PA_ALLOC	_IOWR('v', 6, struct mtk_vcu_memory)
#define MTK_VCU_PA_FREE		_IOWR('v', 7, struct mtk_vcu_memory)
#define MTK_VCU_GCE_FLUSH	_IOW('v', 8, struct mtk_vcu_gce_submit)
#define MTK_VCU_GCE_WAIT	_IOW('v', 9, struct mtk_vcu_gce_wait)

#endif
