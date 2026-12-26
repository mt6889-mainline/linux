// SPDX-License-Identifier: GPL-2.0-only
/* Monolithic Power Systems MP2650 charger monitoring. */
#include <linux/bitfield.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/power_supply.h>

#define MP2650_INPUT_LIMIT	0x00
#define MP2650_IINLIM		GENMASK(6, 0)
#define MP2650_CHARGE_CURRENT	0x02
#define MP2650_TERMINATION	0x03
#define MP2650_ITERM		GENMASK(3, 0)
#define MP2650_STATUS		0x13
#define MP2650_CHG_STAT		GENMASK(3, 2)

static const enum power_supply_property mp2650_properties[] = {
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT,
	POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT,
	POWER_SUPPLY_PROP_CHARGE_TERM_CURRENT,
};

static int mp2650_get_property(struct power_supply *psy,
			       enum power_supply_property prop,
			       union power_supply_propval *val)
{
	static const int status[] = {
		POWER_SUPPLY_STATUS_NOT_CHARGING,
		POWER_SUPPLY_STATUS_CHARGING, /* precharge */
		POWER_SUPPLY_STATUS_CHARGING, /* fast charge */
		POWER_SUPPLY_STATUS_FULL,
	};
	struct i2c_client *client = power_supply_get_drvdata(psy);
	int ret;

	switch (prop) {
	case POWER_SUPPLY_PROP_STATUS:
		ret = i2c_smbus_read_byte_data(client, MP2650_STATUS);
		if (ret < 0)
			return ret;
		val->intval = status[FIELD_GET(MP2650_CHG_STAT, ret)];
		break;
	case POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT:
		ret = i2c_smbus_read_byte_data(client, MP2650_INPUT_LIMIT);
		if (ret < 0)
			return ret;
		val->intval = FIELD_GET(MP2650_IINLIM, ret) * 50000;
		break;
	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT:
		ret = i2c_smbus_read_byte_data(client, MP2650_CHARGE_CURRENT);
		if (ret < 0)
			return ret;
		val->intval = ret * 50000;
		break;
	case POWER_SUPPLY_PROP_CHARGE_TERM_CURRENT:
		ret = i2c_smbus_read_byte_data(client, MP2650_TERMINATION);
		if (ret < 0)
			return ret;
		val->intval = FIELD_GET(MP2650_ITERM, ret) * 100000;
		break;
	default:
		return -EINVAL;
	}

	return 0;
}

static const struct power_supply_desc mp2650_desc = {
	.name = "mp2650",
	.type = POWER_SUPPLY_TYPE_USB,
	.properties = mp2650_properties,
	.num_properties = ARRAY_SIZE(mp2650_properties),
	.get_property = mp2650_get_property,
};

static int mp2650_probe(struct i2c_client *client)
{
	struct power_supply_config cfg = { .drv_data = client };
	struct device *dev = &client->dev;
	struct power_supply *psy;
	int ret;

	if (!i2c_check_functionality(client->adapter, I2C_FUNC_SMBUS_READ_BYTE_DATA))
		return -EOPNOTSUPP;

	/* Preserve the platform's charging policy, including the watchdog. */
	ret = i2c_smbus_read_byte_data(client, MP2650_STATUS);
	if (ret < 0)
		return dev_err_probe(dev, ret, "cannot read charger status\n");

	psy = devm_power_supply_register(dev, &mp2650_desc, &cfg);
	return PTR_ERR_OR_ZERO(psy);
}

static const struct of_device_id mp2650_of_match[] = {
	{ .compatible = "mps,mp2650" },
	{ }
};
MODULE_DEVICE_TABLE(of, mp2650_of_match);

static struct i2c_driver mp2650_driver = {
	.driver = {
		.name = "mp2650-charger",
		.of_match_table = mp2650_of_match,
	},
	.probe = mp2650_probe,
};
module_i2c_driver(mp2650_driver);

MODULE_DESCRIPTION("Monolithic Power Systems MP2650 charger monitor");
MODULE_LICENSE("GPL");
