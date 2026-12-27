// SPDX-License-Identifier: GPL-2.0+
/*
 * ON Semiconductor FAN53870: seven I2C programmable LDOs for camera modules.
 * LDO1 and LDO2 cover 0.800 V to 1.320 V in 8 mV steps (sel 0x63..0xa4);
 * LDO3 through LDO7 cover 1.500 V to 3.412 V in 8 mV steps (sel 0x10..0xff).
 */

#include <linux/bits.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/regmap.h>
#include <linux/regulator/driver.h>

#define FAN53870_PRODUCT_ID		0x00
#define FAN53870_LDO_ENABLE		0x03
#define FAN53870_LDO1_VOUT		0x04
#define FAN53870_LDO12_SEQ		0x0b
#define FAN53870_LDO34_SEQ		0x0c
#define FAN53870_LDO56_SEQ		0x0d
#define FAN53870_LDO7_SEQ		0x0e

static const struct regulator_ops fan53870_ops = {
	.list_voltage = regulator_list_voltage_linear,
	.map_voltage = regulator_map_voltage_linear,
	.get_voltage_sel = regulator_get_voltage_sel_regmap,
	.set_voltage_sel = regulator_set_voltage_sel_regmap,
	.enable = regulator_enable_regmap,
	.disable = regulator_disable_regmap,
	.is_enabled = regulator_is_enabled_regmap,
};

#define FAN53870_LDO(_num, _min, _step, _min_sel, _n_volt)		\
	{								\
		.name = "ldo" #_num,					\
		.of_match = "ldo" #_num,				\
		.regulators_node = "regulators",			\
		.id = (_num) - 1,					\
		.type = REGULATOR_VOLTAGE,				\
		.owner = THIS_MODULE,					\
		.ops = &fan53870_ops,					\
		.n_voltages = (_n_volt),				\
		.linear_min_sel = (_min_sel),				\
		.min_uV = (_min),					\
		.uV_step = (_step),					\
		.vsel_reg = FAN53870_LDO1_VOUT + (_num) - 1,		\
		.vsel_mask = 0xff,					\
		.enable_reg = FAN53870_LDO_ENABLE,			\
		.enable_mask = BIT((_num) - 1),				\
	}

static const struct regulator_desc fan53870_regulators[] = {
	FAN53870_LDO(1,  800000, 8000, 0x63, 0xa5),
	FAN53870_LDO(2,  800000, 8000, 0x63, 0xa5),
	FAN53870_LDO(3, 1500000, 8000, 0x10, 0x100),
	FAN53870_LDO(4, 1500000, 8000, 0x10, 0x100),
	FAN53870_LDO(5, 1500000, 8000, 0x10, 0x100),
	FAN53870_LDO(6, 1500000, 8000, 0x10, 0x100),
	FAN53870_LDO(7, 1500000, 8000, 0x10, 0x100),
};

static const struct regmap_config fan53870_regmap = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = FAN53870_LDO7_SEQ,
};

static void fan53870_disable(void *data)
{
	gpiod_set_value_cansleep(data, 0);
}

static int fan53870_probe(struct i2c_client *i2c)
{
	struct regulator_config config = { .dev = &i2c->dev };
	struct regulator_dev *rdev;
	struct device_node *regulators __free(device_node) = NULL;
	struct gpio_desc *enable;
	unsigned int prod_id;
	int i, ret;

	enable = devm_gpiod_get_optional(&i2c->dev, "enable", GPIOD_OUT_HIGH);
	if (IS_ERR(enable))
		return dev_err_probe(&i2c->dev, PTR_ERR(enable), "enable GPIO\n");
	if (enable) {
		ret = devm_add_action_or_reset(&i2c->dev, fan53870_disable, enable);
		if (ret)
			return ret;
		usleep_range(1000, 2000);
	}

	config.regmap = devm_regmap_init_i2c(i2c, &fan53870_regmap);
	if (IS_ERR(config.regmap))
		return dev_err_probe(&i2c->dev, PTR_ERR(config.regmap),
				     "failed to initialize regmap\n");

	ret = regmap_read(config.regmap, FAN53870_PRODUCT_ID, &prod_id);
	if (ret)
		return dev_err_probe(&i2c->dev, ret, "failed to read product id\n");

	if (prod_id != 0x01)
		return dev_err_probe(&i2c->dev, -ENODEV, "unknown product %#x\n", prod_id);

	regulators = of_get_child_by_name(i2c->dev.of_node, "regulators");
	if (!regulators)
		return -EINVAL;

	for (i = 0; i < ARRAY_SIZE(fan53870_regulators); i++) {
		/* Only take software control of outputs wired on this board. */
		struct device_node *np __free(device_node) =
			of_get_child_by_name(regulators, fan53870_regulators[i].of_match);

		if (!of_device_is_available(np))
			continue;
		ret = regmap_update_bits(config.regmap, FAN53870_LDO12_SEQ + i / 2,
					 0x7 << (4 * (i % 2)), 0);
		if (ret)
			return dev_err_probe(&i2c->dev, ret, "LDO%d sequencing\n", i + 1);

		rdev = devm_regulator_register(&i2c->dev,
					       &fan53870_regulators[i],
					       &config);
		if (IS_ERR(rdev))
			return dev_err_probe(&i2c->dev, PTR_ERR(rdev),
					     "failed to register %s\n",
					     fan53870_regulators[i].name);
	}

	return 0;
}

static const struct of_device_id fan53870_of_match[] = {
	{ .compatible = "onnn,fan53870" },
	{ }
};
MODULE_DEVICE_TABLE(of, fan53870_of_match);

static struct i2c_driver fan53870_driver = {
	.driver = {
		.name = "fan53870-regulator",
		.probe_type = PROBE_PREFER_ASYNCHRONOUS,
		.of_match_table = fan53870_of_match,
	},
	.probe = fan53870_probe,
};
module_i2c_driver(fan53870_driver);

MODULE_DESCRIPTION("ON Semiconductor FAN53870 camera LDO regulator driver");
MODULE_LICENSE("GPL");
