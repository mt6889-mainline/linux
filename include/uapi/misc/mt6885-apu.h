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
#define MT6885_APU_CAP_FIXED_MODEL	0x00000040
#define MT6885_APU_CAP_DEPTHWISE		0x00000080
#define MT6885_APU_CAP_POINTWISE		0x00000100
#define MT6885_APU_CAP_CONVOLUTION	0x00000200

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

/* These IDs select complete digest-checked device-owned images. */
#define MT6885_APU_MODEL_PORTRAIT	1
#define MT6885_APU_MODEL_LANDSCAPE	2
#define MT6885_APU_MODEL_INPUT_BYTES	262144
#define MT6885_APU_MODEL_OUTPUT_BYTES	237600

/*
 * Synchronous fixed-model execution, requiring CAP_SYS_ADMIN.
 * Input and output contain raw tensor bytes, with explicit input padding.
 * flags, elapsed_ns, completed_id, interrupts and reserved must start at zero.
 * No command buffers, addresses or user DMA mappings are accepted.
 */
struct mt6885_apu_model_run {
	__u32 model_id;
	__u32 flags;
	__aligned_u64 input;
	__aligned_u64 output;
	__u32 input_bytes;
	__u32 output_bytes;
	__aligned_u64 elapsed_ns;
	__u32 completed_id;
	__u32 interrupts;
	__u32 reserved[4];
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

#define MT6885_APU_RUN_FIXED_MODEL \
	_IOWR(0xb7, 5, struct mt6885_apu_model_run)

/*
 * /dev/apuvpu synchronous Y8 2-by-2 averaging/downsampling, CAP_SYS_ADMIN.
 * Input width and height must be even, in [2, 64]. Strides are in bytes.
 * Each buffer is bounded to 4096 bytes and its length must equal stride*rows.
 * Output dimensions are width/2 and height/2. Output padding is zero-filled.
 * flags, elapsed_ns, compared_pixels and reserved must start at zero.
 * The fixed firmware is supplied through the Linux firmware loader.
 */
struct mt6885_vpu_image {
	__u32 abi_version;
	__u32 flags;
	__aligned_u64 input;
	__aligned_u64 output;
	__aligned_u64 elapsed_ns;
	__u32 width;
	__u32 height;
	__u32 input_stride;
	__u32 output_stride;
	__u32 input_bytes;
	__u32 output_bytes;
	__u32 compared_pixels;
	__u32 reserved;
};

#define MT6885_VPU_DOWNSAMPLE_Y8 \
	_IOWR(0xb7, 6, struct mt6885_vpu_image)

#define MT6885_VPU_MAX_BATCH 16

/*
 * Run 1..MT6885_VPU_MAX_BATCH images in one firmware/power session.
 * images points to count mt6885_vpu_image records, each validated as above.
 * All inputs are staged before hardware starts. Output records and buffers
 * are copied back only after every operation and runtime suspend succeed.
 * A copy_to_user failure can leave partial output and returns EFAULT.
 * elapsed_ns is the sum of processing callback times, excluding startup.
 * elapsed_ns, compared_pixels, flags and reserved must start at zero.
 */
struct mt6885_vpu_image_batch {
	__u32 abi_version;
	__u32 count;
	__aligned_u64 images;
	__aligned_u64 elapsed_ns;
	__u32 compared_pixels;
	__u32 flags;
	__u32 reserved[8];
};

#define MT6885_VPU_DOWNSAMPLE_Y8_BATCH \
	_IOWR(0xb7, 7, struct mt6885_vpu_image_batch)

/*
 * Larger single-image variant using the same 64-byte record and Y8 operation.
 * Input dimensions are even, in [2, 1024]. Input/output strides are bounded
 * to 2048/1024 bytes, and each complete buffer is bounded to 1 MiB.
 * Requires the verified packed image firmware and the 208 MHz clock profile.
 * The original small-image and batch limits remain unchanged.
 */
#define MT6885_VPU_DOWNSAMPLE_Y8_LARGE \
	_IOWR(0xb7, 8, struct mt6885_vpu_image)

#define MT6885_APU_DEPTHWISE_INPUT_BYTES 528192
#define MT6885_APU_DEPTHWISE_WEIGHT_BYTES 1536
#define MT6885_APU_DEPTHWISE_BIAS_BYTES 128
#define MT6885_APU_DEPTHWISE_OUTPUT_BYTES 31744

/*
 * /dev/apusys synchronous unsigned-byte depthwise convolution, CAP_SYS_ADMIN.
 * Fixed NHWC input [1,126,131,32], kernel [6,7,32], stride 4, no spatial padding,
 * output [1,31,32,32]. Weights hold 1344 channel-interleaved coefficients and
 * 192 zero padding bytes. Bias holds 32 little-endian signed words, each in
 * [-16777216,16777215], including any caller-supplied input-zero correction.
 * The input zero point selects the command mode. It is not subtracted again
 * by the kernel reference. Bias must include the required correction.
 * Positive multiplier is Q31, shift is 0..31, zero points are 0..255.
 * Multiply rounds ties toward positive infinity. The following right shift
 * rounds ties away from zero. Add output zero point and saturate to [0,255].
 * flags, elapsed_ns, compared_bytes and reserved must start at zero.
 * Output is CPU-verified before copy-out. Input/output may overlap.
 * A copy-out failure may leave partial buffers and returns EFAULT.
 * Completion failure retains DMA backing and power until reboot.
 * No command buffers, DMA addresses or user mappings are accepted.
 */
struct mt6885_apu_depthwise {
	__u32 abi_version;
	__u32 flags;
	__aligned_u64 input;
	__aligned_u64 weights;
	__aligned_u64 bias;
	__aligned_u64 output;
	__aligned_u64 elapsed_ns;
	__u32 multiplier;
	__u32 shift;
	__u32 output_zero_point;
	__u32 input_zero_point;
	__u32 compared_bytes;
	__u32 reserved[7];
};

#define MT6885_APU_DEPTHWISE_6X7 \
	_IOWR(0xb7, 9, struct mt6885_apu_depthwise)

#define MT6885_APU_POINTWISE_INPUT_BYTES 262144
#define MT6885_APU_POINTWISE_WEIGHT_BYTES 1536
#define MT6885_APU_POINTWISE_BIAS_BYTES 384
#define MT6885_APU_POINTWISE_OUTPUT_BYTES 1572864

/*
 * /dev/apusys synchronous unsigned-byte 1-by-1 convolution, CAP_SYS_ADMIN.
 * Fixed NHWC input [1,128,128,16], OHWI weights [96,1,1,16], stride one,
 * no spatial padding, NHWC output [1,128,128,96]. Weights are ordinary OHWI
 * bytes without hardware packing or padding. Bias holds 96 little-endian
 * signed words in [-16777216,16777215], including input-zero correction.
 * Accumulate bias + sum(input * (weight - weight_zero_point)). Input zero
 * point selects the hardware mode and is not subtracted a second time.
 * Positive multiplier is Q31, shift is 0..31, all zero points are 0..255.
 * Rounding, saturation, copy-out and uncertain-completion behavior match
 * MT6885_APU_DEPTHWISE_6X7. Output is CPU-verified before copy-out.
 * flags, elapsed_ns, compared_bytes and reserved must start at zero.
 * No caller command buffers, DMA addresses or mappings are accepted.
 */
struct mt6885_apu_pointwise {
	__u32 abi_version;
	__u32 flags;
	__aligned_u64 input;
	__aligned_u64 weights;
	__aligned_u64 bias;
	__aligned_u64 output;
	__aligned_u64 elapsed_ns;
	__u32 multiplier;
	__u32 shift;
	__u32 output_zero_point;
	__u32 input_zero_point;
	__u32 weight_zero_point;
	__u32 compared_bytes;
	__u32 reserved[6];
};

#define MT6885_APU_POINTWISE_1X1 \
	_IOWR(0xb7, 10, struct mt6885_apu_pointwise)

#define MT6885_APU_CONVOLUTION_INPUT_BYTES 196608
#define MT6885_APU_CONVOLUTION_WEIGHT_BYTES 864
#define MT6885_APU_CONVOLUTION_BIAS_BYTES 128
#define MT6885_APU_CONVOLUTION_OUTPUT_BYTES 524288

/*
 * Synchronous unsigned-byte 3-by-3 convolution, requiring CAP_SYS_ADMIN.
 * Dense NHWC [1,256,256,3] input, ordinary OHWI [32,3,3,3] weights,
 * stride two, padding top/left zero and bottom/right one. Dense NHWC
 * [1,128,128,32] output. Input and weight zero points must be 128 and 139.
 * Padding supplies the input zero point. Bias holds signed 25-bit values
 * including input-zero correction. Scalar multiplier, shift, output zero,
 * rounding and saturation follow MT6885_APU_POINTWISE_1X1.
 * The driver supplies channel padding and compressed coefficient storage.
 * All output bytes and every byte outside the DMA output are CPU-checked.
 * flags, elapsed_ns, compared_bytes and reserved must start at zero.
 * Input/output may overlap. Copy-out failure may leave partial buffers.
 * Completion failure retains DMA backing and power until reboot.
 * No caller command buffers, DMA addresses or user mappings are accepted.
 */
struct mt6885_apu_convolution {
	__u32 abi_version;
	__u32 flags;
	__aligned_u64 input;
	__aligned_u64 weights;
	__aligned_u64 bias;
	__aligned_u64 output;
	__aligned_u64 elapsed_ns;
	__u32 multiplier;
	__u32 shift;
	__u32 output_zero_point;
	__u32 input_zero_point;
	__u32 weight_zero_point;
	__u32 compared_bytes;
	__u32 reserved[6];
};

#define MT6885_APU_CONVOLUTION_3X3 \
	_IOWR(0xb7, 11, struct mt6885_apu_convolution)

#endif /* _UAPI_MISC_MT6885_APU_H */
