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

/* The original va field is a round-tripped allocation tag, never an address. */
struct mtk_vcu_memory {
	__aligned_u64 iova;
	__u32 len;
	__u32 reserved;
	__aligned_u64 pa;
	__aligned_u64 tag;
};

#define MTK_VCU_MVA_ALLOC	_IOWR('v', 1, struct mtk_vcu_memory)
#define MTK_VCU_MVA_FREE	_IOWR('v', 2, struct mtk_vcu_memory)
#define MTK_VCU_CACHE_FLUSH_ALL	_IOWR('v', 3, struct mtk_vcu_memory)
#define MTK_VCU_CACHE_FLUSH	_IOWR('v', 4, struct mtk_vcu_memory)
#define MTK_VCU_CACHE_INVALIDATE _IOWR('v', 5, struct mtk_vcu_memory)
#define MTK_VCU_MVA_BASE	0x200000000ULL
#define MTK_VCU_MVA_CACHED	0x400000000ULL

#define MTK_VCU_SET_OBJECT	_IOW('v', 0, struct mtk_vcu_message)
#define MTK_VCU_GET_OBJECT	_IOWR('v', 10, struct mtk_vcu_message)
#define MTK_VCU_GET_LOG_OBJECT	_IOW('v', 11, __u8[1024])

/* Optional session self-test. Register one existing VCU work buffer per role
 * before starting the service. The fd is local to the service process.
 */
struct mtk_vcu_test_buffer {
	struct mtk_vcu_memory mem;
	__s32 fd;
	__u32 role;
	__u32 bytesused;
	/* Input only. Zero selects the original H.264 test. */
	__u32 fourcc;
};

#define MTK_VCU_TEST_INPUT	0
#define MTK_VCU_TEST_OUTPUT	1
#define MTK_VCU_TEST_LUMA	2
#define MTK_VCU_TEST_CHROMA	3
#define MTK_VCU_TEST_BUFFER	_IOW('v', 12, struct mtk_vcu_test_buffer)

/* The daemon maps the same memory twice during shared section relocation. */
#define MTK_VCU_SHMEM_ALLOC	0x80000000U
#define MTK_VCU_SHMEM_COMMIT	0x88000000U
#define MTK_VCU_SHMEM_SIZE	0x80000U

#endif
