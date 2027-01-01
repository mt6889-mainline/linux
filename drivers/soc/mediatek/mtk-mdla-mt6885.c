// SPDX-License-Identifier: GPL-2.0-only
/* MT6885 MDLA register access for staged APU hardware bring-up. */

#include <linux/clk.h>
#include <linux/debugfs.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>

#define MDLA_REVISION	0x500

struct mt6885_mdla {
	struct device *dev;
	void __iomem *base;
	struct clk_bulk_data *clocks;
	int num_clocks;
};

static int mt6885_mdla_revision_get(void *data, u64 *value)
{
	struct mt6885_mdla *mdla = data;
	int ret;

	ret = pm_runtime_resume_and_get(mdla->dev);
	if (ret < 0)
		return ret;

	*value = readl(mdla->base + MDLA_REVISION);
	ret = pm_runtime_put_sync_suspend(mdla->dev);
	return ret < 0 ? ret : 0;
}
DEFINE_DEBUGFS_ATTRIBUTE(mt6885_mdla_revision_fops, mt6885_mdla_revision_get,
			 NULL, "0x%08llx\n");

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
	int ret;

	mdla = devm_kzalloc_obj(dev, *mdla);
	if (!mdla)
		return -ENOMEM;
	mdla->dev = dev;
	mdla->base = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(mdla->base))
		return PTR_ERR(mdla->base);
	mdla->num_clocks = devm_clk_bulk_get_all(dev, &mdla->clocks);
	if (mdla->num_clocks < 0)
		return dev_err_probe(dev, mdla->num_clocks, "Cannot get MDLA clocks\n");
	if (!mdla->num_clocks)
		return -EINVAL;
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
