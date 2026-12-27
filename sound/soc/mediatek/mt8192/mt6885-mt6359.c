// SPDX-License-Identifier: GPL-2.0-only
/* MT6885 audio paths on the OPPO Reno5 Pro. */
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <sound/soc.h>

#include "mt8192-afe-gpio.h"
#include "mt8192-mt6359.h"

SND_SOC_DAILINK_DEFS(playback,
		     DAILINK_COMP_ARRAY(COMP_CPU("DL1")),
		     DAILINK_COMP_ARRAY(COMP_DUMMY()),
		     DAILINK_COMP_ARRAY(COMP_EMPTY()));
SND_SOC_DAILINK_DEFS(capture,
		     DAILINK_COMP_ARRAY(COMP_CPU("UL1")),
		     DAILINK_COMP_ARRAY(COMP_DUMMY()),
		     DAILINK_COMP_ARRAY(COMP_EMPTY()));
SND_SOC_DAILINK_DEFS(adda,
		     DAILINK_COMP_ARRAY(COMP_CPU("ADDA")),
		     DAILINK_COMP_ARRAY(COMP_CODEC("mt6359-sound", "mt6359-snd-codec-aif1")),
		     DAILINK_COMP_ARRAY(COMP_EMPTY()));
SND_SOC_DAILINK_DEFS(speaker,
		     DAILINK_COMP_ARRAY(COMP_CPU("I2S3")),
		     DAILINK_COMP_ARRAY(COMP_CODEC(NULL, "tfa9874-hifi")),
		     DAILINK_COMP_ARRAY(COMP_EMPTY()));

static struct snd_soc_dai_link mt6885_links[] = {
	{
		.name = "Playback",
		.stream_name = "Playback",
		.dynamic = 1,
		.dpcm_merged_format = 1,
		.dpcm_merged_rate = 1,
		.playback_only = 1,
		SND_SOC_DAILINK_REG(playback),
	}, {
		.name = "Capture",
		.stream_name = "Capture",
		.dynamic = 1,
		.capture_only = 1,
		SND_SOC_DAILINK_REG(capture),
	}, {
		.name = "Primary Codec",
		.no_pcm = 1,
		.init = mt8192_mt6359_init,
		SND_SOC_DAILINK_REG(adda),
	}, {
		.name = "I2S3",
		.no_pcm = 1,
		.playback_only = 1,
		SND_SOC_DAILINK_REG(speaker),
	},
};

static void mt6885_put_node(void *node)
{
	of_node_put(node);
}

static int mt6885_mt6359_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct snd_soc_dai_link *link;
	struct snd_soc_card *card;
	struct device_node *afe, *amp;
	int i, ret;

	card = devm_kzalloc(dev, sizeof(*card), GFP_KERNEL);
	if (!card)
		return -ENOMEM;

	afe = of_parse_phandle(dev->of_node, "mediatek,platform", 0);
	if (!afe)
		return dev_err_probe(dev, -EINVAL, "missing AFE phandle\n");
	ret = devm_add_action_or_reset(dev, mt6885_put_node, afe);
	if (ret)
		return ret;

	card->dev = dev;
	card->owner = THIS_MODULE;
	card->name = "mt6885-mt6359";
	card->dai_link = mt6885_links;
	card->num_links = ARRAY_SIZE(mt6885_links);
	/* Older device trees describe only the internal codec. */
	if (of_property_present(dev->of_node, "audio-codec")) {
		amp = of_parse_phandle(dev->of_node, "audio-codec", 0);
		if (!amp)
			return dev_err_probe(dev, -EINVAL, "invalid speaker phandle\n");
		ret = devm_add_action_or_reset(dev, mt6885_put_node, amp);
		if (ret)
			return ret;
		speaker_codecs[0].of_node = amp;
	} else {
		card->num_links--;
	}

	for_each_card_prelinks(card, i, link)
		link->platforms->of_node = afe;

	ret = mt8192_afe_gpio_init(dev);
	if (ret)
		return dev_err_probe(dev, ret, "failed to set MTKAIF pins\n");

	return devm_snd_soc_register_card(dev, card);
}

static const struct of_device_id mt6885_mt6359_match[] = {
	{ .compatible = "oppo,cph2201-sound" },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6885_mt6359_match);

static struct platform_driver mt6885_mt6359_driver = {
	.driver = {
		.name = "mt6885-mt6359",
		.of_match_table = mt6885_mt6359_match,
		.pm = &snd_soc_pm_ops,
	},
	.probe = mt6885_mt6359_probe,
};
module_platform_driver(mt6885_mt6359_driver);

MODULE_DESCRIPTION("OPPO Reno5 Pro MT6885 MT6359 sound card");
MODULE_LICENSE("GPL");
