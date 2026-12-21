// SPDX-License-Identifier: GPL-2.0
/*
 * Samsung ANA6705 AMOLED panel, as assembled on the OPPO Reno5 Pro 5G
 * (CPH2201, project 20131).  1080x2400 command mode, 4 DSI lanes.
 *
 * The initialisation sequence is derived from the OPPO MT6889 vendor
 * kernel.
 */

#include <linux/backlight.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/regulator/consumer.h>

#include <video/mipi_display.h>

#include <drm/drm_mipi_dsi.h>
#include <drm/drm_modes.h>
#include <drm/drm_panel.h>
#include <drm/drm_probe_helper.h>

struct ana6705 {
	struct drm_panel panel;
	struct mipi_dsi_device *dsi;
	struct gpio_desc *bias_gpio;
	struct gpio_desc *reset_gpio;
	struct regulator_bulk_data *supplies;
	bool prepared;
};

static const struct regulator_bulk_data ana6705_supplies[] = {
	{ .supply = "vdd" },
};

struct panel_init_cmd {
	u8 cmd;
	u8 len;
	u8 data[32];
};

static const struct panel_init_cmd ana6705_init[] = {
	{ 0x9d, 1, { 0x01 } },
	{ 0x0b, 0, {  } },
	{ 0xf0, 2, { 0x5a, 0x5a } },
	{ 0xb0, 1, { 0x04 } },
	{ 0xd5, 5, { 0x18, 0x9e, 0x9e, 0x00, 0x14 } },
	{ 0xf0, 2, { 0xa5, 0xa5 } },
	{ 0xf0, 2, { 0x5a, 0x5a } },
	{ 0xfc, 2, { 0x5a, 0x5a } },
	{ 0xb0, 1, { 0x10 } },
	{ 0xd1, 1, { 0x5c } },
	{ 0xd6, 1, { 0x0b } },
	{ 0xfc, 2, { 0xa5, 0xa5 } },
	{ 0xf0, 2, { 0xa5, 0xa5 } },
	{ 0xf0, 2, { 0x5a, 0x5a } },
	{ 0x23, 1, { 0x00 } },
	{ 0xf0, 2, { 0xa5, 0xa5 } },
	{ 0xf0, 2, { 0x5a, 0x5a } },
	{ 0xdf, 3, { 0x53, 0x00, 0x0a } },
	{ 0xb0, 1, { 0x01 } },
	{ 0xe6, 1, { 0x01 } },
	{ 0xf0, 2, { 0xa5, 0xa5 } },
	{ 0x2a, 4, { 0x00, 0x00, 0x04, 0x25 } },
	{ 0x2b, 4, { 0x00, 0x00, 0x09, 0x5f } },
	{ 0xf0, 2, { 0x5a, 0x5a } },
	{ 0xb0, 1, { 0x02 } },
	{ 0xec, 4, { 0x00, 0xc2, 0xc2, 0x2a } },
	{ 0xb0, 1, { 0x0d } },
	{ 0xec, 1, { 0x13 } },
	{ 0xb0, 1, { 0x06 } },
	{ 0xe4, 1, { 0xd0 } },
	{ 0xf0, 2, { 0xa5, 0xa5 } },
	{ 0xf0, 2, { 0x5a, 0x5a } },
	{ 0xb0, 1, { 0x05 } },
	{ 0xbb, 6, { 0x28, 0x32, 0x00, 0x1c, 0x28, 0x32 } },
	{ 0xb0, 1, { 0xfc } },
	{ 0xbb, 1, { 0x32 } },
	{ 0xf0, 2, { 0xa5, 0xa5 } },
	{ 0xf0, 2, { 0x5a, 0x5a } },
	{ 0xd5, 1, { 0x8d } },
	{ 0xb0, 1, { 0x0a } },
	{ 0xd5, 1, { 0x05 } },
	{ 0xf0, 2, { 0xa5, 0xa5 } },
	{ 0xf0, 2, { 0x5a, 0x5a } },
	{ 0xb0, 1, { 0x06 } },
	{ 0xb7, 1, { 0x01 } },
	{ 0xb0, 1, { 0x05 } },
	{ 0xb7, 1, { 0x0d } },
	{ 0xf0, 2, { 0xa5, 0xa5 } },
	{ 0xf0, 2, { 0x5a, 0x5a } },
	{ 0x37, 1, { 0x00 } },
	{ 0xf0, 2, { 0xa5, 0xa5 } },
	{ 0x51, 1, { 0x5c } },
	{ 0xf0, 2, { 0x5a, 0x5a } },
	{ 0xb0, 1, { 0x2b } },
};

static inline struct ana6705 *to_ana6705(struct drm_panel *panel)
{
	return container_of(panel, struct ana6705, panel);
}

static int ana6705_send_cmds(struct ana6705 *ctx,
			    const struct panel_init_cmd *cmds, size_t n)
{
	size_t i;
	int ret;

	for (i = 0; i < n; i++) {
		const struct panel_init_cmd *c = &cmds[i];

		ret = mipi_dsi_dcs_write(ctx->dsi, c->cmd, c->data, c->len);
		if (ret < 0)
			return ret;
	}

	return 0;
}

static int ana6705_prepare(struct drm_panel *panel)
{
	struct ana6705 *ctx = to_ana6705(panel);
	int ret;

	if (ctx->prepared)
		return 0;

	if (ctx->bias_gpio)
		gpiod_set_value_cansleep(ctx->bias_gpio, 1);

	ret = regulator_bulk_enable(ARRAY_SIZE(ana6705_supplies), ctx->supplies);
	if (ret < 0)
		return ret;

	gpiod_set_value_cansleep(ctx->reset_gpio, 1);
	usleep_range(10000, 11000);
	gpiod_set_value_cansleep(ctx->reset_gpio, 0);
	usleep_range(15000, 16000);

	ret = ana6705_send_cmds(ctx, ana6705_init, ARRAY_SIZE(ana6705_init));
	if (ret < 0)
		goto err;

	ctx->prepared = true;
	return 0;

err:
	gpiod_set_value_cansleep(ctx->reset_gpio, 1);
	regulator_bulk_disable(ARRAY_SIZE(ana6705_supplies), ctx->supplies);
	return ret;
}

static int ana6705_enable(struct drm_panel *panel)
{
	struct ana6705 *ctx = to_ana6705(panel);

	return mipi_dsi_dcs_set_display_on(ctx->dsi);
}

static int ana6705_disable(struct drm_panel *panel)
{
	struct ana6705 *ctx = to_ana6705(panel);

	return mipi_dsi_dcs_set_display_off(ctx->dsi);
}

static int ana6705_unprepare(struct drm_panel *panel)
{
	struct ana6705 *ctx = to_ana6705(panel);

	if (!ctx->prepared)
		return 0;

	mipi_dsi_dcs_enter_sleep_mode(ctx->dsi);
	gpiod_set_value_cansleep(ctx->reset_gpio, 1);
	usleep_range(10000, 11000);
	regulator_bulk_disable(ARRAY_SIZE(ana6705_supplies), ctx->supplies);
	if (ctx->bias_gpio)
		gpiod_set_value_cansleep(ctx->bias_gpio, 0);

	ctx->prepared = false;
	return 0;
}

static int ana6705_bl_update_status(struct backlight_device *bl)
{
	struct mipi_dsi_device *dsi = bl_get_data(bl);
	u16 brightness = backlight_get_brightness(bl);
	u8 payload[2] = { brightness >> 8, brightness & 0xff };

	return mipi_dsi_dcs_write(dsi, MIPI_DCS_SET_DISPLAY_BRIGHTNESS,
				 payload, sizeof(payload));
}

static const struct backlight_ops ana6705_bl_ops = {
	.update_status = ana6705_bl_update_status,
};

static struct backlight_device *ana6705_create_backlight(struct mipi_dsi_device *dsi)
{
	struct device *dev = &dsi->dev;
	const struct backlight_properties props = {
		.type = BACKLIGHT_RAW,
		.brightness = 2047,
		.max_brightness = 2047,
	};

	return devm_backlight_device_register(dev, dev_name(dev), dev, dsi,
					     &ana6705_bl_ops, &props);
}

static const struct drm_display_mode ana6705_default_mode = {
	.clock = 163530,
	.hdisplay = 1080,
	.hsync_start = 1080 + 40,
	.hsync_end = 1080 + 40 + 10,
	.htotal = 1080 + 40 + 10 + 20,
	.vdisplay = 2400,
	.vsync_start = 2400 + 20,
	.vsync_end = 2400 + 20 + 2,
	.vtotal = 2400 + 20 + 2 + 8,
	.type = DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED,
};

static int ana6705_get_modes(struct drm_panel *panel,
			     struct drm_connector *connector)
{
	struct drm_display_mode *mode;

	mode = drm_mode_duplicate(connector->dev, &ana6705_default_mode);
	if (!mode)
		return -ENOMEM;

	drm_mode_set_name(mode);
	drm_mode_probed_add(connector, mode);

	connector->display_info.width_mm = 68;
	connector->display_info.height_mm = 152;

	return 1;
}

static const struct drm_panel_funcs ana6705_funcs = {
	.prepare = ana6705_prepare,
	.enable = ana6705_enable,
	.disable = ana6705_disable,
	.unprepare = ana6705_unprepare,
	.get_modes = ana6705_get_modes,
};

static int ana6705_probe(struct mipi_dsi_device *dsi)
{
	struct device *dev = &dsi->dev;
	struct ana6705 *ctx;
	int ret;

	ctx = devm_drm_panel_alloc(dev, struct ana6705, panel,
				   &ana6705_funcs, DRM_MODE_CONNECTOR_DSI);
	if (IS_ERR(ctx))
		return PTR_ERR(ctx);

	ctx->supplies[0].supply = "vdd";
	ret = devm_regulator_bulk_get_const(dev, ARRAY_SIZE(ana6705_supplies),
					   ana6705_supplies, &ctx->supplies);
	if (ret < 0)
		return dev_err_probe(dev, ret, "Failed to get regulators\n");

	ctx->reset_gpio = devm_gpiod_get(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(ctx->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(ctx->reset_gpio),
				     "Failed to get reset-gpios\n");

	ctx->bias_gpio = devm_gpiod_get_optional(dev, "bias", GPIOD_OUT_LOW);

	ctx->dsi = dsi;
	mipi_dsi_set_drvdata(dsi, ctx);

	dsi->lanes = 4;
	dsi->format = MIPI_DSI_FMT_RGB888;
	dsi->mode_flags = MIPI_DSI_CLOCK_NON_CONTINUOUS | MIPI_DSI_MODE_LPM;

	ctx->panel.prepare_prev_first = true;
	ctx->panel.backlight = ana6705_create_backlight(dsi);
	if (IS_ERR(ctx->panel.backlight))
		return dev_err_probe(dev, PTR_ERR(ctx->panel.backlight),
				     "Failed to create backlight\n");

	drm_panel_add(&ctx->panel);

	ret = devm_mipi_dsi_attach(dev, dsi);
	if (ret < 0) {
		drm_panel_remove(&ctx->panel);
		return dev_err_probe(dev, ret, "Failed to attach to DSI host\n");
	}

	return 0;
}

static const struct of_device_id ana6705_of_match[] = {
	{ .compatible = "samsung,ana6705" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, ana6705_of_match);

static struct mipi_dsi_driver ana6705_driver = {
	.probe = ana6705_probe,
	.driver = {
		.name = "panel-samsung-ana6705",
		.of_match_table = ana6705_of_match,
	},
};
module_mipi_dsi_driver(ana6705_driver);

MODULE_AUTHOR("Eric Chen <exer@sweetnsour.net>");
MODULE_DESCRIPTION("Samsung ANA6705 AMOLED panel");
MODULE_LICENSE("GPL");
