// SPDX-License-Identifier: GPL-2.0-only
/* Refresh LK's dual-pipe, command-mode ANA6705 after console updates. */
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/mfd/syscon.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <linux/vt_kern.h>
#include <linux/workqueue.h>

#include "core/fb_internal.h"

#define SPM_PWR_STATUS		0x16c
#define SPM_PWR_STATUS_2ND	0x170
#define DISP_POWER		BIT(20)
#define MM_CG0			0x100
#define MM_CG2			0x1a0
#define MM_PATH_GATES		(BIT(16) | BIT(17) | BIT(19) | BIT(30))
#define OVL_SRC_CON		0x02c
#define OVL_L0_SIZE		0x038
#define OVL_L0_PITCH		0x044
#define OVL_L0_ADDR		0xf40
#define MUTEX_EN		0x020
#define MUTEX_SOF		0x02c
#define MUTEX_MOD		0x030
#define DSI_START		0x000
#define DSI_INTSTA		0x00c
#define DSI_CMD_DONE		BIT(1)
#define DSI_FRAME_DONE		BIT(4)
#define DSI_UNDERRUN		BIT(12)
#define DSI_BUSY		BIT(31)
#define DSI_CON_CTRL		0x010
#define DSI_MODE_CTRL		0x014
#define DSI_TXRX_CTRL		0x018
#define DSI_CMDQ_SIZE		0x060
#define DSI_CMDQ0		0x200
#define DSI_WRITE_MEMORY_START	0x002c3909

struct lk_display {
	struct device *dev;
	void __iomem *dsi;
	void __iomem *mutex;
	void __iomem *left;
	void __iomem *right;
	struct regmap *mmsys;
	struct regmap *spm;
	struct delayed_work refresh;
	struct notifier_block vt;
	bool stopped;
	unsigned int frames;
};

static bool lk_powered(struct lk_display *d)
{
	u32 val;

	if (regmap_read(d->spm, SPM_PWR_STATUS, &val) || !(val & DISP_POWER))
		return false;
	if (regmap_read(d->spm, SPM_PWR_STATUS_2ND, &val) || !(val & DISP_POWER))
		return false;
	if (regmap_read(d->mmsys, MM_CG0, &val) || (val & MM_PATH_GATES))
		return false;

	return !regmap_read(d->mmsys, MM_CG2, &val) && !(val & BIT(0));
}

static bool lk_overlay(void __iomem *ovl, u32 addr)
{
	return (readl(ovl + OVL_SRC_CON) & 1) && readl(ovl + OVL_L0_ADDR) == addr &&
	       (readl(ovl + OVL_L0_PITCH) & 0xffff) == 4352 &&
	       readl(ovl + OVL_L0_SIZE) == (2400 << 16 | 540);
}

static bool lk_ready(struct lk_display *d)
{
	return lk_powered(d) && lk_overlay(d->left, 0x784fc000) &&
	       lk_overlay(d->right, 0x784fc000 + 540 * 4) &&
	       (readl(d->mutex + MUTEX_MOD) & 0x22000bf7) == 0x22000bf7 &&
	       !(readl(d->mutex + MUTEX_SOF) & 7) &&
	       !(readl(d->dsi + DSI_CON_CTRL) & (BIT(0) | BIT(2) | BIT(4))) &&
	       readl(d->dsi + DSI_CMDQ0) == DSI_WRITE_MEMORY_START &&
	       !(readl(d->dsi + DSI_MODE_CTRL) & (BIT(20) | 3)) &&
	       (readl(d->dsi + DSI_TXRX_CTRL) & 0x3c) == 0x3c &&
	       !(readl(d->dsi + DSI_INTSTA) & DSI_BUSY);
}

static void lk_refresh(struct work_struct *work)
{
	struct lk_display *d = container_of(to_delayed_work(work), struct lk_display, refresh);
	void __iomem *dsi = d->dsi;
	u32 status;
	int ret;

	if (d->stopped)
		return;
	if (!lk_ready(d)) {
		d->stopped = true;
		dev_warn(d->dev, "inactive LK pipeline, stopping refresh\n");
		return;
	}

	/* Acknowledge old completion bits before retriggering the full frame. */
	writel(0, dsi + DSI_START);
	writel(0, dsi + DSI_INTSTA);
	writel(1, d->mutex + MUTEX_EN);
	writel(DSI_WRITE_MEMORY_START, dsi + DSI_CMDQ0);
	writel(1, dsi + DSI_CMDQ_SIZE);
	writel(1, dsi + DSI_START);
	ret = readl_poll_timeout(dsi + DSI_INTSTA, status,
				 !(status & DSI_BUSY) && (status & DSI_CMD_DONE), 200, 80000);
	if (ret || (status & DSI_UNDERRUN)) {
		d->stopped = true;
		dev_err(d->dev, "DSI refresh stopped, status %#x\n", status);
	} else if (++d->frames == 1) {
		dev_info(d->dev, "DSI transfer complete, status %#x, frame done %d\n",
			 status, !!(status & DSI_FRAME_DONE));
	}
}

static int lk_vt_update(struct notifier_block *nb, unsigned long event, void *data)
{
	struct lk_display *d = container_of(nb, struct lk_display, vt);

	if (event == VT_UPDATE)
		schedule_delayed_work(&d->refresh, msecs_to_jiffies(80));
	return NOTIFY_OK;
}

static int lk_display_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct lk_display *d;
	struct fb_info *fb;
	int ret;

	if (!of_machine_is_compatible("oppo,cph2201"))
		return -ENODEV;
	fb = get_fb_info(0);
	if (IS_ERR_OR_NULL(fb))
		return -EPROBE_DEFER;
	ret = fb->fix.smem_start == 0x784fc000 && fb->fix.line_length == 4352 &&
	      fb->var.xres == 1080 && fb->var.yres == 2400;
	put_fb_info(fb);
	if (!ret)
		return -ENODEV;
	d = devm_kzalloc(dev, sizeof(*d), GFP_KERNEL);
	if (!d)
		return -ENOMEM;
	d->dev = dev;
	d->dsi = devm_platform_ioremap_resource_byname(pdev, "dsi");
	d->mutex = devm_platform_ioremap_resource_byname(pdev, "mutex");
	d->left = devm_platform_ioremap_resource_byname(pdev, "left");
	d->right = devm_platform_ioremap_resource_byname(pdev, "right");
	if (IS_ERR(d->dsi) || IS_ERR(d->mutex) || IS_ERR(d->left) || IS_ERR(d->right))
		return -ENODEV;
	d->mmsys = syscon_regmap_lookup_by_phandle(dev->of_node, "mediatek,mmsys");
	if (IS_ERR(d->mmsys))
		return dev_err_probe(dev, PTR_ERR(d->mmsys), "failed to get MMSYS\n");
	d->spm = syscon_regmap_lookup_by_phandle(dev->of_node, "mediatek,spm");
	if (IS_ERR(d->spm))
		return dev_err_probe(dev, PTR_ERR(d->spm), "failed to get SPM\n");
	ret = devm_regulator_get_enable(dev, "panel");
	if (ret)
		return dev_err_probe(dev, ret, "failed to enable panel supply\n");
	if (!lk_powered(d))
		return dev_err_probe(dev, -ENODEV, "LK display power or clocks off\n");
	dev_info(dev, "LK left %#x right %#x size %#x pitch %#x src %#x/%#x\n",
		 readl(d->left + OVL_L0_ADDR), readl(d->right + OVL_L0_ADDR),
		 readl(d->left + OVL_L0_SIZE), readl(d->left + OVL_L0_PITCH),
		 readl(d->left + OVL_SRC_CON), readl(d->right + OVL_SRC_CON));
	dev_info(dev, "mutex %#x sof %#x DSI ctl %#x mode %#x txrx %#x status %#x cmd %#x\n",
		 readl(d->mutex + MUTEX_MOD), readl(d->mutex + MUTEX_SOF),
		 readl(d->dsi + DSI_CON_CTRL), readl(d->dsi + DSI_MODE_CTRL),
		 readl(d->dsi + DSI_TXRX_CTRL), readl(d->dsi + DSI_INTSTA),
		 readl(d->dsi + DSI_CMDQ0));
	INIT_DELAYED_WORK(&d->refresh, lk_refresh);
	d->vt.notifier_call = lk_vt_update;
	platform_set_drvdata(pdev, d);
	ret = register_vt_notifier(&d->vt);
	if (ret)
		return ret;
	schedule_delayed_work(&d->refresh, msecs_to_jiffies(80));
	return 0;
}

static int lk_display_suspend(struct device *dev)
{
	struct lk_display *d = dev_get_drvdata(dev);

	disable_delayed_work_sync(&d->refresh);
	return 0;
}

static int lk_display_resume(struct device *dev)
{
	struct lk_display *d = dev_get_drvdata(dev);

	/* The refresh worker rechecks the inherited power and overlay state. */
	enable_delayed_work(&d->refresh);
	schedule_delayed_work(&d->refresh, msecs_to_jiffies(80));
	return 0;
}

static DEFINE_SIMPLE_DEV_PM_OPS(lk_display_pm, lk_display_suspend, lk_display_resume);

static void lk_display_shutdown(struct platform_device *pdev)
{
	struct lk_display *d = platform_get_drvdata(pdev);

	unregister_vt_notifier(&d->vt);
	cancel_delayed_work_sync(&d->refresh);
	dev_info(d->dev, "%u console frames sent\n", d->frames);
}

static const struct of_device_id lk_display_match[] = {
	{ .compatible = "oppo,cph2201-lk-display" },
	{ }
};

static struct platform_driver lk_display_driver = {
	.probe = lk_display_probe,
	.shutdown = lk_display_shutdown,
	.remove = lk_display_shutdown,
	.driver = {
		.name = "reno5pro-lk",
		.of_match_table = lk_display_match,
		.pm = pm_sleep_ptr(&lk_display_pm),
	},
};
builtin_platform_driver(lk_display_driver);
