// SPDX-License-Identifier: GPL-2.0-only
/*
 * MediaTek MT6885 EMI topology, based on the MT6873 family provider.
 * Copyright (c) 2020 MediaTek Inc.
 */
#include <linux/interconnect-provider.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <dt-bindings/interconnect/mediatek,mt6885.h>

#include "icc-emi.h"

#define MT6885_NODE(_name, _id, _next) \
	static struct mtk_icc_node _name = { \
		.name = #_name, .id = MT6885_##_id, \
		.num_links = 1, .links = { MT6885_##_next }, \
	}

static struct mtk_icc_node ddr_emi = {
	.name = "ddr_emi",
	.id = MT6885_SLAVE_DDR_EMI,
	.ep = MTK_EMI_EP_COMBINED,
};

MT6885_NODE(mcusys, MASTER_MCUSYS, SLAVE_DDR_EMI);
MT6885_NODE(mcu_port_0, MASTER_MCU_0, SLAVE_DDR_EMI);
MT6885_NODE(mcu_port_1, MASTER_MCU_1, SLAVE_DDR_EMI);
MT6885_NODE(mcu_port_2, MASTER_MCU_2, SLAVE_DDR_EMI);
MT6885_NODE(mcu_port_3, MASTER_MCU_3, SLAVE_DDR_EMI);
MT6885_NODE(mcu_port_4, MASTER_MCU_4, SLAVE_DDR_EMI);
MT6885_NODE(gpu, MASTER_GPUSYS, SLAVE_DDR_EMI);
MT6885_NODE(mmsys, MASTER_MMSYS, SLAVE_DDR_EMI);
MT6885_NODE(mm_vpu, MASTER_MM_VPU, MASTER_MMSYS);
MT6885_NODE(mm_disp, MASTER_MM_DISP, MASTER_MMSYS);
MT6885_NODE(mm_vdec, MASTER_MM_VDEC, MASTER_MMSYS);
MT6885_NODE(mm_venc, MASTER_MM_VENC, MASTER_MMSYS);
MT6885_NODE(mm_cam, MASTER_MM_CAM, MASTER_MMSYS);
MT6885_NODE(mm_img, MASTER_MM_IMG, MASTER_MMSYS);
MT6885_NODE(mm_mdp, MASTER_MM_MDP, MASTER_MMSYS);
MT6885_NODE(vpusys, MASTER_VPUSYS, SLAVE_DDR_EMI);
MT6885_NODE(vpu_port_0, MASTER_VPU_0, MASTER_VPUSYS);
MT6885_NODE(vpu_port_1, MASTER_VPU_1, MASTER_VPUSYS);
MT6885_NODE(mdlasys, MASTER_MDLASYS, SLAVE_DDR_EMI);
MT6885_NODE(mdla_port_0, MASTER_MDLA_0, MASTER_MDLASYS);
MT6885_NODE(ufs, MASTER_UFS, SLAVE_DDR_EMI);
MT6885_NODE(pcie, MASTER_PCIE, SLAVE_DDR_EMI);
MT6885_NODE(usb, MASTER_USB, SLAVE_DDR_EMI);
MT6885_NODE(dbgif, MASTER_DBGIF, SLAVE_DDR_EMI);

static struct mtk_icc_node hrt_ddr_emi = {
	.name = "hrt_ddr_emi",
	.id = MT6885_SLAVE_HRT_DDR_EMI,
	.ep = 2,
};

MT6885_NODE(hrt_mmsys, MASTER_HRT_MMSYS, SLAVE_HRT_DDR_EMI);
MT6885_NODE(hrt_mm_disp, MASTER_HRT_MM_DISP, MASTER_HRT_MMSYS);
MT6885_NODE(hrt_mm_vdec, MASTER_HRT_MM_VDEC, MASTER_HRT_MMSYS);
MT6885_NODE(hrt_mm_venc, MASTER_HRT_MM_VENC, MASTER_HRT_MMSYS);
MT6885_NODE(hrt_mm_cam, MASTER_HRT_MM_CAM, MASTER_HRT_MMSYS);
MT6885_NODE(hrt_mm_img, MASTER_HRT_MM_IMG, MASTER_HRT_MMSYS);
MT6885_NODE(hrt_mm_mdp, MASTER_HRT_MM_MDP, MASTER_HRT_MMSYS);
MT6885_NODE(hrt_dbgif, MASTER_HRT_DBGIF, SLAVE_HRT_DDR_EMI);
MT6885_NODE(wifi, MASTER_WIFI, SLAVE_DDR_EMI);
MT6885_NODE(bt, MASTER_BT, SLAVE_DDR_EMI);
MT6885_NODE(netsys, MASTER_NETSYS, SLAVE_DDR_EMI);
MT6885_NODE(hrt_adsp, MASTER_HRT_ADSP, SLAVE_HRT_DDR_EMI);
MT6885_NODE(ise, MASTER_ISE, SLAVE_DDR_EMI);

static struct mtk_icc_node *mt6885_nodes[] = {
	[MT6885_SLAVE_DDR_EMI] = &ddr_emi,
	[MT6885_MASTER_MCUSYS] = &mcusys,
	[MT6885_MASTER_MCU_0] = &mcu_port_0,
	[MT6885_MASTER_MCU_1] = &mcu_port_1,
	[MT6885_MASTER_MCU_2] = &mcu_port_2,
	[MT6885_MASTER_MCU_3] = &mcu_port_3,
	[MT6885_MASTER_MCU_4] = &mcu_port_4,
	[MT6885_MASTER_GPUSYS] = &gpu,
	[MT6885_MASTER_MMSYS] = &mmsys,
	[MT6885_MASTER_MM_VPU] = &mm_vpu,
	[MT6885_MASTER_MM_DISP] = &mm_disp,
	[MT6885_MASTER_MM_VDEC] = &mm_vdec,
	[MT6885_MASTER_MM_VENC] = &mm_venc,
	[MT6885_MASTER_MM_CAM] = &mm_cam,
	[MT6885_MASTER_MM_IMG] = &mm_img,
	[MT6885_MASTER_MM_MDP] = &mm_mdp,
	[MT6885_MASTER_VPUSYS] = &vpusys,
	[MT6885_MASTER_VPU_0] = &vpu_port_0,
	[MT6885_MASTER_VPU_1] = &vpu_port_1,
	[MT6885_MASTER_MDLASYS] = &mdlasys,
	[MT6885_MASTER_MDLA_0] = &mdla_port_0,
	[MT6885_MASTER_UFS] = &ufs,
	[MT6885_MASTER_PCIE] = &pcie,
	[MT6885_MASTER_USB] = &usb,
	[MT6885_MASTER_DBGIF] = &dbgif,
	[MT6885_SLAVE_HRT_DDR_EMI] = &hrt_ddr_emi,
	[MT6885_MASTER_HRT_MMSYS] = &hrt_mmsys,
	[MT6885_MASTER_HRT_MM_DISP] = &hrt_mm_disp,
	[MT6885_MASTER_HRT_MM_VDEC] = &hrt_mm_vdec,
	[MT6885_MASTER_HRT_MM_VENC] = &hrt_mm_venc,
	[MT6885_MASTER_HRT_MM_CAM] = &hrt_mm_cam,
	[MT6885_MASTER_HRT_MM_IMG] = &hrt_mm_img,
	[MT6885_MASTER_HRT_MM_MDP] = &hrt_mm_mdp,
	[MT6885_MASTER_HRT_DBGIF] = &hrt_dbgif,
	[MT6885_MASTER_WIFI] = &wifi,
	[MT6885_MASTER_BT] = &bt,
	[MT6885_MASTER_NETSYS] = &netsys,
	[MT6885_MASTER_HRT_ADSP] = &hrt_adsp,
	[MT6885_MASTER_ISE] = &ise,
};

/* DVFSRC accounts for the firmware floor separately from Linux votes. */
static int mt6885_get_bw(struct icc_node *node, u32 *avg, u32 *peak)
{
	*avg = 0;
	*peak = 0;
	return 0;
}

static const struct mtk_icc_desc mt6885_emi = {
	.nodes = mt6885_nodes,
	.num_nodes = ARRAY_SIZE(mt6885_nodes),
	.get_bw = mt6885_get_bw,
};

static const struct of_device_id mt6885_emi_match[] = {
	{ .compatible = "mediatek,mt6885-emi", .data = &mt6885_emi },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6885_emi_match);

static struct platform_driver mt6885_emi_driver = {
	.driver = {
		.name = "emi-icc-mt6885",
		.of_match_table = mt6885_emi_match,
		.sync_state = icc_sync_state,
	},
	.probe = mtk_emi_icc_probe,
	.remove = mtk_emi_icc_remove,
};
module_platform_driver(mt6885_emi_driver);

MODULE_DESCRIPTION("MediaTek MT6885 EMI interconnect driver");
MODULE_LICENSE("GPL");
