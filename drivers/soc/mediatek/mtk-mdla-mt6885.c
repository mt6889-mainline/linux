// SPDX-License-Identifier: GPL-2.0-only
/* MT6885 MDLA register access for staged APU hardware bring-up. */

#include <linux/capability.h>
#include <linux/clk.h>
#include <linux/compat.h>
#include <linux/debugfs.h>
#include <linux/dma-mapping.h>
#include <linux/io.h>
#include <linux/iommu.h>
#include <linux/kref.h>
#include <linux/miscdevice.h>
#include <linux/mutex.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>
#include <uapi/misc/mt6885-apu.h>

#define MDLA_REVISION	0x500

struct mt6885_mdla {
	struct device *dev;
	void __iomem *base;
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
	kref_get(&mdla->ref);
	file->private_data = mdla;
	return nonseekable_open(inode, file);
}

static int mt6885_mdla_release(struct inode *inode, struct file *file)
{
	mt6885_mdla_put(file->private_data);
	return 0;
}

static long mt6885_mdla_ioctl(struct file *file, unsigned int cmd,
			      unsigned long arg)
{
	struct mt6885_mdla *mdla = file->private_data;
	void __user *user = (void __user *)arg;
	struct mt6885_apu_power_test test = {};
	struct mt6885_apu_dma_test dma_test = {};
	struct mt6885_apu_info info = {
		.abi_version = MT6885_APU_ABI_VERSION,
		.soc_id = 6885,
		.mdla_version = 0x0201,
		.mdla_cores = 2,
		.vpu_cores = 3,
		.command_bytes = 0x1c0,
		.capabilities = MT6885_APU_CAP_INFO | MT6885_APU_CAP_POWER_TEST,
	};
	u64 revision;
	int ret;

	switch (cmd) {
	case MT6885_APU_GET_INFO: {
		guard(mutex)(&mdla->lock);
		if (mdla->removed)
			return -ENODEV;
		info.mdla_mask = BIT(mdla->core_id);
		if (device_iommu_mapped(mdla->dev))
			info.capabilities |= MT6885_APU_CAP_DMA_TEST;
		if (mdla->revision_valid) {
			info.hw_revision = mdla->hw_revision;
			info.capabilities |= MT6885_APU_CAP_HW_REVISION;
		}
		return copy_to_user(user, &info, sizeof(info)) ? -EFAULT : 0;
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
	mdla->dev = dev;
	mdla->base = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(mdla->base))
		return PTR_ERR(mdla->base);
	mdla->num_clocks = devm_clk_bulk_get_all(dev, &mdla->clocks);
	if (mdla->num_clocks < 0)
		return dev_err_probe(dev, mdla->num_clocks, "Cannot get MDLA clocks\n");
	if (!mdla->num_clocks)
		return -EINVAL;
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
	},
};
module_platform_driver(mt6885_mdla_driver);

MODULE_DESCRIPTION("MediaTek MT6885 MDLA register diagnostics");
MODULE_LICENSE("GPL");
