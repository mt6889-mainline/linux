// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (C) 2020 MediaTek Inc.
 *
 * Author: ChiYuan Huang <cy_huang@richtek.com>
 */

#include <linux/bitfield.h>
#include <linux/delay.h>
#include <linux/interrupt.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/property.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <linux/usb/tcpci.h>
#include <linux/usb/tcpm.h>

#define MT6360_REG_PHYCTRL1	0x80
#define MT6360_REG_PHYCTRL3	0x82
#define MT6360_REG_PHYCTRL7	0x86
#define MT6360_REG_VCONNCTRL1	0x8C
#define MT6360_REG_MODECTRL2	0x8F
#define MT6360_REG_MTST1		0x9B
#define MT6360_REG_MTST2		0x9C
#define MT6360_REG_SWRESET	0xA0
#define MT6360_REG_DEBCTRL1	0xA1
#define MT6360_REG_DRPCTRL1	0xA2
#define MT6360_REG_DRPCTRL2	0xA3
#define MT6360_REG_I2CTORST	0xBF
#define MT6360_REG_PHYCTRL11	0xCA
#define MT6360_REG_RXCTRL1	0xCE
#define MT6360_REG_RXCTRL2	0xCF
#define MT6360_REG_VCONNCTRL2	0xE2
#define MT6360_REG_VCONNCTRL3	0xE3
#define MT6360_REG_CTDCTRL2	0xEC

/* MT6360_REG_VCONNCTRL1 */
#define MT6360_VCONNCL_ENABLE	BIT(0)
/* MT6360_REG_VCONNCTRL2 */
#define MT6360_VCONN_OVP_ENABLE	GENMASK(4, 3)
/* MT6360_REG_VCONNCTRL3 */
#define MT6360_VCONN_RVP_ENABLE	BIT(7)
/* MT6360_REG_MTST1/2 */
#define MT6360_VCONN_SHORT_GND	BIT(3)
#define MT6360_VCONN_FAULT	(BIT(4) | GENMASK(2, 0))
/* MT6360_REG_RXCTRL2 */
#define MT6360_OPEN40M_ENABLE	BIT(7)
/* MT6360_REG_CTDCTRL2 */
#define MT6360_RPONESHOT_ENABLE	BIT(6)
#define MT6360_RPDET_DISABLE	BIT(7)

#define MT6360_ALERT_MASK	(TCPC_ALERT_TX_SUCCESS | TCPC_ALERT_TX_FAILED | \
				 TCPC_ALERT_TX_DISCARDED | TCPC_ALERT_RX_STATUS | \
				 TCPC_ALERT_RX_HARD_RST | TCPC_ALERT_CC_STATUS | \
				 TCPC_ALERT_POWER_STATUS)

struct mt6360_tcpc_info {
	struct tcpci_data tdata;
	struct tcpci *tcpci;
	struct device *dev;
	struct regulator *vbus;
	bool sourcing;
	bool irq_ready;
	int irq;
};

static int mt6360_tcpc_start_toggling(struct tcpci *tcpci, struct tcpci_data *data,
				      enum typec_cc_status cc)
{
	return regmap_clear_bits(data->regmap, MT6360_REG_CTDCTRL2, MT6360_RPDET_DISABLE);
}

static int mt6360_tcpc_set_vbus(struct tcpci *tcpci, struct tcpci_data *data,
				bool source, bool sink)
{
	struct mt6360_tcpc_info *mti = container_of(data, struct mt6360_tcpc_info, tdata);
	unsigned int power, cc, cc1, cc2;
	int ret;

	if (source && sink)
		return -EINVAL;
	if (mti->sourcing == source)
		return 1;
	if (source) {
		/* TCPM must have resolved a sink attachment before powering the cable. */
		ret = regmap_read(data->regmap, TCPC_CC_STATUS, &cc);
		if (ret)
			return ret;
		if (cc & (TCPC_CC_STATUS_TOGGLING | TCPC_CC_STATUS_TERM))
			return -EBUSY;
		cc1 = FIELD_GET(TCPC_CC_STATUS_CC1, cc);
		cc2 = FIELD_GET(TCPC_CC_STATUS_CC2, cc);
		if (!((cc1 == 2 && cc2 <= 1) || (cc2 == 2 && cc1 <= 1)))
			return -ENOTCONN;
		ret = regmap_read(data->regmap, TCPC_POWER_STATUS, &power);
		if (ret)
			return ret;
		if (!(power & TCPC_POWER_STATUS_VBUS_DET) ||
		    (power & (TCPC_POWER_STATUS_UNINIT | TCPC_POWER_STATUS_VBUS_PRES |
			      TCPC_POWER_STATUS_SINKING_VBUS)))
			return -EBUSY;
		/* The vendor stops automatic Rp connection in a fixed source role. */
		ret = regmap_set_bits(data->regmap, MT6360_REG_CTDCTRL2, MT6360_RPDET_DISABLE);
		if (ret)
			return ret;
		ret = regulator_enable(mti->vbus);
		if (ret)
			regmap_clear_bits(data->regmap, MT6360_REG_CTDCTRL2, MT6360_RPDET_DISABLE);
	} else {
		ret = regulator_disable(mti->vbus);
	}
	if (ret)
		return ret;
	WRITE_ONCE(mti->sourcing, source);

	/* The external charger owns both the source and sink power paths. */
	return 1;
}

static inline int mt6360_tcpc_write16(struct regmap *regmap,
				      unsigned int reg, u16 val)
{
	return regmap_raw_write(regmap, reg, &val, sizeof(u16));
}

static int mt6360_tcpc_clear_vconn_protection(struct regmap *regmap)
{
	int ret, tmp;

	ret = regmap_clear_bits(regmap, MT6360_REG_VCONNCTRL2, MT6360_VCONN_OVP_ENABLE);
	tmp = regmap_clear_bits(regmap, MT6360_REG_VCONNCTRL3, MT6360_VCONN_RVP_ENABLE);

	return ret ? ret : tmp;
}

static int mt6360_tcpc_set_vconn(struct tcpci *tcpci, struct tcpci_data *data,
				 bool enable)
{
	struct regmap *regmap = data->regmap;
	unsigned int fault;
	int ret;

	if (!enable) {
		/* TCPCI calls this hook before updating POWER_CTRL. */
		ret = regmap_clear_bits(regmap, TCPC_POWER_CTRL, TCPC_POWER_CTRL_VCONN_ENABLE);
		if (ret)
			return ret;
		return mt6360_tcpc_clear_vconn_protection(regmap);
	}

	/* Arm both protections before TCPCI turns on the VCONN switch. */
	ret = regmap_set_bits(regmap, MT6360_REG_VCONNCTRL2, MT6360_VCONN_OVP_ENABLE);
	if (ret)
		goto power_off;
	ret = regmap_set_bits(regmap, MT6360_REG_VCONNCTRL3, MT6360_VCONN_RVP_ENABLE);
	if (ret)
		goto power_off;

	usleep_range(20, 50);
	ret = regmap_read(regmap, MT6360_REG_MTST1, &fault);
	if (ret)
		goto power_off;
	if (fault & MT6360_VCONN_SHORT_GND) {
		ret = -EINVAL;
		goto power_off;
	}
	ret = regmap_read(regmap, MT6360_REG_MTST2, &fault);
	if (ret)
		goto power_off;
	if (fault & MT6360_VCONN_FAULT) {
		ret = -EINVAL;
		goto power_off;
	}

	return 0;

power_off:
	/* Retain protection if an I2C failure prevents switching VCONN off. */
	if (!regmap_clear_bits(regmap, TCPC_POWER_CTRL, TCPC_POWER_CTRL_VCONN_ENABLE))
		mt6360_tcpc_clear_vconn_protection(regmap);
	return ret;
}

static int mt6360_tcpc_init(struct tcpci *tcpci, struct tcpci_data *tdata)
{
	struct mt6360_tcpc_info *mti = container_of(tdata, struct mt6360_tcpc_info, tdata);
	struct regmap *regmap = tdata->regmap;
	int ret;

	ret = regmap_write(regmap, MT6360_REG_SWRESET, 0x01);
	if (ret)
		return ret;

	/* after reset command, wait 1~2ms to wait IC action */
	usleep_range(1000, 2000);

	/* write all alert to masked */
	ret = mt6360_tcpc_write16(regmap, TCPC_ALERT_MASK, 0);
	if (ret)
		return ret;

	/* config I2C timeout reset enable , and timeout to 200ms */
	ret = regmap_write(regmap, MT6360_REG_I2CTORST, 0x8F);
	if (ret)
		return ret;

	/* config CC Detect Debounce : 26.7*val us */
	ret = regmap_write(regmap, MT6360_REG_DEBCTRL1, 0x10);
	if (ret)
		return ret;

	/* DRP Toggle Cycle : 51.2 + 6.4*val ms */
	ret = regmap_write(regmap, MT6360_REG_DRPCTRL1, 4);
	if (ret)
		return ret;

	/* DRP Duyt Ctrl : dcSRC: /1024 */
	ret = mt6360_tcpc_write16(regmap, MT6360_REG_DRPCTRL2, 330);
	if (ret)
		return ret;

	/* Enable VCONN Current Limit function */
	ret = regmap_update_bits(regmap, MT6360_REG_VCONNCTRL1, MT6360_VCONNCL_ENABLE,
				 MT6360_VCONNCL_ENABLE);
	if (ret)
		return ret;

	/* Enable cc open 40ms when pmic send vsysuv signal */
	ret = regmap_update_bits(regmap, MT6360_REG_RXCTRL2, MT6360_OPEN40M_ENABLE,
				 MT6360_OPEN40M_ENABLE);
	if (ret)
		return ret;

	/* Enable Rpdet oneshot detection */
	ret = regmap_update_bits(regmap, MT6360_REG_CTDCTRL2, MT6360_RPONESHOT_ENABLE,
				 MT6360_RPONESHOT_ENABLE);
	if (ret)
		return ret;

	/* BMC PHY */
	ret = mt6360_tcpc_write16(regmap, MT6360_REG_PHYCTRL1, 0x3A70);
	if (ret)
		return ret;

	ret = regmap_write(regmap, MT6360_REG_PHYCTRL3,  0x82);
	if (ret)
		return ret;

	ret = regmap_write(regmap, MT6360_REG_PHYCTRL7, 0x36);
	if (ret)
		return ret;

	ret = mt6360_tcpc_write16(regmap, MT6360_REG_PHYCTRL11, 0x3C60);
	if (ret)
		return ret;

	ret = regmap_write(regmap, MT6360_REG_RXCTRL1, 0xE8);
	if (ret)
		return ret;

	/* Set shipping mode off, AUTOIDLE on */
	ret = regmap_write(regmap, MT6360_REG_MODECTRL2, 0x7A);
	if (ret)
		return ret;

	/* Restore alerts after a TCPM-initiated controller reset. */
	if (READ_ONCE(mti->irq_ready))
		return mt6360_tcpc_write16(regmap, TCPC_ALERT_MASK, MT6360_ALERT_MASK);

	return 0;
}

static void mt6360_tcpc_recheck_cc(struct mt6360_tcpc_info *mti)
{
	struct regmap *regmap = mti->tdata.regmap;
	unsigned int alert, role, ctrl, cc, pull;

	if (!READ_ONCE(mti->sourcing))
		return;
	if (regmap_read(regmap, TCPC_ALERT, &alert) ||
	    !(alert & TCPC_ALERT_CC_STATUS) ||
	    (alert & (MT6360_ALERT_MASK & ~TCPC_ALERT_CC_STATUS)))
		return;
	if (regmap_read(regmap, TCPC_ROLE_CTRL, &role) ||
	    (role & TCPC_ROLE_CTRL_DRP) ||
	    FIELD_GET(TCPC_ROLE_CTRL_RP_VAL, role) != TCPC_ROLE_CTRL_RP_VAL_DEF)
		return;
	if (regmap_read(regmap, TCPC_TCPC_CTRL, &ctrl) ||
	    regmap_read(regmap, TCPC_CC_STATUS, &cc) ||
	    (cc & (TCPC_CC_STATUS_TOGGLING | TCPC_CC_STATUS_TERM)))
		return;

	if (ctrl & TCPC_TCPC_CTRL_ORIENTATION) {
		pull = FIELD_GET(TCPC_ROLE_CTRL_CC2, role);
		cc = FIELD_GET(TCPC_CC_STATUS_CC2, cc);
	} else {
		pull = FIELD_GET(TCPC_ROLE_CTRL_CC1, role);
		cc = FIELD_GET(TCPC_CC_STATUS_CC1, cc);
	}
	if (pull != TCPC_ROLE_CTRL_CC_RP || cc != 1)
		return;

	/*
	 * At default Rp, the external-source path can briefly report Ra on
	 * the active CC pin after VBUS rises. The observed pulse lasts about
	 * 2 ms. Recheck before TCPM interprets it as source removal. Open-CC
	 * detachments and other pending alerts retain their normal handling.
	 */
	usleep_range(3000, 4000);
}

static irqreturn_t mt6360_irq(int irq, void *dev_id)
{
	struct mt6360_tcpc_info *mti = dev_id;

	mt6360_tcpc_recheck_cc(mti);
	return tcpci_irq(mti->tcpci);
}

static int mt6360_tcpc_probe(struct platform_device *pdev)
{
	struct mt6360_tcpc_info *mti;
	int ret;

	mti = devm_kzalloc_obj(&pdev->dev, *mti);
	if (!mti)
		return -ENOMEM;

	mti->dev = &pdev->dev;
	mti->tdata.set_vconn = mt6360_tcpc_set_vconn;
	if (device_property_present(mti->dev, "vbus-supply")) {
		mti->vbus = devm_regulator_get(mti->dev, "vbus");
		if (IS_ERR(mti->vbus))
			return dev_err_probe(mti->dev, PTR_ERR(mti->vbus),
					     "cannot get VBUS supply\n");
		mti->tdata.set_vbus = mt6360_tcpc_set_vbus;
		mti->tdata.start_drp_toggling = mt6360_tcpc_start_toggling;
	}

	mti->tdata.regmap = dev_get_regmap(pdev->dev.parent, NULL);
	if (!mti->tdata.regmap) {
		dev_err(&pdev->dev, "Failed to get parent regmap\n");
		return -ENODEV;
	}

	mti->irq = platform_get_irq_byname(pdev, "PD_IRQB");
	if (mti->irq < 0)
		return mti->irq;

	mti->tdata.init = mt6360_tcpc_init;
	mti->tcpci = tcpci_register_port(&pdev->dev, &mti->tdata);
	if (IS_ERR(mti->tcpci)) {
		dev_err(&pdev->dev, "Failed to register tcpci port\n");
		return PTR_ERR(mti->tcpci);
	}

	ret = devm_request_threaded_irq(mti->dev, mti->irq, NULL, mt6360_irq, IRQF_ONESHOT,
					dev_name(&pdev->dev), mti);
	if (ret) {
		tcpci_unregister_port(mti->tcpci);
		return ret;
	}

	/* Keep alerts masked until the handler can service them. */
	WRITE_ONCE(mti->irq_ready, true);
	ret = mt6360_tcpc_write16(mti->tdata.regmap, TCPC_ALERT_MASK, MT6360_ALERT_MASK);
	if (ret) {
		WRITE_ONCE(mti->irq_ready, false);
		disable_irq(mti->irq);
		tcpci_unregister_port(mti->tcpci);
		return ret;
	}

	device_init_wakeup(&pdev->dev, true);
	platform_set_drvdata(pdev, mti);

	return 0;
}

static void mt6360_tcpc_remove(struct platform_device *pdev)
{
	struct mt6360_tcpc_info *mti = platform_get_drvdata(pdev);

	WRITE_ONCE(mti->irq_ready, false);
	disable_irq(mti->irq);
	mt6360_tcpc_write16(mti->tdata.regmap, TCPC_ALERT_MASK, 0);
	tcpci_unregister_port(mti->tcpci);
	if (mti->sourcing)
		regulator_disable(mti->vbus);
}

static int __maybe_unused mt6360_tcpc_suspend(struct device *dev)
{
	struct mt6360_tcpc_info *mti = dev_get_drvdata(dev);

	if (device_may_wakeup(dev))
		enable_irq_wake(mti->irq);

	return 0;
}

static int __maybe_unused mt6360_tcpc_resume(struct device *dev)
{
	struct mt6360_tcpc_info *mti = dev_get_drvdata(dev);

	if (device_may_wakeup(dev))
		disable_irq_wake(mti->irq);

	return 0;
}

static SIMPLE_DEV_PM_OPS(mt6360_tcpc_pm_ops, mt6360_tcpc_suspend, mt6360_tcpc_resume);

static const struct of_device_id __maybe_unused mt6360_tcpc_of_id[] = {
	{ .compatible = "mediatek,mt6360-tcpc", },
	{},
};
MODULE_DEVICE_TABLE(of, mt6360_tcpc_of_id);

static struct platform_driver mt6360_tcpc_driver = {
	.driver = {
		.name = "mt6360-tcpc",
		.pm = &mt6360_tcpc_pm_ops,
		.of_match_table = mt6360_tcpc_of_id,
	},
	.probe = mt6360_tcpc_probe,
	.remove = mt6360_tcpc_remove,
};
module_platform_driver(mt6360_tcpc_driver);

MODULE_AUTHOR("ChiYuan Huang <cy_huang@richtek.com>");
MODULE_DESCRIPTION("MT6360 USB Type-C Port Controller Interface Driver");
MODULE_LICENSE("GPL v2");
