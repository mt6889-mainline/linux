// SPDX-License-Identifier: GPL-2.0-only
/* ON Semiconductor LC898229 closed-loop focus actuator */

#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/nvmem-consumer.h>
#include <linux/pm_runtime.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <media/v4l2-ctrls.h>
#include <media/v4l2-device.h>

#define LC898229_TARGET_H	0x84
#define LC898229_TARGET_L	0x85
#define LC898229_STATUS		0xb3
#define LC898229_LOAD_CAL	0xe0
#define LC898229_VERSION	0xf0
#define LC898229_ID		0xa5

struct lc898229 {
	struct v4l2_subdev sd;
	struct v4l2_ctrl_handler ctrls;
	struct v4l2_ctrl *focus;
	struct regulator_bulk_data supplies[2];
	struct regmap *map;
};

static inline struct lc898229 *to_lc898229(struct v4l2_subdev *sd)
{
	return container_of(sd, struct lc898229, sd);
}

static int lc898229_move(struct lc898229 *vcm, u16 target)
{
	int ret;

	/* Writing the low byte latches the ten-bit target. */
	ret = regmap_write(vcm->map, LC898229_TARGET_H, target >> 8);
	if (ret)
		return ret;

	return regmap_write(vcm->map, LC898229_TARGET_L, target & 0xff);
}

static int lc898229_s_ctrl(struct v4l2_ctrl *ctrl)
{
	struct lc898229 *vcm = container_of(ctrl->handler, struct lc898229, ctrls);
	struct device *dev = vcm->sd.dev;
	int ret;

	if (ctrl->id != V4L2_CID_FOCUS_ABSOLUTE)
		return -EINVAL;

	if (pm_runtime_get_if_in_use(dev) <= 0)
		return 0;
	ret = lc898229_move(vcm, ctrl->val);
	pm_runtime_put(dev);
	return ret;
}

static int lc898229_resume(struct device *dev)
{
	struct lc898229 *vcm = to_lc898229(dev_get_drvdata(dev));
	unsigned int val;
	int ret;

	ret = regulator_bulk_enable(ARRAY_SIZE(vcm->supplies), vcm->supplies);
	if (ret)
		return ret;

	/* Allow the actuator supply to settle before reading the chip ID. */
	usleep_range(20000, 21000);
	ret = regmap_read(vcm->map, LC898229_VERSION, &val);
	if (ret)
		goto disable;
	if (val != LC898229_ID) {
		ret = -ENODEV;
		goto disable;
	}

	ret = regmap_write(vcm->map, LC898229_LOAD_CAL, 1);
	if (ret)
		goto disable;
	usleep_range(20000, 21000);
	ret = regmap_read_poll_timeout(vcm->map, LC898229_STATUS, val,
				       !val, 20000, 400000);
	if (ret)
		goto disable;
	usleep_range(2000, 3000);
	ret = lc898229_move(vcm, vcm->focus->val);
	if (!ret)
		return 0;

disable:
	regulator_bulk_disable(ARRAY_SIZE(vcm->supplies), vcm->supplies);
	return ret;
}

static int lc898229_suspend(struct device *dev)
{
	struct lc898229 *vcm = to_lc898229(dev_get_drvdata(dev));

	return regulator_bulk_disable(ARRAY_SIZE(vcm->supplies), vcm->supplies);
}

static int lc898229_open(struct v4l2_subdev *sd, struct v4l2_subdev_fh *fh)
{
	return pm_runtime_resume_and_get(sd->dev);
}

static int lc898229_close(struct v4l2_subdev *sd, struct v4l2_subdev_fh *fh)
{
	pm_runtime_put_sync(sd->dev);
	return 0;
}

static const struct v4l2_ctrl_ops lc898229_ctrl_ops = {
	.s_ctrl = lc898229_s_ctrl,
};

static const struct v4l2_subdev_internal_ops lc898229_internal_ops = {
	.open = lc898229_open,
	.close = lc898229_close,
};

static const struct v4l2_subdev_ops lc898229_ops = { };

static const struct regmap_config lc898229_regmap = {
	.reg_bits = 8,
	.val_bits = 8,
};

static int lc898229_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct lc898229 *vcm;
	u16 infinity, macro, start;
	u32 limits;
	int ret;

	/* The module stores macro followed by infinity, both little-endian. */
	ret = nvmem_cell_read_variable_le_u32(dev, "focus", &limits);
	if (ret)
		return dev_err_probe(dev, ret, "cannot read focus limits\n");
	macro = limits & 0xffff;
	infinity = limits >> 16;
	if (!infinity || infinity >= macro || macro > 1023)
		return dev_err_probe(dev, -ERANGE, "invalid focus limits\n");
	start = infinity + (macro - infinity) * 5 / 41;

	vcm = devm_kzalloc(dev, sizeof(*vcm), GFP_KERNEL);
	if (!vcm)
		return -ENOMEM;
	vcm->map = devm_regmap_init_i2c(client, &lc898229_regmap);
	if (IS_ERR(vcm->map))
		return PTR_ERR(vcm->map);
	vcm->supplies[0].supply = "vio";
	vcm->supplies[1].supply = "vdd";
	ret = devm_regulator_bulk_get(dev, ARRAY_SIZE(vcm->supplies), vcm->supplies);
	if (ret)
		return dev_err_probe(dev, ret, "cannot get lens supplies\n");

	v4l2_i2c_subdev_init(&vcm->sd, client, &lc898229_ops);
	vcm->sd.internal_ops = &lc898229_internal_ops;
	vcm->sd.flags |= V4L2_SUBDEV_FL_HAS_DEVNODE;
	vcm->sd.entity.function = MEDIA_ENT_F_LENS;
	v4l2_ctrl_handler_init(&vcm->ctrls, 1);
	vcm->focus = v4l2_ctrl_new_std(&vcm->ctrls, &lc898229_ctrl_ops,
				       V4L2_CID_FOCUS_ABSOLUTE, infinity,
				       macro, 1, start);
	ret = vcm->ctrls.error;
	if (ret)
		goto free_ctrls;
	vcm->sd.ctrl_handler = &vcm->ctrls;
	ret = media_entity_pads_init(&vcm->sd.entity, 0, NULL);
	if (ret)
		goto free_ctrls;

	pm_runtime_enable(dev);
	ret = v4l2_async_register_subdev(&vcm->sd);
	if (!ret)
		return 0;
	pm_runtime_disable(dev);
	media_entity_cleanup(&vcm->sd.entity);
free_ctrls:
	v4l2_ctrl_handler_free(&vcm->ctrls);
	return ret;
}

static void lc898229_remove(struct i2c_client *client)
{
	struct v4l2_subdev *sd = i2c_get_clientdata(client);
	struct device *dev = &client->dev;

	v4l2_async_unregister_subdev(sd);
	pm_runtime_disable(dev);
	if (!pm_runtime_status_suspended(dev))
		lc898229_suspend(dev);
	pm_runtime_set_suspended(dev);
	media_entity_cleanup(&sd->entity);
	v4l2_ctrl_handler_free(sd->ctrl_handler);
}

static const struct of_device_id lc898229_of_match[] = {
	{ .compatible = "onnn,lc898229" },
	{ }
};
MODULE_DEVICE_TABLE(of, lc898229_of_match);

static const struct dev_pm_ops lc898229_pm_ops = {
	SYSTEM_SLEEP_PM_OPS(pm_runtime_force_suspend, pm_runtime_force_resume)
	RUNTIME_PM_OPS(lc898229_suspend, lc898229_resume, NULL)
};

static struct i2c_driver lc898229_driver = {
	.driver = {
		.name = "lc898229",
		.of_match_table = lc898229_of_match,
		.pm = pm_ptr(&lc898229_pm_ops),
	},
	.probe = lc898229_probe,
	.remove = lc898229_remove,
};
module_i2c_driver(lc898229_driver);

MODULE_DESCRIPTION("ON Semiconductor LC898229 lens actuator");
MODULE_LICENSE("GPL");
