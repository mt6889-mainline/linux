// SPDX-License-Identifier: GPL-2.0-only
/*
 * MediaTek chip ID block
 *
 * The bootloader-visible registers at 0x08000000 identify the SoC: hardware
 * code, hardware subcode, hardware version and software version.  The vendor
 * kernel exports them through a chipid misc driver; register them as a
 * soc_device instead, which is the mainline interface for the same data.
 */

#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/sys_soc.h>

#define CHIPID_HW_CODE		0x00
#define CHIPID_HW_SUBCODE	0x04
#define CHIPID_HW_VER		0x08
#define CHIPID_SW_VER		0x0c

struct mtk_chipid {
	struct soc_device *soc_dev;
};

static int mtk_chipid_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct soc_device_attribute *attrs;
	struct mtk_chipid *chipid;
	void __iomem *base;
	u32 hw_code, hw_subcode, hw_ver, sw_ver;

	chipid = devm_kzalloc(dev, sizeof(*chipid), GFP_KERNEL);
	if (!chipid)
		return -ENOMEM;

	base = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(base))
		return PTR_ERR(base);

	hw_code = readl(base + CHIPID_HW_CODE);
	hw_subcode = readl(base + CHIPID_HW_SUBCODE);
	hw_ver = readl(base + CHIPID_HW_VER);
	sw_ver = readl(base + CHIPID_SW_VER);

	attrs = devm_kzalloc(dev, sizeof(*attrs), GFP_KERNEL);
	if (!attrs)
		return -ENOMEM;

	attrs->family = "MediaTek";
	if (hw_code && hw_code != 0xffffffff)
		attrs->soc_id = devm_kasprintf(dev, GFP_KERNEL, "MT%04X", hw_code);
	else
		attrs->soc_id = "unknown";
	attrs->revision = devm_kasprintf(dev, GFP_KERNEL,
					"HW ver 0x%08x (subcode 0x%08x), SW 0x%08x",
					hw_ver, hw_subcode, sw_ver);
	if (!attrs->soc_id || !attrs->revision)
		return -ENOMEM;

	chipid->soc_dev = soc_device_register(attrs);
	if (IS_ERR(chipid->soc_dev))
		return PTR_ERR(chipid->soc_dev);

	platform_set_drvdata(pdev, chipid);
	dev_info(dev, "chipid 0x%08x 0x%08x 0x%08x 0x%08x\n",
		 hw_code, hw_subcode, hw_ver, sw_ver);
	return 0;
}

static void mtk_chipid_remove(struct platform_device *pdev)
{
	struct mtk_chipid *chipid = platform_get_drvdata(pdev);

	soc_device_unregister(chipid->soc_dev);
}

static const struct of_device_id mtk_chipid_of_match[] = {
	{ .compatible = "mediatek,mt6889-chipid" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, mtk_chipid_of_match);

static struct platform_driver mtk_chipid_driver = {
	.probe = mtk_chipid_probe,
	.remove = mtk_chipid_remove,
	.driver = {
		.name = "mtk-chipid",
		.of_match_table = mtk_chipid_of_match,
	},
};
module_platform_driver(mtk_chipid_driver);

MODULE_AUTHOR("MT6889 mainline port");
MODULE_DESCRIPTION("MediaTek chip ID driver");
MODULE_LICENSE("GPL");
