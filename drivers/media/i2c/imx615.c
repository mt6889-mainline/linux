// SPDX-License-Identifier: GPL-2.0
/*
 * Sony IMX615, 24 MHz input and four CSI-2 data lanes.
 * Register settings from OPPO's MT6885 imx615mipiraw_Sensor.c.
 * V4L2 scaffolding based on the GalaxyCore GC02M1 driver.
 */

#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/pm_runtime.h>
#include <linux/regulator/consumer.h>
#include <media/v4l2-cci.h>
#include <media/v4l2-ctrls.h>
#include <media/v4l2-fwnode.h>
#include <media/v4l2-subdev.h>

#define IMX615_REG_CHIP_ID		CCI_REG16(0x0016)
#define IMX615_CHIP_ID			0x0615
#define IMX615_REG_VTS			CCI_REG16(0x0340)
#define IMX615_REG_EXPOSURE		CCI_REG16(0x0202)
#define IMX615_REG_GAIN			CCI_REG16(0x0204)
#define IMX615_REG_STREAM		CCI_REG8(0x0100)
#define IMX615_STREAM_ON		1
#define IMX615_STREAM_OFF		0

#define IMX615_XCLK_FREQ		24000000
#define IMX615_PIXEL_RATE		597600000ULL
#define IMX615_WIDTH			3280
#define IMX615_HEIGHT			2464
#define IMX615_HTS			3768
#define IMX615_VTS_MIN			2642
#define IMX615_VTS_DEF			5284
#define IMX615_VTS_MAX			65535
#define IMX615_EXPOSURE_MIN		16
#define IMX615_EXPOSURE_MARGIN		48
#define IMX615_GAIN_MIN			0
#define IMX615_GAIN_MAX			960
#define IMX615_GAIN_DEFAULT		0

static const char * const imx615_supply_names[] = {
	"avdd", "dvdd", "dovdd",
};

/* 24 MHz * 1123 / 19, DDR. */
static const s64 imx615_link_freqs[] = { 709263158 };

static const struct cci_reg_sequence imx615_init_regs[] = {
	{ CCI_REG8(0x0100), 0x00 }, { CCI_REG8(0x0136), 0x18 },
	{ CCI_REG8(0x0137), 0x00 }, { CCI_REG8(0x3c7e), 0x02 },
	{ CCI_REG8(0x3c7f), 0x09 }, { CCI_REG8(0x0111), 0x02 },
	{ CCI_REG8(0x380c), 0x00 }, { CCI_REG8(0x3c00), 0x01 },
	{ CCI_REG8(0x3c01), 0x00 }, { CCI_REG8(0x3c02), 0x00 },
	{ CCI_REG8(0x3c03), 0x03 }, { CCI_REG8(0x3c04), 0xff },
	{ CCI_REG8(0x3c05), 0x01 }, { CCI_REG8(0x3c06), 0x00 },
	{ CCI_REG8(0x3c07), 0x00 }, { CCI_REG8(0x3c08), 0x03 },
	{ CCI_REG8(0x3c09), 0xff }, { CCI_REG8(0x3c0a), 0x00 },
	{ CCI_REG8(0x3c0b), 0x00 }, { CCI_REG8(0x3c0c), 0x10 },
	{ CCI_REG8(0x3c0d), 0x10 }, { CCI_REG8(0x3c0e), 0x10 },
	{ CCI_REG8(0x3c0f), 0x10 }, { CCI_REG8(0x3c10), 0x10 },
	{ CCI_REG8(0x3c11), 0x20 }, { CCI_REG8(0x3c15), 0x00 },
	{ CCI_REG8(0x3c16), 0x00 }, { CCI_REG8(0x3c17), 0x00 },
	{ CCI_REG8(0x3c18), 0x00 }, { CCI_REG8(0x3c19), 0x01 },
	{ CCI_REG8(0x3c1a), 0x00 }, { CCI_REG8(0x3c1b), 0x01 },
	{ CCI_REG8(0x3c1c), 0x00 }, { CCI_REG8(0x3c1d), 0x01 },
	{ CCI_REG8(0x3c1e), 0x00 }, { CCI_REG8(0x3c1f), 0x00 },
	{ CCI_REG8(0x3f89), 0x01 }, { CCI_REG8(0x3f8f), 0x01 },
	{ CCI_REG8(0x53b9), 0x01 }, { CCI_REG8(0x62c4), 0x04 },
	{ CCI_REG8(0x658f), 0x07 }, { CCI_REG8(0x6590), 0x05 },
	{ CCI_REG8(0x6591), 0x07 }, { CCI_REG8(0x6592), 0x05 },
	{ CCI_REG8(0x6593), 0x07 }, { CCI_REG8(0x6594), 0x05 },
	{ CCI_REG8(0x6595), 0x07 }, { CCI_REG8(0x6596), 0x05 },
	{ CCI_REG8(0x6597), 0x05 }, { CCI_REG8(0x6598), 0x05 },
	{ CCI_REG8(0x6599), 0x05 }, { CCI_REG8(0x659a), 0x05 },
	{ CCI_REG8(0x659b), 0x05 }, { CCI_REG8(0x659c), 0x05 },
	{ CCI_REG8(0x659d), 0x05 }, { CCI_REG8(0x659e), 0x07 },
	{ CCI_REG8(0x659f), 0x05 }, { CCI_REG8(0x65a0), 0x07 },
	{ CCI_REG8(0x65a1), 0x05 }, { CCI_REG8(0x65a2), 0x07 },
	{ CCI_REG8(0x65a3), 0x05 }, { CCI_REG8(0x65a4), 0x07 },
	{ CCI_REG8(0x65a5), 0x05 }, { CCI_REG8(0x65a6), 0x05 },
	{ CCI_REG8(0x65a7), 0x05 }, { CCI_REG8(0x65a8), 0x05 },
	{ CCI_REG8(0x65a9), 0x05 }, { CCI_REG8(0x65aa), 0x05 },
	{ CCI_REG8(0x65ab), 0x05 }, { CCI_REG8(0x65ac), 0x05 },
	{ CCI_REG8(0x65ad), 0x07 }, { CCI_REG8(0x65ae), 0x07 },
	{ CCI_REG8(0x65af), 0x07 }, { CCI_REG8(0x65b0), 0x05 },
	{ CCI_REG8(0x65b1), 0x05 }, { CCI_REG8(0x65b2), 0x05 },
	{ CCI_REG8(0x65b3), 0x05 }, { CCI_REG8(0x65b4), 0x07 },
	{ CCI_REG8(0x65b5), 0x07 }, { CCI_REG8(0x65b6), 0x07 },
	{ CCI_REG8(0x65b7), 0x07 }, { CCI_REG8(0x65b8), 0x05 },
	{ CCI_REG8(0x65b9), 0x05 }, { CCI_REG8(0x65ba), 0x05 },
	{ CCI_REG8(0x65bb), 0x05 }, { CCI_REG8(0x65bc), 0x05 },
	{ CCI_REG8(0x65bd), 0x05 }, { CCI_REG8(0x65be), 0x05 },
	{ CCI_REG8(0x65bf), 0x05 }, { CCI_REG8(0x65c0), 0x05 },
	{ CCI_REG8(0x65c1), 0x05 }, { CCI_REG8(0x65c2), 0x05 },
	{ CCI_REG8(0x65c3), 0x05 }, { CCI_REG8(0x65c4), 0x05 },
	{ CCI_REG8(0x65c5), 0x05 }, { CCI_REG8(0x6e1c), 0x00 },
	{ CCI_REG8(0x6e1d), 0x00 }, { CCI_REG8(0x6e25), 0x00 },
	{ CCI_REG8(0x6e38), 0x03 }, { CCI_REG8(0x895c), 0x01 },
	{ CCI_REG8(0x895d), 0x00 }, { CCI_REG8(0x8966), 0x00 },
	{ CCI_REG8(0x8967), 0x4e }, { CCI_REG8(0x896a), 0x00 },
	{ CCI_REG8(0x896b), 0x24 }, { CCI_REG8(0x896f), 0x34 },
	{ CCI_REG8(0x8976), 0x00 }, { CCI_REG8(0x8977), 0x00 },
	{ CCI_REG8(0x9004), 0x15 }, { CCI_REG8(0x9200), 0xb7 },
	{ CCI_REG8(0x9201), 0x34 }, { CCI_REG8(0x9202), 0xb7 },
	{ CCI_REG8(0x9203), 0x36 }, { CCI_REG8(0x9204), 0xb7 },
	{ CCI_REG8(0x9205), 0x37 }, { CCI_REG8(0x9206), 0xb7 },
	{ CCI_REG8(0x9207), 0x38 }, { CCI_REG8(0x9208), 0xb7 },
	{ CCI_REG8(0x9209), 0x39 }, { CCI_REG8(0x920a), 0xb7 },
	{ CCI_REG8(0x920b), 0x3a }, { CCI_REG8(0x920c), 0xb7 },
	{ CCI_REG8(0x920d), 0x3c }, { CCI_REG8(0x920e), 0xb7 },
	{ CCI_REG8(0x920f), 0x3d }, { CCI_REG8(0x9210), 0xb7 },
	{ CCI_REG8(0x9211), 0x3e }, { CCI_REG8(0x9212), 0xb7 },
	{ CCI_REG8(0x9213), 0x3f }, { CCI_REG8(0x9214), 0xf6 },
	{ CCI_REG8(0x9215), 0x13 }, { CCI_REG8(0x9216), 0xf6 },
	{ CCI_REG8(0x9217), 0x34 }, { CCI_REG8(0x9218), 0xf4 },
	{ CCI_REG8(0x9219), 0xa7 }, { CCI_REG8(0x921a), 0xf4 },
	{ CCI_REG8(0x921b), 0xaa }, { CCI_REG8(0x921c), 0xf4 },
	{ CCI_REG8(0x921d), 0xad }, { CCI_REG8(0x921e), 0xf4 },
	{ CCI_REG8(0x921f), 0xb0 }, { CCI_REG8(0x9220), 0xf4 },
	{ CCI_REG8(0x9221), 0xb3 }, { CCI_REG8(0x9222), 0x85 },
	{ CCI_REG8(0x9223), 0x77 }, { CCI_REG8(0x9224), 0xc4 },
	{ CCI_REG8(0x9225), 0x4b }, { CCI_REG8(0x9226), 0xc4 },
	{ CCI_REG8(0x9227), 0x4c }, { CCI_REG8(0x9228), 0xc4 },
	{ CCI_REG8(0x9229), 0x4d }, { CCI_REG8(0x922a), 0xf5 },
	{ CCI_REG8(0x922b), 0x5e }, { CCI_REG8(0x922c), 0xf5 },
	{ CCI_REG8(0x922d), 0x5f }, { CCI_REG8(0x922e), 0xf5 },
	{ CCI_REG8(0x922f), 0x64 }, { CCI_REG8(0x9230), 0xf5 },
	{ CCI_REG8(0x9231), 0x65 }, { CCI_REG8(0x9232), 0xf5 },
	{ CCI_REG8(0x9233), 0x6a }, { CCI_REG8(0x9234), 0xf5 },
	{ CCI_REG8(0x9235), 0x6b }, { CCI_REG8(0x9236), 0xf5 },
	{ CCI_REG8(0x9237), 0x70 }, { CCI_REG8(0x9238), 0xf5 },
	{ CCI_REG8(0x9239), 0x71 }, { CCI_REG8(0x923a), 0xf5 },
	{ CCI_REG8(0x923b), 0x76 }, { CCI_REG8(0x923c), 0xf5 },
	{ CCI_REG8(0x923d), 0x77 }, { CCI_REG8(0x9810), 0x14 },
	{ CCI_REG8(0x9814), 0x14 }, { CCI_REG8(0xc020), 0x00 },
	{ CCI_REG8(0xc026), 0x00 }, { CCI_REG8(0xc027), 0x00 },
	{ CCI_REG8(0xc448), 0x01 }, { CCI_REG8(0xc44f), 0x01 },
	{ CCI_REG8(0xc450), 0x00 }, { CCI_REG8(0xc451), 0x00 },
	{ CCI_REG8(0xc452), 0x01 }, { CCI_REG8(0xc455), 0x00 },
	{ CCI_REG8(0xe206), 0x35 }, { CCI_REG8(0xe226), 0x33 },
	{ CCI_REG8(0xe266), 0x34 }, { CCI_REG8(0xe2a6), 0x31 },
	{ CCI_REG8(0xe2c6), 0x37 }, { CCI_REG8(0xe2e6), 0x32 },
	{ CCI_REG8(0x88d6), 0x60 }, { CCI_REG8(0x9852), 0x00 },
	{ CCI_REG8(0xa569), 0x06 }, { CCI_REG8(0xa56a), 0x13 },
	{ CCI_REG8(0xa56b), 0x13 }, { CCI_REG8(0xa56c), 0x01 },
	{ CCI_REG8(0xa678), 0x00 }, { CCI_REG8(0xa679), 0x20 },
	{ CCI_REG8(0xa812), 0x00 }, { CCI_REG8(0xa813), 0x3f },
	{ CCI_REG8(0xa814), 0x3f }, { CCI_REG8(0xa830), 0x68 },
	{ CCI_REG8(0xa831), 0x56 }, { CCI_REG8(0xa832), 0x2b },
	{ CCI_REG8(0xa833), 0x55 }, { CCI_REG8(0xa834), 0x55 },
	{ CCI_REG8(0xa835), 0x16 }, { CCI_REG8(0xa837), 0x51 },
	{ CCI_REG8(0xa838), 0x34 }, { CCI_REG8(0xa854), 0x4f },
	{ CCI_REG8(0xa855), 0x48 }, { CCI_REG8(0xa856), 0x45 },
	{ CCI_REG8(0xa857), 0x02 }, { CCI_REG8(0xa85a), 0x23 },
	{ CCI_REG8(0xa85b), 0x16 }, { CCI_REG8(0xa85c), 0x12 },
	{ CCI_REG8(0xa85d), 0x02 }, { CCI_REG8(0xaa55), 0x00 },
	{ CCI_REG8(0xaa56), 0x01 }, { CCI_REG8(0xaa57), 0x30 },
	{ CCI_REG8(0xaa58), 0x01 }, { CCI_REG8(0xaa59), 0x30 },
	{ CCI_REG8(0xac72), 0x01 }, { CCI_REG8(0xac73), 0x26 },
	{ CCI_REG8(0xac74), 0x01 }, { CCI_REG8(0xac75), 0x26 },
	{ CCI_REG8(0xac76), 0x00 }, { CCI_REG8(0xac77), 0xc4 },
	{ CCI_REG8(0xae09), 0xff }, { CCI_REG8(0xae0a), 0xff },
	{ CCI_REG8(0xae12), 0x58 }, { CCI_REG8(0xae13), 0x58 },
	{ CCI_REG8(0xae15), 0x10 }, { CCI_REG8(0xae16), 0x10 },
	{ CCI_REG8(0xaf05), 0x48 }, { CCI_REG8(0xb069), 0x02 },
	{ CCI_REG8(0xea4b), 0x00 }, { CCI_REG8(0xea4c), 0x00 },
	{ CCI_REG8(0xea4d), 0x00 }, { CCI_REG8(0xea4e), 0x00 },
	{ CCI_REG8(0xbcf1), 0x00 },
	/* 2x2 binning, 3280x2464 RAW10 */
	{ CCI_REG8(0x0112), 0x0a }, { CCI_REG8(0x0113), 0x0a },
	{ CCI_REG8(0x0114), 0x03 }, { CCI_REG8(0x0342), 0x0e },
	{ CCI_REG8(0x0343), 0xb8 }, { CCI_REG8(0x0340), 0x0a },
	{ CCI_REG8(0x0341), 0x52 }, { CCI_REG8(0x0344), 0x00 },
	{ CCI_REG8(0x0345), 0x00 }, { CCI_REG8(0x0346), 0x00 },
	{ CCI_REG8(0x0347), 0x00 }, { CCI_REG8(0x0348), 0x19 },
	{ CCI_REG8(0x0349), 0x9f }, { CCI_REG8(0x034a), 0x13 },
	{ CCI_REG8(0x034b), 0x3f }, { CCI_REG8(0x0900), 0x01 },
	{ CCI_REG8(0x0901), 0x22 }, { CCI_REG8(0x0902), 0x08 },
	{ CCI_REG8(0x3246), 0x81 }, { CCI_REG8(0x3247), 0x81 },
	{ CCI_REG8(0x0401), 0x00 }, { CCI_REG8(0x0404), 0x00 },
	{ CCI_REG8(0x0405), 0x10 }, { CCI_REG8(0x0408), 0x00 },
	{ CCI_REG8(0x0409), 0x00 }, { CCI_REG8(0x040a), 0x00 },
	{ CCI_REG8(0x040b), 0x00 }, { CCI_REG8(0x040c), 0x0c },
	{ CCI_REG8(0x040d), 0xd0 }, { CCI_REG8(0x040e), 0x09 },
	{ CCI_REG8(0x040f), 0xa0 }, { CCI_REG8(0x034c), 0x0c },
	{ CCI_REG8(0x034d), 0xd0 }, { CCI_REG8(0x034e), 0x09 },
	{ CCI_REG8(0x034f), 0xa0 }, { CCI_REG8(0x0301), 0x05 },
	{ CCI_REG8(0x0303), 0x02 }, { CCI_REG8(0x0305), 0x04 },
	{ CCI_REG8(0x0306), 0x00 }, { CCI_REG8(0x0307), 0xf9 },
	{ CCI_REG8(0x030b), 0x01 }, { CCI_REG8(0x030d), 0x13 },
	{ CCI_REG8(0x030e), 0x04 }, { CCI_REG8(0x030f), 0x63 },
	{ CCI_REG8(0x0310), 0x01 }, { CCI_REG8(0x3620), 0x00 },
	{ CCI_REG8(0x3621), 0x00 }, { CCI_REG8(0x3c12), 0x56 },
	{ CCI_REG8(0x3c13), 0x52 }, { CCI_REG8(0x3c14), 0x3e },
	{ CCI_REG8(0x3f0c), 0x00 }, { CCI_REG8(0x3f14), 0x01 },
	{ CCI_REG8(0x3f80), 0x00 }, { CCI_REG8(0x3f81), 0xa0 },
	{ CCI_REG8(0x3f8c), 0x00 }, { CCI_REG8(0x3f8d), 0x00 },
	{ CCI_REG8(0x3ffc), 0x00 }, { CCI_REG8(0x3ffd), 0x1e },
	{ CCI_REG8(0x3ffe), 0x00 }, { CCI_REG8(0x3fff), 0xdc },
	{ CCI_REG8(0x0202), 0x0a }, { CCI_REG8(0x0203), 0x22 },
	{ CCI_REG8(0x0204), 0x00 }, { CCI_REG8(0x0205), 0x70 },
	{ CCI_REG8(0x020e), 0x01 }, { CCI_REG8(0x020f), 0x00 },
	{ CCI_REG8(0x0210), 0x01 }, { CCI_REG8(0x0211), 0x00 },
	{ CCI_REG8(0x0212), 0x01 }, { CCI_REG8(0x0213), 0x00 },
	{ CCI_REG8(0x0214), 0x01 }, { CCI_REG8(0x0215), 0x00 },
};

struct imx615 {
	struct device *dev;
	struct regmap *regmap;
	struct clk *xclk;
	struct gpio_desc *reset_gpio;
	struct regulator_bulk_data supplies[ARRAY_SIZE(imx615_supply_names)];

	struct v4l2_subdev sd;
	struct media_pad pad;
	struct v4l2_ctrl_handler ctrl_handler;
	struct v4l2_ctrl *vblank;
	struct v4l2_ctrl *exposure;
	struct v4l2_ctrl *gain;
};

static inline struct imx615 *to_imx615(struct v4l2_subdev *sd)
{
	return container_of(sd, struct imx615, sd);
}

static int imx615_set_ctrl(struct v4l2_ctrl *ctrl)
{
	struct imx615 *imx615 = container_of(ctrl->handler, struct imx615,
					     ctrl_handler);
	int ret = 0;

	if (ctrl->id == V4L2_CID_VBLANK) {
		s64 exp_max = IMX615_HEIGHT + ctrl->val - IMX615_EXPOSURE_MARGIN;

		ret = __v4l2_ctrl_modify_range(imx615->exposure,
					       IMX615_EXPOSURE_MIN, exp_max, 1,
					       min_t(s64, imx615->exposure->val, exp_max));
		if (ret)
			return ret;
	}

	if (pm_runtime_get_if_in_use(imx615->dev) <= 0)
		return 0;

	switch (ctrl->id) {
	case V4L2_CID_VBLANK:
		cci_write(imx615->regmap, IMX615_REG_VTS,
			  IMX615_HEIGHT + ctrl->val, &ret);
		break;
	case V4L2_CID_EXPOSURE:
		cci_write(imx615->regmap, IMX615_REG_EXPOSURE, ctrl->val, &ret);
		break;
	case V4L2_CID_ANALOGUE_GAIN:
		cci_write(imx615->regmap, IMX615_REG_GAIN, ctrl->val, &ret);
		break;
	default:
		ret = -EINVAL;
		break;
	}

	pm_runtime_put(imx615->dev);
	return ret;
}

static const struct v4l2_ctrl_ops imx615_ctrl_ops = {
	.s_ctrl = imx615_set_ctrl,
};

static int imx615_enum_mbus_code(struct v4l2_subdev *sd,
				 struct v4l2_subdev_state *state,
				 struct v4l2_subdev_mbus_code_enum *code)
{
	if (code->index > 0)
		return -EINVAL;
	code->code = MEDIA_BUS_FMT_SRGGB10_1X10;
	return 0;
}

static int imx615_enum_frame_size(struct v4l2_subdev *sd,
				  struct v4l2_subdev_state *state,
				  struct v4l2_subdev_frame_size_enum *fse)
{
	if (fse->index > 0 || fse->code != MEDIA_BUS_FMT_SRGGB10_1X10)
		return -EINVAL;
	fse->min_width = IMX615_WIDTH;
	fse->max_width = IMX615_WIDTH;
	fse->min_height = IMX615_HEIGHT;
	fse->max_height = IMX615_HEIGHT;
	return 0;
}

static int imx615_set_fmt(struct v4l2_subdev *sd,
			  const struct v4l2_subdev_client_info *ci,
			  struct v4l2_subdev_state *state,
			  struct v4l2_subdev_format *fmt)
{
	fmt->format.width = IMX615_WIDTH;
	fmt->format.height = IMX615_HEIGHT;
	fmt->format.code = MEDIA_BUS_FMT_SRGGB10_1X10;
	fmt->format.field = V4L2_FIELD_NONE;
	fmt->format.colorspace = V4L2_COLORSPACE_RAW;

	*v4l2_subdev_state_get_format(state, fmt->pad) = fmt->format;
	return 0;
}

static int imx615_init_state(struct v4l2_subdev *sd,
			     struct v4l2_subdev_state *state)
{
	struct v4l2_subdev_format fmt = {
		.which = V4L2_SUBDEV_FORMAT_TRY,
		.format = {
			.width = IMX615_WIDTH,
			.height = IMX615_HEIGHT,
			.code = MEDIA_BUS_FMT_SRGGB10_1X10,
			.field = V4L2_FIELD_NONE,
			.colorspace = V4L2_COLORSPACE_RAW,
		},
	};

	*v4l2_subdev_state_get_format(state, 0) = fmt.format;
	return 0;
}

static int imx615_enable_streams(struct v4l2_subdev *sd,
				 struct v4l2_subdev_state *state,
				 u32 pad, u64 streams_mask)
{
	struct imx615 *imx615 = to_imx615(sd);
	int ret;

	ret = pm_runtime_resume_and_get(imx615->dev);
	if (ret < 0)
		return ret;

	ret = cci_multi_reg_write(imx615->regmap, imx615_init_regs,
				  ARRAY_SIZE(imx615_init_regs), NULL);
	if (ret)
		goto err_pm;

	ret = __v4l2_ctrl_handler_setup(&imx615->ctrl_handler);
	if (ret)
		goto err_pm;

	cci_write(imx615->regmap, IMX615_REG_STREAM, IMX615_STREAM_ON, &ret);
	if (ret)
		goto err_pm;

	return 0;

err_pm:
	pm_runtime_put(imx615->dev);
	return ret;
}

static int imx615_disable_streams(struct v4l2_subdev *sd,
				  struct v4l2_subdev_state *state,
				  u32 pad, u64 streams_mask)
{
	struct imx615 *imx615 = to_imx615(sd);
	int ret = 0;

	cci_write(imx615->regmap, IMX615_REG_STREAM, IMX615_STREAM_OFF, &ret);
	pm_runtime_put(imx615->dev);
	return ret;
}

static const struct v4l2_subdev_video_ops imx615_video_ops = {
	.s_stream = v4l2_subdev_s_stream_helper,
};

static const struct v4l2_subdev_pad_ops imx615_pad_ops = {
	.enum_mbus_code = imx615_enum_mbus_code,
	.enum_frame_size = imx615_enum_frame_size,
	.get_fmt = v4l2_subdev_get_fmt,
	.set_fmt = imx615_set_fmt,
	.enable_streams = imx615_enable_streams,
	.disable_streams = imx615_disable_streams,
};

static const struct v4l2_subdev_ops imx615_subdev_ops = {
	.video = &imx615_video_ops,
	.pad = &imx615_pad_ops,
};

static const struct v4l2_subdev_internal_ops imx615_internal_ops = {
	.init_state = imx615_init_state,
};

static int imx615_power_on(struct device *dev)
{
	struct imx615 *sensor = to_imx615(dev_get_drvdata(dev));
	int i, ret;

	gpiod_set_value_cansleep(sensor->reset_gpio, 1);
	usleep_range(1000, 1500);
	for (i = 0; i < ARRAY_SIZE(sensor->supplies); i++) {
		ret = regulator_enable(sensor->supplies[i].consumer);
		if (ret)
			goto disable;
	}
	usleep_range(1000, 1500);
	ret = clk_prepare_enable(sensor->xclk);
	if (ret)
		goto disable;
	usleep_range(1000, 1500);
	gpiod_set_value_cansleep(sensor->reset_gpio, 0);
	usleep_range(10000, 12000);
	return 0;

disable:
	while (i--)
		regulator_disable(sensor->supplies[i].consumer);
	return ret;
}

static int imx615_power_off(struct device *dev)
{
	struct imx615 *sensor = to_imx615(dev_get_drvdata(dev));
	int i;

	gpiod_set_value_cansleep(sensor->reset_gpio, 1);
	clk_disable_unprepare(sensor->xclk);
	for (i = ARRAY_SIZE(sensor->supplies) - 1; i >= 0; i--)
		regulator_disable(sensor->supplies[i].consumer);
	return 0;
}

static int imx615_identify(struct imx615 *sensor)
{
	u64 id;
	int ret;

	ret = cci_read(sensor->regmap, IMX615_REG_CHIP_ID, &id, NULL);
	if (ret)
		return dev_err_probe(sensor->dev, ret, "cannot read sensor ID\n");
	if (id != IMX615_CHIP_ID)
		return dev_err_probe(sensor->dev, -ENODEV, "unexpected ID %04llx\n", id);
	return 0;
}

static int imx615_init_controls(struct imx615 *imx615)
{
	struct v4l2_fwnode_device_properties props;
	struct v4l2_ctrl_handler *hdl = &imx615->ctrl_handler;
	struct v4l2_ctrl *link_freq, *hblank;
	s64 hb = IMX615_HTS - IMX615_WIDTH;
	int ret;

	ret = v4l2_fwnode_device_parse(imx615->dev, &props);
	if (ret)
		return ret;

	v4l2_ctrl_handler_init(hdl, 8);
	v4l2_ctrl_new_fwnode_properties(hdl, &imx615_ctrl_ops, &props);

	link_freq = v4l2_ctrl_new_int_menu(hdl, &imx615_ctrl_ops,
					   V4L2_CID_LINK_FREQ,
					   ARRAY_SIZE(imx615_link_freqs) - 1,
					   0, imx615_link_freqs);
	if (link_freq)
		link_freq->flags |= V4L2_CTRL_FLAG_READ_ONLY;

	v4l2_ctrl_new_std(hdl, &imx615_ctrl_ops, V4L2_CID_PIXEL_RATE,
			  IMX615_PIXEL_RATE, IMX615_PIXEL_RATE, 1,
			  IMX615_PIXEL_RATE);

	hblank = v4l2_ctrl_new_std(hdl, &imx615_ctrl_ops,
				   V4L2_CID_HBLANK, hb, hb, 1, hb);
	if (hblank)
		hblank->flags |= V4L2_CTRL_FLAG_READ_ONLY;

	imx615->vblank = v4l2_ctrl_new_std(hdl, &imx615_ctrl_ops,
					   V4L2_CID_VBLANK,
					   IMX615_VTS_MIN - IMX615_HEIGHT,
					   IMX615_VTS_MAX - IMX615_HEIGHT,
					   1, IMX615_VTS_DEF - IMX615_HEIGHT);

	imx615->exposure = v4l2_ctrl_new_std(hdl, &imx615_ctrl_ops,
					     V4L2_CID_EXPOSURE,
					     IMX615_EXPOSURE_MIN,
					     IMX615_VTS_DEF - IMX615_EXPOSURE_MARGIN,
					     1, 600);

	imx615->gain = v4l2_ctrl_new_std(hdl, &imx615_ctrl_ops,
					 V4L2_CID_ANALOGUE_GAIN,
					 IMX615_GAIN_MIN, IMX615_GAIN_MAX,
					 1, IMX615_GAIN_DEFAULT);

	if (hdl->error) {
		ret = hdl->error;
		v4l2_ctrl_handler_free(hdl);
		return ret;
	}

	imx615->sd.ctrl_handler = hdl;
	return 0;
}

static int imx615_probe(struct i2c_client *client)
{
	struct imx615 *imx615;
	unsigned int i;
	int ret;

	imx615 = devm_kzalloc(&client->dev, sizeof(*imx615), GFP_KERNEL);
	if (!imx615)
		return -ENOMEM;

	imx615->dev = &client->dev;

	imx615->xclk = devm_v4l2_sensor_clk_get(imx615->dev, NULL);
	if (IS_ERR(imx615->xclk))
		return dev_err_probe(imx615->dev, PTR_ERR(imx615->xclk),
				     "failed to get xclk\n");

	if (clk_get_rate(imx615->xclk) != IMX615_XCLK_FREQ)
		return dev_err_probe(imx615->dev, -EINVAL,
				     "unsupported xclk rate %lu\n",
				     clk_get_rate(imx615->xclk));

	for (i = 0; i < ARRAY_SIZE(imx615_supply_names); i++)
		imx615->supplies[i].supply = imx615_supply_names[i];

	ret = devm_regulator_bulk_get(imx615->dev, ARRAY_SIZE(imx615_supply_names),
				      imx615->supplies);
	if (ret)
		return dev_err_probe(imx615->dev, ret, "failed to get regulators\n");

	imx615->reset_gpio = devm_gpiod_get_optional(imx615->dev, "reset",
						     GPIOD_OUT_HIGH);
	if (IS_ERR(imx615->reset_gpio))
		return dev_err_probe(imx615->dev, PTR_ERR(imx615->reset_gpio),
				     "failed to get reset gpio\n");

	v4l2_i2c_subdev_init(&imx615->sd, client, &imx615_subdev_ops);

	imx615->regmap = devm_cci_regmap_init_i2c(client, 16);
	if (IS_ERR(imx615->regmap))
		return dev_err_probe(imx615->dev, PTR_ERR(imx615->regmap),
				     "failed to init cci regmap\n");

	ret = imx615_power_on(imx615->dev);
	if (ret)
		return ret;

	ret = imx615_identify(imx615);
	if (ret)
		goto err_power_off;

	ret = imx615_init_controls(imx615);
	if (ret)
		goto err_power_off;

	imx615->sd.internal_ops = &imx615_internal_ops;
	imx615->sd.flags |= V4L2_SUBDEV_FL_HAS_DEVNODE;
	imx615->sd.entity.function = MEDIA_ENT_F_CAM_SENSOR;
	imx615->pad.flags = MEDIA_PAD_FL_SOURCE;

	ret = media_entity_pads_init(&imx615->sd.entity, 1, &imx615->pad);
	if (ret)
		goto err_ctrl;

	imx615->sd.state_lock = imx615->ctrl_handler.lock;
	ret = v4l2_subdev_init_finalize(&imx615->sd);
	if (ret)
		goto err_entity;

	pm_runtime_set_active(imx615->dev);
	pm_runtime_enable(imx615->dev);

	ret = v4l2_async_register_subdev_sensor(&imx615->sd);
	if (ret)
		goto err_pm;

	pm_runtime_idle(imx615->dev);
	return 0;

err_pm:
	pm_runtime_disable(imx615->dev);
	pm_runtime_set_suspended(imx615->dev);
	v4l2_subdev_cleanup(&imx615->sd);
err_entity:
	media_entity_cleanup(&imx615->sd.entity);
err_ctrl:
	v4l2_ctrl_handler_free(&imx615->ctrl_handler);
err_power_off:
	imx615_power_off(imx615->dev);
	return ret;
}

static void imx615_remove(struct i2c_client *client)
{
	struct v4l2_subdev *sd = i2c_get_clientdata(client);
	struct imx615 *imx615 = to_imx615(sd);

	v4l2_async_unregister_subdev(sd);
	v4l2_subdev_cleanup(sd);
	media_entity_cleanup(&sd->entity);
	v4l2_ctrl_handler_free(&imx615->ctrl_handler);

	pm_runtime_disable(&client->dev);
	if (!pm_runtime_status_suspended(&client->dev))
		imx615_power_off(&client->dev);
	pm_runtime_set_suspended(&client->dev);
}

static const struct of_device_id imx615_of_match[] = {
	{ .compatible = "sony,imx615" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, imx615_of_match);

static DEFINE_RUNTIME_DEV_PM_OPS(imx615_pm_ops, imx615_power_off,
				 imx615_power_on, NULL);

static struct i2c_driver imx615_i2c_driver = {
	.driver = {
		.name = "imx615",
		.of_match_table = imx615_of_match,
		.pm = pm_ptr(&imx615_pm_ops),
	},
	.probe = imx615_probe,
	.remove = imx615_remove,
};
module_i2c_driver(imx615_i2c_driver);

MODULE_DESCRIPTION("Sony IMX615 image sensor driver");
MODULE_LICENSE("GPL");
