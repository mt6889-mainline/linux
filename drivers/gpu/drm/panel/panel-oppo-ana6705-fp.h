/* SPDX-License-Identifier: GPL-2.0-only */
/* Stock ANA6705 fingerprint HBM and the Phonewave illumination descriptor. */
#include <linux/compat.h>
#include <linux/fp_illumination.h>
#include <linux/fs.h>
#include <linux/kref.h>
#include <linux/miscdevice.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/soc/mediatek/mtk-cmdq-ext.h>
#include <linux/uaccess.h>
#include <linux/workqueue.h>

#define ANA6705_FP_TIMEOUT_MS 3000

struct ana6705_fp {
	struct kref refs;
	/* Serializes descriptors, timeout and removal, never acquired by KMS. */
	struct mutex lock;
	struct miscdevice misc;
	struct delayed_work timeout;
	struct ana6705 *panel;
	bool opened;
};

static void ana6705_hbm_get(struct drm_panel *panel, bool *active)
{
	*active = READ_ONCE(to_ana6705(panel)->fp_active);
}

static void ana6705_hbm_state(struct drm_panel *panel, bool active)
{
	WRITE_ONCE(to_ana6705(panel)->fp_active, active);
}

#define ana6705_fp_seq(...) do { \
	const u8 data[] = { __VA_ARGS__ }; \
	cb(dsi, packet, data, ARRAY_SIZE(data)); \
} while (0)

/* Called with the CRTC locked and a frame-synchronized CMDQ packet. */
static int ana6705_hbm(struct drm_panel *panel, void *dsi, dcs_write_gce cb,
		       void *packet, bool enable)
{
	struct ana6705 *p = to_ana6705(panel);
	unsigned int level;
	int ret;

	if (!cb || !packet)
		return -EINVAL;
	if (!READ_ONCE(p->fp_panel_on))
		return -EHOSTDOWN;
	WRITE_ONCE(p->fp_active, enable);
	if (!enable) {
		/* Stock lcm_setbrightness_normal restores WRCTRLD and requested DBV. */
		level = ana6705_level(backlight_get_brightness(p->bl));
		ana6705_fp_seq(0x53, 0x20);
		ana6705_fp_seq(0x51, level >> 8, level & 0xff);
		return 0;
	}

	/* Stock lcm_finger_HBM_on_setting, including its two 20 ms waits. */
	ana6705_fp_seq(0xf0, 0x5a, 0x5a);
	ana6705_fp_seq(0xb0, 0x05);
	ana6705_fp_seq(0xb7, 0x13);
	ana6705_fp_seq(0xb0, 0x01);
	ana6705_fp_seq(0xb7, 0x4c);
	ana6705_fp_seq(0xf0, 0xa5, 0xa5);
	ret = cmdq_pkt_sleep(packet, CMDQ_US_TO_TICK(20000), CMDQ_GPR_R14);
	if (ret)
		return ret;
	ana6705_fp_seq(0xf0, 0x5a, 0x5a);
	ana6705_fp_seq(0x53, 0xe0);
	ana6705_fp_seq(0x51, 0x0f, 0xff);
	ana6705_fp_seq(0xf0, 0xa5, 0xa5);
	ret = cmdq_pkt_sleep(packet, CMDQ_US_TO_TICK(20000), CMDQ_GPR_R14);
	if (ret)
		return ret;
	ana6705_fp_seq(0xf0, 0x5a, 0x5a);
	ana6705_fp_seq(0xb0, 0x01);
	ana6705_fp_seq(0xb7, 0x44);
	ana6705_fp_seq(0xf0, 0xa5, 0xa5);
	return 0;
}

#undef ana6705_fp_seq

static int ana6705_fp_off_locked(struct ana6705_fp *fp)
{
	struct ana6705 *p = fp->panel;
	int ret;

	cancel_delayed_work(&fp->timeout);
	if (!p || !READ_ONCE(p->fp_active))
		return 0;
	if (!READ_ONCE(p->fp_panel_on)) {
		WRITE_ONCE(p->fp_active, false);
		return 0;
	}
	ret = mtk_dsi_panel_set_hbm(p->dsi, false);
	if (ret && READ_ONCE(p->fp_active))
		mod_delayed_work(system_dfl_wq, &fp->timeout, msecs_to_jiffies(250));
	return ret;
}

static int ana6705_fp_on_locked(struct ana6705_fp *fp)
{
	struct ana6705 *p = fp->panel;
	int ret;

	if (!READ_ONCE(p->fp_panel_on) || !backlight_get_brightness(p->bl))
		return -EHOSTDOWN;
	if (READ_ONCE(p->fp_active))
		return 0; /* Repeated enable cannot extend the deadline. */
	mod_delayed_work(system_dfl_wq, &fp->timeout,
			 msecs_to_jiffies(ANA6705_FP_TIMEOUT_MS));
	ret = mtk_dsi_panel_set_hbm(p->dsi, true);
	if (ret)
		ana6705_fp_off_locked(fp);
	return ret;
}

static void ana6705_fp_timeout(struct work_struct *work)
{
	struct ana6705_fp *fp = container_of(to_delayed_work(work),
					   struct ana6705_fp, timeout);

	mutex_lock(&fp->lock);
	if (ana6705_fp_off_locked(fp) && fp->panel)
		dev_err_ratelimited(&fp->panel->dsi->dev,
				    "fingerprint brightness restoration failed\n");
	mutex_unlock(&fp->lock);
}

static void ana6705_fp_free(struct kref *refs)
{
	struct ana6705_fp *fp = container_of(refs, struct ana6705_fp, refs);

	mutex_destroy(&fp->lock);
	kfree(fp);
}

static int ana6705_fp_open(struct inode *inode, struct file *file)
{
	struct ana6705_fp *fp = container_of(file->private_data,
					   struct ana6705_fp, misc);
	int ret = 0;

	mutex_lock(&fp->lock);
	if (!fp->panel) {
		ret = -ENODEV;
	} else if (fp->opened || READ_ONCE(fp->panel->fp_active)) {
		ret = -EBUSY;
	} else {
		fp->opened = true;
		kref_get(&fp->refs);
		file->private_data = fp;
	}
	mutex_unlock(&fp->lock);
	return ret ?: nonseekable_open(inode, file);
}

static int ana6705_fp_release(struct inode *inode, struct file *file)
{
	struct ana6705_fp *fp = file->private_data;

	mutex_lock(&fp->lock);
	ana6705_fp_off_locked(fp);
	fp->opened = false;
	mutex_unlock(&fp->lock);
	kref_put(&fp->refs, ana6705_fp_free);
	return 0;
}

static long ana6705_fp_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct ana6705_fp *fp = file->private_data;
	struct fp_illumination_info info = {
		.version = 1,
		.panel_width = 1080,
		.panel_height = 2400,
		.max_duration_ms = ANA6705_FP_TIMEOUT_MS,
		.compatible = "oppo,cph2201-ana6705",
	};
	u32 enable;
	int ret = 0;

	mutex_lock(&fp->lock);
	if (!fp->panel) {
		ret = -ENODEV;
		goto unlock;
	}
	switch (cmd) {
	case FP_ILLUMINATION_GET_INFO:
		info.enabled = READ_ONCE(fp->panel->fp_active);
		info.panel_on = READ_ONCE(fp->panel->fp_panel_on);
		if (copy_to_user((void __user *)arg, &info, sizeof(info)))
			ret = -EFAULT;
		break;
	case FP_ILLUMINATION_SET:
		if (copy_from_user(&enable, (void __user *)arg, sizeof(enable)))
			ret = -EFAULT;
		else if (enable > 1)
			ret = -EINVAL;
		else
			ret = enable ? ana6705_fp_on_locked(fp) : ana6705_fp_off_locked(fp);
		break;
	default:
		ret = -ENOTTY;
	}
unlock:
	mutex_unlock(&fp->lock);
	return ret;
}

static const struct file_operations ana6705_fp_fops = {
	.owner = THIS_MODULE,
	.open = ana6705_fp_open,
	.release = ana6705_fp_release,
	.unlocked_ioctl = ana6705_fp_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
};

static void ana6705_fp_destroy(void *data)
{
	struct ana6705_fp *fp = data;

	mutex_lock(&fp->lock);
	if (ana6705_fp_off_locked(fp))
		dev_warn(&fp->panel->dsi->dev, "fingerprint HBM could not be restored\n");
	fp->panel->fp = NULL;
	fp->panel = NULL;
	mutex_unlock(&fp->lock);
	misc_deregister(&fp->misc);
	cancel_delayed_work_sync(&fp->timeout);
	kref_put(&fp->refs, ana6705_fp_free);
}

static int ana6705_fp_init(struct ana6705 *panel)
{
	struct ana6705_fp *fp;
	int ret;

	fp = kzalloc_obj(*fp);
	if (!fp)
		return -ENOMEM;
	kref_init(&fp->refs);
	mutex_init(&fp->lock);
	INIT_DELAYED_WORK(&fp->timeout, ana6705_fp_timeout);
	fp->panel = panel;
	fp->misc = (struct miscdevice) {
		.minor = MISC_DYNAMIC_MINOR,
		.name = "fp_illumination",
		.fops = &ana6705_fp_fops,
		.parent = &panel->dsi->dev,
		.mode = 0600,
	};
	ret = misc_register(&fp->misc);
	if (ret) {
		kref_put(&fp->refs, ana6705_fp_free);
		return ret;
	}
	panel->fp = fp;
	return devm_add_action_or_reset(&panel->dsi->dev, ana6705_fp_destroy, fp);
}
