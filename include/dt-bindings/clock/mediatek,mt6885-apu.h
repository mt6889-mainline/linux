/* SPDX-License-Identifier: (GPL-2.0-only OR BSD-2-Clause) */
#ifndef _DT_BINDINGS_CLK_MEDIATEK_MT6885_APU_H
#define _DT_BINDINGS_CLK_MEDIATEK_MT6885_APU_H

/* APU connection */
#define CLK_APUC_AHB		0
#define CLK_APUC_AXI		1
#define CLK_APUC_ISP		2
#define CLK_APUC_CAM_ADL	3
#define CLK_APUC_IMG_ADL	4
#define CLK_APUC_EMI_26M	5
#define CLK_APUC_VPU_UDI	6
#define CLK_APUC_EDMA_0	7
#define CLK_APUC_EDMA_1	8
#define CLK_APUC_EDMAL_0	9
#define CLK_APUC_EDMAL_1	10
#define CLK_APUC_MNOC		11
#define CLK_APUC_TCM		12
#define CLK_APUC_MD32		13
#define CLK_APUC_IOMMU_0	14
#define CLK_APUC_IOMMU_1	15
#define CLK_APUC_MD32_32K	16

/* APU vcore */
#define CLK_APUV_AHB		0
#define CLK_APUV_AXI		1
#define CLK_APUV_ADL		2
#define CLK_APUV_QOS		3

/* Each VPU has a separate provider with this layout. */
#define CLK_APU_APU		0
#define CLK_APU_AXI_M		1
#define CLK_APU_JTAG		2

/* Each MDLA has a separate provider with this layout. */
#define CLK_APUM_MDLA_CG0	0
#define CLK_APUM_MDLA_CG1	1
#define CLK_APUM_MDLA_CG2	2
#define CLK_APUM_MDLA_CG3	3
#define CLK_APUM_MDLA_CG4	4
#define CLK_APUM_MDLA_CG5	5
#define CLK_APUM_MDLA_CG6	6
#define CLK_APUM_MDLA_CG7	7
#define CLK_APUM_MDLA_CG8	8
#define CLK_APUM_MDLA_CG9	9
#define CLK_APUM_MDLA_CG10	10
#define CLK_APUM_MDLA_CG11	11
#define CLK_APUM_MDLA_CG12	12
#define CLK_APUM_APB		13
#define CLK_APUM_AXI_M		14

#endif
