// SPDX-License-Identifier: GPL-2.0-only
/* MediaTek MT6885 CAMSYS main gates used by SENINF and CAMSV. */
#include <linux/clk-provider.h>
#include <linux/platform_device.h>
#include <dt-bindings/clock/mediatek,mt6885-cam.h>

#include "clk-gate.h"
#include "clk-mtk.h"

static const struct mtk_gate_regs cam_cg = {
	.sta_ofs = 0x0,
	.set_ofs = 0x4,
	.clr_ofs = 0x8,
};

#define GATE_CAM(_id, _name, _bit) \
	GATE_MTK(_id, _name, "cam_sel", &cam_cg, _bit, &mtk_clk_gate_ops_setclr)

static const struct mtk_gate cam_clks[] = {
	GATE_CAM(CLK_CAM_M_LARB14, "cam_larb14", 2),
	GATE_CAM(CLK_CAM_M_CAM, "cam_cam", 6),
	GATE_CAM(CLK_CAM_M_CAMTG, "cam_camtg", 7),
	GATE_CAM(CLK_CAM_M_SENINF, "cam_seninf", 8),
	GATE_CAM(CLK_CAM_M_CAMSV0, "cam_camsv0", 9),
};

static const struct mtk_clk_desc cam_desc = {
	.clks = cam_clks,
	.num_clks = ARRAY_SIZE(cam_clks),
	.need_runtime_pm = true,
};

static const struct of_device_id mt6885_cam_ids[] = {
	{ .compatible = "mediatek,mt6885-camsys", .data = &cam_desc },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6885_cam_ids);

static struct platform_driver mt6885_cam_driver = {
	.probe = mtk_clk_simple_probe,
	.remove = mtk_clk_simple_remove,
	.driver = {
		.name = "clk-mt6885-cam",
		.of_match_table = mt6885_cam_ids,
	},
};
module_platform_driver(mt6885_cam_driver);

MODULE_DESCRIPTION("MediaTek MT6885 camera clocks");
MODULE_LICENSE("GPL");
