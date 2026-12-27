// SPDX-License-Identifier: GPL-2.0-only
/*
 * NXP/Goodix TFA9874 mono I2S amplifier
 *
 * Based on linux-perpetua's TFA987x driver and the TFA9873 driver by
 * Shandorman <98683030+jiganomegsdfdf@users.noreply.github.com>.
 * Register definitions from the NXP tfa98xx driver,
 * Copyright (C) 2014-2020 NXP Semiconductors, All Rights Reserved.
 */

#include <linux/bitfield.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/property.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <sound/soc.h>

#define TFA9874_SYS_CTRL0	0x00
#define TFA9874_PWDN		BIT(0)
#define TFA9874_I2CR		BIT(1)
#define TFA9874_AMPE		BIT(3)
#define TFA9874_DCA		BIT(4)
#define TFA9874_SYS_CTRL1	0x01
#define TFA9874_MANSCONF	BIT(2)
#define TFA9874_REV		0x03
#define TFA9874_TDM_CFG0	0x20
#define TFA9874_TDME		BIT(4)
#define TFA9874_NBCK		GENMASK(15, 12)
#define TFA9874_TDM_CFG1	0x21
#define TFA9874_SLOTS		GENMASK(3, 0)
#define TFA9874_SLLN		GENMASK(8, 4)
#define TFA9874_TDM_CFG2	0x22
#define TFA9874_SSIZE		GENMASK(6, 2)
#define TFA9874_TDM_CFG3	0x23
#define TFA9874_SPKE		BIT(0)
#define TFA9874_DCE		BIT(1)
#define TFA9874_CSE		BIT(3)
#define TFA9874_VSE		BIT(4)
#define TFA9874_TDM_CFG6	0x26
#define TFA9874_SPKS		GENMASK(3, 0)
#define TFA9874_TDM_GAIN	0x61
#define TFA9874_TDMSPKG		GENMASK(9, 6)

static int tfa9874_configure(struct regmap *map)
{
	int ret;

	ret = regmap_write(map, TFA9874_SYS_CTRL0, TFA9874_I2CR);
	if (ret)
		return ret;

	/* Keep the output muted and the boost converter off. */
	ret = regmap_update_bits(map, TFA9874_SYS_CTRL0,
				 TFA9874_PWDN | TFA9874_AMPE | TFA9874_DCA,
				 TFA9874_PWDN);
	if (ret)
		return ret;

	/* 32 bit clocks per frame, two 16-bit slots, one bit I2S delay. */
	ret = regmap_update_bits(map, TFA9874_TDM_CFG0,
				 TFA9874_NBCK | TFA9874_TDME, TFA9874_TDME);
	if (ret)
		return ret;
	ret = regmap_update_bits(map, TFA9874_TDM_CFG1,
				 TFA9874_SLOTS | TFA9874_SLLN,
				 FIELD_PREP(TFA9874_SLOTS, 1) |
				 FIELD_PREP(TFA9874_SLLN, 15));
	if (ret)
		return ret;
	ret = regmap_update_bits(map, TFA9874_TDM_CFG2, TFA9874_SSIZE,
				 FIELD_PREP(TFA9874_SSIZE, 15));
	if (ret)
		return ret;

	/* Receive the first slot. Leave the sense outputs tri-stated. */
	ret = regmap_update_bits(map, TFA9874_TDM_CFG3,
				 TFA9874_SPKE | TFA9874_DCE | TFA9874_CSE |
				 TFA9874_VSE, TFA9874_SPKE);
	if (ret)
		return ret;
	ret = regmap_update_bits(map, TFA9874_TDM_CFG6, TFA9874_SPKS, 0);
	if (ret)
		return ret;

	/* Fixed attenuation until host-side speaker protection is available. */
	ret = regmap_update_bits(map, TFA9874_TDM_GAIN, TFA9874_TDMSPKG,
				 FIELD_PREP(TFA9874_TDMSPKG, 15));
	if (ret)
		return ret;

	return regmap_update_bits(map, TFA9874_SYS_CTRL1, TFA9874_MANSCONF,
				  TFA9874_MANSCONF);
}

static int tfa9874_mute_stream(struct snd_soc_dai *dai, int mute, int stream)
{
	int ret;

	ret = snd_soc_component_update_bits(dai->component, TFA9874_SYS_CTRL0,
					    TFA9874_AMPE, mute ? 0 : TFA9874_AMPE);
	return ret < 0 ? ret : 0;
}

static const struct snd_soc_dapm_widget tfa9874_widgets[] = {
	SND_SOC_DAPM_OUT_DRV("Amp", TFA9874_SYS_CTRL0, 0, 1, NULL, 0),
	SND_SOC_DAPM_OUTPUT("Speaker"),
};

static const struct snd_soc_dapm_route tfa9874_routes[] = {
	{ "Amp", NULL, "Speaker Playback" },
	{ "Speaker", NULL, "Amp" },
};

static const struct snd_soc_component_driver tfa9874_component = {
	.dapm_widgets = tfa9874_widgets,
	.num_dapm_widgets = ARRAY_SIZE(tfa9874_widgets),
	.dapm_routes = tfa9874_routes,
	.num_dapm_routes = ARRAY_SIZE(tfa9874_routes),
};

static const struct snd_soc_dai_ops tfa9874_ops = {
	.mute_stream = tfa9874_mute_stream,
	.no_capture_mute = 1,
};

static struct snd_soc_dai_driver tfa9874_dai = {
	.name = "tfa9874-hifi",
	.playback = {
		.stream_name = "Speaker Playback",
		.channels_min = 1,
		.channels_max = 2,
		.rates = SNDRV_PCM_RATE_48000,
		.formats = SNDRV_PCM_FMTBIT_S16_LE,
	},
	.ops = &tfa9874_ops,
};

static const struct regmap_config tfa9874_regmap = {
	.reg_bits = 8,
	.val_bits = 16,
	.val_format_endian = REGMAP_ENDIAN_BIG,
};

static int tfa9874_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct gpio_desc *reset;
	struct regmap *map;
	unsigned int rev;
	int ret;

	if (device_property_present(dev, "vddd-supply")) {
		ret = devm_regulator_get_enable(dev, "vddd");
		if (ret)
			return dev_err_probe(dev, ret, "cannot enable VDDD\n");
	}

	reset = devm_gpiod_get_optional(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(reset))
		return dev_err_probe(dev, PTR_ERR(reset), "cannot get reset GPIO\n");
	if (reset) {
		usleep_range(1000, 2000);
		gpiod_set_value_cansleep(reset, 0);
		usleep_range(1000, 2000);
	}

	map = devm_regmap_init_i2c(client, &tfa9874_regmap);
	if (IS_ERR(map))
		return PTR_ERR(map);

	ret = regmap_read(map, TFA9874_REV, &rev);
	if (ret)
		return dev_err_probe(dev, ret, "cannot read revision\n");
	if (rev != 0x0c74)
		return dev_err_probe(dev, -ENODEV, "unsupported revision %#x\n", rev);

	ret = tfa9874_configure(map);
	if (ret)
		return dev_err_probe(dev, ret, "cannot configure amplifier\n");

	return devm_snd_soc_register_component(dev, &tfa9874_component,
					       &tfa9874_dai, 1);
}

static const struct of_device_id tfa9874_of_match[] = {
	{ .compatible = "nxp,tfa9874" },
	{ }
};
MODULE_DEVICE_TABLE(of, tfa9874_of_match);

static struct i2c_driver tfa9874_driver = {
	.driver = {
		.name = "tfa9874",
		.of_match_table = tfa9874_of_match,
	},
	.probe = tfa9874_probe,
};
module_i2c_driver(tfa9874_driver);

MODULE_DESCRIPTION("ASoC NXP TFA9874 I2S amplifier driver");
MODULE_LICENSE("GPL");
