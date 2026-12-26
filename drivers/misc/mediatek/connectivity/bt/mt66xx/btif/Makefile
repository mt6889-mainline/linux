# SPDX-License-Identifier: GPL-2.0
#
# MediaTek MT66xx Bluetooth-over-BTIF driver for MT6885.

ccflags-y += -DCONNAC20_CHIPID=6885

MODULE_SRC := $(srctree)/drivers/misc/mediatek/connectivity/bt/mt66xx
CONN_INFRA_SRC := $(srctree)/drivers/misc/mediatek/connectivity/conninfra
CONNFEM_SRC := $(srctree)/drivers/misc/mediatek/connectivity/connfem
CONNADP_SRC := $(srctree)/drivers/misc/mediatek/connectivity/connadp
BTIF_SRC := $(srctree)/drivers/misc/mediatek/btif

ccflags-y += -I$(CONNADP_SRC)/common
ccflags-y += -I$(srctree)/drivers/misc/mediatek/connectivity/compat/include
ccflags-y += -I$(srctree)/drivers/misc/mediatek/include/mt-plat/
ccflags-y += -I$(CONNADP_SRC)/power_throttling
ccflags-y += -I$(CONN_INFRA_SRC)/include
ccflags-y += -I$(CONN_INFRA_SRC)/debug_utility/include
ccflags-y += -I$(CONN_INFRA_SRC)/debug_utility/metlog
ccflags-y += -I$(CONN_INFRA_SRC)/debug_utility/
ccflags-y += -I$(CONNFEM_SRC)/include
ccflags-y += -I$(BTIF_SRC)/common/inc
ccflags-y += -I$(MODULE_SRC)/include
ccflags-y += -I$(MODULE_SRC)/include/btif

ccflags-y += -I$(CONN_INFRA_SRC)/drv_init/include

obj-$(CONFIG_MTK_COMBO_BT) += bt_drv_6885.o
bt_drv_6885-y := btmtk_irq.o btmtk_mt66xx.o btmtk_btif_main.o
