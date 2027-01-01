// SPDX-License-Identifier: GPL-2.0-only
/* Fixed-buffer copy diagnostic for the MT6885 APU EDMA 2.0 engine. */

#include <linux/arm-smccc.h>
#include <linux/capability.h>
#include <linux/clk.h>
#include <linux/completion.h>
#include <linux/debugfs.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/slab.h>
#include <linux/sizes.h>

#define EDMA_CONTROL		0x000
#define EDMA_CONFIG		0x004
#define EDMA_INTERRUPT		0x010
#define EDMA_ERROR		0x014
#define EDMA_DESCRIPTOR_CONFIG	0x0a0
#define EDMA_DESCRIPTOR_ADDRESS	0x0a4
#define EDMA_CLOCK_ENABLE	BIT(0)
#define EDMA_RESET		BIT(4)
#define EDMA_BUS_PROTECT		BIT(12)
#define EDMA_BUS_IDLE		BIT(14)
#define EDMA_EXTERNAL_MODE	BIT(16)
#define EDMA_START		BIT(12)
#define EDMA_EXTERNAL_DONE	BIT(4)
#define EDMA_EXTERNAL_IRQ	BIT(20)
#define EDMA_DESCRIPTOR_IRQ	BIT(16)
#define EDMA_DESCRIPTOR_IOMMU	BIT(12)
#define EDMA_BYTES		SZ_64K
#define EDMA_SOURCE		SZ_4K
#define EDMA_TARGET		(EDMA_SOURCE + EDMA_BYTES)
#define EDMA_ALLOCATION		(EDMA_TARGET + EDMA_BYTES)
#define APU_REVISER_SMC		0xc200051e
#define EDMA_CONTEXT		0x31c

struct mt6885_edma {
	struct device *dev;
	void __iomem *base;
	struct clk *clock;
	struct completion done;
	/* Serialize fixed-buffer tests and their runtime power references. */
	struct mutex lock;
	int irq;
	bool faulted;
};

static irqreturn_t mt6885_edma_irq(int irq, void *data)
{
	struct mt6885_edma *edma = data;
	u32 value = readl(edma->base + EDMA_INTERRUPT);

	if (!(value & EDMA_EXTERNAL_IRQ))
		return IRQ_NONE;
	writel(EDMA_EXTERNAL_IRQ, edma->base + EDMA_INTERRUPT);
	if (value & EDMA_EXTERNAL_DONE)
		complete(&edma->done);
	return IRQ_HANDLED;
}

static int mt6885_edma_context(void)
{
	struct arm_smccc_res res;

	/* Preserve the other engines' boundaries and select EDMA0 boundary 3. */
	arm_smccc_smc(APU_REVISER_SMC, 0, U32_MAX, U32_MAX,
		      0xfffffff3, 0, 0, 0, &res);
	if (res.a0)
		return -EIO;
	arm_smccc_smc(APU_REVISER_SMC, 5, EDMA_CONTEXT, 0, 0, 0, 0, 0, &res);
	if (res.a0)
		return -EIO;
	arm_smccc_smc(APU_REVISER_SMC, 2, EDMA_CONTEXT, 0, 0, 0, 0, 0, &res);
	if (res.a0 || (res.a1 & (GENMASK(25, 21) | GENMASK(1, 0))) != 3)
		return -EIO;
	return 0;
}

static int mt6885_edma_copy_test(void *data, u64 *value)
{
	struct mt6885_edma *edma = data;
	dma_addr_t dma;
	__le32 *descriptor;
	u8 *buffer;
	u32 control;
	u32 mismatches = 0, first_bad = U32_MAX;
	int ret, put_ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	guard(mutex)(&edma->lock);
	if (edma->faulted)
		return -EIO;

	ret = pm_runtime_resume_and_get(edma->dev);
	if (ret < 0)
		return ret;
	ret = mt6885_edma_context();
	if (ret)
		goto suspend;
	buffer = dma_alloc_coherent(edma->dev, EDMA_ALLOCATION, &dma, GFP_KERNEL);
	if (!buffer) {
		ret = -ENOMEM;
		goto suspend;
	}
	if (upper_32_bits(dma) != 3 || upper_32_bits(dma + EDMA_ALLOCATION - 1) != 3) {
		ret = -ERANGE;
		goto free;
	}
	memset(buffer, 0, EDMA_ALLOCATION);
	for (int i = 0; i < EDMA_BYTES; i++)
		buffer[EDMA_SOURCE + i] = (i * 13 + (i >> 8) * 7) & 0xff;
	memset(buffer + EDMA_TARGET, 0xa5, EDMA_BYTES);

	/* One 65536-byte row, byte format, translated source and destination. */
	descriptor = (__le32 *)buffer;
	descriptor[0x00 / 4] = cpu_to_le32(EDMA_BYTES - 1);
	descriptor[0x08 / 4] = cpu_to_le32(EDMA_BYTES);
	descriptor[0x0c / 4] = cpu_to_le32(1);
	descriptor[0x18 / 4] = cpu_to_le32(EDMA_BYTES - 1);
	descriptor[0x1c / 4] = cpu_to_le32(EDMA_BYTES);
	descriptor[0x20 / 4] = cpu_to_le32(1);
	descriptor[0x2c / 4] = cpu_to_le32(lower_32_bits(dma + EDMA_SOURCE));
	descriptor[0x34 / 4] = cpu_to_le32(lower_32_bits(dma + EDMA_TARGET));
	descriptor[0x40 / 4] = cpu_to_le32(BIT(28) | BIT(6) | BIT(1));

	control = readl(edma->base + EDMA_CONTROL) | EDMA_CLOCK_ENABLE;
	writel(control | EDMA_BUS_PROTECT, edma->base + EDMA_CONTROL);
	ret = readl_poll_timeout(edma->base + EDMA_CONTROL, control,
				 control & EDMA_BUS_IDLE, 5, 50000);
	if (ret)
		goto free;
	writel(control | EDMA_RESET, edma->base + EDMA_CONTROL);
	udelay(5);
	control &= ~(EDMA_RESET | EDMA_BUS_PROTECT);
	writel(control, edma->base + EDMA_CONTROL);
	udelay(5);
	writel(EDMA_EXTERNAL_IRQ, edma->base + EDMA_INTERRUPT);
	reinit_completion(&edma->done);
	enable_irq(edma->irq);
	writel(control | EDMA_EXTERNAL_MODE, edma->base + EDMA_CONTROL);
	writel(EDMA_DESCRIPTOR_IRQ | EDMA_DESCRIPTOR_IOMMU,
	       edma->base + EDMA_DESCRIPTOR_CONFIG);
	writel(lower_32_bits(dma), edma->base + EDMA_DESCRIPTOR_ADDRESS);
	dma_wmb();
	writel(EDMA_START, edma->base + EDMA_CONFIG);
	if (!wait_for_completion_timeout(&edma->done, msecs_to_jiffies(2000))) {
		disable_irq(edma->irq);
		edma->faulted = true;
		dev_err(edma->dev, "Copy timeout, status=%#x error=%#x, reboot required\n",
			readl(edma->base + EDMA_INTERRUPT),
			readl(edma->base + EDMA_ERROR));
		/* Keep the mapping and power reference while DMA may still be active. */
		return -ETIMEDOUT;
	}
	disable_irq(edma->irq);
	dma_rmb();

	for (int i = 0; i < EDMA_BYTES; i++) {
		if (buffer[EDMA_SOURCE + i] == buffer[EDMA_TARGET + i])
			continue;
		mismatches++;
		if (first_bad == U32_MAX)
			first_bad = i;
	}
	ret = mismatches ? -EIO : 0;
	if (ret)
		dev_err(edma->dev, "Copy mismatch at %#x, %u bytes differ, error=%#x\n",
			first_bad, mismatches, readl(edma->base + EDMA_ERROR));
	else
		*value = EDMA_BYTES;
free:
	dma_free_coherent(edma->dev, EDMA_ALLOCATION, buffer, dma);
suspend:
	put_ret = pm_runtime_put_sync_suspend(edma->dev);
	return ret ? ret : min(put_ret, 0);
}
DEFINE_DEBUGFS_ATTRIBUTE(mt6885_edma_test_fops, mt6885_edma_copy_test, NULL, "%llu\n");

static int mt6885_edma_resume(struct device *dev)
{
	struct mt6885_edma *edma = dev_get_drvdata(dev);

	return clk_prepare_enable(edma->clock);
}

static int mt6885_edma_suspend(struct device *dev)
{
	struct mt6885_edma *edma = dev_get_drvdata(dev);

	clk_disable_unprepare(edma->clock);
	return 0;
}

static void mt6885_edma_debugfs_remove(void *data)
{
	debugfs_remove_recursive(data);
}

static int mt6885_edma_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct mt6885_edma *edma;
	struct dentry *directory;
	int ret;

	edma = devm_kzalloc(dev, sizeof(*edma), GFP_KERNEL);
	if (!edma)
		return -ENOMEM;
	edma->dev = dev;
	mutex_init(&edma->lock);
	init_completion(&edma->done);
	edma->base = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(edma->base))
		return PTR_ERR(edma->base);
	edma->clock = devm_clk_get(dev, NULL);
	if (IS_ERR(edma->clock))
		return dev_err_probe(dev, PTR_ERR(edma->clock), "Cannot get EDMA clock\n");
	edma->irq = platform_get_irq(pdev, 0);
	if (edma->irq < 0)
		return edma->irq;
	ret = devm_request_irq(dev, edma->irq, mt6885_edma_irq, IRQF_NO_AUTOEN,
			       dev_name(dev), edma);
	if (ret)
		return ret;
	ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(34));
	if (ret)
		return ret;
	platform_set_drvdata(pdev, edma);
	ret = devm_pm_runtime_enable(dev);
	if (ret)
		return ret;
	directory = debugfs_create_dir(dev_name(dev), NULL);
	if (IS_ERR(directory))
		return PTR_ERR(directory);
	ret = devm_add_action_or_reset(dev, mt6885_edma_debugfs_remove, directory);
	if (ret)
		return ret;
	debugfs_create_file("copy_test", 0400, directory, edma, &mt6885_edma_test_fops);
	return 0;
}

static const struct of_device_id mt6885_edma_of_match[] = {
	{ .compatible = "mediatek,mt6885-apu-edma" },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6885_edma_of_match);

static DEFINE_RUNTIME_DEV_PM_OPS(mt6885_edma_pm_ops, mt6885_edma_suspend,
				mt6885_edma_resume, NULL);

static struct platform_driver mt6885_edma_driver = {
	.probe = mt6885_edma_probe,
	.driver = {
		.name = "mt6885-apu-edma",
		.of_match_table = mt6885_edma_of_match,
		.pm = pm_ptr(&mt6885_edma_pm_ops),
		.suppress_bind_attrs = true,
	},
};
module_platform_driver(mt6885_edma_driver);

MODULE_DESCRIPTION("MediaTek MT6885 APU EDMA fixed-buffer diagnostics");
MODULE_LICENSE("GPL");
