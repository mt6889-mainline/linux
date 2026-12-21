// SPDX-License-Identifier: GPL-2.0
/*
 * BOE NT37800 AMOLED panel, as assembled on the OPPO Reno5 Pro 5G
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

struct nt37800 {
	struct drm_panel panel;
	struct mipi_dsi_device *dsi;
	struct gpio_desc *bias_gpio;
	struct gpio_desc *reset_gpio;
	struct regulator_bulk_data *supplies;
	bool prepared;
};

static const struct regulator_bulk_data nt37800_supplies[] = {
	{ .supply = "vdd" },
};

struct panel_init_cmd {
	u8 cmd;
	u8 len;
	u8 data[32];
};

static const struct panel_init_cmd nt37800_init[] = {
	{ 0xff, 4, { 0xaa, 0x37, 0xa5, 0x51 } },
	{ 0x6f, 1, { 0x0f } },
	{ 0xfd, 2, { 0x01, 0x2e } },
	{ 0xf0, 5, { 0x37, 0xaa, 0x34, 0x08, 0x01 } },
	{ 0xb7, 8, { 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e } },
	{ 0xc3, 7, { 0x8d, 0x01, 0x9c, 0xd0, 0x14, 0x01, 0x00 } },
	{ 0x6f, 1, { 0x01 } },
	{ 0xd2, 1, { 0x01 } },
	{ 0x6f, 1, { 0x03 } },
	{ 0xd2, 1, { 0x21 } },
	{ 0x6f, 1, { 0x06 } },
	{ 0xd2, 1, { 0x00 } },
	{ 0x6f, 1, { 0x0f } },
	{ 0xd2, 1, { 0x00 } },
	{ 0xc7, 1, { 0x01 } },
	{ 0x23, 0, {  } },
	{ 0x35, 1, { 0x14 } },
	{ 0x33, 4, { 0x00, 0x00, 0x0f, 0xfe } },
	{ 0x2a, 4, { 0x00, 0x00, 0x04, 0x25 } },
	{ 0x2b, 4, { 0x00, 0x00, 0x09, 0x5f } },
	{ 0x5b, 18, { 0x59, 0x1c, 0x00, 0x0e, 0xc2, 0x00, 0x03, 0x1c, 0x02, 0x8c, 0x00, 0x0f, 0x05, 0x0e, 0x02, 0x8b, 0x0a, 0xf0 } },
	{ 0x03, 1, { 0x01 } },
	{ 0x5a, 1, { 0x01 } },
	{ 0x2c, 0, {  } },
	{ 0x52, 1, { 0xae } },
	{ 0x2f, 1, { 0x01 } },
	{ 0xf0, 5, { 0x37, 0xaa, 0x34, 0x08, 0x01 } },
	{ 0xcd, 2, { 0x05, 0x51 } },
	{ 0x6f, 1, { 0x0a } },
	{ 0xd8, 1, { 0x0e } },
	{ 0x0b, 0, {  } },
	{ 0x1d, 0, {  } },
};

static inline struct nt37800 *to_nt37800(struct drm_panel *panel)
{
	return container_of(panel, struct nt37800, panel);
}

static int nt37800_send_cmds(struct nt37800 *ctx,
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

static int nt37800_prepare(struct drm_panel *panel)
{
	struct nt37800 *ctx = to_nt37800(panel);
	int ret;

	if (ctx->prepared)
		return 0;

	if (ctx->bias_gpio)
		gpiod_set_value_cansleep(ctx->bias_gpio, 1);

	ret = regulator_bulk_enable(ARRAY_SIZE(nt37800_supplies), ctx->supplies);
	if (ret < 0)
		return ret;

	gpiod_set_value_cansleep(ctx->reset_gpio, 1);
	usleep_range(10000, 11000);
	gpiod_set_value_cansleep(ctx->reset_gpio, 0);
	usleep_range(15000, 16000);

	ret = nt37800_send_cmds(ctx, nt37800_init, ARRAY_SIZE(nt37800_init));
	if (ret < 0)
		goto err;

	ctx->prepared = true;
	return 0;

err:
	gpiod_set_value_cansleep(ctx->reset_gpio, 1);
	regulator_bulk_disable(ARRAY_SIZE(nt37800_supplies), ctx->supplies);
	return ret;
}

static int nt37800_enable(struct drm_panel *panel)
{
	struct nt37800 *ctx = to_nt37800(panel);

	return mipi_dsi_dcs_set_display_on(ctx->dsi);
}

static int nt37800_disable(struct drm_panel *panel)
{
	struct nt37800 *ctx = to_nt37800(panel);

	return mipi_dsi_dcs_set_display_off(ctx->dsi);
}

static int nt37800_unprepare(struct drm_panel *panel)
{
	struct nt37800 *ctx = to_nt37800(panel);

	if (!ctx->prepared)
		return 0;

	mipi_dsi_dcs_enter_sleep_mode(ctx->dsi);
	gpiod_set_value_cansleep(ctx->reset_gpio, 1);
	usleep_range(10000, 11000);
	regulator_bulk_disable(ARRAY_SIZE(nt37800_supplies), ctx->supplies);
	if (ctx->bias_gpio)
		gpiod_set_value_cansleep(ctx->bias_gpio, 0);

	ctx->prepared = false;
	return 0;
}

static int nt37800_bl_update_status(struct backlight_device *bl)
{
	struct mipi_dsi_device *dsi = bl_get_data(bl);
	u16 brightness = backlight_get_brightness(bl);
	u8 payload[2] = { brightness >> 8, brightness & 0xff };

	return mipi_dsi_dcs_write(dsi, MIPI_DCS_SET_DISPLAY_BRIGHTNESS,
				 payload, sizeof(payload));
}

static const struct backlight_ops nt37800_bl_ops = {
	.update_status = nt37800_bl_update_status,
};

static struct backlight_device *nt37800_create_backlight(struct mipi_dsi_device *dsi)
{
	struct device *dev = &dsi->dev;
	const struct backlight_properties props = {
		.type = BACKLIGHT_RAW,
		.brightness = 2047,
		.max_brightness = 2047,
	};

	return devm_backlight_device_register(dev, dev_name(dev), dev, dsi,
					     &nt37800_bl_ops, &props);
}

static const struct drm_display_mode nt37800_default_mode = {
	.clock = 170434,
	.hdisplay = 1080,
	.hsync_start = 1080 + 52,
	.hsync_end = 1080 + 52 + 14,
	.htotal = 1080 + 52 + 14 + 22,
	.vdisplay = 2400,
	.vsync_start = 2400 + 21,
	.vsync_end = 2400 + 21 + 2,
	.vtotal = 2400 + 21 + 2 + 9,
	.type = DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED,
};

static int nt37800_get_modes(struct drm_panel *panel,
			     struct drm_connector *connector)
{
	struct drm_display_mode *mode;

	mode = drm_mode_duplicate(connector->dev, &nt37800_default_mode);
	if (!mode)
		return -ENOMEM;

	drm_mode_set_name(mode);
	drm_mode_probed_add(connector, mode);

	connector->display_info.width_mm = 68;
	connector->display_info.height_mm = 152;

	return 1;
}

static const struct drm_panel_funcs nt37800_funcs = {
	.prepare = nt37800_prepare,
	.enable = nt37800_enable,
	.disable = nt37800_disable,
	.unprepare = nt37800_unprepare,
	.get_modes = nt37800_get_modes,
};

static int nt37800_probe(struct mipi_dsi_device *dsi)
{
	struct device *dev = &dsi->dev;
	struct nt37800 *ctx;
	int ret;

	ctx = devm_drm_panel_alloc(dev, struct nt37800, panel,
				   &nt37800_funcs, DRM_MODE_CONNECTOR_DSI);
	if (IS_ERR(ctx))
		return PTR_ERR(ctx);

	ctx->supplies[0].supply = "vdd";
	ret = devm_regulator_bulk_get_const(dev, ARRAY_SIZE(nt37800_supplies),
					   nt37800_supplies, &ctx->supplies);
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
	ctx->panel.backlight = nt37800_create_backlight(dsi);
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

static const struct of_device_id nt37800_of_match[] = {
	{ .compatible = "boe,nt37800" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, nt37800_of_match);

static struct mipi_dsi_driver nt37800_driver = {
	.probe = nt37800_probe,
	.driver = {
		.name = "panel-boe-nt37800",
		.of_match_table = nt37800_of_match,
	},
};
module_mipi_dsi_driver(nt37800_driver);

MODULE_AUTHOR("Eric Chen <exer@sweetnsour.net>");
MODULE_DESCRIPTION("BOE NT37800 AMOLED panel");
MODULE_LICENSE("GPL");
