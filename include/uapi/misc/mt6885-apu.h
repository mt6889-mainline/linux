/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */
#ifndef _UAPI_MISC_MT6885_APU_H
#define _UAPI_MISC_MT6885_APU_H

#include <linux/ioctl.h>
#include <linux/types.h>

/* Native Linux interface. Vendor Android APUSYS ioctls are unsupported. */
#define MT6885_APU_ABI_VERSION		1
#define MT6885_APU_CAP_INFO		0x00000001
#define MT6885_APU_CAP_POWER_TEST	0x00000002
#define MT6885_APU_CAP_INFERENCE		0x00000004
#define MT6885_APU_CAP_HW_REVISION	0x00000008
#define MT6885_APU_CAP_DMA_TEST		0x00000010
#define MT6885_APU_CAP_SELFTEST		0x00000020

struct mt6885_apu_info {
	__u32 abi_version;
	__u32 soc_id;
	/* Command-format version and engine counts come from the device runtime/source. */
	__u32 mdla_version;
	__u32 mdla_cores;
	__u32 vpu_cores;
	__u32 command_bytes;
	/* Engines exposed by this device instance, independent of chip fuses. */
	__u32 mdla_mask;
	__u32 capabilities;
	/* Valid only with MT6885_APU_CAP_HW_REVISION. */
	__u32 hw_revision;
	__u32 reserved[7];
};

struct mt6885_apu_power_test {
	__u32 hw_revision;
	__u32 reserved[3];
};

/* Page-table mapping validation only. No accelerator workload is submitted. */
struct mt6885_apu_dma_test {
	__aligned_u64 iova;
	__u32 bytes;
	__u32 pages;
};

struct mt6885_apu_selftest {
	__aligned_u64 elapsed_ns;
	__u32 completed_id;
	__u32 interrupts;
	__u32 compared_bytes;
	__u32 mismatched_bytes;
	__u32 reserved[2];
};

#define MT6885_APU_GET_INFO \
	_IOR(0xb7, 0, struct mt6885_apu_info)
#define MT6885_APU_POWER_TEST \
	_IOR(0xb7, 1, struct mt6885_apu_power_test)

#define MT6885_APU_DMA_TEST \
	_IOR(0xb7, 2, struct mt6885_apu_dma_test)

#define MT6885_APU_SELFTEST \
	_IOR(0xb7, 3, struct mt6885_apu_selftest)

#define MT6885_APU_SELFTEST_MAXPOWER \
	_IOR(0xb7, 4, struct mt6885_apu_selftest)

#endif /* _UAPI_MISC_MT6885_APU_H */
