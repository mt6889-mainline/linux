// SPDX-License-Identifier: GPL-2.0-only
/* MT6885 dual-pipe DRM handoff for the OPPO CPH2201 Samsung ANA6705. */
#include <linux/backlight.h>
#include <linux/clk.h>
#include <linux/completion.h>
#include <linux/dma-mapping.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/mailbox_controller.h>
#include <linux/mfd/syscon.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <linux/soc/mediatek/mtk-cmdq.h>

#include <video/mipi_display.h>

#include <drm/clients/drm_client_setup.h>
#include <drm/drm_atomic.h>
#include <drm/drm_atomic_state_helper.h>
#include <drm/drm_connector.h>
#include <drm/drm_damage_helper.h>
#include <drm/drm_device.h>
#include <drm/drm_drv.h>
#include <drm/drm_fbdev_shmem.h>
#include <drm/drm_framebuffer.h>
#include <drm/drm_gem_atomic_helper.h>
#include <drm/drm_gem_framebuffer_helper.h>
#include <drm/drm_gem_shmem_helper.h>
#include <drm/drm_managed.h>
#include <drm/drm_modeset_helper.h>
#include <drm/drm_modeset_helper_vtables.h>
#include <drm/drm_of.h>
#include <drm/drm_print.h>
#include <drm/drm_probe_helper.h>

#include "drm_sysfb_helper.h"
#include <drm/drm_atomic_helper.h>
#include <drm/drm_fourcc.h>

#define SPM_PWR_STATUS		0x16c
#define SPM_PWR_STATUS_2ND	0x170
#define DISP_POWER		BIT(20)
#define MM_CG0			0x100
#define MM_CG2			0x1a0
#define MM_PATH_GATES		(BIT(16) | BIT(17) | BIT(19) | BIT(30))
#define OVL_SRC_CON		0x02c
#define OVL_L0_SIZE		0x038
#define OVL_L0_PITCH		0x044
#define OVL_L0_ADDR		0xf40
#define MUTEX_EN		0x020
#define MUTEX_SOF		0x02c
#define MUTEX_MOD		0x030
#define MUTEX_MOD1		0x034
#define DSI_START		0x000
#define DSI_INTSTA		0x00c
#define DSI_CMD_DONE		BIT(1)
#define DSI_FRAME_DONE		BIT(4)
#define DSI_UNDERRUN		BIT(12)
#define DSI_BUSY		BIT(31)
#define DSI_CON_CTRL		0x010
#define DSI_MODE_CTRL		0x014
#define DSI_TXRX_CTRL		0x018
#define DSI_CMDQ_SIZE		0x060
#define DSI_CMDQ0		0x200
#define DSI_CMDQ1		0x204
#define DSI_LONG_PACKET		BIT(1)
#define DSI_HSTX		BIT(3)
#define DSI_WRITE_MEMORY_START	0x002c3909

struct lk_display {
	struct drm_sysfb_device sysfb;
	struct drm_plane plane;
	struct drm_crtc crtc;
	struct drm_encoder encoder;
	struct drm_connector connector;
	struct device *dev;
	struct mutex lock; /* DSI command queue shared with the backlight */
	bool suspended;
	void __iomem *dsi;
	void __iomem *mutex;
	void __iomem *left;
	void __iomem *right;
	struct regmap *mmsys;
	struct regmap *spm;
	struct cmdq_client gce;
	struct cmdq_pkt pkt;
	struct completion frame_done;
	int gce_status;
	unsigned int irq_frames;
	bool stopped;
	unsigned int frames;
};

static bool lk_powered(struct lk_display *d)
{
	u32 val;

	if (regmap_read(d->spm, SPM_PWR_STATUS, &val) || !(val & DISP_POWER))
		return false;
	if (regmap_read(d->spm, SPM_PWR_STATUS_2ND, &val) || !(val & DISP_POWER))
		return false;
	if (regmap_read(d->mmsys, MM_CG0, &val) || (val & MM_PATH_GATES))
		return false;

	return !regmap_read(d->mmsys, MM_CG2, &val) && !(val & BIT(0));
}

static bool lk_overlay(void __iomem *ovl, u32 addr)
{
	return (readl(ovl + OVL_SRC_CON) & 1) && readl(ovl + OVL_L0_ADDR) == addr &&
	       (readl(ovl + OVL_L0_PITCH) & 0xffff) == 4352 &&
	       readl(ovl + OVL_L0_SIZE) == (2400 << 16 | 540);
}

static bool lk_ready(struct lk_display *d)
{
	return lk_powered(d) && lk_overlay(d->left, 0x784fc000) &&
	       lk_overlay(d->right, 0x784fc000 + 540 * 4) &&
	       (readl(d->mutex + MUTEX_MOD) & 0x22000bf7) == 0x22000bf7 &&
	       !(readl(d->mutex + MUTEX_SOF) & 7) &&
	       !(readl(d->dsi + DSI_CON_CTRL) & (BIT(0) | BIT(2) | BIT(4))) &&
	       readl(d->dsi + DSI_CMDQ0) == DSI_WRITE_MEMORY_START &&
	       !(readl(d->dsi + DSI_MODE_CTRL) & (BIT(20) | 3)) &&
	       (readl(d->dsi + DSI_TXRX_CTRL) & 0x3c) == 0x3c &&
	       !(readl(d->dsi + DSI_INTSTA) & DSI_BUSY);
}

/* MT6885 GCE-D event for the command-mode DSI0 end of frame. */
#define MT6885_DSI0_FRAME_DONE	57

static void lk_gce_done(struct mbox_client *client, void *message)
{
	struct lk_display *d = container_of(client, struct lk_display, gce.client);
	struct cmdq_cb_data *data = message;

	d->gce_status = data->sta;
	complete(&d->frame_done);
}

static void lk_gce_release(void *data)
{
	struct lk_display *d = data;

	if (!d->gce.chan)
		return;
	/* The mailbox shutdown drains the thread before the DMA unmap. */
	mbox_free_channel(d->gce.chan);
	cmdq_pkt_destroy(&d->gce, &d->pkt);
	d->gce.chan = NULL;
}

static int lk_gce_init(struct lk_display *d)
{
	struct mbox_client *client = &d->gce.client;
	struct cmdq_pkt *pkt = &d->pkt;
	struct mbox_chan *chan;
	struct device *dev;
	int ret;

	init_completion(&d->frame_done);
	client->dev = d->dev;
	client->knows_txdone = true;
	client->rx_callback = lk_gce_done;
	chan = mbox_request_channel(client, 0);
	if (IS_ERR(chan))
		return PTR_ERR(chan);
	d->gce.chan = chan;
	dev = chan->mbox->dev;
	ret = cmdq_pkt_create(&d->gce, pkt, 4 * CMDQ_INST_SIZE);
	if (ret) {
		mbox_free_channel(chan);
		d->gce.chan = NULL;
		return ret;
	}
	/* Only observe DSI. LK still owns the routing and panel state. */
	dma_sync_single_for_cpu(dev, pkt->pa_base, pkt->buf_size, DMA_TO_DEVICE);
	ret = cmdq_pkt_clear_event(pkt, MT6885_DSI0_FRAME_DONE);
	if (!ret)
		ret = cmdq_pkt_wfe(pkt, MT6885_DSI0_FRAME_DONE, true);
	if (!ret)
		ret = cmdq_pkt_eoc(pkt);
	if (!ret)
		ret = cmdq_pkt_jump_rel(pkt, CMDQ_JUMP_PASS, pkt->priv.shift_pa);
	if (ret) {
		lk_gce_release(d);
		return ret;
	}
	dma_sync_single_for_device(dev, pkt->pa_base, pkt->buf_size, DMA_TO_DEVICE);
	return devm_add_action_or_reset(d->dev, lk_gce_release, d);
}

static void lk_gce_arm(struct lk_display *d)
{
	struct device *dev = d->gce.chan->mbox->dev;
	int ret;

	reinit_completion(&d->frame_done);
	ret = pm_runtime_resume_and_get(dev);
	if (ret >= 0) {
		ret = mbox_send_message(d->gce.chan, &d->pkt);
		if (ret >= 0) {
			mbox_client_txdone(d->gce.chan, 0);
			return;
		}
		pm_runtime_put_autosuspend(dev);
	}
	dev_warn(d->dev, "GCE submit failed (%d), using polling\n", ret);
	lk_gce_release(d);
}

static void lk_gce_wait(struct lk_display *d)
{
	struct device *dev = d->gce.chan->mbox->dev;

	if (!wait_for_completion_timeout(&d->frame_done, msecs_to_jiffies(80)) ||
	    d->gce_status) {
		dev_warn(d->dev, "GCE frame event missing, using polling\n");
		lk_gce_release(d);
	} else {
		d->irq_frames++;
	}
	pm_runtime_mark_last_busy(dev);
	pm_runtime_put_autosuspend(dev);
}

/* OPPO oplus20131 ANA6705 normal mode. Level 1 is reserved for AOD. */
static int ana6705_update_status(struct backlight_device *bl)
{
	struct lk_display *d = bl_get_data(bl);
	void __iomem *dsi = d->dsi;
	u32 level = backlight_get_brightness(bl);
	u32 status, saved, size, packet;
	int ret;

	if (level == 1)
		level = 2;
	guard(mutex)(&d->lock);
	if (d->suspended || d->stopped || !lk_ready(d))
		return -EBUSY;

	/* MT6885 DSI uses a length header and a little-endian payload word.
	 * The two brightness bytes within the DCS packet are big-endian.
	 */
	saved = readl(dsi + DSI_CMDQ1);
	size = readl(dsi + DSI_CMDQ_SIZE);
	packet = MIPI_DCS_SET_DISPLAY_BRIGHTNESS | (level & 0xff00) |
		 (level & 0xff) << 16;
	writel(0, dsi + DSI_START);
	writel(0, dsi + DSI_INTSTA);
	writel(packet, dsi + DSI_CMDQ1);
	writel(3 << 16 | MIPI_DSI_DCS_LONG_WRITE << 8 | DSI_HSTX | DSI_LONG_PACKET,
	       dsi + DSI_CMDQ0);
	writel(2, dsi + DSI_CMDQ_SIZE);
	writel(1, dsi + DSI_START);
	ret = readl_poll_timeout(dsi + DSI_INTSTA, status,
				 !(status & DSI_BUSY) && (status & DSI_CMD_DONE), 100, 80000);
	if (status & DSI_BUSY) {
		d->stopped = true;
		dev_err(d->dev, "DSI busy after brightness request, stopping refresh\n");
		return -ETIMEDOUT;
	}
	writel(0, dsi + DSI_START);
	writel(saved, dsi + DSI_CMDQ1);
	writel(DSI_WRITE_MEMORY_START, dsi + DSI_CMDQ0);
	writel(size, dsi + DSI_CMDQ_SIZE);
	if (!ret && !(status & DSI_UNDERRUN))
		return 0;
	return ret ?: -EIO;
}

static const struct backlight_ops ana6705_bl_ops = {
	.update_status = ana6705_update_status,
};

static int ana6705_backlight_init(struct lk_display *d)
{
	struct backlight_properties props = {
		.type = BACKLIGHT_RAW,
		.max_brightness = 2047,
		.brightness = 640,
	};
	struct backlight_device *bl;

	bl = devm_backlight_device_register(d->dev, "ana6705", d->dev, d,
					    &ana6705_bl_ops, &props);
	if (IS_ERR(bl))
		return PTR_ERR(bl);
	return backlight_update_status(bl);
}

static void lk_refresh(struct lk_display *d)
{
	void __iomem *dsi = d->dsi;
	u32 status;
	int ret;

	lockdep_assert_held(&d->lock);
	if (d->stopped || d->suspended)
		return;
	if (!lk_ready(d)) {
		d->stopped = true;
		dev_warn(d->dev, "inactive LK pipeline, stopping refresh\n");
		return;
	}

	/* Acknowledge old completion bits before retriggering the full frame. */
	writel(0, dsi + DSI_START);
	writel(0, dsi + DSI_INTSTA);
	writel(1, d->mutex + MUTEX_EN);
	writel(DSI_WRITE_MEMORY_START, dsi + DSI_CMDQ0);
	writel(1, dsi + DSI_CMDQ_SIZE);
	if (d->gce.chan)
		lk_gce_arm(d);
	writel(1, dsi + DSI_START);
	if (d->gce.chan)
		lk_gce_wait(d);
	ret = readl_poll_timeout(dsi + DSI_INTSTA, status,
				 !(status & DSI_BUSY) && (status & DSI_CMD_DONE), 200, 80000);
	if (ret || (status & DSI_UNDERRUN)) {
		d->stopped = true;
		dev_err(d->dev, "DSI refresh stopped, status %#x\n", status);
	} else if (++d->frames == 1) {
		dev_info(d->dev, "DSI transfer complete, status %#x, frame done %d\n",
			 status, !!(status & DSI_FRAME_DONE));
	}
}

static void lk_plane_commit(struct drm_plane *plane, struct drm_atomic_commit *state,
			    bool disable)
{
	struct lk_display *d = container_of(plane, struct lk_display, plane);
	int idx;

	if (!drm_dev_enter(plane->dev, &idx))
		return;
	mutex_lock(&d->lock);
	if (disable && d->suspended)
		goto out;
	if (disable)
		drm_sysfb_plane_helper_atomic_disable(plane, state);
	else
		drm_sysfb_plane_helper_atomic_update(plane, state);
	/* Finish the command-mode transfer before retiring the commit. */
	lk_refresh(d);
out:
	mutex_unlock(&d->lock);
	drm_dev_exit(idx);
}

static void lk_plane_update(struct drm_plane *plane, struct drm_atomic_commit *state)
{
	lk_plane_commit(plane, state, false);
}

static void lk_plane_disable(struct drm_plane *plane, struct drm_atomic_commit *state)
{
	lk_plane_commit(plane, state, true);
}

static const struct drm_plane_helper_funcs lk_plane_helpers = {
	.begin_fb_access = drm_sysfb_plane_helper_begin_fb_access,
	.end_fb_access = drm_gem_end_shadow_fb_access,
	.atomic_check = drm_sysfb_plane_helper_atomic_check,
	.atomic_update = lk_plane_update,
	.atomic_disable = lk_plane_disable,
};

static const struct drm_plane_funcs lk_primary_plane_funcs = {
	DRM_SYSFB_PLANE_FUNCS,
	.destroy = drm_plane_cleanup,
};

static const struct drm_crtc_helper_funcs lk_crtc_helper_funcs = {
	DRM_SYSFB_CRTC_HELPER_FUNCS,
};

static const struct drm_crtc_funcs lk_crtc_funcs = {
	DRM_SYSFB_CRTC_FUNCS,
	.destroy = drm_crtc_cleanup,
};

static const struct drm_encoder_funcs lk_encoder_funcs = {
	.destroy = drm_encoder_cleanup,
};

static const struct drm_connector_helper_funcs lk_connector_helper_funcs = {
	DRM_SYSFB_CONNECTOR_HELPER_FUNCS,
};

static const struct drm_connector_funcs lk_connector_funcs = {
	DRM_SYSFB_CONNECTOR_FUNCS,
	.destroy = drm_connector_cleanup,
};

static const struct drm_mode_config_funcs lk_mode_config_funcs = {
	DRM_SYSFB_MODE_CONFIG_FUNCS,
};

/* OPPO oplus20131_samsung_ana6705_1080p_dsi_cmd.c default mode. */
static const struct drm_display_mode ana6705_mode = {
	DRM_MODE("1080x2400", DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED,
		 163530, 1080, 1120, 1130, 1150, 0, 2400, 2420, 2422, 2430, 0, 0),
	.width_mm = 67,
	.height_mm = 149,
};

static int lk_modeset_init(struct lk_display *d)
{
	static const u32 formats[] = { DRM_FORMAT_XRGB8888 };
	static const u64 modifiers[] = { DRM_SYSFB_PLANE_FORMAT_MODIFIERS };
	struct drm_device *drm = &d->sysfb.dev;
	int ret;

	d->sysfb.fb_mode = ana6705_mode;
	/* LK blends the ARGB layer. Force opaque alpha on XRGB copies. */
	d->sysfb.fb_format = drm_format_info(DRM_FORMAT_ARGB8888);
	d->sysfb.fb_pitch = 4352;
	ret = drmm_mode_config_init(drm);
	if (ret)
		return ret;
	drm->mode_config.min_width = drm->mode_config.max_width = ana6705_mode.hdisplay;
	drm->mode_config.min_height = drm->mode_config.max_height = ana6705_mode.vdisplay;
	drm->mode_config.preferred_depth = 24;
	drm->mode_config.funcs = &lk_mode_config_funcs;
	ret = drm_universal_plane_init(drm, &d->plane, 0, &lk_primary_plane_funcs,
				       formats, ARRAY_SIZE(formats), modifiers,
				       DRM_PLANE_TYPE_PRIMARY, NULL);
	if (ret)
		return ret;
	drm_plane_helper_add(&d->plane, &lk_plane_helpers);
	drm_plane_enable_fb_damage_clips(&d->plane);
	ret = drm_crtc_init_with_planes(drm, &d->crtc, &d->plane, NULL, &lk_crtc_funcs, NULL);
	if (ret)
		return ret;
	drm_crtc_helper_add(&d->crtc, &lk_crtc_helper_funcs);
	ret = drm_encoder_init(drm, &d->encoder, &lk_encoder_funcs, DRM_MODE_ENCODER_DSI, NULL);
	if (ret)
		return ret;
	d->encoder.possible_crtcs = drm_crtc_mask(&d->crtc);
	ret = drm_connector_init(drm, &d->connector, &lk_connector_funcs, DRM_MODE_CONNECTOR_DSI);
	if (ret)
		return ret;
	drm_connector_helper_add(&d->connector, &lk_connector_helper_funcs);
	ret = drm_connector_attach_encoder(&d->connector, &d->encoder);
	if (ret)
		return ret;
	drm_mode_config_reset(drm);
	return 0;
}

DEFINE_DRM_GEM_FOPS(lk_fops);

static const struct drm_driver lk_drm_driver = {
	DRM_GEM_SHMEM_DRIVER_OPS,
	DRM_FBDEV_SHMEM_DRIVER_OPS,
	.name = "mt6885-dsi",
	.desc = "OPPO Reno5 Pro LK command-mode display",
	.major = 1,
	.driver_features = DRIVER_ATOMIC | DRIVER_GEM | DRIVER_MODESET,
	.fops = &lk_fops,
};

static int lk_display_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct clk_bulk_data *clks;
	struct lk_display *d;
	struct resource *res;
	void __iomem *fb;
	int ret;

	if (!of_machine_is_compatible("oppo,cph2201"))
		return -ENODEV;
	d = devm_drm_dev_alloc(dev, &lk_drm_driver, struct lk_display, sysfb.dev);
	if (IS_ERR(d))
		return PTR_ERR(d);
	d->dev = dev;
	mutex_init(&d->lock);
	ret = devm_clk_bulk_get_all_enabled(dev, &clks);
	if (ret <= 0)
		return dev_err_probe(dev, ret ?: -EINVAL, "missing display clocks\n");
	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "scanout");
	if (!res || res->start != 0x784fc000 || resource_size(res) < 4352 * 2400)
		return -EINVAL;
	fb = devm_ioremap_resource_wc(dev, res);
	if (IS_ERR(fb))
		return PTR_ERR(fb);
	iosys_map_set_vaddr_iomem(&d->sysfb.fb_addr, fb);
	d->dsi = devm_platform_ioremap_resource_byname(pdev, "dsi");
	d->mutex = devm_platform_ioremap_resource_byname(pdev, "mutex");
	d->left = devm_platform_ioremap_resource_byname(pdev, "left");
	d->right = devm_platform_ioremap_resource_byname(pdev, "right");
	if (IS_ERR(d->dsi) || IS_ERR(d->mutex) || IS_ERR(d->left) || IS_ERR(d->right))
		return -ENODEV;
	d->mmsys = syscon_regmap_lookup_by_phandle(dev->of_node, "mediatek,mmsys");
	if (IS_ERR(d->mmsys))
		return dev_err_probe(dev, PTR_ERR(d->mmsys), "failed to get MMSYS\n");
	d->spm = syscon_regmap_lookup_by_phandle(dev->of_node, "mediatek,spm");
	if (IS_ERR(d->spm))
		return dev_err_probe(dev, PTR_ERR(d->spm), "failed to get SPM\n");
	ret = devm_regulator_get_enable(dev, "panel");
	if (ret)
		return dev_err_probe(dev, ret, "failed to enable panel supply\n");
	if (!lk_powered(d))
		return dev_err_probe(dev, -ENODEV, "LK display power or clocks off\n");
	dev_info(dev, "LK left %#x right %#x size %#x pitch %#x src %#x/%#x\n",
		 readl(d->left + OVL_L0_ADDR), readl(d->right + OVL_L0_ADDR),
		 readl(d->left + OVL_L0_SIZE), readl(d->left + OVL_L0_PITCH),
		 readl(d->left + OVL_SRC_CON), readl(d->right + OVL_SRC_CON));
	dev_info(dev, "mutex %#x/%#x sof %#x DSI ctl %#x mode %#x txrx %#x status %#x cmd %#x\n",
		 readl(d->mutex + MUTEX_MOD), readl(d->mutex + MUTEX_MOD1),
		 readl(d->mutex + MUTEX_SOF),
		 readl(d->dsi + DSI_CON_CTRL), readl(d->dsi + DSI_MODE_CTRL),
		 readl(d->dsi + DSI_TXRX_CTRL), readl(d->dsi + DSI_INTSTA),
		 readl(d->dsi + DSI_CMDQ0));
	if (of_property_present(dev->of_node, "mboxes")) {
		ret = lk_gce_init(d);
		if (ret == -EPROBE_DEFER)
			return ret;
		if (ret)
			dev_warn(dev, "GCE unavailable (%d), using polling\n", ret);
	}
	ret = ana6705_backlight_init(d);
	if (ret)
		dev_warn(dev, "ANA6705 brightness setup failed (%d)\n", ret);
	else
		dev_info(dev, "ANA6705 brightness command complete\n");
	platform_set_drvdata(pdev, d);
	ret = lk_modeset_init(d);
	if (ret)
		return ret;
	ret = drm_dev_register(&d->sysfb.dev, 0);
	if (ret)
		return ret;
	drm_client_setup(&d->sysfb.dev, d->sysfb.fb_format);
	return 0;
}

static int lk_display_suspend(struct device *dev)
{
	struct lk_display *d = dev_get_drvdata(dev);
	int ret;

	/* The command-mode panel retains the last frame in suspend. */
	mutex_lock(&d->lock);
	d->suspended = true;
	mutex_unlock(&d->lock);
	ret = drm_mode_config_helper_suspend(&d->sysfb.dev);
	if (ret) {
		guard(mutex)(&d->lock);
		d->suspended = false;
	}
	return ret;
}

static int lk_display_resume(struct device *dev)
{
	struct lk_display *d = dev_get_drvdata(dev);

	mutex_lock(&d->lock);
	d->suspended = false;
	mutex_unlock(&d->lock);
	return drm_mode_config_helper_resume(&d->sysfb.dev);
}

static DEFINE_SIMPLE_DEV_PM_OPS(lk_display_pm, lk_display_suspend, lk_display_resume);

static void lk_display_shutdown(struct platform_device *pdev)
{
	struct lk_display *d = platform_get_drvdata(pdev);

	drm_dev_unplug(&d->sysfb.dev);
	guard(mutex)(&d->lock);
	d->stopped = true;
	dev_info(d->dev, "%u DRM frames sent, %u GCE completions\n",
		 d->frames, d->irq_frames);
}

static const struct of_device_id lk_display_match[] = {
	{ .compatible = "oppo,cph2201-lk-display" },
	{ }
};

static struct platform_driver lk_display_driver = {
	.probe = lk_display_probe,
	.shutdown = lk_display_shutdown,
	.remove = lk_display_shutdown,
	.driver = {
		.name = "reno5pro-drm",
		.of_match_table = lk_display_match,
		.pm = pm_sleep_ptr(&lk_display_pm),
	},
};
builtin_platform_driver(lk_display_driver);
