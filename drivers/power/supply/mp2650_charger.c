// SPDX-License-Identifier: GPL-2.0-only
/* Monolithic Power Systems MP2650 charger. */
#include <linux/atomic.h>
#include <linux/bitfield.h>
#include <linux/delay.h>
#include <linux/devm-helpers.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/pm.h>
#include <linux/pm_wakeup.h>
#include <linux/power_supply.h>
#include <linux/property.h>
#include <linux/regulator/driver.h>

#define MP2650_INPUT_LIMIT	0x00
#define MP2650_IINLIM		GENMASK(6, 0)
#define MP2650_CHARGE_CURRENT	0x02
#define MP2650_TERMINATION	0x03
#define MP2650_ITERM		GENMASK(3, 0)
#define MP2650_OTG_VOLTAGE	0x06
#define MP2650_OTG_VSEL		GENMASK(6, 0)
#define MP2650_OTG_CURRENT	0x07
#define MP2650_OTG_ILIM		GENMASK(3, 0)
#define MP2650_CONTROL		0x08
#define MP2650_REG_RESET	BIT(7)
#define MP2650_WDT_RESET	BIT(6)
#define MP2650_OTG_EN		BIT(5)
#define MP2650_CHG_EN		BIT(4)
#define MP2650_LEARN_EN		BIT(3)
#define MP2650_STATUS		0x13
#define MP2650_ACOK		BIT(1)
#define MP2650_CHG_STAT		GENMASK(3, 2)
#define MP2650_FAULT		0x14
#define MP2650_NTC		GENMASK(2, 0)
#define MP2650_BAT_OVP		BIT(3)
#define MP2650_CHG_FAULT	GENMASK(5, 4)
#define MP2650_OTG_FAULT	BIT(6)
#define MP2650_WATCHDOG		BIT(7)
#define MP2650_VBUS		0x1c
#define MP2650_IBUS		0x1e
#define MP2650_ADC_VALUE	GENMASK(15, 6)
#define MP2650_BOOST_BURST	0x3e
#define MP2650_BOOST_STARTUP	0x3f
#define MP2650_ACCESS_KEY	0x53
#define MP2650_ACCESS_UNLOCK	0x95

struct mp2650 {
	struct i2c_client *client;
	struct power_supply *psy;
	struct delayed_work poll;
	atomic_t settle_polls;
	struct mutex lock;
	struct gpio_desc *otg_enable;
	struct gpio_desc *input_disable;
	bool vbus_prepared;
	bool boost_prepared;
	bool boost_saved;
	u8 saved_boost_burst;
	bool sourcing;
	bool restore_charge;
	u8 saved_otg_voltage;
	u8 saved_otg_current;
	bool inhibited;
	int status;
	int health;
};

static int mp2650_health(int fault)
{
	static const int ntc[] = {
		POWER_SUPPLY_HEALTH_GOOD, POWER_SUPPLY_HEALTH_COLD,
		POWER_SUPPLY_HEALTH_COOL, POWER_SUPPLY_HEALTH_WARM,
		POWER_SUPPLY_HEALTH_OVERHEAT,
	};
	u32 temp;

	if (fault < 0)
		return fault;
	if (fault & MP2650_BAT_OVP)
		return POWER_SUPPLY_HEALTH_OVERVOLTAGE;
	switch (FIELD_GET(MP2650_CHG_FAULT, fault)) {
	case 1:
		return POWER_SUPPLY_HEALTH_OVERVOLTAGE;
	case 2:
		return POWER_SUPPLY_HEALTH_OVERHEAT;
	case 3:
		return POWER_SUPPLY_HEALTH_SAFETY_TIMER_EXPIRE;
	}
	if (fault & MP2650_WATCHDOG)
		return POWER_SUPPLY_HEALTH_WATCHDOG_TIMER_EXPIRE;
	if (fault & MP2650_OTG_FAULT)
		return POWER_SUPPLY_HEALTH_UNSPEC_FAILURE;
	temp = FIELD_GET(MP2650_NTC, fault);
	return temp < ARRAY_SIZE(ntc) ? ntc[temp] : POWER_SUPPLY_HEALTH_UNKNOWN;
}

/* Restore the vendor boost setup and always attempt to close register access. */
static int mp2650_restore_boost(struct mp2650 *chip)
{
	struct i2c_client *client = chip->client;
	int ret, close;

	if (!chip->boost_prepared)
		return 0;
	ret = i2c_smbus_write_byte_data(client, MP2650_ACCESS_KEY, MP2650_ACCESS_UNLOCK);
	if (ret < 0)
		goto lock;
	if (chip->boost_saved) {
		ret = i2c_smbus_write_byte_data(client, MP2650_BOOST_STARTUP, 0);
		if (ret < 0)
			goto lock;
		ret = i2c_smbus_write_byte_data(client, MP2650_BOOST_BURST,
						chip->saved_boost_burst);
	}
lock:
	close = i2c_smbus_write_byte_data(client, MP2650_ACCESS_KEY, 0);
	if (ret < 0 || close < 0)
		return ret < 0 ? ret : close;
	chip->boost_prepared = false;
	chip->boost_saved = false;
	return 0;
}

static int mp2650_vbus_off(struct mp2650 *chip)
{
	struct i2c_client *client = chip->client;
	int ctrl, ret, restore;

	lockdep_assert_held(&chip->lock);
	if (!chip->vbus_prepared)
		return 0;

	/* Isolate the output even if the charger has stopped responding. */
	gpiod_set_value_cansleep(chip->otg_enable, 0);
	if (chip->sourcing)
		pm_relax(&client->dev);
	chip->sourcing = false;
	ctrl = i2c_smbus_read_byte_data(client, MP2650_CONTROL);
	if (ctrl < 0) {
		ret = ctrl;
		goto restore_boost;
	}
	ctrl &= ~(MP2650_OTG_EN | MP2650_REG_RESET | MP2650_WDT_RESET);
	ret = i2c_smbus_write_byte_data(client, MP2650_CONTROL, ctrl);
	if (ret < 0)
		goto restore_boost;
	ret = i2c_smbus_read_byte_data(client, MP2650_CONTROL);
	if (ret >= 0)
		ret = ret & MP2650_OTG_EN ? -EIO : 0;
restore_boost:
	restore = mp2650_restore_boost(chip);
	if (ret < 0 || restore < 0)
		return ret < 0 ? ret : restore;

	gpiod_set_value_cansleep(chip->input_disable, 0);
	ret = i2c_smbus_write_byte_data(client, MP2650_OTG_VOLTAGE,
					chip->saved_otg_voltage);
	if (ret < 0)
		return ret;
	ret = i2c_smbus_write_byte_data(client, MP2650_OTG_CURRENT,
					chip->saved_otg_current);
	if (ret < 0)
		return ret;
	if (chip->restore_charge) {
		ret = i2c_smbus_write_byte_data(client, MP2650_CONTROL,
						ctrl | MP2650_CHG_EN);
		if (ret < 0)
			return ret;
	}
	chip->vbus_prepared = false;
	return 0;
}

static int mp2650_vbus_enable(struct regulator_dev *rdev)
{
	struct mp2650 *chip = rdev_get_drvdata(rdev);
	struct i2c_client *client = chip->client;
	int ctrl, voltage, ilim, burst, ret, rollback;

	guard(mutex)(&chip->lock);
	if (chip->inhibited || chip->vbus_prepared)
		return -EBUSY;
	ret = mp2650_health(i2c_smbus_read_byte_data(client, MP2650_FAULT));
	if (ret != POWER_SUPPLY_HEALTH_GOOD)
		return ret < 0 ? ret : -EPERM;
	ret = i2c_smbus_read_byte_data(client, MP2650_STATUS);
	if (ret < 0)
		return ret;
	if (ret & (MP2650_ACOK | MP2650_CHG_STAT))
		return -EBUSY;
	ctrl = i2c_smbus_read_byte_data(client, MP2650_CONTROL);
	if (ctrl < 0)
		return ctrl;
	if (ctrl & (MP2650_REG_RESET | MP2650_WDT_RESET | MP2650_OTG_EN | MP2650_LEARN_EN))
		return -EBUSY;
	voltage = i2c_smbus_read_byte_data(client, MP2650_OTG_VOLTAGE);
	if (voltage < 0)
		return voltage;
	ilim = i2c_smbus_read_byte_data(client, MP2650_OTG_CURRENT);
	if (ilim < 0)
		return ilim;
	chip->saved_otg_voltage = voltage;
	chip->saved_otg_current = ilim;
	chip->restore_charge = ctrl & MP2650_CHG_EN;
	chip->vbus_prepared = true;
	ctrl &= ~MP2650_CHG_EN;
	ret = i2c_smbus_write_byte_data(client, MP2650_CONTROL, ctrl);
	if (ret < 0)
		goto restore;
	/* 4.75 V base plus five 50 mV steps. Limit the output to 500 mA. */
	voltage = (voltage & ~MP2650_OTG_VSEL) | 5;
	ilim = (ilim & ~MP2650_OTG_ILIM) | 2;
	ret = i2c_smbus_write_byte_data(client, MP2650_OTG_VOLTAGE, voltage);
	if (ret < 0)
		goto restore;
	ret = i2c_smbus_write_byte_data(client, MP2650_OTG_CURRENT, ilim);
	if (ret < 0)
		goto restore;
	ret = i2c_smbus_read_byte_data(client, MP2650_OTG_VOLTAGE);
	if (ret != voltage) {
		ret = ret < 0 ? ret : -EIO;
		goto restore;
	}
	ret = i2c_smbus_read_byte_data(client, MP2650_OTG_CURRENT);
	if (ret != ilim) {
		ret = ret < 0 ? ret : -EIO;
		goto restore;
	}
	ret = i2c_smbus_read_byte_data(client, MP2650_STATUS);
	if (ret < 0 || (ret & (MP2650_ACOK | MP2650_CHG_STAT))) {
		ret = ret < 0 ? ret : -EBUSY;
		goto restore;
	}
	/*
	 * The board vendor enables burst mode and holds this startup override
	 * until the converter has been running for 10 ms.
	 */
	chip->boost_prepared = true;
	ret = i2c_smbus_write_byte_data(client, MP2650_ACCESS_KEY, MP2650_ACCESS_UNLOCK);
	if (ret < 0)
		goto restore;
	burst = i2c_smbus_read_byte_data(client, MP2650_BOOST_BURST);
	if (burst < 0) {
		ret = burst;
		goto restore;
	}
	ret = i2c_smbus_read_byte_data(client, MP2650_BOOST_STARTUP);
	if (ret) {
		ret = ret < 0 ? ret : -EBUSY;
		goto restore;
	}
	chip->saved_boost_burst = burst;
	chip->boost_saved = true;
	ret = i2c_smbus_write_byte_data(client, MP2650_BOOST_BURST, 0);
	if (ret < 0)
		goto restore;
	ret = i2c_smbus_write_byte_data(client, MP2650_BOOST_STARTUP, 0x20);
	if (ret < 0)
		goto restore;
	gpiod_set_value_cansleep(chip->otg_enable, 1);
	ret = i2c_smbus_write_byte_data(client, MP2650_CONTROL, ctrl | MP2650_OTG_EN);
	if (ret < 0)
		goto restore;
	ret = i2c_smbus_read_byte_data(client, MP2650_CONTROL);
	if (ret < 0 || !(ret & MP2650_OTG_EN)) {
		ret = ret < 0 ? ret : -EIO;
		goto restore;
	}
	usleep_range(10000, 11000);
	ret = i2c_smbus_write_byte_data(client, MP2650_BOOST_STARTUP, 0);
	if (ret < 0)
		goto restore;
	ret = i2c_smbus_write_byte_data(client, MP2650_ACCESS_KEY, 0);
	if (ret < 0)
		goto restore;
	gpiod_set_value_cansleep(chip->input_disable, 1);
	chip->sourcing = true;
	/* Keep the watchdog worker running while an accessory draws power. */
	pm_stay_awake(&client->dev);
	return 0;

restore:
	rollback = mp2650_vbus_off(chip);
	if (rollback)
		dev_err(&client->dev, "cannot restore after VBUS failure: %d\n", rollback);
	return ret;
}

static int mp2650_vbus_disable(struct regulator_dev *rdev)
{
	struct mp2650 *chip = rdev_get_drvdata(rdev);

	guard(mutex)(&chip->lock);
	return mp2650_vbus_off(chip);
}

static int mp2650_vbus_is_enabled(struct regulator_dev *rdev)
{
	struct mp2650 *chip = rdev_get_drvdata(rdev);
	int ret;

	guard(mutex)(&chip->lock);
	ret = i2c_smbus_read_byte_data(chip->client, MP2650_CONTROL);
	return ret < 0 ? ret : chip->sourcing && !!(ret & MP2650_OTG_EN);
}

static const struct regulator_ops mp2650_vbus_ops = {
	.enable = mp2650_vbus_enable,
	.disable = mp2650_vbus_disable,
	.is_enabled = mp2650_vbus_is_enabled,
	.list_voltage = regulator_list_voltage_linear,
};

static const struct regulator_desc mp2650_vbus_desc = {
	.name = "mp2650-usb-otg-vbus",
	.of_match = "usb-otg-vbus",
	.type = REGULATOR_VOLTAGE,
	.owner = THIS_MODULE,
	.ops = &mp2650_vbus_ops,
	.n_voltages = 1,
	.min_uV = 5000000,
	.fixed_uV = 5000000,
};

static void mp2650_stop_vbus(void *data)
{
	struct mp2650 *chip = data;
	int ret;

	guard(mutex)(&chip->lock);
	ret = mp2650_vbus_off(chip);
	if (ret)
		dev_warn(&chip->client->dev, "cannot stop VBUS: %d\n", ret);
}

static void mp2650_disable_wakeup(void *data)
{
	device_init_wakeup(data, false);
}

static int mp2650_register_vbus(struct mp2650 *chip)
{
	struct device *dev = &chip->client->dev;
	struct regulator_config config = { .dev = dev, .driver_data = chip };
	struct regulator_dev *rdev;
	int ret;

	struct fwnode_handle *node __free(fwnode_handle) =
		device_get_named_child_node(dev, "usb-otg-vbus");
	if (!node)
		return 0;
	chip->otg_enable = devm_gpiod_get(dev, "otg-enable", GPIOD_OUT_LOW);
	if (IS_ERR(chip->otg_enable))
		return PTR_ERR(chip->otg_enable);
	chip->input_disable = devm_gpiod_get(dev, "input-disable", GPIOD_OUT_LOW);
	if (IS_ERR(chip->input_disable))
		return PTR_ERR(chip->input_disable);
	ret = device_init_wakeup(dev, true);
	if (ret)
		return ret;
	ret = devm_add_action_or_reset(dev, mp2650_disable_wakeup, dev);
	if (ret)
		return ret;
	rdev = devm_regulator_register(dev, &mp2650_vbus_desc, &config);
	if (IS_ERR(rdev))
		return PTR_ERR(rdev);
	/* Stop output before devres releases the regulator and its GPIOs. */
	return devm_add_action_or_reset(dev, mp2650_stop_vbus, chip);
}

static void mp2650_poll(struct work_struct *work)
{
	struct mp2650 *chip = container_of(to_delayed_work(work), struct mp2650, poll);
	int status, health;

	status = i2c_smbus_read_byte_data(chip->client, MP2650_STATUS);
	health = mp2650_health(i2c_smbus_read_byte_data(chip->client, MP2650_FAULT));
	scoped_guard(mutex, &chip->lock) {
		if (chip->sourcing) {
			int ctrl = i2c_smbus_read_byte_data(chip->client, MP2650_CONTROL);

			/* Service the existing watchdog only while sourcing VBUS. */
			if (health != POWER_SUPPLY_HEALTH_GOOD || ctrl < 0 ||
			    !(ctrl & MP2650_OTG_EN)) {
				mp2650_vbus_off(chip);
			} else if (!(ctrl & (MP2650_REG_RESET | MP2650_WDT_RESET))) {
				i2c_smbus_write_byte_data(chip->client, MP2650_CONTROL,
							  ctrl | MP2650_WDT_RESET);
			}
		}
	}
	if (status >= 0 && health >= 0) {
		status &= MP2650_ACOK | MP2650_CHG_STAT;
		if (chip->status != status || chip->health != health) {
			chip->status = status;
			chip->health = health;
			power_supply_changed(chip->psy);
		}
	}
	/* Input detection can precede ACOK and the start of charging. */
	queue_delayed_work(system_freezable_wq, &chip->poll,
			   atomic_dec_if_positive(&chip->settle_polls) >= 0 ?
			   msecs_to_jiffies(200) : round_jiffies_relative(5 * HZ));
}

static irqreturn_t mp2650_input_changed(int irq, void *data)
{
	struct mp2650 *chip = data;

	atomic_set(&chip->settle_polls, 5);
	mod_delayed_work(system_freezable_wq, &chip->poll, 0);
	return IRQ_HANDLED;
}

static const enum power_supply_property mp2650_properties[] = {
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_HEALTH,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT,
	POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT,
	POWER_SUPPLY_PROP_CHARGE_TERM_CURRENT,
	POWER_SUPPLY_PROP_CHARGE_BEHAVIOUR,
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
	struct mp2650 *chip = power_supply_get_drvdata(psy);
	struct i2c_client *client = chip->client;
	int ret;

	switch (prop) {
	case POWER_SUPPLY_PROP_CHARGE_BEHAVIOUR:
		scoped_guard(mutex, &chip->lock) {
			if (chip->inhibited) {
				ret = i2c_smbus_read_byte_data(client, MP2650_CONTROL);
				if (ret < 0)
					return ret;
				if (ret & MP2650_CHG_EN)
					chip->inhibited = false;
			}
			val->intval = chip->inhibited ?
				POWER_SUPPLY_CHARGE_BEHAVIOUR_INHIBIT_CHARGE :
				POWER_SUPPLY_CHARGE_BEHAVIOUR_AUTO;
		}
		break;
	case POWER_SUPPLY_PROP_HEALTH:
		ret = mp2650_health(i2c_smbus_read_byte_data(client, MP2650_FAULT));
		if (ret < 0)
			return ret;
		val->intval = ret;
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
	case POWER_SUPPLY_PROP_CURRENT_NOW:
		/* ACOK enables input measurements independently of battery-only mode. */
		if (!i2c_check_functionality(client->adapter, I2C_FUNC_SMBUS_READ_WORD_DATA))
			return -ENODATA;
		ret = i2c_smbus_read_byte_data(client, MP2650_STATUS);
		if (ret < 0)
			return ret;
		if (!(ret & MP2650_ACOK))
			return -ENODATA;
		ret = i2c_smbus_read_word_data(client, prop == POWER_SUPPLY_PROP_VOLTAGE_NOW ?
					       MP2650_VBUS : MP2650_IBUS);
		if (ret < 0)
			return ret;
		if (prop == POWER_SUPPLY_PROP_VOLTAGE_NOW && !FIELD_GET(MP2650_ADC_VALUE, ret))
			return -ENODATA;
		val->intval = FIELD_GET(MP2650_ADC_VALUE, ret) *
			      (prop == POWER_SUPPLY_PROP_VOLTAGE_NOW ? 25000 : 6250);
		break;
	case POWER_SUPPLY_PROP_ONLINE:
	case POWER_SUPPLY_PROP_STATUS:
		ret = i2c_smbus_read_byte_data(client, MP2650_STATUS);
		if (ret < 0)
			return ret;
		if (prop == POWER_SUPPLY_PROP_ONLINE)
			val->intval = !!(ret & MP2650_ACOK);
		else if (!(ret & MP2650_ACOK))
			val->intval = POWER_SUPPLY_STATUS_DISCHARGING;
		else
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

/*
 * Only undo a pause that this driver initiated. Never override an
 * existing firmware inhibit, switch on boost or replay a reset command.
 */
static int mp2650_inhibit_charge(struct mp2650 *chip, bool inhibit)
{
	struct i2c_client *client = chip->client;
	int ctrl, ret;

	lockdep_assert_held(&chip->lock);
	if (!inhibit && !chip->inhibited)
		return 0;

	ctrl = i2c_smbus_read_byte_data(client, MP2650_CONTROL);
	if (ctrl < 0)
		return ctrl;
	if (ctrl & (MP2650_REG_RESET | MP2650_WDT_RESET | MP2650_OTG_EN | MP2650_LEARN_EN))
		return -EBUSY;

	if (inhibit) {
		if (!(ctrl & MP2650_CHG_EN))
			return chip->inhibited ? 0 : -EPERM;
		ret = i2c_smbus_read_byte_data(client, MP2650_STATUS);
		if (ret < 0)
			return ret;
		if (!(ret & MP2650_ACOK))
			return -ENODEV;
		ctrl &= ~MP2650_CHG_EN;
	} else {
		ctrl |= MP2650_CHG_EN;
	}

	ret = i2c_smbus_write_byte_data(client, MP2650_CONTROL, ctrl);
	if (ret < 0)
		return ret;

	/* Retain ownership until an explicit restore has been verified. */
	chip->inhibited = true;
	ret = i2c_smbus_read_byte_data(client, MP2650_CONTROL);
	if (ret < 0)
		return ret;
	chip->inhibited = !(ret & MP2650_CHG_EN);
	return chip->inhibited == inhibit ? 0 : -EIO;
}

static int mp2650_set_property(struct power_supply *psy, enum power_supply_property prop,
			       const union power_supply_propval *val)
{
	struct mp2650 *chip = power_supply_get_drvdata(psy);
	bool was_inhibited;
	int ret;

	if (prop != POWER_SUPPLY_PROP_CHARGE_BEHAVIOUR ||
	    (val->intval != POWER_SUPPLY_CHARGE_BEHAVIOUR_AUTO &&
	     val->intval != POWER_SUPPLY_CHARGE_BEHAVIOUR_INHIBIT_CHARGE))
		return -EINVAL;

	guard(mutex)(&chip->lock);
	was_inhibited = chip->inhibited;
	ret = mp2650_inhibit_charge(chip, val->intval != POWER_SUPPLY_CHARGE_BEHAVIOUR_AUTO);
	if (was_inhibited != chip->inhibited)
		power_supply_changed(psy);
	return ret;
}

static void mp2650_restore(void *data)
{
	struct mp2650 *chip = data;
	int ret;

	guard(mutex)(&chip->lock);
	ret = mp2650_inhibit_charge(chip, false);
	if (ret)
		dev_warn(&chip->client->dev, "cannot restore charging: %d\n", ret);
}

static void mp2650_shutdown(struct i2c_client *client)
{
	mp2650_stop_vbus(i2c_get_clientdata(client));
	mp2650_restore(i2c_get_clientdata(client));
}

static const struct power_supply_desc mp2650_desc = {
	.name = "mp2650",
	.type = POWER_SUPPLY_TYPE_USB,
	.properties = mp2650_properties,
	.num_properties = ARRAY_SIZE(mp2650_properties),
	.get_property = mp2650_get_property,
	/* Only the battery knows when it is safe to pause charging. */
	.set_property = mp2650_set_property,
	.charge_behaviours = BIT(POWER_SUPPLY_CHARGE_BEHAVIOUR_AUTO) |
			     BIT(POWER_SUPPLY_CHARGE_BEHAVIOUR_INHIBIT_CHARGE),
};

static int mp2650_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct power_supply_config cfg = { .fwnode = dev_fwnode(dev) };
	struct mp2650 *chip;
	int ret;

	if (!i2c_check_functionality(client->adapter, I2C_FUNC_SMBUS_BYTE_DATA))
		return -EOPNOTSUPP;

	/* Preserve the platform's charging policy, including the watchdog. */
	ret = i2c_smbus_read_byte_data(client, MP2650_STATUS);
	if (ret < 0)
		return dev_err_probe(dev, ret, "cannot read charger status\n");

	chip = devm_kzalloc_obj(dev, *chip);
	if (!chip)
		return -ENOMEM;
	chip->client = client;
	chip->status = ret & (MP2650_ACOK | MP2650_CHG_STAT);
	mutex_init(&chip->lock);
	ret = devm_add_action_or_reset(dev, mp2650_restore, chip);
	if (ret)
		return ret;

	i2c_set_clientdata(client, chip);
	chip->health = POWER_SUPPLY_HEALTH_UNKNOWN;
	cfg.drv_data = chip;
	chip->psy = devm_power_supply_register(dev, &mp2650_desc, &cfg);
	if (IS_ERR(chip->psy))
		return PTR_ERR(chip->psy);
	ret = mp2650_register_vbus(chip);
	if (ret)
		return dev_err_probe(dev, ret, "cannot register USB VBUS\n");

	ret = devm_delayed_work_autocancel(dev, &chip->poll, mp2650_poll);
	if (ret)
		return ret;
	if (client->irq > 0) {
		ret = devm_request_threaded_irq(dev, client->irq, NULL, mp2650_input_changed,
						IRQF_ONESHOT, "mp2650-input", chip);
		if (ret)
			dev_warn(dev, "input IRQ unavailable, polling: %d\n", ret);
	}
	queue_delayed_work(system_freezable_wq, &chip->poll, HZ);
	return 0;
}

static int mp2650_resume(struct device *dev)
{
	struct mp2650 *chip = dev_get_drvdata(dev);

	/* The cable may have changed while the polling queue was frozen. */
	mod_delayed_work(system_freezable_wq, &chip->poll, 0);
	return 0;
}

static DEFINE_SIMPLE_DEV_PM_OPS(mp2650_pm_ops, NULL, mp2650_resume);

static const struct of_device_id mp2650_of_match[] = {
	{ .compatible = "mps,mp2650" },
	{ }
};
MODULE_DEVICE_TABLE(of, mp2650_of_match);

static struct i2c_driver mp2650_driver = {
	.driver = {
		.name = "mp2650-charger",
		.pm = pm_sleep_ptr(&mp2650_pm_ops),
		.of_match_table = mp2650_of_match,
	},
	.probe = mp2650_probe,
	.shutdown = mp2650_shutdown,
};
module_i2c_driver(mp2650_driver);

MODULE_DESCRIPTION("Monolithic Power Systems MP2650 charger");
MODULE_LICENSE("GPL");
