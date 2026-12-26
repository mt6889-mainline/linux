/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
/* Based on MediaTek's MT6885 mtk_vcu_controls.h, Copyright (c) 2019 MediaTek Inc. */
#ifndef _UAPI_LINUX_MTK_VCU_H
#define _UAPI_LINUX_MTK_VCU_H

#include <linux/ioctl.h>
#include <linux/types.h>

/* Both the arm32 service and arm64 kernel use fixed-size message records. */
struct mtk_vcu_message {
	__s32 id;
	__u32 len;
	__u8 data[80];
};

#define MTK_VCU_SET_OBJECT	_IOW('v', 0, struct mtk_vcu_message)
#define MTK_VCU_GET_OBJECT	_IOWR('v', 10, struct mtk_vcu_message)
#define MTK_VCU_GET_LOG_OBJECT	_IOW('v', 11, __u8[1024])

/* The daemon maps the same memory twice during shared section relocation. */
#define MTK_VCU_SHMEM_ALLOC	0x80000000U
#define MTK_VCU_SHMEM_COMMIT	0x88000000U
#define MTK_VCU_SHMEM_SIZE	0x80000U

#endif
