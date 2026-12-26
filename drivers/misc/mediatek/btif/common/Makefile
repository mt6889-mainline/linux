# SPDX-License-Identifier: GPL-2.0-only
ccflags-y += -I$(src)/inc -I$(src)/plat_inc -DBTIF_DBG_SUPPORT=0
obj-$(CONFIG_MTK_BTIF) += btif_drv.o
btif_drv-y := mtk_btif.o mtk_btif_exp.o btif_dma_plat.o btif_plat.o
