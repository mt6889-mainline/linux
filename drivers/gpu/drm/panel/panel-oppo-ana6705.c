// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2015 MediaTek Inc.
 * Samsung ANA6705 on OPPO CPH2201. Commands and timings from the
 * OPPO 4.19 oplus20131_samsung_ana6705_1080p_dsi_cmd driver.
 */
#include <linux/backlight.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/regulator/consumer.h>
#include <drm/drm_connector.h>
#include <drm/drm_mipi_dsi.h>
#include <drm/drm_panel.h>
#include <video/mipi_display.h>

#include "../mediatek/mediatek_v2/mtk_panel_ext.h"

/* Userspace arms the next blank after presenting its lock screen frame. */
static bool ambient;
module_param(ambient, bool, 0664);
MODULE_PARM_DESC(ambient, "Keep the last frame at 10 nits while scanout is off");

struct ana6705_fp;

struct ana6705 {
	struct drm_panel panel;
	struct mipi_dsi_device *dsi;
	struct gpio_desc *reset;
	struct backlight_device *bl;
	struct mtk_panel_params params[2];
	struct ana6705_fp *fp;
	bool in_aod;
	/* Changed under the MediaTek CRTC lock, observed by the misc device. */
	bool fp_active;
	bool fp_panel_on;
};

static const struct drm_display_mode modes[] = {
	{ DRM_MODE("1080x2400", DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED,
		   167670, 1080, 1120, 1130, 1150, 0, 2400, 2420, 2422, 2430, 0, 0) },
	{ DRM_MODE("1080x2400", DRM_MODE_TYPE_DRIVER,
		   251505, 1080, 1120, 1130, 1150, 0, 2400, 2420, 2422, 2430, 0, 0) },
};

static const struct mtk_panel_params defaults = {
	.output_mode = MTK_PANEL_DSC_SINGLE_PORT,
	.physical_width_um = 67000,
	.physical_height_um = 149000,
	/*
	 * Command mode sends one DSC burst per update. Keep the 90 Hz lane
	 * rate at 60 Hz too so the burst finishes well before the next TE.
	 * The panel's 0x60 command controls the scan rate independently.
	 */
	.data_rate = 830,
	.dyn_fps.vact_timing_fps = 60,
	.dsc_params = {
		.enable = 1,
		.ver = 17,
		.slice_mode = 1,
		.rgb_swap = 0,
		.dsc_cfg = 34,
		.rct_on = 1,
		.bit_per_channel = 8,
		.dsc_line_buf_depth = 9,
		.bp_enable = 1,
		.bit_per_pixel = 128,
		.pic_height = 2400,
		.pic_width = 1080,
		.slice_height = 30,
		.slice_width = 540,
		.chunk_size = 540,
		.xmit_delay = 512,
		.dec_delay = 526,
		.scale_value = 32,
		.increment_interval = 739,
		.decrement_interval = 7,
		.line_bpg_offset = 12,
		.nfl_bpg_offset = 848,
		.slice_bpg_offset = 868,
		.initial_offset = 6144,
		.final_offset = 4336,
		.flatness_minqp = 3,
		.flatness_maxqp = 12,
		.rc_model_size = 8192,
		.rc_edge_factor = 6,
		.rc_quant_incr_limit0 = 11,
		.rc_quant_incr_limit1 = 11,
		.rc_tgt_offset_hi = 3,
		.rc_tgt_offset_lo = 3,
	},
};

static struct ana6705 *to_ana6705(struct drm_panel *panel)
{
	return container_of(panel, struct ana6705, panel);
}

static int ana6705_get_modes(struct drm_panel *panel, struct drm_connector *connector)
{
	struct drm_display_mode *mode;
	int i;

	connector->display_info.width_mm = 67;
	connector->display_info.height_mm = 149;
	for (i = 0; i < ARRAY_SIZE(modes); i++) {
		mode = drm_mode_duplicate(connector->dev, &modes[i]);
		if (!mode)
			return i ?: -ENOMEM;
		drm_mode_probed_add(connector, mode);
	}
	return i;
}

/* The connector list may be sorted independently of the panel table. */
static int ana6705_index(struct drm_connector *connector, unsigned int index)
{
	struct drm_display_mode *mode;
	int i;

	list_for_each_entry(mode, &connector->modes, head) {
		if (index--)
			continue;
		for (i = 0; i < ARRAY_SIZE(modes); i++)
			if (drm_mode_equal(mode, &modes[i]))
				return i;
		break;
	}
	return -EINVAL;
}

static int ana6705_params(struct drm_panel *panel, struct drm_connector *connector,
			  unsigned int mode)
{
	struct mtk_panel_ext *ext = find_panel_ext(panel);
	int index = ana6705_index(connector, mode);

	if (!ext || index < 0)
		return -EINVAL;
	ext->params = &to_ana6705(panel)->params[index];
	return 0;
}

static void ana6705_write(struct mipi_dsi_multi_context *ctx, const u8 *data, size_t len)
{
	if (data[0] < 0xb0)
		mipi_dsi_dcs_write_buffer_multi(ctx, data, len);
	else
		mipi_dsi_generic_write_multi(ctx, data, len);
}

#define ana6705_seq(ctx, ...) do { \
	const u8 seq[] = { __VA_ARGS__ }; \
	ana6705_write(ctx, seq, ARRAY_SIZE(seq)); \
} while (0)

static int ana6705_switch(struct drm_panel *panel, struct drm_connector *connector,
			  unsigned int from, unsigned int to,
			  enum MTK_PANEL_MODE_SWITCH_STAGE stage)
{
	struct mipi_dsi_multi_context ctx = { .dsi = to_ana6705(panel)->dsi };
	int index = ana6705_index(connector, to);

	if (index < 0)
		return index;
	if (from == to || stage != (index ? AFTER_DSI_POWERON : BEFORE_DSI_POWERDOWN))
		return 0;
	ana6705_seq(&ctx, 0xf0, 0x5a, 0x5a);
	ana6705_seq(&ctx, 0x60, index ? 0x10 : 0x00);
	ana6705_seq(&ctx, 0xf0, 0xa5, 0xa5);
	if (index)
		usleep_range(3000, 4000);
	else
		usleep_range(26000, 27000);
	return ctx.accum_err;
}

/* The command-mode panel already holds the last complete DSC frame. */
static int ana6705_enter_aod(struct ana6705 *p)
{
	struct mipi_dsi_multi_context ctx = { .dsi = p->dsi };

	ana6705_seq(&ctx, 0xf0, 0x5a, 0x5a);
	ana6705_seq(&ctx, 0xb0, 0x14);
	ana6705_seq(&ctx, 0xd3, 0x4d, 0x4d);
	ana6705_seq(&ctx, 0xf7, 0x03);
	ana6705_seq(&ctx, 0xf0, 0xa5, 0xa5);
	mipi_dsi_msleep(&ctx, 20);

	/* The low-power oscillator requires the 60 Hz selector. */
	ana6705_seq(&ctx, 0xf0, 0x5a, 0x5a);
	ana6705_seq(&ctx, 0xfc, 0x5a, 0x5a);
	ana6705_seq(&ctx, 0x60, 0x00);
	ana6705_seq(&ctx, 0xb0, 0x16);
	ana6705_seq(&ctx, 0xd1, 0x22);
	ana6705_seq(&ctx, 0xb0, 0x0b);
	ana6705_seq(&ctx, 0xd8, 0x00, 0x00);
	ana6705_seq(&ctx, 0x53, 0x23);
	ana6705_seq(&ctx, 0xe3, 0x00);
	ana6705_seq(&ctx, 0xfc, 0xa5, 0xa5);
	ana6705_seq(&ctx, 0xf0, 0xa5, 0xa5);
	mipi_dsi_msleep(&ctx, 20);
	return ctx.accum_err;
}

static int ana6705_exit_aod(struct ana6705 *p, bool high_refresh)
{
	struct mipi_dsi_multi_context ctx = { .dsi = p->dsi };

	ana6705_seq(&ctx, 0xf0, 0x5a, 0x5a);
	ana6705_seq(&ctx, 0xfc, 0x5a, 0x5a);
	ana6705_seq(&ctx, 0xb0, 0x16);
	ana6705_seq(&ctx, 0xd1, 0x5c);
	ana6705_seq(&ctx, 0xb0, 0x0b);
	ana6705_seq(&ctx, 0xd8, 0x04, 0xb8);
	ana6705_seq(&ctx, 0x53, 0x28);
	ana6705_seq(&ctx, 0x60, 0x00);
	ana6705_seq(&ctx, 0xb0, 0x14);
	ana6705_seq(&ctx, 0xd3, 0x59, 0x59);
	ana6705_seq(&ctx, 0xf7, 0x03);
	ana6705_seq(&ctx, 0xfc, 0xa5, 0xa5);
	ana6705_seq(&ctx, 0xf0, 0xa5, 0xa5);
	mipi_dsi_msleep(&ctx, 20);

	if (high_refresh) {
		ana6705_seq(&ctx, 0xf0, 0x5a, 0x5a);
		ana6705_seq(&ctx, 0x60, 0x10);
		ana6705_seq(&ctx, 0xf0, 0xa5, 0xa5);
		mipi_dsi_msleep(&ctx, 3);
	}
	ana6705_seq(&ctx, 0x53, 0x20);
	return ctx.accum_err;
}

static int ana6705_prepare(struct drm_panel *panel)
{
	struct ana6705 *p = to_ana6705(panel);
	struct mipi_dsi_multi_context ctx = { .dsi = p->dsi };
	struct mtk_panel_ext *ext = find_panel_ext(panel);
	bool high_refresh = ext && ext->params == &p->params[1];
	int ret;

	/* A minute update also needs normal TE timing, even with ambient set. */
	if (p->in_aod) {
		p->in_aod = false;
		ret = ana6705_exit_aod(p, high_refresh);
		if (!ret)
			return 0;
		dev_warn(&p->dsi->dev, "AOD exit failed (%d), resetting panel\n", ret);
	}

	gpiod_set_value_cansleep(p->reset, 1);
	msleep(2);
	gpiod_set_value_cansleep(p->reset, 0);
	msleep(2);
	gpiod_set_value_cansleep(p->reset, 1);
	msleep(22);

	/* DSC Setting */
	ana6705_seq(&ctx, 0x9e, 0x11, 0x00, 0x00, 0x89, 0x30, 0x80, 0x09, 0x60, 0x04,
		    0x38, 0x00, 0x1e, 0x02, 0x1c, 0x02, 0x1c, 0x02, 0x00, 0x02,
		    0x0e, 0x00, 0x20, 0x02, 0xe3, 0x00, 0x07, 0x00, 0x0c, 0x03,
		    0x50, 0x03, 0x64, 0x18, 0x00, 0x10, 0xf0, 0x03, 0x0c, 0x20,
		    0x00, 0x06, 0x0b, 0x0b, 0x33, 0x0e, 0x1c, 0x2a, 0x38, 0x46,
		    0x54, 0x62, 0x69, 0x70, 0x77, 0x79, 0x7b, 0x7d, 0x7e, 0x01,
		    0x02, 0x01, 0x00, 0x09, 0x40, 0x09, 0xbe, 0x19, 0xfc, 0x19,
		    0xfa, 0x19, 0xf8, 0x1a, 0x38, 0x1a, 0x78, 0x1a, 0xb6, 0x2a,
		    0xf6, 0x2b, 0x34, 0x2b, 0x74, 0x3b, 0x74, 0x6b, 0xf4, 0x00,
		    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00);
	ana6705_seq(&ctx, 0x9d, 0x01);

	/* Sleep Out Setting */
	ana6705_seq(&ctx, 0x11);
	mipi_dsi_msleep(&ctx, 15);

	/* VLIN current limit */
	ana6705_seq(&ctx, 0xf0, 0x5a, 0x5a);
	ana6705_seq(&ctx, 0xb0, 0x04);
	ana6705_seq(&ctx, 0xd5, 0x24, 0x9e, 0x9e, 0x00, 0x20);
	ana6705_seq(&ctx, 0xf0, 0xa5, 0xa5);

	/* OSC Setting */
	ana6705_seq(&ctx, 0xf0, 0x5a, 0x5a);
	ana6705_seq(&ctx, 0xfc, 0x5a, 0x5a);
	ana6705_seq(&ctx, 0xb0, 0x16);
	ana6705_seq(&ctx, 0xd1, 0x5c);
	ana6705_seq(&ctx, 0xd6, 0x11);
	ana6705_seq(&ctx, 0xfc, 0xa5, 0xa5);
	ana6705_seq(&ctx, 0xf0, 0xa5, 0xa5);

	/* TE vsync ON */
	ana6705_seq(&ctx, 0xf0, 0x5a, 0x5a);
	ana6705_seq(&ctx, 0x35, 0x00);
	ana6705_seq(&ctx, 0xf0, 0xa5, 0xa5);

	/* Tsp hsync ON */
	ana6705_seq(&ctx, 0xf0, 0x5a, 0x5a);
	ana6705_seq(&ctx, 0xdf, 0x83, 0x00, 0x10);
	ana6705_seq(&ctx, 0xb0, 0x01);
	ana6705_seq(&ctx, 0xe6, 0x01);
	ana6705_seq(&ctx, 0xf0, 0xa5, 0xa5);

	/* CASET/PASET Setting */
	ana6705_seq(&ctx, 0x2a, 0x00, 0x00, 0x04, 0x37);
	ana6705_seq(&ctx, 0x2b, 0x00, 0x00, 0x09, 0x5f);

	/* ERR_FG Setting */
	ana6705_seq(&ctx, 0xf0, 0x5a, 0x5a);
	ana6705_seq(&ctx, 0xb0, 0x02);
	ana6705_seq(&ctx, 0xec, 0x00, 0xc2, 0xc2, 0x42);
	ana6705_seq(&ctx, 0xb0, 0x0d);
	ana6705_seq(&ctx, 0xec, 0x19);
	ana6705_seq(&ctx, 0xb0, 0x06);
	ana6705_seq(&ctx, 0xe4, 0xd0);
	ana6705_seq(&ctx, 0xf0, 0xa5, 0xa5);

	/* AID cycle Setting */
	ana6705_seq(&ctx, 0xf0, 0x5a, 0x5a);
	ana6705_seq(&ctx, 0xb0, 0x05);
	ana6705_seq(&ctx, 0xbb, 0x40, 0x50, 0x00, 0x28, 0x40, 0x50);
	ana6705_seq(&ctx, 0xb0, 0xfc);
	ana6705_seq(&ctx, 0xbb, 0x50);
	ana6705_seq(&ctx, 0xf0, 0xa5, 0xa5);

	/* FD Setting */
	ana6705_seq(&ctx, 0xf0, 0x5a, 0x5a);
	ana6705_seq(&ctx, 0xd5, 0x8d);
	ana6705_seq(&ctx, 0xb0, 0x0a);
	ana6705_seq(&ctx, 0xd5, 0x05);
	ana6705_seq(&ctx, 0xf0, 0xa5, 0xa5);

	/* ELVSS Dim Setting */
	ana6705_seq(&ctx, 0xf0, 0x5a, 0x5a);
	ana6705_seq(&ctx, 0xb0, 0x06);
	ana6705_seq(&ctx, 0xb7, 0x01);
	ana6705_seq(&ctx, 0xb0, 0x05);
	ana6705_seq(&ctx, 0xb7, 0x13);
	ana6705_seq(&ctx, 0xf0, 0xa5, 0xa5);

	/* ACL off */
	ana6705_seq(&ctx, 0xf0, 0x5a, 0x5a);
	ana6705_seq(&ctx, 0x55, 0x00);
	ana6705_seq(&ctx, 0xf0, 0xa5, 0xa5);

	/* SEED Setting */
	ana6705_seq(&ctx, 0x81, 0x92);
	ana6705_seq(&ctx, 0xf0, 0x5a, 0x5a);
	ana6705_seq(&ctx, 0xb0, 0x2b);
	ana6705_seq(&ctx, 0xb1, 0x00);
	ana6705_seq(&ctx, 0xf0, 0xa5, 0xa5);

	/* A full KMS modeset resets the panel, including its refresh selector. */
	ana6705_seq(&ctx, 0xf0, 0x5a, 0x5a);
	ana6705_seq(&ctx, 0x60, high_refresh ? 0x10 : 0x00);
	ana6705_seq(&ctx, 0xf0, 0xa5, 0xa5);
	mipi_dsi_msleep(&ctx, 70);

	/* Backlight Dimming Setting */
	ana6705_seq(&ctx, 0x51, 0x00, 0x00);
	ana6705_seq(&ctx, 0x53, 0x20);

	/* Display On */
	ana6705_seq(&ctx, 0x9f, 0x5a, 0x5a);
	ana6705_seq(&ctx, 0x29);
	ana6705_seq(&ctx, 0x9f, 0xa5, 0xa5);
	return ctx.accum_err;
}

static unsigned int ana6705_level(unsigned int level)
{
	/* OPPO reserves 1 for always-on display. */
	return level == 1 ? 2 : min(level, 2047U);
}

#include "panel-oppo-ana6705-fp.h"

static int ana6705_enable(struct drm_panel *panel)
{
	struct ana6705 *p = to_ana6705(panel);
	unsigned int level = ana6705_level(backlight_get_brightness(p->bl));
	int ret;

	ret = mipi_dsi_dcs_set_display_brightness_large(p->dsi, level);
	if (!ret)
		WRITE_ONCE(p->fp_panel_on, true);
	return ret;
}

static int ana6705_unprepare(struct drm_panel *panel)
{
	struct ana6705 *p = to_ana6705(panel);
	struct mipi_dsi_multi_context ctx = { .dsi = p->dsi };
	bool hbm = READ_ONCE(p->fp_active);
	int ret;

	/* Never take fp->lock here. An ioctl can hold it while waiting for CRTC. */
	WRITE_ONCE(p->fp_panel_on, false);
	WRITE_ONCE(p->fp_active, false);
	if (p->fp)
		cancel_delayed_work(&p->fp->timeout);

	/* Never retain a fingerprint illumination frame or a shutdown screen. */
	if (READ_ONCE(ambient) && !hbm && system_state == SYSTEM_RUNNING) {
		ret = ana6705_enter_aod(p);
		if (!ret) {
			p->in_aod = true;
			return 0;
		}
		dev_warn(&p->dsi->dev, "AOD entry failed (%d), blanking panel\n", ret);
	}

	mipi_dsi_dcs_set_display_off_multi(&ctx);
	mipi_dsi_msleep(&ctx, 20);
	mipi_dsi_dcs_enter_sleep_mode_multi(&ctx);
	mipi_dsi_msleep(&ctx, 150);
	return ctx.accum_err;
}

static const struct drm_panel_funcs ana6705_funcs = {
	.prepare = ana6705_prepare,
	.enable = ana6705_enable,
	.unprepare = ana6705_unprepare,
	.get_modes = ana6705_get_modes,
};

static int ana6705_set_bl(void *dsi, dcs_write_gce cb, void *handle, unsigned int level)
{
	u16 value = ana6705_level(level);
	u8 cmd[] = { MIPI_DCS_SET_DISPLAY_BRIGHTNESS, value >> 8, value & 0xff };

	if (!cb)
		return -EINVAL;
	cb(dsi, handle, cmd, sizeof(cmd));
	return 0;
}

static struct mtk_panel_funcs ana6705_ext = {
	.set_backlight_cmdq = ana6705_set_bl,
	.ext_param_set = ana6705_params,
	.mode_switch = ana6705_switch,
	.hbm_set_cmdq = ana6705_hbm,
	.hbm_get_state = ana6705_hbm_get,
	.hbm_set_state = ana6705_hbm_state,
};

static int ana6705_update(struct backlight_device *bl)
{
	struct ana6705 *p = bl_get_data(bl);

	if (!p->panel.enabled)
		return 0;
	if (READ_ONCE(p->fp_active))
		return 0;
	return mtk_dsi_panel_set_brightness(p->dsi, backlight_get_brightness(bl));
}

static int ana6705_get_brightness(struct backlight_device *bl)
{
	struct ana6705 *p = bl_get_data(bl);

	if (!p->panel.enabled)
		return 0;
	if (READ_ONCE(p->fp_active))
		return backlight_get_brightness(bl);
	return mtk_dsi_panel_get_brightness(p->dsi);
}

static const struct backlight_ops ana6705_bl_ops = {
	.get_brightness = ana6705_get_brightness,
	.update_status = ana6705_update,
};

static void ana6705_detach(void *data)
{
	struct mtk_panel_ctx *ctx = find_panel_ctx(data);

	if (ctx) {
		mtk_panel_detach(ctx);
		mtk_panel_remove(ctx);
	}
}

static int ana6705_probe(struct mipi_dsi_device *dsi)
{
	struct backlight_properties props = {
		.type = BACKLIGHT_RAW,
		.max_brightness = 2047,
		/* LK leaves the command-mode panel lit at this level. */
		.brightness = 1023,
	};
	struct device *dev = &dsi->dev;
	struct ana6705 *p;
	int ret;

	p = devm_drm_panel_alloc(dev, struct ana6705, panel, &ana6705_funcs,
				 DRM_MODE_CONNECTOR_DSI);
	if (IS_ERR(p))
		return PTR_ERR(p);
	p->dsi = dsi;
	dsi->lanes = 4;
	dsi->format = MIPI_DSI_FMT_RGB888;
	dsi->mode_flags = MIPI_DSI_MODE_LPM | MIPI_DSI_CLOCK_NON_CONTINUOUS;

	/* Keep LK's shared bias and 1.12 V supply on through display sleep. */
	p->reset = devm_gpiod_get(dev, "reset", GPIOD_ASIS);
	if (IS_ERR(p->reset))
		return dev_err_probe(dev, PTR_ERR(p->reset), "panel reset unavailable\n");
	ret = devm_regulator_get_enable(dev, "ldo3");
	if (ret)
		return dev_err_probe(dev, ret, "panel supply unavailable\n");
	p->bl = devm_backlight_device_register(dev, "ana6705", dev, p,
					       &ana6705_bl_ops, &props);
	if (IS_ERR(p->bl))
		return PTR_ERR(p->bl);
	p->params[0] = defaults;
	p->params[1] = defaults;
	p->params[1].dyn_fps.vact_timing_fps = 90;
	ret = mtk_panel_ext_create(dev, p->params, &ana6705_ext, &p->panel);
	if (ret)
		return ret;
	ret = devm_add_action_or_reset(dev, ana6705_detach, &p->panel);
	if (ret)
		return ret;
	p->panel.prepared = true;
	p->panel.enabled = true;
	p->fp_panel_on = true;
	ret = devm_drm_panel_add(dev, &p->panel);
	if (ret)
		return ret;
	ret = devm_mipi_dsi_attach(dev, dsi);
	if (ret)
		return ret;
	return IS_ENABLED(CONFIG_TEE_FP) ? ana6705_fp_init(p) : 0;
}

static const struct of_device_id ana6705_match[] = {
	{ .compatible = "oppo,cph2201-ana6705" },
	{ }
};
MODULE_DEVICE_TABLE(of, ana6705_match);

static struct mipi_dsi_driver ana6705_driver = {
	.probe = ana6705_probe,
	.driver = {
		.name = "panel-oppo-ana6705",
		.of_match_table = ana6705_match,
	},
};
module_mipi_dsi_driver(ana6705_driver);

MODULE_DESCRIPTION("OPPO Reno5 Pro Samsung ANA6705 display");
MODULE_LICENSE("GPL");
