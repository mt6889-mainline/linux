// SPDX-License-Identifier: GPL-2.0-only
/* MT6885 CPU subsystem suspend handshake with the power management MCU. */
#include <linux/bitops.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/suspend.h>

#define MCUPM_AP_READY		0x00
#define MCUPM_PWR_CTRL		0x10
#define MCUPM_MCUSYS_CTRL	BIT(0)
#define MCUPM_TASK_STA		0x20
#define MCUPM_TASK_INIT		1
#define MCUPM_TASK_INIT_FINISH	2
#define MCUPM_TASK_WAIT		3
#define MCUPM_MBOX3_BUSY	BIT(3)

struct mt6885_mcupm {
	void __iomem *mbox;
	void __iomem *status;
};

static bool mt6885_mcupm_ready(u32 state)
{
	return state == MCUPM_TASK_INIT_FINISH || state == MCUPM_TASK_WAIT;
}

static int mt6885_mcupm_prepare(struct device *dev)
{
	struct mt6885_mcupm *pm = dev_get_drvdata(dev);
	void __iomem *mbox = pm->mbox;
	u32 state;
	int ret;

	if (pm_suspend_target_state != PM_SUSPEND_MEM)
		return 0;

	/* The firmware consumes AP_READY once and retains it across sleep. */
	if (!readl(mbox + MCUPM_AP_READY)) {
		state = readl(mbox + MCUPM_TASK_STA);
		if (state != MCUPM_TASK_INIT || readl(mbox + MCUPM_PWR_CTRL) ||
		    (readl(pm->status) & MCUPM_MBOX3_BUSY)) {
			dev_err(dev, "mailbox unavailable (task %u)\n", state);
			return -EBUSY;
		}

		/* Leave regulator and PLL control with their existing owners. */
		writel(MCUPM_MCUSYS_CTRL, mbox + MCUPM_PWR_CTRL);
		if (readl(mbox + MCUPM_PWR_CTRL) != MCUPM_MCUSYS_CTRL)
			return -EIO;
		writel(1, mbox + MCUPM_AP_READY);
	}

	ret = readl_poll_timeout(mbox + MCUPM_TASK_STA, state,
				 mt6885_mcupm_ready(state), 1000, 1000000);
	if (ret) {
		dev_err(dev, "firmware not ready for suspend (task %u)\n", state);
		return ret;
	}

	if (readl(mbox + MCUPM_AP_READY) != 1 ||
	    !(readl(mbox + MCUPM_PWR_CTRL) & MCUPM_MCUSYS_CTRL))
		return -EIO;

	return 0;
}

static const struct dev_pm_ops mt6885_mcupm_pm_ops = {
	.prepare = mt6885_mcupm_prepare,
};

static int mt6885_mcupm_probe(struct platform_device *pdev)
{
	struct mt6885_mcupm *pm;

	pm = devm_kzalloc(&pdev->dev, sizeof(*pm), GFP_KERNEL);
	if (!pm)
		return -ENOMEM;

	pm->mbox = devm_platform_ioremap_resource_byname(pdev, "mailbox");
	if (IS_ERR(pm->mbox))
		return PTR_ERR(pm->mbox);

	pm->status = devm_platform_ioremap_resource_byname(pdev, "status");
	if (IS_ERR(pm->status))
		return PTR_ERR(pm->status);

	platform_set_drvdata(pdev, pm);
	return 0;
}

static const struct of_device_id mt6885_mcupm_of_match[] = {
	{ .compatible = "mediatek,mt6885-mcupm" },
	{ }
};

static struct platform_driver mt6885_mcupm_driver = {
	.probe = mt6885_mcupm_probe,
	.driver = {
		.name = "mt6885-mcupm",
		.of_match_table = mt6885_mcupm_of_match,
		.pm = &mt6885_mcupm_pm_ops,
		.suppress_bind_attrs = true,
	},
};
builtin_platform_driver(mt6885_mcupm_driver);
