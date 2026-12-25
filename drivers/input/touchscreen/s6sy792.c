// SPDX-License-Identifier: GPL-2.0-only
/* Samsung S6SY792 touchscreen with 16-byte FIFO records. */
#include <linux/bitfield.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/input/mt.h>
#include <linux/input/touchscreen.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/regulator/consumer.h>
#include <linux/unaligned.h>

#define S6SY792_SENSE_ON	0x10
#define S6SY792_SENSE_OFF	0x11
#define S6SY792_FW_INTEGRITY	0x21
#define S6SY792_BOOT_STATUS	0x55
#define S6SY792_READ_EVENT	0x60
#define S6SY792_CLEAR_FIFO	0x62
#define S6SY792_APP_MODE	0x20
#define S6SY792_FW_VALID	BIT(7)
#define S6SY792_EVENT_TYPE	GENMASK(1, 0)
#define S6SY792_CONTACT_ID	GENMASK(5, 2)
#define S6SY792_ACTION		GENMASK(7, 6)
#define S6SY792_RELEASE		3
#define S6SY792_LEFT		GENMASK(5, 0)
#define S6SY792_MAX_CONTACTS	10
#define S6SY792_FIFO_DEPTH	32

struct s6sy792 {
	struct i2c_client *client;
	struct input_dev *input;
	struct touchscreen_properties prop;
};

static void s6sy792_report(struct s6sy792 *ts, const u8 *event, unsigned long *seen)
{
	unsigned int id = FIELD_GET(S6SY792_CONTACT_ID, event[0]);
	unsigned int action = FIELD_GET(S6SY792_ACTION, event[0]);
	struct input_dev *input = ts->input;

	if (FIELD_GET(S6SY792_EVENT_TYPE, event[0]) || !action ||
	    !id || id > S6SY792_MAX_CONTACTS)
		return;

	/* The FIFO may contain a short press and release in one interrupt. */
	if (*seen & BIT(id - 1)) {
		input_mt_sync_frame(input);
		input_sync(input);
		*seen = 0;
	}
	*seen |= BIT(id - 1);
	input_mt_slot(input, id - 1);
	if (!input_mt_report_slot_state(input, MT_TOOL_FINGER, action != S6SY792_RELEASE))
		return;

	touchscreen_report_pos(input, &ts->prop, get_unaligned_le16(event + 1),
			       get_unaligned_le16(event + 3), true);
	input_report_abs(input, ABS_MT_TOUCH_MAJOR, event[5]);
	input_report_abs(input, ABS_MT_PRESSURE, event[7] & 0x3f);
}

static irqreturn_t s6sy792_irq(int irq, void *data)
{
	struct s6sy792 *ts = data;
	unsigned long seen = 0;
	u8 event[16];
	int i, ret;

	for (i = 0; i < S6SY792_FIFO_DEPTH; i++) {
		ret = i2c_smbus_read_i2c_block_data(ts->client, S6SY792_READ_EVENT,
						    sizeof(event), event);
		if (ret != sizeof(event)) {
			dev_err_ratelimited(&ts->client->dev, "FIFO read failed (%d)\n", ret);
			break;
		}
		if (!event[0])
			break;
		s6sy792_report(ts, event, &seen);
		if (!(event[8] & S6SY792_LEFT))
			break;
	}
	input_mt_sync_frame(ts->input);
	input_sync(ts->input);
	return IRQ_HANDLED;
}

static void s6sy792_stop(void *data)
{
	struct i2c_client *client = data;

	i2c_smbus_write_byte(client, S6SY792_SENSE_OFF);
}

static int s6sy792_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct gpio_desc *reset;
	struct input_dev *input;
	struct s6sy792 *ts;
	int ret;

	if (!i2c_check_functionality(client->adapter, I2C_FUNC_SMBUS_WRITE_BYTE |
				     I2C_FUNC_SMBUS_READ_BYTE_DATA |
				     I2C_FUNC_SMBUS_READ_I2C_BLOCK))
		return -EOPNOTSUPP;

	ts = devm_kzalloc(dev, sizeof(*ts), GFP_KERNEL);
	if (!ts)
		return -ENOMEM;
	ts->client = client;
	i2c_set_clientdata(client, ts);
	input = devm_input_allocate_device(dev);
	if (!input)
		return -ENOMEM;
	ts->input = input;
	input->name = "Samsung S6SY792";
	input->id.bustype = BUS_I2C;
	input_set_capability(input, EV_ABS, ABS_MT_POSITION_X);
	input_set_capability(input, EV_ABS, ABS_MT_POSITION_Y);
	input_set_abs_params(input, ABS_MT_TOUCH_MAJOR, 0, 255, 0, 0);
	input_set_abs_params(input, ABS_MT_PRESSURE, 0, 63, 0, 0);
	touchscreen_parse_properties(input, true, &ts->prop);
	if (!ts->prop.max_x || !ts->prop.max_y)
		return -EINVAL;
	ret = input_mt_init_slots(input, S6SY792_MAX_CONTACTS, INPUT_MT_DIRECT);
	if (ret)
		return ret;

	reset = devm_gpiod_get(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(reset))
		return dev_err_probe(dev, PTR_ERR(reset), "Failed to get reset GPIO\n");
	ret = devm_regulator_get_enable(dev, "vdd");
	if (ret)
		return dev_err_probe(dev, ret, "Failed to enable VDD\n");
	usleep_range(1000, 2000);
	ret = devm_regulator_get_enable(dev, "avdd");
	if (ret)
		return dev_err_probe(dev, ret, "Failed to enable AVDD\n");
	msleep(10);
	gpiod_set_value_cansleep(reset, 0);
	msleep(100);

	ret = i2c_smbus_read_byte_data(client, S6SY792_BOOT_STATUS);
	if (ret != S6SY792_APP_MODE)
		return dev_err_probe(dev, ret < 0 ? ret : -ENODEV,
				     "Unexpected boot status %d\n", ret);
	ret = i2c_smbus_read_byte_data(client, S6SY792_FW_INTEGRITY);
	if (ret < 0 || !(ret & S6SY792_FW_VALID))
		return dev_err_probe(dev, ret < 0 ? ret : -EIO, "Firmware check failed\n");
	ret = i2c_smbus_write_byte(client, S6SY792_CLEAR_FIFO);
	if (ret)
		return ret;
	ret = i2c_smbus_write_byte(client, S6SY792_SENSE_ON);
	if (ret)
		return ret;
	ret = devm_add_action_or_reset(dev, s6sy792_stop, client);
	if (ret)
		return ret;
	ret = input_register_device(input);
	if (ret)
		return ret;
	return devm_request_threaded_irq(dev, client->irq, NULL, s6sy792_irq,
					 IRQF_ONESHOT, dev_name(dev), ts);
}

static int s6sy792_suspend(struct device *dev)
{
	struct s6sy792 *ts = dev_get_drvdata(dev);
	struct i2c_client *client = ts->client;
	int ret;

	disable_irq(client->irq);
	ret = i2c_smbus_write_byte(client, S6SY792_SENSE_OFF);
	if (ret) {
		enable_irq(client->irq);
		return ret;
	}
	input_mt_drop_unused(ts->input);
	input_mt_sync_frame(ts->input);
	input_sync(ts->input);
	return 0;
}

static int s6sy792_resume(struct device *dev)
{
	struct i2c_client *client = to_i2c_client(dev);
	int ret;

	ret = i2c_smbus_write_byte(client, S6SY792_CLEAR_FIFO);
	if (!ret)
		ret = i2c_smbus_write_byte(client, S6SY792_SENSE_ON);
	enable_irq(client->irq);
	return ret;
}

static DEFINE_SIMPLE_DEV_PM_OPS(s6sy792_pm, s6sy792_suspend, s6sy792_resume);

static const struct of_device_id s6sy792_of_match[] = {
	{ .compatible = "samsung,s6sy792" },
	{ }
};
MODULE_DEVICE_TABLE(of, s6sy792_of_match);

static struct i2c_driver s6sy792_driver = {
	.driver = {
		.name = "s6sy792",
		.of_match_table = s6sy792_of_match,
		.pm = pm_sleep_ptr(&s6sy792_pm),
	},
	.probe = s6sy792_probe,
};
module_i2c_driver(s6sy792_driver);

MODULE_DESCRIPTION("Samsung S6SY792 touchscreen driver");
MODULE_LICENSE("GPL");
