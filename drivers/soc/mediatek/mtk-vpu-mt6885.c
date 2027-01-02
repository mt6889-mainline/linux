// SPDX-License-Identifier: GPL-2.0-only
/* Bounded firmware boot diagnostic for the MT6885 APU Xtensa VPUs. */

#include <crypto/sha2.h>
#include <linux/arm-smccc.h>
#include <linux/capability.h>
#include <linux/clk.h>
#include <linux/completion.h>
#include <linux/compat.h>
#include <linux/debugfs.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/firmware.h>
#include <linux/interrupt.h>
#include <linux/iommu.h>
#include <linux/iopoll.h>
#include <linux/ktime.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/miscdevice.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/property.h>
#include <linux/regmap.h>
#include <linux/seq_file.h>
#include <linux/sizes.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <uapi/misc/mt6885-apu.h>

#define VPU_CLOCK_CLEAR 0x108
#define VPU_RESET 0x10c
#define VPU_INTERRUPT 0x200
#define VPU_HOST_INTERRUPT 0x204
#define VPU_INFO(_n) (0x250 + (_n) * 4)
#define VPU_RESET_VECTOR 0x2f8
#define VPU_CONTROL 0x910
#define VPU_DEFAULT0 0x93c
#define VPU_DEFAULT1 0x940
#define VPU_INBOX_MASK 0x0a4
#define VPU_STALL BIT(23)
#define VPU_READY BIT(16)
#define VPU_CHECK_STATE 0x100
#define VPU_ADDRESS(_core) (0x37da00000ULL + (u64)(_core) * 0x900000)
#define VPU_BOOT_BYTES SZ_4M
#define VPU_PROGRAM_BYTES (VPU_BOOT_BYTES + SZ_64K)
#define VPU_LOCAL_BYTES SZ_4K
#define VPU_WORK_BYTES 0x12000
#define VPU_WORK_OFFSET (VPU_PROGRAM_BYTES + VPU_LOCAL_BYTES)
#define VPU_ALGORITHM_OFFSET (VPU_WORK_OFFSET + VPU_WORK_BYTES)
#define VPU_IO_OFFSET (VPU_ALGORITHM_OFFSET + SZ_256K)
#define VPU_ALLOCATION (VPU_IO_OFFSET + SZ_16K)
#define VPU_FIRMWARE_BYTES (VPU_BOOT_BYTES + VPU_LOCAL_BYTES)
#define VPU_ALGORITHM_BYTES 169411
#define VPU_HOST_VERSION 0x18070300
#define VPU_REVISER_SMC 0xc200051e

static bool verbose;
module_param(verbose, bool, 0600);
MODULE_PARM_DESC(verbose, "Enable bounded VPU firmware control, context, info and debug logs");

static bool packed_images;
module_param(packed_images, bool, 0600);
MODULE_PARM_DESC(packed_images, "Use the verified packed-integer Y8 image firmware");

struct mt6885_vpu {
	struct device *dev;
	u32 core_id;
	u64 address;
	struct miscdevice misc;
	struct regmap *config;
	struct clk_bulk_data *clocks;
	int num_clocks;
	int irq;
	struct completion ready;
	/* Serialize boot tests, mappings and their runtime power references. */
	struct mutex lock;
	u32 expected_state;
	u32 state;
	u32 status;
	u32 interrupts;
	u32 context_interrupts;
	bool faulted;
	void *retained_buffer;
};

static irqreturn_t mt6885_vpu_interrupt(int irq, void *data)
{
	struct mt6885_vpu *vpu = data;
	u32 state, status;
	int ret;

	ret = regmap_read(vpu->config, VPU_INFO(17), &state);
	if (ret)
		return IRQ_NONE;
	ret = regmap_read(vpu->config, VPU_INFO(0), &status);
	if (ret)
		return IRQ_NONE;
	regmap_write(vpu->config, VPU_INFO(17), 0);
	regmap_write(vpu->config, VPU_INTERRUPT, 1);
	vpu->interrupts++;
	/* D2D may unlock the XOS context before its final completion. */
	if (vpu->expected_state == BIT(19) && state == (BIT(21) | VPU_CHECK_STATE) &&
	    (status & 0xff) == 1)
		vpu->context_interrupts++;
	vpu->state = state;
	vpu->status = status;
	if ((state & 0xffff) == VPU_CHECK_STATE &&
	    ((state & vpu->expected_state) || (status & 0xff) == 8))
		complete(&vpu->ready);
	return IRQ_HANDLED;
}

static int mt6885_vpu_context(struct mt6885_vpu *vpu)
{
	u32 offset = 0x310 + vpu->core_id * sizeof(u32);
	u32 boundary = U32_MAX & ~(0xcU << (vpu->core_id * 4));
	struct arm_smccc_res res;

	arm_smccc_smc(VPU_REVISER_SMC, 7, 0, 0, 0, 0, 0, 0, &res);
	if (res.a0)
		return -EIO;
	/* Preserve all other engine boundaries while selecting boundary three. */
	arm_smccc_smc(VPU_REVISER_SMC, 0, U32_MAX, boundary,
		      U32_MAX, 0, 0, 0, &res);
	if (res.a0)
		return -EIO;
	arm_smccc_smc(VPU_REVISER_SMC, 5, offset, 0, 0, 0, 0, 0, &res);
	if (res.a0)
		return -EIO;
	arm_smccc_smc(VPU_REVISER_SMC, 2, offset, 0, 0, 0, 0, 0, &res);
	if (res.a0 || (res.a1 & (GENMASK(25, 21) | GENMASK(1, 0))) != 3)
		return -EIO;
	return 0;
}

static bool mt6885_vpu_code_reserved(struct mt6885_vpu *vpu)
{
	struct iommu_resv_region *region;
	LIST_HEAD(regions);
	bool reserved = false;

	iommu_get_resv_regions(vpu->dev, &regions);
	list_for_each_entry(region, &regions, list) {
		if (region->type == IOMMU_RESV_RESERVED && region->start <= vpu->address &&
		    region->start + region->length >= vpu->address + VPU_PROGRAM_BYTES) {
			reserved = true;
			break;
		}
	}
	iommu_put_resv_regions(vpu->dev, &regions);
	return reserved;
}

static int mt6885_vpu_alias(struct mt6885_vpu *vpu, struct iommu_domain *domain,
			    dma_addr_t dma, size_t *mapped)
{
	int ret;

	/* The general-data DMA allocator reserves the complete VPU-code region. */
	for (size_t offset = 0; offset < VPU_PROGRAM_BYTES; offset += PAGE_SIZE) {
		phys_addr_t physical = iommu_iova_to_phys(domain, dma + offset);

		if (!physical || iommu_iova_to_phys(domain, vpu->address + offset))
			return -EBUSY;
		ret = iommu_map(domain, vpu->address + offset, physical, PAGE_SIZE,
				IOMMU_READ | IOMMU_WRITE, GFP_KERNEL);
		if (ret)
			return ret;
		*mapped += PAGE_SIZE;
	}
	return 0;
}

static int mt6885_vpu_configure(struct mt6885_vpu *vpu, dma_addr_t dma)
{
	struct regmap *map = vpu->config;
	int ret;

	ret = regmap_write(map, VPU_CLOCK_CLEAR, GENMASK(2, 0));
	if (ret)
		return ret;
	ret = regmap_write(map, VPU_RESET_VECTOR, lower_32_bits(vpu->address));
	if (ret)
		return ret;
	ret = regmap_update_bits(map, VPU_CONTROL,
				 BIT(31) | BIT(19) | BIT(26) | GENMASK(16, 1) | BIT(17),
				 BIT(31) | BIT(19) | BIT(26) | (vpu->core_id << 1));
	if (ret)
		return ret;
	ret = regmap_set_bits(map, VPU_RESET, BIT(12));
	if (ret)
		return ret;
	ret = regmap_clear_bits(map, VPU_RESET, BIT(12));
	if (ret)
		return ret;
	ret = regmap_set_bits(map, VPU_RESET, BIT(8) | BIT(4));
	if (ret)
		return ret;
	ret = regmap_clear_bits(map, VPU_RESET, BIT(8) | BIT(4));
	if (ret)
		return ret;
	ret = regmap_set_bits(map, VPU_DEFAULT0, BIT(24) | BIT(19) | BIT(28));
	if (ret)
		return ret;
	ret = regmap_set_bits(map, VPU_DEFAULT1, BIT(1) | BIT(6));
	if (ret)
		return ret;
	ret = regmap_write(map, VPU_INBOX_MASK, U32_MAX);
	if (ret)
		return ret;
	ret = regmap_write(map, VPU_INFO(19), lower_32_bits(dma + VPU_PROGRAM_BYTES));
	if (ret)
		return ret;
	ret = regmap_write(map, VPU_INFO(21),
			   lower_32_bits(dma + VPU_WORK_OFFSET));
	if (ret)
		return ret;
	ret = regmap_write(map, VPU_INFO(22), VPU_WORK_BYTES);
	if (ret)
		return ret;
	ret = regmap_write(map, VPU_INFO(17), 0);
	if (ret)
		return ret;
	ret = regmap_write(map, VPU_INTERRUPT, 1);
	if (ret)
		return ret;
	return regmap_write(map, VPU_INFO(1), 0);
}

/* Enter with the IRQ disabled. Every return leaves it disabled. */
static int mt6885_vpu_command(struct mt6885_vpu *vpu, u32 command, u32 expected,
			      u64 *elapsed)
{
	struct regmap *map = vpu->config;
	u64 start;
	u32 value;
	int ret;

	ret = regmap_read_poll_timeout(map, 0x90c, value, value & BIT(7), 10, 10000);
	if (ret)
		return ret;
	ret = regmap_write(map, VPU_INFO(17), 0);
	if (ret)
		return ret;
	ret = regmap_write(map, VPU_INTERRUPT, 1);
	if (ret)
		return ret;
	ret = regmap_write(map, VPU_INFO(1), command);
	if (ret)
		return ret;
	reinit_completion(&vpu->ready);
	vpu->expected_state = expected;
	vpu->state = 0;
	vpu->status = 0;
	vpu->interrupts = 0;
	vpu->context_interrupts = 0;
	enable_irq(vpu->irq);
	dma_wmb();
	start = ktime_get_ns();
	ret = regmap_clear_bits(map, VPU_CONTROL, VPU_STALL);
	if (!ret)
		ret = regmap_set_bits(map, VPU_HOST_INTERRUPT, 1);
	if (!ret && !wait_for_completion_timeout(&vpu->ready, msecs_to_jiffies(2000)))
		ret = -ETIMEDOUT;
	*elapsed = ktime_get_ns() - start;
	disable_irq(vpu->irq);
	if (ret)
		return ret;
	value = vpu->status & 0xff;
	if (vpu->context_interrupts > 1 ||
	    vpu->interrupts != 1 + vpu->context_interrupts || (value != 1 && value != 2))
		return -EIO;
	return 0;
}

struct mt6885_vpu_plane {
	__le32 stride;
	__le32 bytes;
	__le64 address;
};

struct mt6885_vpu_buffer {
	u8 port;
	u8 format;
	u8 planes;
	u8 reserved;
	__le32 width;
	__le32 height;
	__le32 padding;
	struct mt6885_vpu_plane plane[3];
};

static const struct {
	u32 words;
	u32 pattern;
	u32 key;
} mt6885_vpu_requests[] = {
	{ 1, 0xa5c36d28, 0x5a96c3a5 },
	{ 257, 0x3ac5f097, 0 },
	{ 1024, 0x1144ccaa, 0xffffffff },
};

static size_t mt6885_vpu_request_input(unsigned int pass)
{
	return VPU_IO_OFFSET + 64 + pass * 128;
}

static size_t mt6885_vpu_request_output(unsigned int pass)
{
	return mt6885_vpu_request_input(pass) + SZ_8K;
}

static void mt6885_vpu_request_prepare(void *buffer, dma_addr_t dma, unsigned int pass)
{
	struct mt6885_vpu_buffer *descriptors = buffer + VPU_ALGORITHM_OFFSET + SZ_4K;
	__le32 *settings = buffer + VPU_ALGORITHM_OFFSET + SZ_4K + 0x200;
	u32 words = mt6885_vpu_requests[pass].words;
	__le32 *input = buffer + mt6885_vpu_request_input(pass);

	static_assert(sizeof(*descriptors) == 64);
	memset(descriptors, 0, sizeof(*descriptors) * 2);
	for (int n = 0; n < 2; n++) {
		descriptors[n].port = n;
		descriptors[n].planes = 1;
		descriptors[n].width = cpu_to_le32(words);
		descriptors[n].height = cpu_to_le32(1);
		descriptors[n].plane[0].stride = cpu_to_le32(words * sizeof(u32));
		descriptors[n].plane[0].bytes = cpu_to_le32(words * sizeof(u32));
	}
	descriptors[0].plane[0].address = cpu_to_le64(dma + mt6885_vpu_request_input(pass));
	descriptors[1].plane[0].address = cpu_to_le64(dma + mt6885_vpu_request_output(pass));
	settings[0] = cpu_to_le32(mt6885_vpu_requests[pass].key);
	settings[1] = cpu_to_le32(words);
	memset(buffer + mt6885_vpu_request_input(pass) - 64, 0xa5, SZ_4K + 128);
	memset(buffer + mt6885_vpu_request_output(pass) - 64, 0xa5, SZ_4K + 128);
	for (int n = 0; n < words; n++)
		input[n] = cpu_to_le32((u32)n * 0x9e3779b9U ^ mt6885_vpu_requests[pass].pattern);
}

static int mt6885_vpu_request_verify(void *buffer, dma_addr_t dma, unsigned int pass)
{
	const __le32 *request = buffer + VPU_BOOT_BYTES + 0xb000;
	const __le32 *input = buffer + mt6885_vpu_request_input(pass);
	const __le32 *output = buffer + mt6885_vpu_request_output(pass);
	u32 words = mt6885_vpu_requests[pass].words;

	/* Callback request fields observed with the fixed bootstrap on VPU0. */
	if (le32_to_cpu(request[12]) != lower_32_bits(dma + VPU_ALGORITHM_OFFSET + SZ_4K) ||
	    le32_to_cpu(request[13]) != lower_32_bits(dma + VPU_ALGORITHM_OFFSET + SZ_4K + 0x200) ||
	    le32_to_cpu(request[14]) != 32)
		return -EIO;
	for (int n = 0; n < words; n++) {
		u32 expected = (u32)n * 0x9e3779b9U ^ mt6885_vpu_requests[pass].pattern;

		if (le32_to_cpu(input[n]) != expected ||
		    le32_to_cpu(output[n]) != (expected ^ mt6885_vpu_requests[pass].key))
			return -EIO;
	}
	/* Include unused output capacity, both ends and the complete input guard. */
	for (int n = 0; n < 64; n++)
		if (((u8 *)input)[n - 64] != 0xa5 || ((u8 *)input)[SZ_4K + n] != 0xa5 ||
		    ((u8 *)output)[n - 64] != 0xa5)
			return -EIO;
	for (int n = words * sizeof(u32); n < SZ_4K + 64; n++)
		if (((u8 *)output)[n] != 0xa5)
			return -EIO;
	return 0;
}

static const struct {
	u32 width;
	u32 height;
	u32 input_stride;
	u32 output_stride;
} mt6885_vpu_images[] = {
	{ 1, 1, 8, 4 },
	{ 17, 9, 40, 24 },
	{ 32, 32, 64, 32 },
};

static u8 mt6885_vpu_image_input_byte(unsigned int index, unsigned int pass)
{
	if (pass < 2)
		return pass ? 255 : 0;
	return ((index * 37) ^ (index >> 3) ^ 0xa7) & 0xff;
}

static void mt6885_vpu_image_prepare(void *buffer, dma_addr_t dma, unsigned int pass)
{
	struct mt6885_vpu_buffer *descriptors = buffer + VPU_ALGORITHM_OFFSET + SZ_4K;
	u8 *input = buffer + mt6885_vpu_request_input(pass);

	memset(descriptors, 0, sizeof(*descriptors) * 2);
	for (int n = 0; n < 2; n++) {
		u32 width = mt6885_vpu_images[pass].width * (n ? 1 : 2);
		u32 height = mt6885_vpu_images[pass].height * (n ? 1 : 2);
		u32 stride = n ? mt6885_vpu_images[pass].output_stride :
				 mt6885_vpu_images[pass].input_stride;

		descriptors[n].port = n;
		descriptors[n].format = 1; /* Vendor Y8 buffer format. */
		descriptors[n].planes = 1;
		descriptors[n].width = cpu_to_le32(width);
		descriptors[n].height = cpu_to_le32(height);
		descriptors[n].plane[0].stride = cpu_to_le32(stride);
		descriptors[n].plane[0].bytes = cpu_to_le32(stride * height);
	}
	descriptors[0].plane[0].address = cpu_to_le64(dma + mt6885_vpu_request_input(pass));
	descriptors[1].plane[0].address = cpu_to_le64(dma + mt6885_vpu_request_output(pass));
	memset(input - 64, 0xa5, SZ_4K + 128);
	memset(buffer + mt6885_vpu_request_output(pass) - 64, 0xa5, SZ_4K + 128);
	for (int n = 0; n < SZ_4K; n++)
		input[n] = mt6885_vpu_image_input_byte(n, pass);
}

static int mt6885_vpu_image_verify(void *buffer, unsigned int pass)
{
	const u8 *input = buffer + mt6885_vpu_request_input(pass);
	const u8 *output = buffer + mt6885_vpu_request_output(pass);
	u32 width = mt6885_vpu_images[pass].width;
	u32 height = mt6885_vpu_images[pass].height;
	u32 input_stride = mt6885_vpu_images[pass].input_stride;
	u32 output_stride = mt6885_vpu_images[pass].output_stride;

	for (int n = 0; n < SZ_4K; n++) {
		u32 x = n % output_stride, y = n / output_stride;
		u32 expected = 0xa5;

		if (input[n] != mt6885_vpu_image_input_byte(n, pass))
			return -EIO;
		if (x < width && y < height) {
			const u8 *pixel = input + y * 2 * input_stride + x * 2;

			expected = (pixel[0] + pixel[1] + pixel[input_stride] +
				    pixel[input_stride + 1]) / 4;
		}
		if (output[n] != expected)
			return -EIO;
	}
	for (int n = 0; n < 64; n++)
		if (input[n - 64] != 0xa5 || input[SZ_4K + n] != 0xa5 ||
		    output[n - 64] != 0xa5 || output[SZ_4K + n] != 0xa5)
			return -EIO;
	return 0;
}

struct mt6885_vpu_image_io {
	struct mt6885_vpu_image request;
	/* Optional separate storage for the bounded large-image operation. */
	void *large;
	u8 input[SZ_4K];
	u8 output[SZ_4K];
};

static size_t mt6885_vpu_image_output(const struct mt6885_vpu_image_io *io)
{
	return io->large ? VPU_IO_OFFSET + SZ_1M + 192 : mt6885_vpu_request_output(0);
}

static void mt6885_vpu_image_prepare_io(void *buffer, dma_addr_t dma,
					const struct mt6885_vpu_image_io *io)
{
	const struct mt6885_vpu_image *request = &io->request;
	struct mt6885_vpu_buffer *descriptors = buffer + VPU_ALGORITHM_OFFSET + SZ_4K;
	size_t capacity = io->large ? SZ_1M : SZ_4K;
	u8 *input = buffer + mt6885_vpu_request_input(0);
	u8 *output = buffer + mt6885_vpu_image_output(io);

	memset(descriptors, 0, sizeof(*descriptors) * 2);
	for (int n = 0; n < 2; n++) {
		u32 stride = n ? request->output_stride : request->input_stride;
		u32 rows = request->height / (n ? 2 : 1);

		descriptors[n].port = n;
		descriptors[n].format = 1;
		descriptors[n].planes = 1;
		descriptors[n].width = cpu_to_le32(request->width / (n ? 2 : 1));
		descriptors[n].height = cpu_to_le32(rows);
		descriptors[n].plane[0].stride = cpu_to_le32(stride);
		descriptors[n].plane[0].bytes = cpu_to_le32(stride * rows);
	}
	descriptors[0].plane[0].address = cpu_to_le64(dma + mt6885_vpu_request_input(0));
	descriptors[1].plane[0].address = cpu_to_le64(dma + mt6885_vpu_image_output(io));
	memset(input - 64, 0xa5, capacity + 128);
	memset(output - 64, 0xa5, capacity + 128);
	memcpy(input, io->large ?: io->input, capacity);
}

static int mt6885_vpu_image_verify_io(void *buffer, struct mt6885_vpu_image_io *io)
{
	const struct mt6885_vpu_image *request = &io->request;
	size_t capacity = io->large ? SZ_1M : SZ_4K;
	const u8 *input = buffer + mt6885_vpu_request_input(0);
	const u8 *output = buffer + mt6885_vpu_image_output(io);
	u8 *result = io->large ? io->large + SZ_1M : io->output;

	if (memcmp(input, io->large ?: io->input, capacity))
		return -EIO;
	for (size_t n = 0; n < capacity; n++) {
		u32 x = n % request->output_stride;
		u32 y = n / request->output_stride;
		u32 expected = 0xa5;

		if (x < request->width / 2 && y < request->height / 2) {
			const u8 *pixel = input + y * 2 * request->input_stride + x * 2;

			expected = (pixel[0] + pixel[1] + pixel[request->input_stride] +
				    pixel[request->input_stride + 1]) / 4;
			result[n] = expected;
		}
		if (output[n] != expected)
			return -EIO;
	}
	for (int n = 0; n < 64; n++)
		if (input[n - 64] != 0xa5 || input[capacity + n] != 0xa5 ||
		    output[n - 64] != 0xa5 || output[capacity + n] != 0xa5)
			return -EIO;
	return 0;
}

static int mt6885_vpu_execute(struct mt6885_vpu *vpu, struct seq_file *seq,
			      unsigned int mode, struct mt6885_vpu_image_io *io,
			      unsigned int io_count)
{
	const struct firmware *firmware, *algorithm = NULL;
	struct iommu_domain *domain;
	u8 digest[SHA256_DIGEST_SIZE];
	static const u8 expected[][SHA256_DIGEST_SIZE] = {
		{
			0xb8, 0x0c, 0xea, 0xe7, 0x46, 0xa8, 0x36, 0x24,
			0x8c, 0xd9, 0xf3, 0x43, 0x65, 0x81, 0x03, 0x19,
			0x47, 0x03, 0xc3, 0xd2, 0xe0, 0x2c, 0x48, 0x8e,
			0xca, 0xd6, 0xb3, 0xfe, 0x59, 0xc3, 0x88, 0xe6,
		},
		{
			0x0b, 0xe2, 0xae, 0x8d, 0x32, 0x19, 0x72, 0x5b,
			0xa3, 0xa9, 0x91, 0xfb, 0xe3, 0x92, 0xad, 0xd4,
			0xcf, 0xe4, 0xdd, 0x52, 0xae, 0xec, 0xca, 0xec,
			0x95, 0x54, 0x11, 0x10, 0xc2, 0xea, 0x93, 0xe5,
		},
		{
			0x7a, 0x01, 0xc6, 0xf4, 0xdd, 0x01, 0xfb, 0x72,
			0xb6, 0x8a, 0xa2, 0xe8, 0x00, 0x02, 0x55, 0x11,
			0x88, 0xd8, 0x08, 0xb3, 0xb0, 0xba, 0x1b, 0x44,
			0xef, 0xcf, 0x68, 0x7e, 0x79, 0xc8, 0x23, 0xed,
		},
	};
	static const char * const boot_names[] = {
		"mediatek/mt6885/vpu0-boot.bin",
		"mediatek/mt6885/vpu1-boot.bin",
		"mediatek/mt6885/vpu2-boot.bin",
	};
	static const char * const call_boot_names[] = {
		"mediatek/mt6885/vpu0-call-boot.bin",
		"mediatek/mt6885/vpu1-call-boot.bin",
		"mediatek/mt6885/vpu2-call-boot.bin",
	};
	size_t mapped = 0;
	size_t allocation = io && io->large ? VPU_IO_OFFSET + SZ_2M + SZ_4K :
					    VPU_ALLOCATION;
	size_t entry_bytes = mode == 2 ? 79 : mode == 3 ? 64 :
			     mode == 8 ? 384 : mode == 5 ? 256 :
			     mode == 6 || mode == 7 ? 320 : 128;
	dma_addr_t dma;
	void *buffer;
	static const u8 call_boot_digest[][SHA256_DIGEST_SIZE] = {
		{
			0x89, 0x92, 0xff, 0x70, 0xaa, 0x02, 0xd8, 0x73,
			0x65, 0x94, 0x31, 0x48, 0x17, 0x4a, 0x5d, 0x0b,
			0x25, 0xb0, 0x65, 0x12, 0x9a, 0xee, 0x83, 0xde,
			0xd5, 0x61, 0x26, 0x58, 0x89, 0x2a, 0xf3, 0x9e,
		},
		{
			0x67, 0xbe, 0xf9, 0xa6, 0xc9, 0x7e, 0x3e, 0xbf,
			0x73, 0x82, 0x23, 0x0f, 0x2d, 0x40, 0x51, 0xf4,
			0x73, 0xec, 0x0e, 0xfa, 0x1d, 0x59, 0x45, 0xca,
			0xf3, 0x34, 0x82, 0xe9, 0xaf, 0x4a, 0xb6, 0xf2,
		},
		{
			0x3f, 0x54, 0x92, 0x0e, 0x54, 0xf0, 0x38, 0x76,
			0x89, 0x83, 0x9a, 0xec, 0x1f, 0xcd, 0x5e, 0x63,
			0x32, 0x45, 0x3f, 0x19, 0xf5, 0x3a, 0x0d, 0x10,
			0xa2, 0x2c, 0x81, 0x29, 0x03, 0x3d, 0xb5, 0xf7,
		},
	};
	u64 start, elapsed, command_elapsed = 0, loader_elapsed = 0, call_elapsed = 0;
	u64 trace_elapsed = 0;
	u32 call_args[7] = {}, call_result = 0;
	u32 vector_compared = 0;
	u32 request_compared = 0, image_compared = 0;
	u32 value, version = 0;
	int ret, put_ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (vpu->core_id && mode >= 3 && mode != 8)
		return -EOPNOTSUPP;
	guard(mutex)(&vpu->lock);
	if (vpu->faulted)
		return -EIO;
	domain = iommu_get_domain_for_dev(vpu->dev);
	if (!domain || !(domain->type & __IOMMU_DOMAIN_PAGING))
		return -ENODEV;
	if (!mt6885_vpu_code_reserved(vpu))
		return -EINVAL;
	ret = request_firmware_direct(&firmware, mode >= 3 ?
				      call_boot_names[vpu->core_id] :
				      boot_names[vpu->core_id], vpu->dev);
	if (ret)
		return ret;
	if (firmware->size != VPU_FIRMWARE_BYTES) {
		ret = -EINVAL;
		goto release;
	}
	sha256(firmware->data, firmware->size, digest);
	if (memcmp(digest, mode >= 3 ? call_boot_digest[vpu->core_id] :
		   expected[vpu->core_id], sizeof(digest))) {
		ret = -EINVAL;
		goto release;
	}
	if (mode >= 2) {
		static const u8 algorithm_digest[][SHA256_DIGEST_SIZE] = {
			{
				0x12, 0xc5, 0x1f, 0x32, 0x2f, 0xe1, 0x98, 0x0d,
				0x26, 0x80, 0x23, 0xf1, 0x6c, 0x6c, 0x8a, 0xe1,
				0x92, 0xe2, 0xda, 0x10, 0xbd, 0xf0, 0xe2, 0x20,
				0xe9, 0xe0, 0x14, 0x7a, 0xc6, 0x94, 0x47, 0xca,
			},
			{
				0x0a, 0x21, 0x66, 0x2d, 0xd1, 0x82, 0x65, 0x6f,
				0x29, 0xd6, 0xe8, 0x09, 0x74, 0x70, 0x73, 0xad,
				0xbf, 0x2b, 0x91, 0x5b, 0xb9, 0x97, 0x60, 0x05,
				0xa7, 0xb8, 0x21, 0xac, 0xfa, 0xaf, 0x35, 0xce,
			},
			{
				0x51, 0x4e, 0x81, 0x34, 0x9e, 0xb8, 0x52, 0x57,
				0xf8, 0xac, 0xe9, 0x8c, 0x76, 0x4c, 0x1b, 0xb2,
				0x98, 0x0e, 0xf8, 0x50, 0x95, 0x86, 0xa1, 0x41,
				0xae, 0x8e, 0x0b, 0xe3, 0x32, 0xbd, 0x98, 0xbb,
			},
		};
		static const char * const loader_names[] = {
			"mediatek/mt6885/vpu0-unpack.elf",
			"mediatek/mt6885/vpu1-unpack.elf",
			"mediatek/mt6885/vpu2-unpack.elf",
		};

		static const u8 call_digest[SHA256_DIGEST_SIZE] = {
			0x44, 0x42, 0x39, 0xc6, 0xa0, 0x2c, 0xd5, 0x8f,
			0xd9, 0x93, 0x7c, 0x3f, 0x35, 0xa3, 0x59, 0xdf,
			0x51, 0x32, 0xfb, 0x49, 0xa0, 0x42, 0xb3, 0xa2,
			0xa9, 0x7b, 0x57, 0x0b, 0x2e, 0xb5, 0x7f, 0x4e,
		};
		static const u8 vector_digest[SHA256_DIGEST_SIZE] = {
			0x16, 0xc5, 0x53, 0xc9, 0xb4, 0x34, 0x82, 0x84,
			0x91, 0x62, 0xe4, 0x5e, 0x50, 0xee, 0x8a, 0xb1,
			0x72, 0xa5, 0x89, 0x1c, 0xfd, 0x45, 0x20, 0x5d,
			0x71, 0x2b, 0x06, 0xff, 0xe2, 0xcd, 0x3c, 0x0b,
		};
		static const u8 request_digest[SHA256_DIGEST_SIZE] = {
			0x54, 0xf4, 0xac, 0x4d, 0xf0, 0x3b, 0xd0, 0xf6,
			0xab, 0x19, 0x89, 0xee, 0x20, 0x54, 0xd8, 0x19,
			0xb0, 0x9a, 0xcd, 0x42, 0x58, 0x3d, 0x80, 0x72,
			0xe8, 0xda, 0xa4, 0x5e, 0x58, 0x14, 0xa4, 0x3b,
		};
		static const u8 image_digest[SHA256_DIGEST_SIZE] = {
			0xe5, 0xc5, 0x27, 0x64, 0x28, 0x68, 0x52, 0xd9,
			0x6c, 0x68, 0x84, 0x42, 0xeb, 0x50, 0xa5, 0x12,
			0x37, 0x95, 0xc6, 0x9a, 0xd8, 0x61, 0x98, 0x69,
			0x09, 0x9a, 0x84, 0xec, 0x4e, 0xcf, 0x11, 0x45,
		};
		static const u8 packed_digest[][SHA256_DIGEST_SIZE] = {
			{
				0x81, 0x4f, 0x87, 0xf6, 0xb2, 0x33, 0x1f, 0xba,
				0x3a, 0x8a, 0x6f, 0xf5, 0x79, 0x1d, 0xd5, 0x71,
				0x83, 0x82, 0xa9, 0x77, 0x4a, 0x74, 0xb3, 0xde,
				0x4a, 0x14, 0x0f, 0x1a, 0xe8, 0x69, 0x0c, 0xf9,
			},
			{
				0x24, 0xf3, 0x06, 0xea, 0xaf, 0xa3, 0xf1, 0xd8,
				0x84, 0x0a, 0x08, 0x47, 0x01, 0x74, 0x11, 0x1e,
				0x04, 0x77, 0xa5, 0x6a, 0x02, 0xb5, 0x84, 0x44,
				0x7a, 0x5f, 0xff, 0xcd, 0xe9, 0x66, 0x64, 0x7e,
			},
			{
				0xe1, 0x6b, 0x44, 0xf2, 0x0f, 0xd0, 0x4d, 0xbc,
				0x67, 0x23, 0x7c, 0xd9, 0x48, 0xc6, 0x9c, 0xd9,
				0x67, 0x77, 0xe1, 0xb0, 0xb3, 0x48, 0x93, 0x99,
				0x5e, 0xc0, 0x7f, 0x8d, 0x7f, 0xb2, 0xcb, 0xd7,
			},
		};
		static const u8 trax_digest[SHA256_DIGEST_SIZE] = {
			0x68, 0x27, 0x0c, 0xf1, 0x89, 0x5f, 0xdd, 0x42,
			0x88, 0x4a, 0xc3, 0xad, 0xcb, 0xb2, 0xa4, 0x92,
			0x34, 0xec, 0x92, 0x8b, 0x14, 0x78, 0x7f, 0x58,
			0xdc, 0x8b, 0x08, 0x49, 0x51, 0x65, 0xe7, 0x38,
		};
		static const char * const packed_names[] = {
			"mediatek/mt6885/vpu0-image-packed.elf",
			"mediatek/mt6885/vpu1-image-packed.elf",
			"mediatek/mt6885/vpu2-image-packed.elf",
		};
		const char *name = mode == 8 ? packed_names[vpu->core_id] :
					      mode == 7 ? "mediatek/mt6885/vpu0-trax.elf" :
					      mode == 6 ? "mediatek/mt6885/vpu0-image.elf" :
					      mode == 5 ? "mediatek/mt6885/vpu0-request.elf" :
					      mode == 2 ? loader_names[vpu->core_id] :
					      mode == 3 ? "mediatek/mt6885/vpu0-call.elf" :
					      "mediatek/mt6885/vpu0-vector.elf";

		ret = request_firmware_direct(&algorithm, name, vpu->dev);
		if (ret)
			goto release;
		if (algorithm->size != VPU_ALGORITHM_BYTES) {
			ret = -EINVAL;
			goto release;
		}
		sha256(algorithm->data, algorithm->size, digest);
		if (memcmp(digest, mode == 2 ? algorithm_digest[vpu->core_id] :
			   mode == 3 ? call_digest :
			   mode == 5 ? request_digest :
			   mode == 6 ? image_digest :
			   mode == 7 ? trax_digest :
			   mode == 8 ? packed_digest[vpu->core_id] :
			   vector_digest, sizeof(digest))) {
			ret = -EINVAL;
			goto release;
		}
	}
	ret = pm_runtime_resume_and_get(vpu->dev);
	if (ret < 0)
		goto release;
	ret = regmap_set_bits(vpu->config, VPU_CONTROL, VPU_STALL);
	if (ret)
		goto suspend;
	ret = mt6885_vpu_context(vpu);
	if (ret)
		goto suspend;
	buffer = dma_alloc_coherent(vpu->dev, allocation, &dma, GFP_KERNEL);
	if (!buffer) {
		ret = -ENOMEM;
		goto suspend;
	}
	if (upper_32_bits(dma) != 3 || upper_32_bits(dma + allocation - 1) != 3) {
		ret = -ERANGE;
		goto free;
	}
	memset(buffer, 0, allocation);
	memcpy(buffer, firmware->data, VPU_BOOT_BYTES);
	memcpy(buffer + VPU_PROGRAM_BYTES, firmware->data + VPU_BOOT_BYTES, VPU_LOCAL_BYTES);
	/* Enable control-level firmware messages in the bounded work area. */
	*(__le32 *)(buffer + VPU_WORK_OFFSET + 0x20) =
		cpu_to_le32(READ_ONCE(verbose) ? GENMASK(4, 1) : BIT(1));
	if (algorithm)
		memcpy(buffer + VPU_ALGORITHM_OFFSET, algorithm->data, algorithm->size);
	ret = mt6885_vpu_alias(vpu, domain, dma, &mapped);
	if (ret)
		goto unmap;
	ret = mt6885_vpu_configure(vpu, dma);
	if (ret)
		goto unmap;
	reinit_completion(&vpu->ready);
	vpu->expected_state = VPU_READY;
	vpu->state = 0;
	vpu->status = 0;
	vpu->interrupts = 0;
	vpu->context_interrupts = 0;
	enable_irq(vpu->irq);
	dma_wmb();
	start = ktime_get_ns();
	ret = regmap_clear_bits(vpu->config, VPU_CONTROL, VPU_STALL);
	if (ret)
		goto fault;
	if (!wait_for_completion_timeout(&vpu->ready, msecs_to_jiffies(2000))) {
		ret = -ETIMEDOUT;
		goto fault;
	}
	elapsed = ktime_get_ns() - start;
	disable_irq(vpu->irq);
	if ((vpu->status & 0xff) != 1 || vpu->interrupts != 1) {
		ret = -EIO;
		goto retain;
	}
	if (mode) {
		ret = regmap_write(vpu->config, VPU_INFO(23),
				   lower_32_bits(ktime_get_real_ns() / NSEC_PER_USEC));
		if (ret)
			goto retain;
		ret = regmap_write(vpu->config, VPU_INFO(29), VPU_HOST_VERSION);
		if (ret)
			goto retain;
		ret = mt6885_vpu_command(vpu, 0x40, BIT(17), &command_elapsed);
		if (ret)
			goto retain;
		ret = regmap_read(vpu->config, VPU_INFO(20), &version);
		if (ret)
			goto retain;
		if (version < VPU_HOST_VERSION) {
			ret = -EIO;
			goto retain;
		}
	}
	if (mode >= 3) {
		const struct reg_sequence trace_settings[] = {
			{ VPU_INFO(5), 0 },
			{ VPU_INFO(6), 0 },
			{ VPU_INFO(18), 0 },
		};

		/* Complete the vendor startup exchange with profiling disabled. */
		ret = regmap_multi_reg_write(vpu->config, trace_settings,
					     ARRAY_SIZE(trace_settings));
		if (ret)
			goto retain;
		ret = mt6885_vpu_command(vpu, 0x42, BIT(23), &trace_elapsed);
		if (ret)
			goto retain;
	}
	if (mode >= 2) {
		ret = regmap_write(vpu->config, VPU_INFO(12),
				   lower_32_bits(dma + VPU_ALGORITHM_OFFSET));
		if (ret)
			goto retain;
		ret = regmap_write(vpu->config, VPU_INFO(13), algorithm->size);
		if (ret)
			goto retain;
		for (int n = 14; n <= 16; n++) {
			ret = regmap_write(vpu->config, VPU_INFO(n), 0);
			if (ret)
				goto retain;
		}
		ret = mt6885_vpu_command(vpu, 1, BIT(18), &loader_elapsed);
		if (ret)
			goto retain;
		dma_rmb();
		/* Compare the complete immutable entry function at its ELF address. */
		if (memcmp(buffer + VPU_BOOT_BYTES + 0x790,
			   algorithm->data + 0xb30, entry_bytes)) {
			ret = -EIO;
			goto retain;
		}
	}
	if (mode >= 3) {
		u32 parameters[] = {
			0, 0, lower_32_bits(dma + VPU_ALGORITHM_OFFSET + SZ_4K),
			lower_32_bits(dma + VPU_ALGORITHM_OFFSET + SZ_4K + 0x200), 32,
		};

		if (mode == 4) {
			memset(buffer + VPU_BOOT_BYTES + 0x8000 - 64, 0xa5, SZ_4K + 128);
			memset(buffer + VPU_BOOT_BYTES + 0xa000 - 64, 0xa5, SZ_4K + 128);
			for (int n = 0; n < SZ_4K / sizeof(u32); n++)
				*(__le32 *)(buffer + VPU_BOOT_BYTES + 0x8000 + n * 4) =
					cpu_to_le32((u32)n * 0x9e3779b9U ^ 0xa5c36d28U);
		}
		for (unsigned int pass = 0;
		     pass < (io ? io_count : mode == 5 || mode == 6 || mode == 8 ? 3 : 1);
		     pass++) {
			struct mt6885_vpu_image_io *current_io = io ? &io[pass] : NULL;

			if (mode == 5 || mode == 6 || mode == 8) {
				if (mode == 5)
					mt6885_vpu_request_prepare(buffer, dma, pass);
				else if (current_io)
					mt6885_vpu_image_prepare_io(buffer, dma, current_io);
				else
					mt6885_vpu_image_prepare(buffer, dma, pass);
				parameters[1] = 2;
			}
			memset(buffer + VPU_BOOT_BYTES + 0x38c0, 0, sizeof(call_args));
			for (int n = 0; n < ARRAY_SIZE(parameters); n++) {
				ret = regmap_write(vpu->config, VPU_INFO(11 + n), parameters[n]);
				if (ret)
					goto retain;
			}
			ret = mt6885_vpu_command(vpu, 0x22, BIT(19), &call_elapsed);
			dma_rmb();
			for (int n = 0; n < ARRAY_SIZE(call_args); n++)
				call_args[n] = le32_to_cpu(*(__le32 *)(buffer + VPU_BOOT_BYTES +
								     0x38c0 + n * 4));
			if (ret) {
				dev_info(vpu->dev, "VPU probe args=%#x,%#x,%#x,%#x,%#x,%#x marker=%#x\n",
					 call_args[0], call_args[1], call_args[2], call_args[3],
					 call_args[4], call_args[5], call_args[6]);
				goto retain;
			}
			ret = regmap_read(vpu->config, VPU_INFO(2), &call_result);
			if (ret)
				goto retain;
			if (call_args[6] != 0x5a || call_result) {
				dev_err(vpu->dev, "VPU call marker=%#x result=%#x\n",
					call_args[6], call_result);
				ret = -EIO;
				goto retain;
			}
			if (mode == 5) {
				ret = mt6885_vpu_request_verify(buffer, dma, pass);
				if (ret)
					goto retain;
				request_compared += mt6885_vpu_requests[pass].words * sizeof(u32);
			}
			if (mode == 6 || mode == 8) {
				ret = current_io ? mt6885_vpu_image_verify_io(buffer, current_io) :
					   mt6885_vpu_image_verify(buffer, pass);
				if (ret)
					goto retain;
				if (current_io) {
					struct mt6885_vpu_image *request = &current_io->request;

					request->elapsed_ns = call_elapsed;
					request->compared_pixels =
						request->width * request->height / 4;
				} else {
					image_compared += mt6885_vpu_images[pass].width *
							  mt6885_vpu_images[pass].height;
				}
			}
		}
	}
	if (mode == 4) {
		for (int n = 0; n < SZ_4K / sizeof(u32); n++) {
			u32 expected = (u32)n * 0x9e3779b9U ^ 0xa5c36d28U;
			u32 input = le32_to_cpu(*(__le32 *)(buffer + VPU_BOOT_BYTES +
							  0x8000 + n * 4));
			u32 output = le32_to_cpu(*(__le32 *)(buffer + VPU_BOOT_BYTES +
							   0xa000 + n * 4));

			if (input != expected || output != (expected ^ 0x5a96c3a5U)) {
				ret = -EIO;
				goto retain;
			}
		}
		for (int n = 0; n < 64; n++) {
			u8 *input = buffer + VPU_BOOT_BYTES + 0x8000;
			u8 *output = buffer + VPU_BOOT_BYTES + 0xa000;

			if (input[n - 64] != 0xa5 || input[SZ_4K + n] != 0xa5 ||
			    output[n - 64] != 0xa5 || output[SZ_4K + n] != 0xa5) {
				ret = -EIO;
				goto retain;
			}
		}
		vector_compared = SZ_4K;
	}
	ret = regmap_read_poll_timeout(vpu->config, 0x90c, value, value & BIT(7), 10, 10000);
	if (ret)
		goto retain;
	ret = regmap_set_bits(vpu->config, VPU_CONTROL, VPU_STALL);
	if (ret)
		goto retain;
	/* Successful RPC shutdown stops all accesses before aliases are removed. */
	ret = pm_runtime_put_sync_suspend(vpu->dev);
	if (ret < 0)
		goto retain;
	if (seq) {
		if (mode >= 3) {
			seq_printf(seq, "state=%#x status=%#x interrupts=%u context_interrupts=%u trace_ns=%llu call_ns=%llu result=%#x args=%#x,%#x,%#x,%#x,%#x,%#x marker=%#x",
				   vpu->state, vpu->status, vpu->interrupts,
				   vpu->context_interrupts, trace_elapsed,
				   call_elapsed, call_result,
				   call_args[0], call_args[1], call_args[2], call_args[3],
				   call_args[4], call_args[5], call_args[6]);
			if (mode == 4)
				seq_printf(seq, " compared_bytes=%u", vector_compared);
			if (mode == 5)
				seq_printf(seq, " compared_bytes=%u cases=3", request_compared);
			if (mode == 6 || mode == 8)
				seq_printf(seq, " compared_pixels=%u cases=3", image_compared);
			if (mode == 7) {
				static const char * const names[] = {
					"power_control", "power_status", "eri_status", "ocd_id",
					"lock_status", "auth_status", "config_id0", "config_id1",
				};
				const __le32 *trax = buffer + VPU_BOOT_BYTES + 0xb000;

				seq_printf(seq, " trax_context_result=%d",
					   (s32)le32_to_cpu(trax[0]));
				for (int n = 0; n < ARRAY_SIZE(names); n++)
					seq_printf(seq, " %s=%#x", names[n],
						   le32_to_cpu(trax[1 + n]));
				seq_printf(seq, " trax_version=%#x trax_ram_bytes=%u",
					   le32_to_cpu(trax[32]), le32_to_cpu(trax[33]));
			}
			seq_putc(seq, '\n');
		} else if (mode)
			seq_printf(seq, "version=%#x state=%#x status=%#x interrupts=%u mailbox_ns=%llu loader_ns=%llu boot_ns=%llu compared_bytes=%u\n",
				   version, vpu->state, vpu->status, vpu->interrupts,
				   command_elapsed, loader_elapsed, elapsed, mode == 2 ? 79 : 0);
		else
			seq_printf(seq, "state=%#x status=%#x interrupts=%u elapsed_ns=%llu\n",
				   vpu->state, vpu->status, vpu->interrupts, elapsed);
	}
	if (iommu_unmap(domain, vpu->address, mapped) != mapped) {
		vpu->faulted = true;
		ret = -EIO;
		dev_err(vpu->dev, "VPU alias removal incomplete, backing retained until reboot\n");
		goto release;
	}
	dma_free_coherent(vpu->dev, allocation, buffer, dma);
	ret = 0;
	goto release;
unmap:
	if (mapped && iommu_unmap(domain, vpu->address, mapped) != mapped) {
		vpu->faulted = true;
		ret = -EIO;
		dev_err(vpu->dev, "VPU alias removal incomplete, backing retained until reboot\n");
		goto suspend;
	}
free:
	dma_free_coherent(vpu->dev, allocation, buffer, dma);
suspend:
	put_ret = pm_runtime_put_sync_suspend(vpu->dev);
	if (!ret && put_ret < 0)
		ret = put_ret;
release:
	release_firmware(algorithm);
	release_firmware(firmware);
	return ret;
fault:
	disable_irq(vpu->irq);
retain:
	/* Preserve backing, translations and power after uncertain completion. */
	vpu->retained_buffer = buffer;
	vpu->faulted = true;
	regmap_set_bits(vpu->config, VPU_CONTROL, VPU_STALL);
	dev_err(vpu->dev, "VPU diagnostic failed %d, expected=%#x state=%#x status=%#x interrupts=%u, reboot required\n",
		ret, vpu->expected_state, vpu->state, vpu->status, vpu->interrupts);
	goto release;
}

static int mt6885_vpu_test_show(struct seq_file *seq, unsigned int mode)
{
	return mt6885_vpu_execute(seq->private, seq, mode, NULL, 0);
}

static int mt6885_vpu_image_validate(const struct mt6885_vpu_image *request, bool large)
{
	u32 dimension = large ? 1024 : 64;
	u32 input_stride = large ? 2048 : 128;
	u32 capacity = large ? SZ_1M : SZ_4K;

	if (request->abi_version != MT6885_APU_ABI_VERSION || request->flags ||
	    request->elapsed_ns || request->compared_pixels || request->reserved ||
	    request->width < 2 || request->width > dimension || request->width % 2 ||
	    request->height < 2 || request->height > dimension || request->height % 2 ||
	    request->input_stride < request->width || request->input_stride > input_stride ||
	    request->output_stride < request->width / 2 ||
	    request->output_stride > input_stride / 2)
		return -EINVAL;
	/* All dimensions and strides are bounded before multiplication. */
	if (request->input_bytes != request->input_stride * request->height ||
	    request->output_bytes != request->output_stride * (request->height / 2) ||
	    request->input_bytes > capacity || request->output_bytes > capacity)
		return -EINVAL;
	return 0;
}

static long mt6885_vpu_batch_ioctl(struct mt6885_vpu *vpu, void __user *user)
{
	struct mt6885_vpu_image_batch batch;
	struct mt6885_vpu_image *requests;
	struct mt6885_vpu_image_io *io;
	int ret;

	if (copy_from_user(&batch, user, sizeof(batch)))
		return -EFAULT;
	if (batch.abi_version != MT6885_APU_ABI_VERSION ||
	    !batch.count || batch.count > MT6885_VPU_MAX_BATCH ||
	    batch.elapsed_ns || batch.compared_pixels || batch.flags ||
	    memchr_inv(batch.reserved, 0, sizeof(batch.reserved)))
		return -EINVAL;
	if (!batch.images)
		return -EFAULT;
	requests = memdup_array_user(u64_to_user_ptr(batch.images), batch.count,
				     sizeof(*requests));
	if (IS_ERR(requests))
		return PTR_ERR(requests);
	io = kvcalloc(batch.count, sizeof(*io), GFP_KERNEL);
	if (!io) {
		ret = -ENOMEM;
		goto free_requests;
	}
	/* Snapshot and validate every input before the first power transition. */
	for (unsigned int n = 0; n < batch.count; n++) {
		io[n].request = requests[n];
		ret = mt6885_vpu_image_validate(&io[n].request, false);
		if (ret)
			goto free_io;
		if (!requests[n].input || !requests[n].output ||
		    !access_ok(u64_to_user_ptr(requests[n].output), requests[n].output_bytes) ||
		    copy_from_user(io[n].input, u64_to_user_ptr(requests[n].input),
				   requests[n].input_bytes)) {
			ret = -EFAULT;
			goto free_io;
		}
	}
	ret = mt6885_vpu_execute(vpu, NULL, vpu->core_id || READ_ONCE(packed_images) ? 8 : 6,
				 io, batch.count);
	if (ret)
		goto free_io;
	for (unsigned int n = 0; n < batch.count; n++) {
		requests[n] = io[n].request;
		batch.elapsed_ns += requests[n].elapsed_ns;
		batch.compared_pixels += requests[n].compared_pixels;
		if (copy_to_user(u64_to_user_ptr(requests[n].output), io[n].output,
				 requests[n].output_bytes)) {
			ret = -EFAULT;
			goto free_io;
		}
	}
	if (copy_to_user(u64_to_user_ptr(batch.images), requests,
			 batch.count * sizeof(*requests)) ||
	    copy_to_user(user, &batch, sizeof(batch)))
		ret = -EFAULT;
free_io:
	kvfree(io);
free_requests:
	kfree(requests);
	return ret;
}

static long mt6885_vpu_ioctl(struct file *file, unsigned int command, unsigned long argument)
{
	struct mt6885_vpu *vpu = container_of(file->private_data, struct mt6885_vpu, misc);
	struct mt6885_vpu_image_io *io;
	void __user *user = (void __user *)argument;
	bool large = command == MT6885_VPU_DOWNSAMPLE_Y8_LARGE;
	unsigned int mode;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (command == MT6885_VPU_DOWNSAMPLE_Y8_BATCH)
		return mt6885_vpu_batch_ioctl(vpu, user);
	if (command != MT6885_VPU_DOWNSAMPLE_Y8 && !large)
		return -ENOTTY;
	/* Keep the bounded callback timeout at the verified operating point. */
	if (large && clk_get_rate(vpu->clocks[0].clk) != 208000000)
		return -EOPNOTSUPP;
	io = kzalloc_obj(*io);
	if (!io)
		return -ENOMEM;
	if (copy_from_user(&io->request, user, sizeof(io->request))) {
		ret = -EFAULT;
		goto free;
	}
	ret = mt6885_vpu_image_validate(&io->request, large);
	if (ret)
		goto free;
	if (large) {
		io->large = kvzalloc(SZ_2M, GFP_KERNEL);
		if (!io->large) {
			ret = -ENOMEM;
			goto free;
		}
	}
	if (!io->request.input || !io->request.output ||
	    !access_ok(u64_to_user_ptr(io->request.output), io->request.output_bytes) ||
	    copy_from_user(io->large ?: io->input, u64_to_user_ptr(io->request.input),
			   io->request.input_bytes)) {
		ret = -EFAULT;
		goto free;
	}
	mode = large || vpu->core_id || READ_ONCE(packed_images) ? 8 : 6;
	ret = mt6885_vpu_execute(vpu, NULL, mode, io, 1);
	if (ret)
		goto free;
	if (copy_to_user(u64_to_user_ptr(io->request.output),
			 io->large ? io->large + SZ_1M : io->output,
			 io->request.output_bytes) ||
	    copy_to_user(user, &io->request, sizeof(io->request)))
		ret = -EFAULT;
free:
	kvfree(io->large);
	kfree(io);
	return ret;
}

static const struct file_operations mt6885_vpu_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = mt6885_vpu_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
};

static void mt6885_vpu_misc_remove(void *data)
{
	misc_deregister(data);
}

static int mt6885_vpu_boot_show(struct seq_file *seq, void *unused)
{
	return mt6885_vpu_test_show(seq, 0);
}
DEFINE_SHOW_ATTRIBUTE(mt6885_vpu_boot);

static int mt6885_vpu_mailbox_show(struct seq_file *seq, void *unused)
{
	return mt6885_vpu_test_show(seq, 1);
}
DEFINE_SHOW_ATTRIBUTE(mt6885_vpu_mailbox);

static int mt6885_vpu_loader_show(struct seq_file *seq, void *unused)
{
	return mt6885_vpu_test_show(seq, 2);
}
DEFINE_SHOW_ATTRIBUTE(mt6885_vpu_loader);

static int mt6885_vpu_call_show(struct seq_file *seq, void *unused)
{
	return mt6885_vpu_test_show(seq, 3);
}
DEFINE_SHOW_ATTRIBUTE(mt6885_vpu_call);

static int mt6885_vpu_vector_show(struct seq_file *seq, void *unused)
{
	return mt6885_vpu_test_show(seq, 4);
}
DEFINE_SHOW_ATTRIBUTE(mt6885_vpu_vector);

static int mt6885_vpu_request_show(struct seq_file *seq, void *unused)
{
	return mt6885_vpu_test_show(seq, 5);
}
DEFINE_SHOW_ATTRIBUTE(mt6885_vpu_request);

static int mt6885_vpu_image_show(struct seq_file *seq, void *unused)
{
	return mt6885_vpu_test_show(seq, 6);
}
DEFINE_SHOW_ATTRIBUTE(mt6885_vpu_image);

static int mt6885_vpu_image_packed_show(struct seq_file *seq, void *unused)
{
	return mt6885_vpu_test_show(seq, 8);
}
DEFINE_SHOW_ATTRIBUTE(mt6885_vpu_image_packed);

static int mt6885_vpu_trax_show(struct seq_file *seq, void *unused)
{
	return mt6885_vpu_test_show(seq, 7);
}
DEFINE_SHOW_ATTRIBUTE(mt6885_vpu_trax);

static ssize_t mt6885_vpu_fault_work_read(struct file *file, char __user *user,
					  size_t bytes, loff_t *position)
{
	struct mt6885_vpu *vpu = file->private_data;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	guard(mutex)(&vpu->lock);
	if (!vpu->faulted || !vpu->retained_buffer)
		return -ENODATA;
	dma_rmb();
	return simple_read_from_buffer(user, bytes, position,
				       vpu->retained_buffer + VPU_WORK_OFFSET, VPU_WORK_BYTES);
}

static const struct file_operations mt6885_vpu_fault_work_fops = {
	.owner = THIS_MODULE,
	.open = simple_open,
	.read = mt6885_vpu_fault_work_read,
	.llseek = default_llseek,
};

static int mt6885_vpu_resume(struct device *dev)
{
	struct mt6885_vpu *vpu = dev_get_drvdata(dev);

	return clk_bulk_prepare_enable(vpu->num_clocks, vpu->clocks);
}

static int mt6885_vpu_suspend(struct device *dev)
{
	struct mt6885_vpu *vpu = dev_get_drvdata(dev);

	clk_bulk_disable_unprepare(vpu->num_clocks, vpu->clocks);
	return 0;
}

static void mt6885_vpu_debugfs_remove(void *directory)
{
	debugfs_remove_recursive(directory);
}

static int mt6885_vpu_probe(struct platform_device *pdev)
{
	static const char * const node_names[] = { "apuvpu", "apuvpu1", "apuvpu2" };
	struct device *dev = &pdev->dev;
	struct mt6885_vpu *vpu;
	struct dentry *directory;
	int ret;

	vpu = devm_kzalloc(dev, sizeof(*vpu), GFP_KERNEL);
	if (!vpu)
		return -ENOMEM;
	vpu->dev = dev;
	if (device_property_present(dev, "mediatek,core-id")) {
		ret = device_property_read_u32(dev, "mediatek,core-id", &vpu->core_id);
		if (ret)
			return ret;
	}
	if (vpu->core_id > 2)
		return -EINVAL;
	vpu->address = VPU_ADDRESS(vpu->core_id);
	mutex_init(&vpu->lock);
	init_completion(&vpu->ready);
	vpu->config = syscon_regmap_lookup_by_phandle(dev->of_node, "mediatek,config");
	if (IS_ERR(vpu->config))
		return dev_err_probe(dev, PTR_ERR(vpu->config), "Cannot get VPU controls\n");
	vpu->num_clocks = devm_clk_bulk_get_all(dev, &vpu->clocks);
	if (vpu->num_clocks < 0)
		return vpu->num_clocks;
	if (vpu->num_clocks != 3)
		return -EINVAL;
	vpu->irq = platform_get_irq(pdev, 0);
	if (vpu->irq < 0)
		return vpu->irq;
	ret = devm_request_threaded_irq(dev, vpu->irq, NULL, mt6885_vpu_interrupt,
					IRQF_ONESHOT | IRQF_NO_AUTOEN, dev_name(dev), vpu);
	if (ret)
		return ret;
	ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(34));
	if (ret)
		return ret;
	platform_set_drvdata(pdev, vpu);
	ret = devm_pm_runtime_enable(dev);
	if (ret)
		return ret;
	directory = debugfs_create_dir(dev_name(dev), NULL);
	if (IS_ERR(directory))
		return PTR_ERR(directory);
	ret = devm_add_action_or_reset(dev, mt6885_vpu_debugfs_remove, directory);
	if (ret)
		return ret;
	debugfs_create_file("boot_test", 0400, directory, vpu, &mt6885_vpu_boot_fops);
	debugfs_create_file("mailbox_test", 0400, directory, vpu, &mt6885_vpu_mailbox_fops);
	debugfs_create_file("fault_work", 0400, directory, vpu, &mt6885_vpu_fault_work_fops);
	debugfs_create_file("loader_test", 0400, directory, vpu, &mt6885_vpu_loader_fops);
	if (!vpu->core_id) {
		debugfs_create_file("vector_test", 0400, directory, vpu,
				    &mt6885_vpu_vector_fops);
		debugfs_create_file("trax_test", 0400, directory, vpu,
				    &mt6885_vpu_trax_fops);
		debugfs_create_file("image_test", 0400, directory, vpu,
				    &mt6885_vpu_image_fops);
		debugfs_create_file("request_test", 0400, directory, vpu,
				    &mt6885_vpu_request_fops);
		debugfs_create_file("call_test", 0400, directory, vpu,
				    &mt6885_vpu_call_fops);
	}
	debugfs_create_file("image_packed_test", 0400, directory, vpu,
			    &mt6885_vpu_image_packed_fops);
	vpu->misc.minor = MISC_DYNAMIC_MINOR;
	vpu->misc.name = node_names[vpu->core_id];
	vpu->misc.fops = &mt6885_vpu_fops;
	vpu->misc.parent = dev;
	vpu->misc.mode = 0600;
	ret = misc_register(&vpu->misc);
	if (ret)
		return ret;
	return devm_add_action_or_reset(dev, mt6885_vpu_misc_remove, &vpu->misc);
}

static const struct of_device_id mt6885_vpu_of_match[] = {
	{ .compatible = "mediatek,mt6885-apu-vpu" },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6885_vpu_of_match);

static DEFINE_RUNTIME_DEV_PM_OPS(mt6885_vpu_pm_ops, mt6885_vpu_suspend,
				mt6885_vpu_resume, NULL);

static struct platform_driver mt6885_vpu_driver = {
	.probe = mt6885_vpu_probe,
	.driver = {
		.name = "mt6885-apu-vpu",
		.of_match_table = mt6885_vpu_of_match,
		.pm = pm_ptr(&mt6885_vpu_pm_ops),
		.suppress_bind_attrs = true,
	},
};
module_platform_driver(mt6885_vpu_driver);

MODULE_DESCRIPTION("MediaTek MT6885 APU Xtensa VPU firmware boot diagnostics");
MODULE_LICENSE("GPL");
