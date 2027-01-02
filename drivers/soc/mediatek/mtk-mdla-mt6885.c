// SPDX-License-Identifier: GPL-2.0-only
/* MT6885 MDLA register access for staged APU hardware bring-up. */

#include <crypto/sha2.h>
#include <linux/arm-smccc.h>
#include <linux/capability.h>
#include <linux/clk.h>
#include <linux/compat.h>
#include <linux/completion.h>
#include <linux/debugfs.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/firmware.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/iommu.h>
#include <linux/kref.h>
#include <linux/ktime.h>
#include <linux/mfd/syscon.h>
#include <linux/miscdevice.h>
#include <linux/mutex.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/regmap.h>
#include <linux/seq_file.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>
#include <linux/unaligned.h>
#include <uapi/misc/mt6885-apu.h>

#define MDLA_REVISION	0x500
#define MDLA_INTP0	0x504
#define MDLA_INTP2	0x50c
#define MDLA_CDMA1	0x514
#define MDLA_CDMA2	0x518
#define MDLA_CDMA3	0x51c
#define MDLA_CDMA4	0x520
#define MDLA_FIN0	0x534
#define MDLA_FIN3	0x584
#define MDLA_DONE	BIT(2)
#define MDLA_PMU_IRQ	BIT(9)
#define MDLA_IRQ_MASK	GENMASK(20, 0)
#define MDLA_CONFIG_AXI	0x120
#define MDLA_CONFIG_AXI1 0x124
#define MDLA_AXI_MMU	(BIT(1) | BIT(10))
#define MT6885_APU_SMC	0xc200051e
#define REVISER_BOUNDARY 0
#define REVISER_READ	2
#define REVISER_CONTEXT 5
#define REVISER_INIT_IP 7
#define MDLA_COMMAND_SIZE 448
#define MDLA_DONE_ID 1
#define MDLA_CHAIN_COMMANDS 73
#define MDLA_SWCMD_ID 0x150
#define MDLA_SWCMD_INTERRUPT 0x154
#define MDLA_SWCMD_CONTROL 0x15c
#define MDLA_SWCMD_INTERRUPT_ENABLE BIT(24)
#define MDLA_SWCMD_FLOW_MASK (BIT(15) | BIT(16))
#define MDLA_CLOCK_CLEAR 0x8
#define MDLA_ENG0 0x550
#define MDLA_ENG1 0x554
#define MDLA_ENG2 0x558
#define MDLA_ENG11 0x57c

struct mt6885_mdla_vector {
	const char *name;
	u32 file_bytes;
	u32 header_bytes;
	u32 input_bytes;
	u32 weight_bytes;
	u32 quant_bytes;
	u32 output_bytes;
	u8 digest[SHA256_DIGEST_SIZE];
};

static const struct mt6885_mdla_vector mt6885_mdla_depthwise = {
	.name = "mediatek/mt6885/mdla-depthwise.vec",
	.file_bytes = 593824,
	.header_bytes = 32,
	.input_bytes = 528192,
	.weight_bytes = 1536,
	.quant_bytes = 128,
	.output_bytes = 31744,
	.digest = {
		0x80, 0xf3, 0x37, 0x5c, 0xbe, 0x2e, 0x88, 0x98,
		0x02, 0x7c, 0xe1, 0x0f, 0xfa, 0x4c, 0xc1, 0x25,
		0xbb, 0x2a, 0x04, 0xfa, 0xeb, 0x6d, 0x46, 0x81,
		0x38, 0x0f, 0xb6, 0x5c, 0xaf, 0xd3, 0x97, 0x5d,
	},
};

static const struct mt6885_mdla_vector mt6885_mdla_maxpower = {
	.name = "mediatek/mt6885/mdla-maxpower.vec",
	.file_bytes = 5065828,
	.header_bytes = 36,
	.input_bytes = 574592,
	.weight_bytes = 294912,
	.quant_bytes = 1536,
	.output_bytes = 2097152,
	.digest = {
		0xdb, 0x11, 0xdf, 0xea, 0x55, 0x97, 0x2f, 0xce,
		0xbf, 0x89, 0x0b, 0xbf, 0xea, 0x6b, 0x7c, 0x04,
		0xbb, 0x6c, 0x75, 0x39, 0x62, 0x23, 0x60, 0x04,
		0x4b, 0xca, 0x11, 0xc9, 0x6f, 0xa5, 0xa8, 0xd3,
	},
};

struct mt6885_mdla {
	struct device *dev;
	void __iomem *base;
	struct regmap *config;
	struct completion done;
	u32 completed_id;
	u32 interrupt_count;
	int irq;
	bool faulted;
	struct clk_bulk_data *clocks;
	int num_clocks;
	struct miscdevice misc;
	struct kref ref;
	/* Serialize register tests, cached identification and device removal. */
	struct mutex lock;
	u32 hw_revision;
	u8 core_id;
	bool revision_valid;
	bool removed;
};

static int mt6885_mdla_revision_get(void *data, u64 *value)
{
	struct mt6885_mdla *mdla = data;
	int ret;

	guard(mutex)(&mdla->lock);
	if (mdla->removed)
		return -ENODEV;
	if (mdla->faulted)
		return -EIO;

	ret = pm_runtime_resume_and_get(mdla->dev);
	if (ret < 0)
		return ret;

	*value = readl(mdla->base + MDLA_REVISION);
	ret = pm_runtime_put_sync_suspend(mdla->dev);
	if (ret < 0)
		return ret;
	if (*value == U32_MAX)
		return -EIO;
	mdla->hw_revision = *value;
	mdla->revision_valid = true;
	return 0;
}
DEFINE_DEBUGFS_ATTRIBUTE(mt6885_mdla_revision_fops, mt6885_mdla_revision_get,
			 NULL, "0x%08llx\n");

static int mt6885_mdla_dma_test(struct mt6885_mdla *mdla,
				struct mt6885_apu_dma_test *test)
{
	const size_t bytes = SZ_64K;
	struct iommu_domain *domain;
	dma_addr_t dma;
	void *buffer;
	int ret, put_ret;

	guard(mutex)(&mdla->lock);
	if (mdla->removed)
		return -ENODEV;
	if (mdla->faulted)
		return -EIO;
	domain = iommu_get_domain_for_dev(mdla->dev);
	if (!domain || !(domain->type & __IOMMU_DOMAIN_PAGING))
		return -ENODEV;

	ret = pm_runtime_resume_and_get(mdla->dev);
	if (ret < 0)
		return ret;
	buffer = dma_alloc_coherent(mdla->dev, bytes, &dma, GFP_KERNEL);
	if (!buffer) {
		ret = -ENOMEM;
		goto suspend;
	}
	if (upper_32_bits(dma) != 3 || upper_32_bits(dma + bytes - 1) != 3) {
		ret = -ERANGE;
		goto free;
	}
	memset(buffer, 0x5a, bytes);
	for (size_t offset = 0; offset < bytes; offset += PAGE_SIZE) {
		void *address = buffer + offset;
		phys_addr_t expected;

		if (is_vmalloc_addr(address))
			expected = page_to_phys(vmalloc_to_page(address));
		else
			expected = virt_to_phys(address);
		if (iommu_iova_to_phys(domain, dma + offset) != expected) {
			ret = -EIO;
			goto free;
		}
	}
	test->iova = dma;
	test->bytes = bytes;
	test->pages = bytes / PAGE_SIZE;
	ret = 0;
free:
	dma_free_coherent(mdla->dev, bytes, buffer, dma);
suspend:
	put_ret = pm_runtime_put_sync_suspend(mdla->dev);
	return ret ? ret : min(put_ret, 0);
}

static irqreturn_t mt6885_mdla_interrupt(int irq, void *data)
{
	struct mt6885_mdla *mdla = data;
	u32 status = readl(mdla->base + MDLA_INTP0);

	if (!(status & (MDLA_DONE | MDLA_PMU_IRQ)))
		return IRQ_NONE;
	if (status & MDLA_DONE) {
		/* FIN0 latches the completed command identifier. */
		readl(mdla->base + MDLA_FIN0);
		mdla->completed_id = readl(mdla->base + MDLA_FIN3);
		mdla->interrupt_count++;
	}
	writel(status & (MDLA_DONE | MDLA_PMU_IRQ), mdla->base + MDLA_INTP0);
	if (status & MDLA_DONE)
		complete(&mdla->done);
	return IRQ_HANDLED;
}

static int mt6885_mdla_context(struct mt6885_mdla *mdla)
{
	struct arm_smccc_res res;
	u32 shift = mdla->core_id * 4;
	u32 boundary = (U32_MAX & ~(0xf << shift)) | (3 << shift);
	u32 offset = 0x308 + mdla->core_id * 4;

	/* Initialize the protected address-routing IP before selecting a context. */
	arm_smccc_smc(MT6885_APU_SMC, REVISER_INIT_IP, 0, 0, 0, 0, 0, 0, &res);
	if (res.a0)
		return -EIO;
	/* Use the stock firmware service for the protected REVISER registers. */
	arm_smccc_smc(MT6885_APU_SMC, REVISER_BOUNDARY, boundary, U32_MAX,
		      U32_MAX, 0, 0, 0, &res);
	if (res.a0)
		return -EIO;
	arm_smccc_smc(MT6885_APU_SMC, REVISER_CONTEXT, offset, 0, 0, 0, 0, 0, &res);
	if (res.a0)
		return -EIO;
	arm_smccc_smc(MT6885_APU_SMC, REVISER_READ, offset, 0, 0, 0, 0, 0, &res);
	if (res.a0 || (res.a1 & (GENMASK(25, 21) | GENMASK(1, 0))) != 3)
		return -EIO;
	return 0;
}

static int mt6885_mdla_run(struct mt6885_mdla *mdla, dma_addr_t dma, u32 commands,
			   struct mt6885_apu_selftest *result)
{
	u64 start;
	int ret;

	ret = regmap_write(mdla->config, MDLA_CLOCK_CLEAR, U32_MAX);
	if (!ret)
		ret = regmap_update_bits(mdla->config, MDLA_CONFIG_AXI,
					 MDLA_AXI_MMU, MDLA_AXI_MMU);
	if (!ret)
		ret = regmap_update_bits(mdla->config, MDLA_CONFIG_AXI1,
					 MDLA_AXI_MMU, MDLA_AXI_MMU);
	if (ret)
		return ret;
	writel(0, mdla->base + MDLA_ENG0);
	writel(0, mdla->base + MDLA_ENG1);
	writel(0, mdla->base + MDLA_ENG2);
	writel(0x600, mdla->base + MDLA_ENG11);
	writel(MDLA_DONE | MDLA_PMU_IRQ, mdla->base + MDLA_INTP0);
	reinit_completion(&mdla->done);
	mdla->interrupt_count = 0;
	mdla->completed_id = 0;
	writel(MDLA_IRQ_MASK & ~MDLA_DONE, mdla->base + MDLA_INTP2);
	enable_irq(mdla->irq);
	dma_wmb();
	start = ktime_get_ns();
	writel(lower_32_bits(dma), mdla->base + MDLA_CDMA1);
	writel(commands, mdla->base + MDLA_CDMA2);
	writel(MDLA_DONE_ID, mdla->base + MDLA_CDMA3);
	if (!wait_for_completion_timeout(&mdla->done, msecs_to_jiffies(2000))) {
		ret = -ETIMEDOUT;
		goto fault;
	}
	result->elapsed_ns = ktime_get_ns() - start;
	disable_irq(mdla->irq);
	writel(MDLA_IRQ_MASK, mdla->base + MDLA_INTP2);
	if (mdla->completed_id != commands ||
	    readl(mdla->base + MDLA_CDMA4) != MDLA_DONE_ID) {
		ret = -EIO;
		goto retain;
	}
	result->completed_id = mdla->completed_id;
	result->interrupts = mdla->interrupt_count;
	return 0;
fault:
	writel(MDLA_IRQ_MASK, mdla->base + MDLA_INTP2);
	disable_irq(mdla->irq);
retain:
	/* Keep backing pages and power valid while DMA state is uncertain. */
	mdla->faulted = true;
	dev_err(mdla->dev, "MDLA completion invalid, int=%#x fin=%#x cdma=%#x, reboot required\n",
		readl(mdla->base + MDLA_INTP0), readl(mdla->base + MDLA_FIN3),
		readl(mdla->base + MDLA_CDMA4));
	return ret;
}

#define MDLA_DEPTHWISE_PATTERNS 12
#define MDLA_DEPTHWISE_PARAMETER_PATTERNS 24

static u8 mt6885_mdla_depthwise_input(u32 pattern, u32 index)
{
	static const u8 values[] = { 0, 1, 8, 9, 10, 127, 254, 255 };
	u32 value;

	if (pattern <= ARRAY_SIZE(values))
		return values[pattern - 1];
	switch (pattern) {
	case 9:
		return (index / 32 + index % 32) & 1 ? 255 : 0;
	case 10:
		return index * 17 + (index / 32) * 53;
	case 11:
		return index == 0 || index == 528191 ? 255 : 9;
	default:
		/* A reproducible integer hash, with no global random state. */
		value = index + 1;
		value ^= value >> 16;
		value *= 0x7feb352d;
		value ^= value >> 15;
		value *= 0x846ca68b;
		return value ^ (value >> 16);
	}
}

/* Fixed parameter cases change tensor data and arithmetic, never DMA geometry. */
static void mt6885_mdla_depthwise_parameters(u32 pattern, u8 *weights, u8 *quant, u8 *command)
{
	static const s32 accumulators[] = { -255, -7, -5, -3, -2, -1, 0, 1,
					    2, 3, 5, 7, 255 };
	u32 multiplier = 0x46a9abe4;
	u32 shift = 7;
	u8 input_zero = 9, output_zero = 246;

	if (pattern <= MDLA_DEPTHWISE_PATTERNS)
		return;
	memset(weights, 0, 1536);
	for (u32 tap = 0; tap < 42; tap++) {
		for (u32 channel = 0; channel < 32; channel++) {
			u8 weight;

			switch (pattern) {
			case 13:
				weight = 0;
				break;
			case 14:
			case 17:
			case 18:
				weight = 1;
				break;
			case 15:
				weight = 255;
				break;
			case 16:
				weight = tap == channel % 42 ? channel + 1 : 0;
				break;
			default:
				weight = 0;
				break;
			}
			weights[tap * 32 + channel] = weight;
		}
	}
	if (pattern == 17 || pattern == 18) {
		/* 6-by-7 averaging, with opposite input/output zero points. */
		input_zero = pattern == 17 ? 0 : 255;
		output_zero = input_zero;
		multiplier = 1636178018;
		shift = 5;
	} else if (pattern >= 19) {
		output_zero = 128;
		multiplier = pattern == 23 ? 1 : 0x40000000;
		shift = pattern == 20 ? 1 : pattern == 21 ? 7 : pattern == 22 ? 31 : 0;
		if (pattern == 24)
			multiplier = 0x7fffffff;
	}
	for (u32 channel = 0; channel < 32; channel++) {
		s32 bias = 0;

		for (u32 tap = 0; tap < 42; tap++)
			bias -= input_zero * weights[tap * 32 + channel];
		if (pattern >= 19)
			bias = accumulators[channel % ARRAY_SIZE(accumulators)];
		put_unaligned_le32(bias, quant + channel * 4);
	}
	put_unaligned_le32(multiplier, command + 0x58);
	put_unaligned_le32(shift << 8 | output_zero, command + 0x5c);
	put_unaligned_le32(input_zero << 16, command + 0xc4);
}

/* Fixed unsigned 6-by-7 depthwise geometry, stride four, no spatial padding. */
static void mt6885_mdla_depthwise_reference(const u8 *input, const u8 *weights,
					    const u8 *quant, const u8 *command, u8 *output)
{
	s32 multiplier = get_unaligned_le32(command + 0x58);
	u32 control = get_unaligned_le32(command + 0x5c);
	u32 shift = control >> 8;
	u8 zero_point = control;

	for (u32 y = 0; y < 31; y++) {
		for (u32 x = 0; x < 32; x++) {
			for (u32 channel = 0; channel < 32; channel++) {
				s32 accumulator = get_unaligned_le32(quant + channel * 4);
				s64 scaled;

				for (u32 ky = 0; ky < 6; ky++) {
					for (u32 kx = 0; kx < 7; kx++) {
						u32 source = ((y * 4 + ky) * 131 + x * 4 + kx) * 32;
						u32 coefficient = (ky * 7 + kx) * 32;

						accumulator += input[source + channel] *
							       weights[coefficient + channel];
					}
				}
				/*
				 * Q31 nearest rounding, followed by signed shift rounding.
				 * The parameter cases include exact halfway products.
				 */
				scaled = ((s64)accumulator * multiplier + (1LL << 30)) >> 31;
				if (shift)
					scaled = (scaled + (1LL << (shift - 1)) -
						  (scaled < 0)) >> shift;
				output[(y * 32 + x) * 32 + channel] =
					clamp_val(scaled + zero_point, 0, 255);
			}
		}
		cond_resched();
	}
}

struct mt6885_mdla_depthwise_io {
	const u8 *input;
	const u8 *weights;
	const u8 *bias;
	u8 *output;
	u32 multiplier;
	u32 shift;
	u8 input_zero;
	u8 output_zero;
};

static int mt6885_mdla_selftest(struct mt6885_mdla *mdla,
				struct mt6885_apu_selftest *result,
				const struct mt6885_mdla_vector *vector, bool chain, u32 pattern,
				const struct mt6885_mdla_depthwise_io *io)
{
	const struct firmware *firmware;
	const u8 *input, *weights, *quant, *golden, *mask;
	u8 *reference = NULL;
	u32 commands = chain ? MDLA_CHAIN_COMMANDS : 1;
	size_t input_offset = PAGE_ALIGN(commands * MDLA_COMMAND_SIZE);
	size_t weight_offset = input_offset + PAGE_ALIGN(vector->input_bytes);
	size_t quant_offset = weight_offset + PAGE_ALIGN(vector->weight_bytes);
	size_t output_offset = quant_offset + PAGE_ALIGN(vector->quant_bytes);
	size_t output_stride = PAGE_ALIGN(vector->output_bytes);
	size_t buffer_bytes = output_offset + commands * output_stride;
	u8 digest[SHA256_DIGEST_SIZE];
	dma_addr_t dma;
	u8 *buffer;
	int ret, put_ret;

	guard(mutex)(&mdla->lock);
	if (mdla->removed)
		return -ENODEV;
	if (mdla->faulted)
		return -EIO;
	if (!device_iommu_mapped(mdla->dev))
		return -ENODEV;
	ret = request_firmware_direct(&firmware, vector->name, mdla->dev);
	if (ret)
		return ret;
	/* Accept only the device-owned functional vectors, never arbitrary commands. */
	if (firmware->size != vector->file_bytes) {
		ret = -EINVAL;
		goto release;
	}
	sha256(firmware->data, firmware->size, digest);
	if (memcmp(digest, vector->digest, sizeof(digest))) {
		ret = -EINVAL;
		goto release;
	}
	if (pattern || io) {
		if (pattern > MDLA_DEPTHWISE_PARAMETER_PATTERNS || chain || (pattern && io) ||
		    vector != &mt6885_mdla_depthwise) {
			ret = -EINVAL;
			goto release;
		}
		reference = kvmalloc(vector->output_bytes + vector->weight_bytes +
				     vector->quant_bytes, GFP_KERNEL);
		if (!reference) {
			ret = -ENOMEM;
			goto release;
		}
	}
	ret = pm_runtime_resume_and_get(mdla->dev);
	if (ret < 0)
		goto release;
	ret = mt6885_mdla_context(mdla);
	if (ret)
		goto suspend;
	buffer = dma_alloc_coherent(mdla->dev, buffer_bytes, &dma, GFP_KERNEL);
	if (!buffer) {
		ret = -ENOMEM;
		goto suspend;
	}
	if (upper_32_bits(dma) != 3 || upper_32_bits(dma + buffer_bytes - 1) != 3) {
		ret = -ERANGE;
		goto free;
	}
	input = firmware->data + vector->header_bytes + MDLA_COMMAND_SIZE;
	weights = input + vector->input_bytes;
	quant = weights + vector->weight_bytes;
	golden = quant + vector->quant_bytes;
	mask = golden + vector->output_bytes;
	memset(buffer, 0, buffer_bytes);
	if (io) {
		input = io->input;
		weights = io->weights;
		quant = io->bias;
	}
	memcpy(buffer + input_offset, input, vector->input_bytes);
	memcpy(buffer + weight_offset, weights, vector->weight_bytes);
	memcpy(buffer + quant_offset, quant, vector->quant_bytes);
	if (pattern) {
		for (u32 i = 0; i < vector->input_bytes; i++)
			buffer[input_offset + i] = mt6885_mdla_depthwise_input(pattern, i);
	}
	for (u32 i = 0; i < commands; i++) {
		u8 *command = buffer + i * MDLA_COMMAND_SIZE;
		size_t offset = output_offset + i * output_stride;
		u32 interrupt;

		memcpy(command, firmware->data + vector->header_bytes, MDLA_COMMAND_SIZE);
		memset(buffer + offset, 0xcd, vector->output_bytes);
		put_unaligned_le32(lower_32_bits(dma + input_offset), command);
		put_unaligned_le32(lower_32_bits(dma + weight_offset), command + 4);
		put_unaligned_le32(lower_32_bits(dma + offset), command + 8);
		if (vector == &mt6885_mdla_depthwise) {
			put_unaligned_le32(lower_32_bits(dma + quant_offset), command + 0x54);
		} else {
			put_unaligned_le32(lower_32_bits(dma + quant_offset), command + 0xd8);
			put_unaligned_le32(lower_32_bits(dma + quant_offset + 1024),
					   command + 0xd4);
		}
		put_unaligned_le32(i + 1, command + MDLA_SWCMD_ID);
		interrupt = get_unaligned_le32(command + MDLA_SWCMD_INTERRUPT);
		interrupt &= ~MDLA_SWCMD_INTERRUPT_ENABLE;
		if (i + 1 == commands)
			interrupt |= MDLA_SWCMD_INTERRUPT_ENABLE;
		put_unaligned_le32(interrupt, command + MDLA_SWCMD_INTERRUPT);
		put_unaligned_le32(get_unaligned_le32(command + MDLA_SWCMD_CONTROL) &
				   ~MDLA_SWCMD_FLOW_MASK, command + MDLA_SWCMD_CONTROL);
	}
	if (io) {
		put_unaligned_le32(io->multiplier, buffer + 0x58);
		put_unaligned_le32(io->shift << 8 | io->output_zero, buffer + 0x5c);
		put_unaligned_le32(io->input_zero << 16, buffer + 0xc4);
	}
	if (pattern || io) {
		if (pattern)
			mt6885_mdla_depthwise_parameters(pattern, buffer + weight_offset,
							 buffer + quant_offset, buffer);
		mt6885_mdla_depthwise_reference(buffer + input_offset, buffer + weight_offset,
						buffer + quant_offset, buffer, reference);
		memcpy(reference + vector->output_bytes, buffer + weight_offset,
		       vector->weight_bytes);
		memcpy(reference + vector->output_bytes + vector->weight_bytes,
		       buffer + quant_offset, vector->quant_bytes);
		golden = reference;
	}

	ret = mt6885_mdla_run(mdla, dma, commands, result);
	if (mdla->faulted)
		goto release;
	if (ret)
		goto free;

	dma_rmb();
	if (pattern || io) {
		for (u32 i = 0; i < vector->input_bytes; i++) {
			u8 expected = io ? input[i] : mt6885_mdla_depthwise_input(pattern, i);

			if (buffer[input_offset + i] != expected) {
				ret = -EIO;
				goto free;
			}
		}
		if (memcmp(buffer + weight_offset, reference + vector->output_bytes,
			   vector->weight_bytes) ||
		    memcmp(buffer + quant_offset,
			   reference + vector->output_bytes + vector->weight_bytes,
			   vector->quant_bytes) ||
		    memchr_inv(buffer + MDLA_COMMAND_SIZE, 0, input_offset - MDLA_COMMAND_SIZE) ||
		    memchr_inv(buffer + input_offset + vector->input_bytes, 0,
			       weight_offset - input_offset - vector->input_bytes) ||
		    memchr_inv(buffer + weight_offset + vector->weight_bytes, 0,
			       quant_offset - weight_offset - vector->weight_bytes) ||
		    memchr_inv(buffer + quant_offset + vector->quant_bytes, 0,
			       output_offset - quant_offset - vector->quant_bytes) ||
		    memchr_inv(buffer + output_offset + vector->output_bytes, 0,
			       output_stride - vector->output_bytes)) {
			ret = -EIO;
			goto free;
		}
	}
	result->completed_id = mdla->completed_id;
	result->interrupts = mdla->interrupt_count;
	for (u32 command = 0; command < commands; command++) {
		u8 *output = buffer + output_offset + command * output_stride;

		for (u32 i = 0; i < vector->output_bytes; i++) {
			if (!mask[i])
				continue;
			result->compared_bytes++;
			if ((output[i] & mask[i]) != (golden[i] & mask[i]))
				result->mismatched_bytes++;
		}
	}

	ret = 0;
	if (io) {
		if (result->mismatched_bytes || result->interrupts != 1)
			ret = -EIO;
		else
			memcpy(io->output, buffer + output_offset, vector->output_bytes);
	}
free:
	dma_free_coherent(mdla->dev, buffer_bytes, buffer, dma);
suspend:
	put_ret = pm_runtime_put_sync_suspend(mdla->dev);
	if (!ret && put_ret < 0)
		ret = put_ret;
release:
	kvfree_sensitive(reference, vector->output_bytes + vector->weight_bytes +
			 vector->quant_bytes);
	release_firmware(firmware);
	return ret;
}

static int mt6885_mdla_chain_test_get(void *data, u64 *value)
{
	struct mt6885_apu_selftest result = {};
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	ret = mt6885_mdla_selftest(data, &result, &mt6885_mdla_depthwise,
				   true, 0, NULL);
	if (ret)
		return ret;
	if (result.compared_bytes != MDLA_CHAIN_COMMANDS * mt6885_mdla_depthwise.output_bytes ||
	    result.mismatched_bytes || result.interrupts != 1)
		return -EIO;
	*value = result.compared_bytes;
	return 0;
}
DEFINE_DEBUGFS_ATTRIBUTE(mt6885_mdla_chain_test_fops, mt6885_mdla_chain_test_get,
			 NULL, "%llu\n");

static int mt6885_mdla_depthwise_patterns(struct mt6885_mdla *mdla, u64 *value,
					  u32 first, u32 last)
{
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	*value = 0;
	for (u32 pattern = first; pattern <= last; pattern++) {
		struct mt6885_apu_selftest result = {};

		ret = mt6885_mdla_selftest(mdla, &result, &mt6885_mdla_depthwise,
					   false, pattern, NULL);
		if (ret)
			return ret;
		if (result.compared_bytes != mt6885_mdla_depthwise.output_bytes ||
		    result.mismatched_bytes || result.interrupts != 1) {
			dev_err(mdla->dev, "Depthwise pattern %u failed, compared=%u mismatched=%u irq=%u\n",
				pattern, result.compared_bytes, result.mismatched_bytes,
				result.interrupts);
			return -EIO;
		}
		*value += result.compared_bytes;
	}
	return 0;
}

static int mt6885_mdla_depthwise_range_get(void *data, u64 *value)
{
	return mt6885_mdla_depthwise_patterns(data, value, 1, MDLA_DEPTHWISE_PATTERNS);
}

static int mt6885_mdla_depthwise_parameter_get(void *data, u64 *value)
{
	return mt6885_mdla_depthwise_patterns(data, value, MDLA_DEPTHWISE_PATTERNS + 1,
					     MDLA_DEPTHWISE_PARAMETER_PATTERNS);
}
DEFINE_DEBUGFS_ATTRIBUTE(mt6885_mdla_depthwise_parameter_fops, mt6885_mdla_depthwise_parameter_get,
			 NULL, "%llu\n");

DEFINE_DEBUGFS_ATTRIBUTE(mt6885_mdla_depthwise_range_fops, mt6885_mdla_depthwise_range_get,
			 NULL, "%llu\n");

/* Private diagnostic images are made by the native offline model loader. */
struct mt6885_mdla_model {
	const char *name;
	u8 digest[SHA256_DIGEST_SIZE];
};

static const struct mt6885_mdla_model mt6885_mdla_model_portrait = {
	.name = "mediatek/mt6885/mdla-awb.diag",
	.digest = {
		0x52, 0xb9, 0x65, 0xdd, 0x2e, 0x7b, 0x54, 0x93,
		0xe5, 0x8f, 0x40, 0x64, 0x49, 0xa5, 0x9f, 0x54,
		0xc4, 0x04, 0xa7, 0xf1, 0x9f, 0x70, 0x16, 0xbf,
		0xac, 0xbb, 0xb6, 0xe2, 0x09, 0x61, 0xf9, 0x4a,
	},
};

static const struct mt6885_mdla_model mt6885_mdla_model_landscape = {
	.name = "mediatek/mt6885/mdla-awb-landscape.diag",
	.digest = {
		0x71, 0xef, 0x10, 0x8b, 0x80, 0xda, 0x61, 0xc6,
		0x13, 0x9e, 0x5c, 0xd6, 0xe8, 0xbc, 0xfc, 0xa6,
		0x48, 0x18, 0x71, 0xf1, 0x0f, 0x3d, 0x1f, 0xe2,
		0xca, 0x05, 0x51, 0x2f, 0xf0, 0x59, 0x4f, 0x1d,
	},
};

#define MDLA_MODEL_ARENA_BYTES 7606272
#define MDLA_MODEL_HEADER_BYTES 4096
#define MDLA_MODEL_COMMAND_OFFSET 7573504
#define MDLA_MODEL_COMMAND_BYTES (73 * MDLA_COMMAND_SIZE)
#define MDLA_MODEL_INPUT_OFFSET 5103616
#define MDLA_MODEL_INPUT_BYTES 262144
#define MDLA_MODEL_OUTPUT_OFFSET 7331840
#define MDLA_MODEL_OUTPUT_BYTES 237600
#define MDLA_MODEL_RELOCATIONS 254

#define MDLA_POINTWISE_COMMAND 3
#define MDLA_POINTWISE_PATTERNS 6
#define MDLA_POINTWISE_PARAMETER_PATTERNS 24
#define MDLA_POINTWISE_INPUT_OFFSET 6938624
#define MDLA_POINTWISE_INPUT_BYTES 262144
#define MDLA_POINTWISE_OUTPUT_OFFSET 5365760
#define MDLA_POINTWISE_OUTPUT_BYTES 1572864
#define MDLA_POINTWISE_WEIGHT_OFFSET 4964352
#define MDLA_POINTWISE_BIAS_OFFSET 4956160

#define MDLA_SPATIAL_PATTERNS 12
#define MDLA_SPATIAL_INPUT_OFFSET MDLA_MODEL_INPUT_OFFSET
#define MDLA_SPATIAL_OUTPUT_OFFSET 5365760
#define MDLA_SPATIAL_OUTPUT_BYTES 524288
#define MDLA_SPATIAL_WEIGHT_OFFSET 5054464
#define MDLA_SPATIAL_BIAS_OFFSET 4546560
#define MDLA_SPATIAL_MASK_OFFSET 5095424
#define MDLA_SPATIAL_WEIGHT_BYTES 2048

enum mt6885_mdla_model_test {
	MDLA_MODEL_TEST_FULL,
	MDLA_MODEL_TEST_POINTWISE,
	MDLA_MODEL_TEST_POINTWISE_PARAMETERS,
	MDLA_MODEL_TEST_SPATIAL,
};

static u8 mt6885_mdla_pointwise_input(u32 pattern, u32 index)
{
	u32 pixel = index / 16;
	u32 channel = index % 16;

	switch (pattern) {
	case 0:
		return 0;
	case 1:
		return 1;
	case 2:
		return 137;
	case 3:
		return 255;
	case 4:
		return pixel * 17 + channel * 53;
	default:
		return channel == pixel % 16 ? 255 : 137;
	}
}

/* Change arithmetic data only, retaining the verified 128-by-128 geometry. */
static void mt6885_mdla_pointwise_parameters(u8 *buffer, u32 pattern)
{
	static const s32 accumulators[] = { -255, -7, -5, -3, -2, -1, 0, 1,
					    2, 3, 5, 7, 255 };
	u8 *command = buffer + MDLA_MODEL_COMMAND_OFFSET +
		      MDLA_POINTWISE_COMMAND * MDLA_COMMAND_SIZE;
	u8 *weights = buffer + MDLA_POINTWISE_WEIGHT_OFFSET;
	u8 *bias = buffer + MDLA_POINTWISE_BIAS_OFFSET;
	u32 multiplier = 0x40000000;
	u32 shift = 4;
	u8 input_zero = 137, weight_zero = 104, output_zero = 128;
	u32 control;

	if (pattern < MDLA_POINTWISE_PATTERNS)
		return;
	if (pattern == 12 || pattern == 13) {
		input_zero = pattern == 12 ? 0 : 255;
		weight_zero = input_zero;
		output_zero = input_zero;
		multiplier = 0x60000000;
		shift = 6;
	} else if (pattern >= 14 && pattern <= 19) {
		multiplier = pattern == 18 ? 1 : 0x40000000;
		shift = pattern == 15 ? 1 : pattern == 16 ? 7 : pattern == 17 ? 31 : 0;
		if (pattern == 19)
			multiplier = 0x7fffffff;
	} else if (pattern == 20) {
		shift = 17;
	} else if (pattern >= 21) {
		input_zero = pattern == 21 ? 0 : pattern == 22 ? 255 : 137;
		weight_zero = pattern == 21 ? 255 : pattern == 22 ? 0 : 127;
		multiplier = 0x79ab1234;
		shift = 12;
	}
	for (u32 channel = 0; channel < 96; channel++) {
		s32 value = 0;

		for (u32 ci = 0; ci < 16; ci++) {
			u32 offset = (channel / 16 * 2 + ci % 4 / 2) * 256 +
				     (ci / 4 * 16 + channel % 16) * 2 + ci % 2;
			u8 weight;

			switch (pattern) {
			case 7:
				weight = weight_zero + 1;
				break;
			case 8:
				weight = weight_zero - 1;
				break;
			case 9:
				weight = 0;
				break;
			case 10:
				weight = 255;
				break;
			case 11:
				weight = ci == channel % 16 ? weight_zero + 1 : weight_zero;
				break;
			case 12:
			case 13:
			case 21:
			case 22:
			case 23:
				weight = channel * 43 + ci * 71 + channel * ci * 3;
				break;
			default:
				weight = weight_zero;
				break;
			}
			weights[offset] = weight;
			value -= input_zero * ((s32)weight - weight_zero);
		}
		if (pattern >= 14 && pattern <= 19)
			value = accumulators[channel % ARRAY_SIZE(accumulators)];
		else if (pattern == 20)
			value = channel & 1 ? 16777215 : -16777216;
		put_unaligned_le32(value, bias + channel * 4);
	}
	put_unaligned_le32(multiplier, command + 0x58);
	control = get_unaligned_le32(command + 0x5c);
	control &= ~(GENMASK(22, 15) | GENMASK(12, 8) | GENMASK(7, 0));
	control |= weight_zero << 15 | shift << 8 | output_zero;
	put_unaligned_le32(control, command + 0x5c);
	put_unaligned_le32(input_zero << 16, command + 0xc4);
}

/* Independently index packed weights and calculate the fixed 1-by-1 layer. */
static int mt6885_mdla_pointwise_compare(struct mt6885_mdla *mdla,
					 const u8 *buffer, u32 pattern)
{
	const u8 *command = buffer + MDLA_MODEL_COMMAND_OFFSET +
			    MDLA_POINTWISE_COMMAND * MDLA_COMMAND_SIZE;
	const u8 *weights = buffer + MDLA_POINTWISE_WEIGHT_OFFSET;
	const u8 *bias = buffer + MDLA_POINTWISE_BIAS_OFFSET;
	const u8 *input = buffer + MDLA_POINTWISE_INPUT_OFFSET;
	const u8 *output = buffer + MDLA_POINTWISE_OUTPUT_OFFSET;
	u32 control = get_unaligned_le32(command + 0x5c);
	u32 shift = (control >> 8) & 31;
	u8 weight_zero = control >> 15;
	u8 output_zero = control;
	s32 multiplier = get_unaligned_le32(command + 0x58);
	u32 different = 0;
	u32 first = 0;
	u8 first_expected = 0;

	for (u32 pixel = 0; pixel < 128 * 128; pixel++) {
		for (u32 channel = 0; channel < 96; channel++) {
			s32 accumulator = get_unaligned_le32(bias + channel * 4);
			u32 at = pixel * 96 + channel;
			s64 scaled;
			u8 expected;

			for (u32 ci = 0; ci < 16; ci++) {
				u32 block = channel / 16;
				u32 half = ci % 4 / 2;
				u32 offset = (block * 2 + half) * 256 +
					     (ci / 4 * 16 + channel % 16) * 2 + ci % 2;

				accumulator += input[pixel * 16 + ci] *
					       ((s32)weights[offset] - weight_zero);
			}
			scaled = ((s64)accumulator * multiplier + (1LL << 30)) >> 31;
			if (shift)
				scaled = (scaled + (1LL << (shift - 1)) - (scaled < 0)) >> shift;
			expected = clamp_val(scaled + output_zero, 0, 255);
			if (output[at] != expected) {
				if (!different) {
					first = at;
					first_expected = expected;
				}
				different++;
			}
		}
		if (!(pixel % 128))
			cond_resched();
	}
	if (!different)
		return 0;
	dev_err(mdla->dev,
		"Pointwise pattern %u differs at %u bytes, first %u expected %u got %u\n",
		pattern, different, first, first_expected, output[first]);
	return -EIO;
}

static int mt6885_mdla_pointwise_prepare(u8 *buffer, dma_addr_t dma, u32 pattern)
{
	u8 *command = buffer + MDLA_MODEL_COMMAND_OFFSET +
		      MDLA_POINTWISE_COMMAND * MDLA_COMMAND_SIZE;

	if (get_unaligned_le32(command) != lower_32_bits(dma + MDLA_POINTWISE_INPUT_OFFSET) ||
	    get_unaligned_le32(command + 4) !=
		lower_32_bits(dma + MDLA_POINTWISE_WEIGHT_OFFSET) ||
	    get_unaligned_le32(command + 8) !=
		lower_32_bits(dma + MDLA_POINTWISE_OUTPUT_OFFSET) ||
	    get_unaligned_le32(command + 0x54) !=
		lower_32_bits(dma + MDLA_POINTWISE_BIAS_OFFSET))
		return -EINVAL;
	for (u32 i = 0; i < MDLA_POINTWISE_INPUT_BYTES; i++)
		buffer[MDLA_POINTWISE_INPUT_OFFSET + i] =
			mt6885_mdla_pointwise_input(pattern % MDLA_POINTWISE_PATTERNS, i);
	mt6885_mdla_pointwise_parameters(buffer, pattern);
	memset(buffer + MDLA_POINTWISE_OUTPUT_OFFSET, pattern & 1 ? 0xa5 : 0xcd,
	       MDLA_POINTWISE_OUTPUT_BYTES);
	put_unaligned_le32(1, command + MDLA_SWCMD_ID);
	put_unaligned_le32(MDLA_SWCMD_INTERRUPT_ENABLE, command + MDLA_SWCMD_INTERRUPT);
	put_unaligned_le32(get_unaligned_le32(command + MDLA_SWCMD_CONTROL) &
			   ~MDLA_SWCMD_FLOW_MASK, command + MDLA_SWCMD_CONTROL);
	return 0;
}

/* Synthetic NHWC pixels, with a fourth physical channel that must be ignored. */
static u8 mt6885_mdla_spatial_input(u32 pattern, u32 index)
{
	u32 pixel = index / 4;
	u32 channel = index % 4;

	if (channel == 3)
		return pixel * 29 + pattern * 47;
	switch (pattern) {
	case 0:
		return 0;
	case 1:
		return 128;
	case 2:
		return 255;
	case 4:
		return channel == pixel % 3 ? 255 : 128;
	case 5:
		return pixel / 256 == 0 || pixel % 256 == 0 ? 255 : 128;
	default:
		return pixel * 17 + channel * 53;
	}
}

/* Fixed 32-by-3-by-3-by-3 OHWI layout, with two 512-byte halves per OC block. */
static u32 mt6885_mdla_spatial_weight(u32 channel, u32 y, u32 x, u32 ci)
{
	return (channel / 16 * 2 + ci / 2) * 512 +
	       ((y * 3 + x) * 16 + channel % 16) * 2 + ci % 2;
}

static int mt6885_mdla_spatial_parameters(u8 *buffer, u32 pattern)
{
	static const s32 accumulators[] = { -255, -7, -3, -1, 0, 1, 3, 7, 255 };
	u8 *command = buffer + MDLA_MODEL_COMMAND_OFFSET;
	u8 *weights = buffer + MDLA_SPATIAL_WEIGHT_OFFSET;
	u8 *mask = buffer + MDLA_SPATIAL_MASK_OFFSET;
	u8 *bias = buffer + MDLA_SPATIAL_BIAS_OFFSET;
	u8 *packed;
	u32 control;

	if (pattern < 6)
		return 0;
	packed = kmalloc(MDLA_SPATIAL_WEIGHT_BYTES, GFP_KERNEL);
	if (!packed)
		return -ENOMEM;
	memset(packed, 139, MDLA_SPATIAL_WEIGHT_BYTES);
	for (u32 channel = 0; channel < 32; channel++) {
		s32 value = 0;

		for (u32 y = 0; y < 3; y++) {
			for (u32 x = 0; x < 3; x++) {
				for (u32 ci = 0; ci < 3; ci++) {
					u32 wi = mt6885_mdla_spatial_weight(channel, y, x, ci);
					u8 weight = 139;

					switch (pattern) {
					case 7:
						weight += y == 1 && x == 1 && ci == channel % 3;
						break;
					case 8:
						weight++;
						break;
					case 9:
						weight--;
						break;
					case 10:
						weight += y * 3 + x == channel % 9 &&
							  ci == channel % 3;
						break;
					case 11:
						weight = channel * 43 + y * 29 + x * 53 + ci * 71;
						break;
					}
					packed[wi] = weight;
					value -= 128 * ((s32)weight - 139);
				}
			}
		}
		if (pattern == 6)
			value = accumulators[channel % ARRAY_SIZE(accumulators)];
		put_unaligned_le32(value, bias + channel * 4);
	}
	/* Retain block pitch. A clear mask bit supplies the repeated 0x8b8b word. */
	memset(weights, 0, MDLA_SPATIAL_WEIGHT_BYTES);
	memset(mask, 0, MDLA_SPATIAL_WEIGHT_BYTES / 16);
	for (u32 block = 0; block < 4; block++) {
		u32 used = 0;

		for (u32 word = 0; word < 256; word++) {
			u16 value = get_unaligned_le16(packed + block * 512 + word * 2);

			if (value == 0x8b8b)
				continue;
			mask[block * 32 + word / 8] |= BIT(word % 8);
			put_unaligned_le16(value, weights + block * 512 + used);
			used += 2;
		}
	}
	kfree(packed);
	put_unaligned_le32(pattern == 7 || pattern == 10 ? 0x7fffffff : 0x40000000,
			   command + 0x58);
	control = get_unaligned_le32(command + 0x5c);
	control &= ~(GENMASK(12, 8) | GENMASK(7, 0));
	control |= (pattern == 6 || pattern == 7 || pattern == 10 ? 0 :
		    pattern == 11 ? 8 : 4) << 8 | 128;
	put_unaligned_le32(control, command + 0x5c);
	return 0;
}

static int mt6885_mdla_spatial_prepare(u8 *buffer, dma_addr_t dma, u32 pattern)
{
	u8 *command = buffer + MDLA_MODEL_COMMAND_OFFSET;
	int ret;

	if (get_unaligned_le32(command) != lower_32_bits(dma + MDLA_SPATIAL_INPUT_OFFSET) ||
	    get_unaligned_le32(command + 4) != lower_32_bits(dma + MDLA_SPATIAL_WEIGHT_OFFSET) ||
	    get_unaligned_le32(command + 8) != lower_32_bits(dma + MDLA_SPATIAL_OUTPUT_OFFSET) ||
	    get_unaligned_le32(command + 0x54) != lower_32_bits(dma + MDLA_SPATIAL_BIAS_OFFSET) ||
	    get_unaligned_le32(command + 0xb4) != lower_32_bits(dma + MDLA_SPATIAL_MASK_OFFSET))
		return -EINVAL;
	for (u32 i = 0; i < MDLA_MODEL_INPUT_BYTES; i++)
		buffer[MDLA_SPATIAL_INPUT_OFFSET + i] = mt6885_mdla_spatial_input(pattern, i);
	ret = mt6885_mdla_spatial_parameters(buffer, pattern);
	if (ret)
		return ret;
	memset(buffer + MDLA_SPATIAL_OUTPUT_OFFSET, pattern & 1 ? 0xa5 : 0xcd,
	       MDLA_SPATIAL_OUTPUT_BYTES);
	put_unaligned_le32(1, command + MDLA_SWCMD_ID);
	put_unaligned_le32(MDLA_SWCMD_INTERRUPT_ENABLE, command + MDLA_SWCMD_INTERRUPT);
	put_unaligned_le32(get_unaligned_le32(command + MDLA_SWCMD_CONTROL) &
			   ~MDLA_SWCMD_FLOW_MASK, command + MDLA_SWCMD_CONTROL);
	return 0;
}

static s32 mt6885_mdla_spatial_accumulate(const u8 *input, const u8 *weights,
					  u32 pixel, u32 channel, u8 weight_zero)
{
	s32 accumulator = 0;

	for (u32 ky = 0; ky < 3; ky++) {
		for (u32 kx = 0; kx < 3; kx++) {
			s32 iy = (pixel / 128) * 2 + ky;
			s32 ix = (pixel % 128) * 2 + kx;

			for (u32 ci = 0; ci < 3; ci++) {
				u32 wi = mt6885_mdla_spatial_weight(channel, ky, kx, ci);
				u8 value = 128;

				if (iy >= 0 && ix >= 0 && iy < 256 && ix < 256)
					value = input[(iy * 256 + ix) * 4 + ci];
				accumulator += value * ((s32)weights[wi] - weight_zero);
			}
		}
	}
	return accumulator;
}

static int mt6885_mdla_spatial_compare(struct mt6885_mdla *mdla, const u8 *buffer, u32 pattern)
{
	const u8 *command = buffer + MDLA_MODEL_COMMAND_OFFSET;
	const u8 *compressed = buffer + MDLA_SPATIAL_WEIGHT_OFFSET;
	const u8 *mask = buffer + MDLA_SPATIAL_MASK_OFFSET;
	const u8 *bias = buffer + MDLA_SPATIAL_BIAS_OFFSET;
	const u8 *input = buffer + MDLA_SPATIAL_INPUT_OFFSET;
	const u8 *output = buffer + MDLA_SPATIAL_OUTPUT_OFFSET;
	u32 control = get_unaligned_le32(command + 0x5c);
	u32 shift = (control >> 8) & 31;
	u8 weight_zero = control >> 15;
	u8 output_zero = control;
	s32 multiplier = get_unaligned_le32(command + 0x58);
	u8 *weights;
	u32 different = 0, first = 0;
	u8 first_expected = 0;
	int ret = 0;

	weights = kmalloc(MDLA_SPATIAL_WEIGHT_BYTES, GFP_KERNEL);
	if (!weights)
		return -ENOMEM;
	for (u32 block = 0; block < 4; block++) {
		u32 used = 0;

		for (u32 word = 0; word < 256; word++) {
			u16 value = 0x8b8b;

			if (mask[block * 32 + word / 8] & BIT(word % 8)) {
				value = get_unaligned_le16(compressed + block * 512 + used);
				used += 2;
			}
			put_unaligned_le16(value, weights + block * 512 + word * 2);
		}
	}
	for (u32 pixel = 0; pixel < 128 * 128; pixel++) {
		for (u32 channel = 0; channel < 32; channel++) {
			s32 accumulator = get_unaligned_le32(bias + channel * 4);
			u32 at = pixel * 32 + channel;
			s64 scaled;
			u8 expected;

			accumulator += mt6885_mdla_spatial_accumulate(input, weights, pixel,
								   channel, weight_zero);
			scaled = ((s64)accumulator * multiplier + (1LL << 30)) >> 31;
			if (shift)
				scaled = (scaled + (1LL << (shift - 1)) - (scaled < 0)) >> shift;
			expected = clamp_val(scaled + output_zero, 0, 255);
			if (output[at] != expected) {
				if (!different) {
					first = at;
					first_expected = expected;
				}
				different++;
			}
		}
		cond_resched();
	}
	if (different) {
		dev_err(mdla->dev,
			"Spatial pattern %u differs at %u bytes, first %u expected %u got %u\n",
			pattern, different, first, first_expected, output[first]);
		ret = -EIO;
	}
	kfree(weights);
	return ret;
}

struct mt6885_mdla_convolution_io {
	const u8 *input;
	const u8 *weights;
	const u8 *bias;
	u8 *output;
	u32 multiplier;
	u32 shift;
	u8 input_zero;
	u8 weight_zero;
	u8 output_zero;
	u64 elapsed_ns;
};

/* Convert ordinary OHWI coefficients to the independently verified layout. */
static void mt6885_mdla_pointwise_stage(u8 *buffer, struct mt6885_mdla_convolution_io *io)
{
	u8 *command = buffer + MDLA_MODEL_COMMAND_OFFSET +
		      MDLA_POINTWISE_COMMAND * MDLA_COMMAND_SIZE;
	u8 *weights = buffer + MDLA_POINTWISE_WEIGHT_OFFSET;
	u32 control = get_unaligned_le32(command + 0x5c);

	memcpy(buffer + MDLA_POINTWISE_INPUT_OFFSET, io->input, MDLA_POINTWISE_INPUT_BYTES);
	memcpy(buffer + MDLA_POINTWISE_BIAS_OFFSET, io->bias, MT6885_APU_POINTWISE_BIAS_BYTES);
	for (u32 channel = 0; channel < 96; channel++) {
		for (u32 ci = 0; ci < 16; ci++) {
			u32 offset = (channel / 16 * 2 + ci % 4 / 2) * 256 +
				     (ci / 4 * 16 + channel % 16) * 2 + ci % 2;

			weights[offset] = io->weights[channel * 16 + ci];
		}
	}
	put_unaligned_le32(io->multiplier, command + 0x58);
	control &= ~(GENMASK(22, 15) | GENMASK(12, 8) | GENMASK(7, 0));
	control |= io->weight_zero << 15 | io->shift << 8 | io->output_zero;
	put_unaligned_le32(control, command + 0x5c);
	put_unaligned_le32(io->input_zero << 16, command + 0xc4);
}

/* Stage dense NHWC input and OHWI weights into the fixed padded DMA arena. */
static int mt6885_mdla_spatial_stage(u8 *buffer, struct mt6885_mdla_convolution_io *io)
{
	u8 *command = buffer + MDLA_MODEL_COMMAND_OFFSET;
	u8 *weights = buffer + MDLA_SPATIAL_WEIGHT_OFFSET;
	u8 *mask = buffer + MDLA_SPATIAL_MASK_OFFSET;
	u8 *input = buffer + MDLA_SPATIAL_INPUT_OFFSET;
	u32 control = get_unaligned_le32(command + 0x5c);
	u8 *packed;

	packed = kmalloc(MDLA_SPATIAL_WEIGHT_BYTES, GFP_KERNEL);
	if (!packed)
		return -ENOMEM;
	for (u32 pixel = 0; pixel < 256 * 256; pixel++) {
		memcpy(input + pixel * 4, io->input + pixel * 3, 3);
		input[pixel * 4 + 3] = 128;
	}
	memcpy(buffer + MDLA_SPATIAL_BIAS_OFFSET, io->bias,
	       MT6885_APU_CONVOLUTION_BIAS_BYTES);
	memset(packed, 139, MDLA_SPATIAL_WEIGHT_BYTES);
	for (u32 co = 0; co < 32; co++)
		for (u32 y = 0; y < 3; y++)
			for (u32 x = 0; x < 3; x++)
				for (u32 ci = 0; ci < 3; ci++)
					packed[mt6885_mdla_spatial_weight(co, y, x, ci)] =
						io->weights[((co * 3 + y) * 3 + x) * 3 + ci];
	memset(weights, 0, MDLA_SPATIAL_WEIGHT_BYTES);
	memset(mask, 0, MDLA_SPATIAL_WEIGHT_BYTES / 16);
	for (u32 block = 0; block < 4; block++) {
		u32 used = 0;

		for (u32 word = 0; word < 256; word++) {
			u16 value = get_unaligned_le16(packed + block * 512 + word * 2);

			if (value == 0x8b8b)
				continue;
			mask[block * 32 + word / 8] |= BIT(word % 8);
			put_unaligned_le16(value, weights + block * 512 + used);
			used += 2;
		}
	}
	kfree_sensitive(packed);
	put_unaligned_le32(io->multiplier, command + 0x58);
	control &= ~(GENMASK(12, 8) | GENMASK(7, 0));
	control |= io->shift << 8 | io->output_zero;
	put_unaligned_le32(control, command + 0x5c);
	return 0;
}

static int mt6885_mdla_model_execute(struct mt6885_mdla *mdla,
				     const struct mt6885_mdla_model *model,
				     struct seq_file *seq, struct mt6885_apu_model_run *request,
				     enum mt6885_mdla_model_test test,
				     struct mt6885_mdla_convolution_io *io)
{
	const size_t bytes = MDLA_MODEL_ARENA_BYTES;
	bool pointwise = test == MDLA_MODEL_TEST_POINTWISE ||
			 test == MDLA_MODEL_TEST_POINTWISE_PARAMETERS;
	bool spatial = test == MDLA_MODEL_TEST_SPATIAL;
	bool bounded = pointwise || spatial;
	u32 command_offset = spatial ? 0 : MDLA_POINTWISE_COMMAND * MDLA_COMMAND_SIZE;
	u32 output_offset = spatial ? MDLA_SPATIAL_OUTPUT_OFFSET : MDLA_POINTWISE_OUTPUT_OFFSET;
	u32 output_bytes = spatial ? MDLA_SPATIAL_OUTPUT_BYTES : MDLA_POINTWISE_OUTPUT_BYTES;
	u32 first_pass = test == MDLA_MODEL_TEST_POINTWISE_PARAMETERS ?
			 MDLA_POINTWISE_PATTERNS : 0;
	u32 passes = test == MDLA_MODEL_TEST_POINTWISE_PARAMETERS ?
		     MDLA_POINTWISE_PARAMETER_PATTERNS :
		     pointwise ? MDLA_POINTWISE_PATTERNS :
		     spatial ? MDLA_SPATIAL_PATTERNS : request ? 1 : 3;
	const struct firmware *firmware;
	u8 digest[SHA256_DIGEST_SIZE];
	u8 *buffer, *first = NULL, *output;
	dma_addr_t dma;
	u32 different = 0;
	int ret, put_ret;

	if (io)
		passes = 1;
	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	guard(mutex)(&mdla->lock);
	if (mdla->removed)
		return -ENODEV;
	if (mdla->faulted)
		return -EIO;
	if (!device_iommu_mapped(mdla->dev))
		return -ENODEV;
	ret = request_firmware_direct(&firmware, model->name, mdla->dev);
	if (ret)
		return ret;
	if (firmware->size != MDLA_MODEL_HEADER_BYTES + bytes) {
		ret = -EINVAL;
		goto release;
	}
	sha256(firmware->data, firmware->size, digest);
	if (memcmp(digest, model->digest, sizeof(digest))) {
		ret = -EINVAL;
		goto release;
	}
	if (!request) {
		first = kvmalloc(bounded ? bytes : MDLA_MODEL_OUTPUT_BYTES, GFP_KERNEL);
		if (!first) {
			ret = -ENOMEM;
			goto release;
		}
	}
	ret = pm_runtime_resume_and_get(mdla->dev);
	if (ret < 0)
		goto free_first;
	ret = mt6885_mdla_context(mdla);
	if (ret)
		goto suspend;
	buffer = dma_alloc_coherent(mdla->dev, bytes, &dma, GFP_KERNEL);
	if (!buffer) {
		ret = -ENOMEM;
		goto suspend;
	}
	if (upper_32_bits(dma) != 3 || upper_32_bits(dma + bytes - 1) != 3) {
		ret = -ERANGE;
		goto free;
	}
	output = buffer + MDLA_MODEL_OUTPUT_OFFSET;
	for (u32 pass = first_pass; pass < passes; pass++) {
		struct mt6885_apu_selftest result = {};

		memcpy(buffer, firmware->data + MDLA_MODEL_HEADER_BYTES, bytes);
		/* The two identical inputs use different initial output sentinels. */
		memset(output, pass == 0 ? 0xcd : 0xa5, MDLA_MODEL_OUTPUT_BYTES);
		if (request && copy_from_user(buffer + MDLA_MODEL_INPUT_OFFSET,
					      u64_to_user_ptr(request->input),
					      MDLA_MODEL_INPUT_BYTES)) {
			ret = -EFAULT;
			goto free;
		}
		if (!bounded && pass == 1) {
			u8 *input = buffer + MDLA_MODEL_INPUT_OFFSET;

			/* Three byte channels per pixel, with a fourth padding byte. */
			for (u32 i = 0; i < MDLA_MODEL_INPUT_BYTES; i++)
				input[i] = i % 4 == 3 ? 0 : (i / 4) * 17 + (i % 4) * 53;
		}
		for (u32 i = 0; i < MDLA_MODEL_RELOCATIONS; i++) {
			u32 offset = get_unaligned_le32(firmware->data + 64 + i * 4);
			u32 target;

			if (offset < MDLA_MODEL_COMMAND_OFFSET ||
			    offset > MDLA_MODEL_COMMAND_OFFSET + MDLA_MODEL_COMMAND_BYTES - 4) {
				ret = -EINVAL;
				goto free;
			}
			target = get_unaligned_le32(buffer + offset);
			if (target >= bytes) {
				ret = -EINVAL;
				goto free;
			}
			put_unaligned_le32(lower_32_bits(dma + target), buffer + offset);
		}
		if (bounded) {
			ret = spatial ? mt6885_mdla_spatial_prepare(buffer, dma, pass) :
					mt6885_mdla_pointwise_prepare(buffer, dma, pass);
			if (ret)
				goto free;
			if (io) {
				if (spatial) {
					ret = mt6885_mdla_spatial_stage(buffer, io);
					if (ret)
						goto free;
				} else {
					mt6885_mdla_pointwise_stage(buffer, io);
				}
			}
			memcpy(first, buffer, bytes);
			ret = mt6885_mdla_run(mdla,
					      dma + MDLA_MODEL_COMMAND_OFFSET +
					      command_offset,
					      1, &result);
		} else {
			ret = mt6885_mdla_run(mdla, dma + MDLA_MODEL_COMMAND_OFFSET, 73, &result);
		}
		if (mdla->faulted)
			goto free_first;
		if (ret)
			goto free;
		dma_rmb();
		if (result.interrupts != 1) {
			ret = -EIO;
			goto free;
		}
		if (bounded) {
			size_t end = output_offset + output_bytes;

			if (memcmp(first, buffer, output_offset) ||
			    memcmp(first + end, buffer + end, bytes - end)) {
				ret = -EIO;
				goto free;
			}
			memcpy(first + output_offset,
			       buffer + output_offset, output_bytes);
			ret = spatial ? mt6885_mdla_spatial_compare(mdla, first, pass) :
					mt6885_mdla_pointwise_compare(mdla, first, pass);
			if (ret)
				goto free;
			if (io) {
				memcpy(io->output, first + output_offset,
				       output_bytes);
				io->elapsed_ns = result.elapsed_ns;
			} else {
				seq_printf(seq,
					   "pattern=%u compared_bytes=%u elapsed_ns=%llu guards=unchanged\n",
					   pass, output_bytes, result.elapsed_ns);
			}
			continue;
		}
		if (request) {
			if (copy_to_user(u64_to_user_ptr(request->output), output,
					 MDLA_MODEL_OUTPUT_BYTES)) {
				ret = -EFAULT;
				goto free;
			}
			request->elapsed_ns = result.elapsed_ns;
			request->completed_id = result.completed_id;
			request->interrupts = result.interrupts;
			goto free;
		}
		sha256(output, MDLA_MODEL_OUTPUT_BYTES, digest);
		seq_printf(seq, "pass=%u commands=%u interrupts=%u elapsed_ns=%llu sha256=%*phN\n",
			   pass, result.completed_id, result.interrupts, result.elapsed_ns,
			   SHA256_DIGEST_SIZE, digest);
		if (pass == 0) {
			memcpy(first, output, MDLA_MODEL_OUTPUT_BYTES);
		} else if (pass == 1) {
			for (u32 i = 0; i < MDLA_MODEL_OUTPUT_BYTES; i++)
				different += first[i] != output[i];
		} else if (memcmp(first, output, MDLA_MODEL_OUTPUT_BYTES)) {
			ret = -EIO;
			goto free;
		}
	}
	if (bounded)
		goto free;
	if (!different) {
		ret = -EIO;
		goto free;
	}
	seq_printf(seq, "output_bytes=%u changed_by_input=%u repeated_output=identical\n",
		   MDLA_MODEL_OUTPUT_BYTES, different);
free:
	dma_free_coherent(mdla->dev, bytes, buffer, dma);
suspend:
	put_ret = pm_runtime_put_sync_suspend(mdla->dev);
	if (!ret && put_ret < 0)
		ret = put_ret;
free_first:
	kvfree(first);
release:
	release_firmware(firmware);
	return ret;
}

static int mt6885_mdla_pointwise_show(struct seq_file *seq, void *unused)
{
	return mt6885_mdla_model_execute(seq->private, &mt6885_mdla_model_portrait,
					 seq, NULL, MDLA_MODEL_TEST_POINTWISE, NULL);
}
DEFINE_SHOW_ATTRIBUTE(mt6885_mdla_pointwise);

static int mt6885_mdla_pointwise_parameters_show(struct seq_file *seq, void *unused)
{
	return mt6885_mdla_model_execute(seq->private, &mt6885_mdla_model_portrait,
					 seq, NULL, MDLA_MODEL_TEST_POINTWISE_PARAMETERS, NULL);
}
DEFINE_SHOW_ATTRIBUTE(mt6885_mdla_pointwise_parameters);

static int mt6885_mdla_spatial_show(struct seq_file *seq, void *unused)
{
	return mt6885_mdla_model_execute(seq->private, &mt6885_mdla_model_portrait,
					 seq, NULL, MDLA_MODEL_TEST_SPATIAL, NULL);
}
DEFINE_SHOW_ATTRIBUTE(mt6885_mdla_spatial);

static int mt6885_mdla_portrait_show(struct seq_file *seq, void *unused)
{
	return mt6885_mdla_model_execute(seq->private, &mt6885_mdla_model_portrait,
					 seq, NULL, MDLA_MODEL_TEST_FULL, NULL);
}
DEFINE_SHOW_ATTRIBUTE(mt6885_mdla_portrait);

static int mt6885_mdla_landscape_show(struct seq_file *seq, void *unused)
{
	return mt6885_mdla_model_execute(seq->private, &mt6885_mdla_model_landscape,
					 seq, NULL, MDLA_MODEL_TEST_FULL, NULL);
}
DEFINE_SHOW_ATTRIBUTE(mt6885_mdla_landscape);

static void mt6885_mdla_free(struct kref *ref)
{
	struct mt6885_mdla *mdla = container_of(ref, struct mt6885_mdla, ref);

	kfree(mdla);
}

static void mt6885_mdla_put(void *data)
{
	struct mt6885_mdla *mdla = data;

	kref_put(&mdla->ref, mt6885_mdla_free);
}

static int mt6885_mdla_open(struct inode *inode, struct file *file)
{
	struct mt6885_mdla *mdla =
		container_of(file->private_data, struct mt6885_mdla, misc);

	guard(mutex)(&mdla->lock);
	if (mdla->removed)
		return -ENODEV;
	if (mdla->faulted)
		return -EIO;
	kref_get(&mdla->ref);
	file->private_data = mdla;
	return nonseekable_open(inode, file);
}

static int mt6885_mdla_release(struct inode *inode, struct file *file)
{
	mt6885_mdla_put(file->private_data);
	return 0;
}

static long mt6885_mdla_depthwise_ioctl(struct mt6885_mdla *mdla, void __user *user)
{
	const u32 input_bytes = MT6885_APU_DEPTHWISE_INPUT_BYTES;
	const u32 weight_bytes = MT6885_APU_DEPTHWISE_WEIGHT_BYTES;
	const u32 bias_bytes = MT6885_APU_DEPTHWISE_BIAS_BYTES;
	const u32 output_bytes = MT6885_APU_DEPTHWISE_OUTPUT_BYTES;
	struct mt6885_apu_selftest result = {};
	struct mt6885_apu_depthwise request;
	struct mt6885_mdla_depthwise_io io;
	u8 *data;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (copy_from_user(&request, user, sizeof(request)))
		return -EFAULT;
	if (request.abi_version != MT6885_APU_ABI_VERSION || request.flags ||
	    request.elapsed_ns || request.compared_bytes ||
	    memchr_inv(request.reserved, 0, sizeof(request.reserved)) ||
	    !request.multiplier || request.multiplier > S32_MAX || request.shift > 31 ||
	    request.input_zero_point > U8_MAX || request.output_zero_point > U8_MAX)
		return -EINVAL;
	if (!request.input || !request.weights || !request.bias || !request.output ||
	    !access_ok(u64_to_user_ptr(request.input), input_bytes) ||
	    !access_ok(u64_to_user_ptr(request.weights), weight_bytes) ||
	    !access_ok(u64_to_user_ptr(request.bias), bias_bytes) ||
	    !access_ok(u64_to_user_ptr(request.output), output_bytes))
		return -EFAULT;
	data = kvzalloc(input_bytes + weight_bytes + bias_bytes + output_bytes, GFP_KERNEL);
	if (!data)
		return -ENOMEM;
	io.input = data;
	io.weights = data + input_bytes;
	io.bias = data + input_bytes + weight_bytes;
	io.output = data + input_bytes + weight_bytes + bias_bytes;
	io.multiplier = request.multiplier;
	io.shift = request.shift;
	io.input_zero = request.input_zero_point;
	io.output_zero = request.output_zero_point;
	if (copy_from_user(data, u64_to_user_ptr(request.input), input_bytes) ||
	    copy_from_user(data + input_bytes, u64_to_user_ptr(request.weights), weight_bytes) ||
	    copy_from_user(data + input_bytes + weight_bytes,
			   u64_to_user_ptr(request.bias), bias_bytes)) {
		ret = -EFAULT;
		goto free;
	}
	if (memchr_inv(io.weights + 1344, 0, weight_bytes - 1344)) {
		ret = -EINVAL;
		goto free;
	}
	for (u32 channel = 0; channel < 32; channel++) {
		s32 bias = get_unaligned_le32(io.bias + channel * 4);

		if (bias < -16777216 || bias > 16777215) {
			ret = -ERANGE;
			goto free;
		}
	}
	ret = mt6885_mdla_selftest(mdla, &result, &mt6885_mdla_depthwise, false, 0, &io);
	if (ret)
		goto free;
	if (result.compared_bytes != output_bytes || result.mismatched_bytes ||
	    result.interrupts != 1 || result.completed_id != 1 || !result.elapsed_ns) {
		ret = -EIO;
		goto free;
	}
	if (copy_to_user(u64_to_user_ptr(request.output), io.output, output_bytes)) {
		ret = -EFAULT;
		goto free;
	}
	request.elapsed_ns = result.elapsed_ns;
	request.compared_bytes = result.compared_bytes;
	ret = copy_to_user(user, &request, sizeof(request)) ? -EFAULT : 0;
free:
	kvfree_sensitive(data, input_bytes + weight_bytes + bias_bytes + output_bytes);
	return ret;
}

static long mt6885_mdla_pointwise_ioctl(struct mt6885_mdla *mdla, void __user *user)
{
	const u32 input_bytes = MT6885_APU_POINTWISE_INPUT_BYTES;
	const u32 weight_bytes = MT6885_APU_POINTWISE_WEIGHT_BYTES;
	const u32 bias_bytes = MT6885_APU_POINTWISE_BIAS_BYTES;
	const u32 output_bytes = MT6885_APU_POINTWISE_OUTPUT_BYTES;
	struct mt6885_apu_pointwise request;
	struct mt6885_mdla_convolution_io io = {};
	u8 *data;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (copy_from_user(&request, user, sizeof(request)))
		return -EFAULT;
	if (request.abi_version != MT6885_APU_ABI_VERSION || request.flags ||
	    request.elapsed_ns || request.compared_bytes ||
	    memchr_inv(request.reserved, 0, sizeof(request.reserved)) ||
	    !request.multiplier || request.multiplier > S32_MAX || request.shift > 31 ||
	    request.input_zero_point > U8_MAX || request.output_zero_point > U8_MAX ||
	    request.weight_zero_point > U8_MAX)
		return -EINVAL;
	if (!request.input || !request.weights || !request.bias || !request.output ||
	    !access_ok(u64_to_user_ptr(request.input), input_bytes) ||
	    !access_ok(u64_to_user_ptr(request.weights), weight_bytes) ||
	    !access_ok(u64_to_user_ptr(request.bias), bias_bytes) ||
	    !access_ok(u64_to_user_ptr(request.output), output_bytes))
		return -EFAULT;
	data = kvzalloc(input_bytes + weight_bytes + bias_bytes + output_bytes, GFP_KERNEL);
	if (!data)
		return -ENOMEM;
	io.input = data;
	io.weights = data + input_bytes;
	io.bias = data + input_bytes + weight_bytes;
	io.output = data + input_bytes + weight_bytes + bias_bytes;
	io.multiplier = request.multiplier;
	io.shift = request.shift;
	io.input_zero = request.input_zero_point;
	io.weight_zero = request.weight_zero_point;
	io.output_zero = request.output_zero_point;
	if (copy_from_user(data, u64_to_user_ptr(request.input), input_bytes) ||
	    copy_from_user(data + input_bytes, u64_to_user_ptr(request.weights), weight_bytes) ||
	    copy_from_user(data + input_bytes + weight_bytes,
			   u64_to_user_ptr(request.bias), bias_bytes)) {
		ret = -EFAULT;
		goto free;
	}
	for (u32 channel = 0; channel < 96; channel++) {
		s32 bias = get_unaligned_le32(io.bias + channel * 4);

		if (bias < -16777216 || bias > 16777215) {
			ret = -ERANGE;
			goto free;
		}
	}
	ret = mt6885_mdla_model_execute(mdla, &mt6885_mdla_model_portrait, NULL, NULL,
					MDLA_MODEL_TEST_POINTWISE, &io);
	if (ret)
		goto free;
	if (!io.elapsed_ns) {
		ret = -EIO;
		goto free;
	}
	if (copy_to_user(u64_to_user_ptr(request.output), io.output, output_bytes)) {
		ret = -EFAULT;
		goto free;
	}
	request.elapsed_ns = io.elapsed_ns;
	request.compared_bytes = output_bytes;
	ret = copy_to_user(user, &request, sizeof(request)) ? -EFAULT : 0;
free:
	kvfree_sensitive(data, input_bytes + weight_bytes + bias_bytes + output_bytes);
	return ret;
}

static long mt6885_mdla_convolution_ioctl(struct mt6885_mdla *mdla, void __user *user)
{
	const u32 input_bytes = MT6885_APU_CONVOLUTION_INPUT_BYTES;
	const u32 weight_bytes = MT6885_APU_CONVOLUTION_WEIGHT_BYTES;
	const u32 bias_bytes = MT6885_APU_CONVOLUTION_BIAS_BYTES;
	const u32 output_bytes = MT6885_APU_CONVOLUTION_OUTPUT_BYTES;
	struct mt6885_apu_convolution request;
	struct mt6885_mdla_convolution_io io = {};
	u8 *data;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (copy_from_user(&request, user, sizeof(request)))
		return -EFAULT;
	if (request.abi_version != MT6885_APU_ABI_VERSION || request.flags ||
	    request.elapsed_ns || request.compared_bytes ||
	    memchr_inv(request.reserved, 0, sizeof(request.reserved)) ||
	    !request.multiplier || request.multiplier > S32_MAX || request.shift > 31 ||
	    request.input_zero_point != 128 || request.output_zero_point > U8_MAX ||
	    request.weight_zero_point != 139)
		return -EINVAL;
	if (!request.input || !request.weights || !request.bias || !request.output ||
	    !access_ok(u64_to_user_ptr(request.input), input_bytes) ||
	    !access_ok(u64_to_user_ptr(request.weights), weight_bytes) ||
	    !access_ok(u64_to_user_ptr(request.bias), bias_bytes) ||
	    !access_ok(u64_to_user_ptr(request.output), output_bytes))
		return -EFAULT;
	data = kvzalloc(input_bytes + weight_bytes + bias_bytes + output_bytes, GFP_KERNEL);
	if (!data)
		return -ENOMEM;
	io.input = data;
	io.weights = data + input_bytes;
	io.bias = data + input_bytes + weight_bytes;
	io.output = data + input_bytes + weight_bytes + bias_bytes;
	io.multiplier = request.multiplier;
	io.shift = request.shift;
	io.input_zero = request.input_zero_point;
	io.weight_zero = request.weight_zero_point;
	io.output_zero = request.output_zero_point;
	if (copy_from_user(data, u64_to_user_ptr(request.input), input_bytes) ||
	    copy_from_user(data + input_bytes, u64_to_user_ptr(request.weights), weight_bytes) ||
	    copy_from_user(data + input_bytes + weight_bytes,
			   u64_to_user_ptr(request.bias), bias_bytes)) {
		ret = -EFAULT;
		goto free;
	}
	for (u32 channel = 0; channel < 32; channel++) {
		s32 bias = get_unaligned_le32(io.bias + channel * 4);

		if (bias < -16777216 || bias > 16777215) {
			ret = -ERANGE;
			goto free;
		}
	}
	ret = mt6885_mdla_model_execute(mdla, &mt6885_mdla_model_portrait, NULL, NULL,
					MDLA_MODEL_TEST_SPATIAL, &io);
	if (ret)
		goto free;
	if (!io.elapsed_ns) {
		ret = -EIO;
		goto free;
	}
	if (copy_to_user(u64_to_user_ptr(request.output), io.output, output_bytes)) {
		ret = -EFAULT;
		goto free;
	}
	request.elapsed_ns = io.elapsed_ns;
	request.compared_bytes = output_bytes;
	ret = copy_to_user(user, &request, sizeof(request)) ? -EFAULT : 0;
free:
	kvfree_sensitive(data, input_bytes + weight_bytes + bias_bytes + output_bytes);
	return ret;
}

static long mt6885_mdla_ioctl(struct file *file, unsigned int cmd,
			      unsigned long arg)
{
	struct mt6885_mdla *mdla = file->private_data;
	void __user *user = (void __user *)arg;
	struct mt6885_apu_power_test test = {};
	struct mt6885_apu_dma_test dma_test = {};
	struct mt6885_apu_selftest selftest = {};
	struct mt6885_apu_info info = {
		.abi_version = MT6885_APU_ABI_VERSION,
		.soc_id = 6885,
		.mdla_version = 0x0105,
		.mdla_cores = 2,
		.vpu_cores = 3,
		.command_bytes = 0x1c0,
		.capabilities = MT6885_APU_CAP_INFO | MT6885_APU_CAP_POWER_TEST,
	};
	u64 revision;
	int ret;

	switch (cmd) {
	case MT6885_APU_CONVOLUTION_3X3:
		return mt6885_mdla_convolution_ioctl(mdla, user);
	case MT6885_APU_POINTWISE_1X1:
		return mt6885_mdla_pointwise_ioctl(mdla, user);
	case MT6885_APU_DEPTHWISE_6X7:
		return mt6885_mdla_depthwise_ioctl(mdla, user);
	case MT6885_APU_GET_INFO: {
		guard(mutex)(&mdla->lock);
		if (mdla->removed)
			return -ENODEV;
		info.mdla_mask = BIT(mdla->core_id);
		if (device_iommu_mapped(mdla->dev))
			info.capabilities |= MT6885_APU_CAP_DMA_TEST | MT6885_APU_CAP_SELFTEST |
					     MT6885_APU_CAP_FIXED_MODEL | MT6885_APU_CAP_DEPTHWISE |
					     MT6885_APU_CAP_POINTWISE | MT6885_APU_CAP_CONVOLUTION;
		if (mdla->revision_valid) {
			info.hw_revision = mdla->hw_revision;
			info.capabilities |= MT6885_APU_CAP_HW_REVISION;
		}
		return copy_to_user(user, &info, sizeof(info)) ? -EFAULT : 0;
	}
	case MT6885_APU_RUN_FIXED_MODEL: {
		struct mt6885_apu_model_run request;
		const struct mt6885_mdla_model *model;

		if (!capable(CAP_SYS_ADMIN))
			return -EPERM;
		if (copy_from_user(&request, user, sizeof(request)))
			return -EFAULT;
		if (request.flags || request.elapsed_ns || request.completed_id ||
		    request.interrupts ||
		    memchr_inv(request.reserved, 0, sizeof(request.reserved)) ||
		    request.input_bytes != MT6885_APU_MODEL_INPUT_BYTES ||
		    request.output_bytes != MT6885_APU_MODEL_OUTPUT_BYTES)
			return -EINVAL;
		switch (request.model_id) {
		case MT6885_APU_MODEL_PORTRAIT:
			model = &mt6885_mdla_model_portrait;
			break;
		case MT6885_APU_MODEL_LANDSCAPE:
			model = &mt6885_mdla_model_landscape;
			break;
		default:
			return -EINVAL;
		}
		if (!request.input || !request.output ||
		    !access_ok(u64_to_user_ptr(request.input), request.input_bytes) ||
		    !access_ok(u64_to_user_ptr(request.output), request.output_bytes))
			return -EFAULT;
		ret = mt6885_mdla_model_execute(mdla, model, NULL, &request,
						MDLA_MODEL_TEST_FULL, NULL);
		if (ret)
			return ret;
		return copy_to_user(user, &request, sizeof(request)) ? -EFAULT : 0;
	}
	case MT6885_APU_POWER_TEST:
		if (!capable(CAP_SYS_ADMIN))
			return -EPERM;
		ret = mt6885_mdla_revision_get(mdla, &revision);
		if (ret)
			return ret;
		test.hw_revision = revision;
		return copy_to_user(user, &test, sizeof(test)) ? -EFAULT : 0;
	case MT6885_APU_DMA_TEST:
		if (!capable(CAP_SYS_ADMIN))
			return -EPERM;
		ret = mt6885_mdla_dma_test(mdla, &dma_test);
		if (ret)
			return ret;
		return copy_to_user(user, &dma_test, sizeof(dma_test)) ? -EFAULT : 0;
	case MT6885_APU_SELFTEST:
	case MT6885_APU_SELFTEST_MAXPOWER:
		if (!capable(CAP_SYS_ADMIN))
			return -EPERM;
		ret = mt6885_mdla_selftest(mdla, &selftest,
					   cmd == MT6885_APU_SELFTEST ?
					   &mt6885_mdla_depthwise : &mt6885_mdla_maxpower,
					   false, 0, NULL);
		if (ret)
			return ret;
		return copy_to_user(user, &selftest, sizeof(selftest)) ? -EFAULT : 0;
	default:
		return -ENOTTY;
	}
}

static const struct file_operations mt6885_mdla_fops = {
	.owner = THIS_MODULE,
	.open = mt6885_mdla_open,
	.release = mt6885_mdla_release,
	.unlocked_ioctl = mt6885_mdla_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
};

static void mt6885_mdla_deregister(void *data)
{
	struct mt6885_mdla *mdla = data;

	/* Existing file descriptors retain the object but cannot access hardware. */
	mutex_lock(&mdla->lock);
	mdla->removed = true;
	mutex_unlock(&mdla->lock);
	misc_deregister(&mdla->misc);
}

static void mt6885_mdla_debugfs_remove(void *data)
{
	debugfs_remove_recursive(data);
}

static int mt6885_mdla_runtime_resume(struct device *dev)
{
	struct mt6885_mdla *mdla = dev_get_drvdata(dev);

	return clk_bulk_prepare_enable(mdla->num_clocks, mdla->clocks);
}

static int mt6885_mdla_runtime_suspend(struct device *dev)
{
	struct mt6885_mdla *mdla = dev_get_drvdata(dev);

	clk_bulk_disable_unprepare(mdla->num_clocks, mdla->clocks);
	return 0;
}

static int mt6885_mdla_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct mt6885_mdla *mdla;
	struct dentry *directory;
	struct resource *resource;
	int ret;

	mdla = kzalloc_obj(*mdla);
	if (!mdla)
		return -ENOMEM;
	kref_init(&mdla->ref);
	mutex_init(&mdla->lock);
	init_completion(&mdla->done);
	ret = devm_add_action_or_reset(dev, mt6885_mdla_put, mdla);
	if (ret)
		return ret;
	resource = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	if (!resource)
		return -EINVAL;
	if (resource->start == 0x19036000)
		mdla->core_id = 0;
	else if (resource->start == 0x1903a000)
		mdla->core_id = 1;
	else
		return -EINVAL;
	mdla->config = syscon_regmap_lookup_by_phandle(dev->of_node, "mediatek,config");
	if (IS_ERR(mdla->config))
		return PTR_ERR(mdla->config);
	mdla->dev = dev;
	mdla->base = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(mdla->base))
		return PTR_ERR(mdla->base);
	mdla->num_clocks = devm_clk_bulk_get_all(dev, &mdla->clocks);
	if (mdla->num_clocks < 0)
		return dev_err_probe(dev, mdla->num_clocks, "Cannot get MDLA clocks\n");
	if (!mdla->num_clocks)
		return -EINVAL;
	ret = platform_get_irq(pdev, 0);
	if (ret < 0)
		return ret;
	mdla->irq = ret;
	ret = devm_request_irq(dev, ret, mt6885_mdla_interrupt, IRQF_NO_AUTOEN,
			       dev_name(dev), mdla);
	if (ret)
		return ret;
	ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(34));
	if (ret)
		return ret;
	platform_set_drvdata(pdev, mdla);
	ret = devm_pm_runtime_enable(dev);
	if (ret)
		return ret;

	directory = debugfs_create_dir(dev_name(dev), NULL);
	if (IS_ERR(directory))
		return PTR_ERR(directory);
	ret = devm_add_action_or_reset(dev, mt6885_mdla_debugfs_remove, directory);
	if (ret)
		return ret;
	debugfs_create_file("revision", 0400, directory, mdla,
			    &mt6885_mdla_revision_fops);
	debugfs_create_file("chain_test", 0400, directory, mdla,
			    &mt6885_mdla_chain_test_fops);
	debugfs_create_file("depthwise_range_test", 0400, directory, mdla,
			    &mt6885_mdla_depthwise_range_fops);
	debugfs_create_file("depthwise_parameter_test", 0400, directory, mdla,
			    &mt6885_mdla_depthwise_parameter_fops);
	debugfs_create_file("pointwise_test", 0400, directory, mdla,
			    &mt6885_mdla_pointwise_fops);
	debugfs_create_file("pointwise_parameter_test", 0400, directory, mdla,
			    &mt6885_mdla_pointwise_parameters_fops);
	debugfs_create_file("spatial_test", 0400, directory, mdla, &mt6885_mdla_spatial_fops);
	debugfs_create_file("model_test", 0400, directory, mdla,
			    &mt6885_mdla_portrait_fops);
	debugfs_create_file("model_landscape_test", 0400, directory, mdla,
			    &mt6885_mdla_landscape_fops);

	mdla->misc.minor = MISC_DYNAMIC_MINOR;
	mdla->misc.name = mdla->core_id ? "apusys-mdla1" : "apusys";
	mdla->misc.fops = &mt6885_mdla_fops;
	mdla->misc.parent = dev;
	mdla->misc.mode = 0600;
	ret = misc_register(&mdla->misc);
	if (ret)
		return ret;
	ret = devm_add_action_or_reset(dev, mt6885_mdla_deregister, mdla);
	if (ret)
		return ret;

	return 0;
}

static const struct of_device_id mt6885_mdla_of_match[] = {
	{ .compatible = "mediatek,mt6885-mdla" },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6885_mdla_of_match);

static DEFINE_RUNTIME_DEV_PM_OPS(mt6885_mdla_pm_ops, mt6885_mdla_runtime_suspend,
				mt6885_mdla_runtime_resume, NULL);

static struct platform_driver mt6885_mdla_driver = {
	.probe = mt6885_mdla_probe,
	.driver = {
		.name = "mt6885-mdla",
		.of_match_table = mt6885_mdla_of_match,
		.pm = pm_ptr(&mt6885_mdla_pm_ops),
		.suppress_bind_attrs = true,
	},
};
module_platform_driver(mt6885_mdla_driver);

MODULE_DESCRIPTION("MediaTek MT6885 MDLA register diagnostics");
MODULE_LICENSE("GPL");
