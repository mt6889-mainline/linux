// SPDX-License-Identifier: GPL-2.0-only
/* Bounded firmware boot diagnostic for the MT6885 APU Xtensa VPU0. */

#include <crypto/sha2.h>
#include <linux/arm-smccc.h>
#include <linux/capability.h>
#include <linux/clk.h>
#include <linux/completion.h>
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
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/regmap.h>
#include <linux/seq_file.h>
#include <linux/sizes.h>

#define VPU_CLOCK_CLEAR 0x108
#define VPU_RESET 0x10c
#define VPU_INTERRUPT 0x200
#define VPU_INFO(_n) (0x250 + (_n) * 4)
#define VPU_RESET_VECTOR 0x2f8
#define VPU_CONTROL 0x910
#define VPU_DEFAULT0 0x93c
#define VPU_DEFAULT1 0x940
#define VPU_INBOX_MASK 0x0a4
#define VPU_STALL BIT(23)
#define VPU_READY BIT(16)
#define VPU_CHECK_STATE 0x100
#define VPU_ADDRESS 0x37da00000ULL
#define VPU_PROGRAM_BYTES SZ_4M
#define VPU_LOCAL_BYTES SZ_4K
#define VPU_WORK_BYTES 0x12000
#define VPU_ALLOCATION (VPU_PROGRAM_BYTES + VPU_LOCAL_BYTES + VPU_WORK_BYTES)
#define VPU_FIRMWARE_BYTES (VPU_PROGRAM_BYTES + VPU_LOCAL_BYTES)
#define VPU_REVISER_SMC 0xc200051e

struct mt6885_vpu {
	struct device *dev;
	struct regmap *config;
	struct clk_bulk_data *clocks;
	int num_clocks;
	int irq;
	struct completion ready;
	/* Serialize boot tests, mappings and their runtime power references. */
	struct mutex lock;
	u32 state;
	u32 status;
	u32 interrupts;
	bool faulted;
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
	if ((state & 0xffff) == VPU_CHECK_STATE && (state & VPU_READY)) {
		vpu->state = state;
		vpu->status = status;
		complete(&vpu->ready);
	}
	return IRQ_HANDLED;
}

static int mt6885_vpu_context(void)
{
	struct arm_smccc_res res;

	arm_smccc_smc(VPU_REVISER_SMC, 7, 0, 0, 0, 0, 0, 0, &res);
	if (res.a0)
		return -EIO;
	/* Preserve the MDLA and EDMA boundaries while selecting VPU0 boundary 3. */
	arm_smccc_smc(VPU_REVISER_SMC, 0, U32_MAX, 0xfffffff3,
		      U32_MAX, 0, 0, 0, &res);
	if (res.a0)
		return -EIO;
	arm_smccc_smc(VPU_REVISER_SMC, 5, 0x310, 0, 0, 0, 0, 0, &res);
	if (res.a0)
		return -EIO;
	arm_smccc_smc(VPU_REVISER_SMC, 2, 0x310, 0, 0, 0, 0, 0, &res);
	if (res.a0 || (res.a1 & (GENMASK(25, 21) | GENMASK(1, 0))) != 3)
		return -EIO;
	return 0;
}

static bool mt6885_vpu_code_reserved(struct device *dev)
{
	struct iommu_resv_region *region;
	LIST_HEAD(regions);
	bool reserved = false;

	iommu_get_resv_regions(dev, &regions);
	list_for_each_entry(region, &regions, list) {
		if (region->type == IOMMU_RESV_RESERVED && region->start <= VPU_ADDRESS &&
		    region->start + region->length >= VPU_ADDRESS + VPU_PROGRAM_BYTES) {
			reserved = true;
			break;
		}
	}
	iommu_put_resv_regions(dev, &regions);
	return reserved;
}

static int mt6885_vpu_alias(struct iommu_domain *domain, dma_addr_t dma, size_t *mapped)
{
	int ret;

	/* The general-data DMA allocator reserves the complete VPU-code region. */
	for (size_t offset = 0; offset < VPU_PROGRAM_BYTES; offset += PAGE_SIZE) {
		phys_addr_t physical = iommu_iova_to_phys(domain, dma + offset);

		if (!physical || iommu_iova_to_phys(domain, VPU_ADDRESS + offset))
			return -EBUSY;
		ret = iommu_map(domain, VPU_ADDRESS + offset, physical, PAGE_SIZE,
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
	ret = regmap_write(map, VPU_RESET_VECTOR, lower_32_bits(VPU_ADDRESS));
	if (ret)
		return ret;
	ret = regmap_update_bits(map, VPU_CONTROL,
				 BIT(31) | BIT(19) | BIT(26) | GENMASK(16, 1) | BIT(17),
				 BIT(31) | BIT(19) | BIT(26));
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
			   lower_32_bits(dma + VPU_FIRMWARE_BYTES));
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

static int mt6885_vpu_boot_show(struct seq_file *seq, void *unused)
{
	struct mt6885_vpu *vpu = seq->private;
	const struct firmware *firmware;
	struct iommu_domain *domain;
	u8 digest[SHA256_DIGEST_SIZE];
	static const u8 expected[SHA256_DIGEST_SIZE] = {
		0x8b, 0xb6, 0xae, 0x5f, 0x64, 0xe2, 0xd3, 0x71,
		0xbb, 0x6b, 0xc8, 0x48, 0x35, 0x74, 0x21, 0x9b,
		0xe7, 0xea, 0x1b, 0xa3, 0xdd, 0x09, 0x0e, 0x65,
		0x24, 0xab, 0x9d, 0x75, 0x60, 0xd0, 0xaa, 0x01,
	};
	size_t mapped = 0;
	dma_addr_t dma;
	void *buffer;
	u64 start, elapsed;
	u32 value;
	int ret, put_ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	guard(mutex)(&vpu->lock);
	if (vpu->faulted)
		return -EIO;
	domain = iommu_get_domain_for_dev(vpu->dev);
	if (!domain || !(domain->type & __IOMMU_DOMAIN_PAGING))
		return -ENODEV;
	if (!mt6885_vpu_code_reserved(vpu->dev))
		return -EINVAL;
	ret = request_firmware_direct(&firmware, "mediatek/mt6885/vpu0-boot.bin", vpu->dev);
	if (ret)
		return ret;
	if (firmware->size != VPU_FIRMWARE_BYTES) {
		ret = -EINVAL;
		goto release;
	}
	sha256(firmware->data, firmware->size, digest);
	if (memcmp(digest, expected, sizeof(digest))) {
		ret = -EINVAL;
		goto release;
	}
	ret = pm_runtime_resume_and_get(vpu->dev);
	if (ret < 0)
		goto release;
	ret = regmap_set_bits(vpu->config, VPU_CONTROL, VPU_STALL);
	if (ret)
		goto suspend;
	ret = mt6885_vpu_context();
	if (ret)
		goto suspend;
	buffer = dma_alloc_coherent(vpu->dev, VPU_ALLOCATION, &dma, GFP_KERNEL);
	if (!buffer) {
		ret = -ENOMEM;
		goto suspend;
	}
	if (upper_32_bits(dma) != 3 || upper_32_bits(dma + VPU_ALLOCATION - 1) != 3) {
		ret = -ERANGE;
		goto free;
	}
	memset(buffer, 0, VPU_ALLOCATION);
	memcpy(buffer, firmware->data, firmware->size);
	ret = mt6885_vpu_alias(domain, dma, &mapped);
	if (ret)
		goto unmap;
	ret = mt6885_vpu_configure(vpu, dma);
	if (ret)
		goto unmap;
	reinit_completion(&vpu->ready);
	vpu->state = 0;
	vpu->status = 0;
	vpu->interrupts = 0;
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
	if ((vpu->status & 0xff) != 1) {
		ret = -EIO;
		goto retain;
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
	seq_printf(seq, "state=%#x status=%#x interrupts=%u elapsed_ns=%llu\n",
		   vpu->state, vpu->status, vpu->interrupts, elapsed);
	if (iommu_unmap(domain, VPU_ADDRESS, mapped) != mapped) {
		vpu->faulted = true;
		ret = -EIO;
		dev_err(vpu->dev, "VPU alias removal incomplete, backing retained until reboot\n");
		goto release;
	}
	dma_free_coherent(vpu->dev, VPU_ALLOCATION, buffer, dma);
	ret = 0;
	goto release;
unmap:
	if (mapped && iommu_unmap(domain, VPU_ADDRESS, mapped) != mapped) {
		vpu->faulted = true;
		ret = -EIO;
		dev_err(vpu->dev, "VPU alias removal incomplete, backing retained until reboot\n");
		goto suspend;
	}
free:
	dma_free_coherent(vpu->dev, VPU_ALLOCATION, buffer, dma);
suspend:
	put_ret = pm_runtime_put_sync_suspend(vpu->dev);
	if (!ret && put_ret < 0)
		ret = put_ret;
release:
	release_firmware(firmware);
	return ret;
fault:
	disable_irq(vpu->irq);
retain:
	/* Preserve backing, translations and power after uncertain completion. */
	vpu->faulted = true;
	regmap_set_bits(vpu->config, VPU_CONTROL, VPU_STALL);
	dev_err(vpu->dev, "VPU boot failed %d, state=%#x status=%#x, reboot required\n",
		ret, vpu->state, vpu->status);
	goto release;
}
DEFINE_SHOW_ATTRIBUTE(mt6885_vpu_boot);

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
	struct device *dev = &pdev->dev;
	struct mt6885_vpu *vpu;
	struct dentry *directory;
	int ret;

	vpu = devm_kzalloc(dev, sizeof(*vpu), GFP_KERNEL);
	if (!vpu)
		return -ENOMEM;
	vpu->dev = dev;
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
	return 0;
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
