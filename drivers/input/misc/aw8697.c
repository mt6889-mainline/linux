// SPDX-License-Identifier: GPL-2.0-only
/*
 * AW8697 RAM playback for the OPPO 832 actuator. Register sequences from
 * OPPO's aw8697_haptic driver and the Xaga AW8697 input driver.
 * Copyright (c) 2021 AWINIC Technology CO., LTD.
 */
#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <linux/module.h>
#include <linux/regmap.h>
#include <linux/unaligned.h>
#include <linux/workqueue.h>

#define AW_ID		0x00
#define AW_SYSCTRL	0x04
#define AW_RAMINIT	BIT(5)
#define AW_STANDBY	BIT(0)
#define AW_GO		0x05
#define AW_WAVSEQ1	0x07
#define AW_WAVLOOP1	0x0f
#define AW_BASE_ADDR	0x21
#define AW_PWMDBG	0x2e
#define AW_GAIN		0x39
#define AW_RAMADDR	0x40
#define AW_RAMDATA	0x42
#define AW_STATE	0x46
#define AW_FW		"aw8697_haptic_235.bin"

struct aw8697 {
	struct regmap *map;
	struct gpio_desc *reset;
	struct delayed_work work;
	u16 magnitude;
	bool suspended;
};

static const struct regmap_config aw8697_regmap = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = 0x7f,
};

static int aw8697_load(struct aw8697 *aw, const struct firmware *fw)
{
	u8 block[32];
	u16 sum = 0;
	size_t i, len;
	int ret, end;

	if (fw->size < 9 || get_unaligned_be16(fw->data + 2) != 0x800 ||
	    fw->size - 4 > 8192 - 0x800)
		return -EINVAL;
	for (i = 2; i < fw->size; i++)
		sum += fw->data[i];
	if (sum != get_unaligned_be16(fw->data))
		return -EBADMSG;

	ret = regmap_set_bits(aw->map, AW_SYSCTRL, AW_RAMINIT);
	if (ret)
		return ret;
	ret = regmap_bulk_write(aw->map, AW_BASE_ADDR, fw->data + 2, 2);
	if (!ret)
		ret = regmap_bulk_write(aw->map, AW_RAMADDR, fw->data + 2, 2);
	for (i = 4; !ret && i < fw->size; i += len) {
		len = min(sizeof(block), fw->size - i);
		ret = regmap_noinc_write(aw->map, AW_RAMDATA, fw->data + i, len);
	}
	if (!ret)
		ret = regmap_bulk_write(aw->map, AW_RAMADDR, fw->data + 2, 2);
	for (i = 4; !ret && i < fw->size; i += len) {
		len = min(sizeof(block), fw->size - i);
		ret = regmap_noinc_read(aw->map, AW_RAMDATA, block, len);
		if (!ret && memcmp(block, fw->data + i, len))
			ret = -EIO;
	}
	end = regmap_clear_bits(aw->map, AW_SYSCTRL, AW_RAMINIT);
	return ret ?: end;
}

static int aw8697_stop(struct aw8697 *aw)
{
	unsigned int state;
	int ret;

	ret = regmap_write(aw->map, AW_GO, 0);
	if (!ret)
		ret = regmap_read_poll_timeout(aw->map, AW_STATE, state, !(state & 0xf),
					       1000, 50000);
	return ret ?: regmap_set_bits(aw->map, AW_SYSCTRL, AW_STANDBY);
}

static void aw8697_work(struct work_struct *work)
{
	struct aw8697 *aw = container_of(to_delayed_work(work), struct aw8697, work);
	u16 magnitude = READ_ONCE(aw->magnitude);
	unsigned int state;
	int ret;

	ret = aw8697_stop(aw);
	if (ret || !magnitude || READ_ONCE(aw->suspended))
		goto out;

	/* RAM mode, boost bypass. Use finite loops even if the host stalls. */
	ret = regmap_write(aw->map, AW_GAIN, DIV_ROUND_UP(magnitude, 1024));
	if (!ret)
		ret = regmap_clear_bits(aw->map, AW_SYSCTRL, GENMASK(3, 0));
	if (!ret)
		ret = regmap_write(aw->map, AW_GO, 1);
	if (!ret) {
		usleep_range(2000, 2500);
		ret = regmap_read(aw->map, AW_STATE, &state);
		if (ret || !(state & 0xf)) {
			ret = ret ?: -EIO;
			aw8697_stop(aw);
			goto out;
		}
		dev_info_once(regmap_get_device(aw->map), "RAM playback state %#x\n", state);
		if (READ_ONCE(aw->magnitude) && !READ_ONCE(aw->suspended))
			queue_delayed_work(system_wq, &aw->work, msecs_to_jiffies(100));
	}
out:
	if (ret)
		dev_err_ratelimited(regmap_get_device(aw->map), "rumble failed: %d\n", ret);
}

static int aw8697_play(struct input_dev *input, void *data, struct ff_effect *effect)
{
	struct aw8697 *aw = input_get_drvdata(input);
	struct ff_rumble_effect *rumble = &effect->u.rumble;

	if (READ_ONCE(aw->suspended))
		return -EBUSY;
	WRITE_ONCE(aw->magnitude, max(rumble->strong_magnitude, rumble->weak_magnitude));
	mod_delayed_work(system_wq, &aw->work, 0);
	return 0;
}

static int aw8697_suspend(struct device *dev)
{
	struct aw8697 *aw = dev_get_drvdata(dev);

	WRITE_ONCE(aw->suspended, true);
	WRITE_ONCE(aw->magnitude, 0);
	cancel_delayed_work_sync(&aw->work);
	return aw8697_stop(aw);
}

static int aw8697_resume(struct device *dev)
{
	struct aw8697 *aw = dev_get_drvdata(dev);

	WRITE_ONCE(aw->suspended, false);
	return 0;
}

static DEFINE_SIMPLE_DEV_PM_OPS(aw8697_pm, aw8697_suspend, aw8697_resume);

static void aw8697_reset(void *data)
{
	struct aw8697 *aw = data;

	cancel_delayed_work_sync(&aw->work);
	gpiod_set_value_cansleep(aw->reset, 1);
}

static int aw8697_probe(struct i2c_client *client)
{
	static const struct reg_sequence init[] = {
		{ AW_SYSCTRL, AW_STANDBY }, { AW_PWMDBG, 0x40 },
		{ AW_WAVSEQ1, 1 }, { AW_WAVSEQ1 + 1, 0 }, { AW_WAVLOOP1, 0xe0 },
	};
	struct device *dev = &client->dev;
	const struct firmware *fw;
	struct input_dev *input;
	struct aw8697 *aw;
	unsigned int id;
	int ret;

	aw = devm_kzalloc(dev, sizeof(*aw), GFP_KERNEL);
	if (!aw)
		return -ENOMEM;
	i2c_set_clientdata(client, aw);
	INIT_DELAYED_WORK(&aw->work, aw8697_work);
	aw->map = devm_regmap_init_i2c(client, &aw8697_regmap);
	if (IS_ERR(aw->map))
		return PTR_ERR(aw->map);
	aw->reset = devm_gpiod_get(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(aw->reset))
		return dev_err_probe(dev, PTR_ERR(aw->reset), "reset GPIO unavailable\n");
	ret = devm_add_action_or_reset(dev, aw8697_reset, aw);
	if (ret)
		return ret;
	usleep_range(2000, 2500);
	gpiod_set_value_cansleep(aw->reset, 0);
	usleep_range(5000, 5500);
	ret = regmap_read(aw->map, AW_ID, &id);
	if (ret || id != 0x97)
		return dev_err_probe(dev, ret ?: -ENODEV, "failed to identify AW8697\n");
	ret = regmap_multi_reg_write(aw->map, init, ARRAY_SIZE(init));
	if (ret)
		return ret;
	ret = request_firmware(&fw, AW_FW, dev);
	if (ret)
		return ret;
	ret = aw8697_load(aw, fw);
	release_firmware(fw);
	if (ret)
		return dev_err_probe(dev, ret, "waveform verification failed\n");

	input = devm_input_allocate_device(dev);
	if (!input)
		return -ENOMEM;
	input->name = "AW8697 haptics";
	input->id.bustype = BUS_I2C;
	input_set_drvdata(input, aw);
	input_set_capability(input, EV_FF, FF_RUMBLE);
	ret = input_ff_create_memless(input, NULL, aw8697_play);
	if (ret)
		return ret;
	return input_register_device(input);
}

static const struct of_device_id aw8697_ids[] = {
	{ .compatible = "oppo,cph2201-aw8697" },
	{ }
};
MODULE_DEVICE_TABLE(of, aw8697_ids);

static struct i2c_driver aw8697_driver = {
	.probe = aw8697_probe,
	.driver = {
		.name = "aw8697",
		.of_match_table = aw8697_ids,
		.pm = pm_sleep_ptr(&aw8697_pm),
	},
};
module_i2c_driver(aw8697_driver);

MODULE_FIRMWARE(AW_FW);
MODULE_DESCRIPTION("Awinic AW8697 RAM haptics for OPPO CPH2201");
MODULE_LICENSE("GPL");
