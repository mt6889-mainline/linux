# SPDX-License-Identifier: GPL-2.0-only
obj-$(CONFIG_MTK_GPS_SUPPORT) += gps_drv.o

gps_drv-y := data_link/gps_dl_module.o \
	data_link/gps_dl_context.o \
	data_link/lib/gps_dl_dma_buf.o \
	data_link/lib/gps_dl_lib_misc.o \
	data_link/lib/gps_dl_hist_rec.o \
	data_link/lib/gps_dl_hist_rec2.o \
	data_link/lib/gps_dl_time_tick.o \
	data_link/lib/gps_dl_name_list.o \
	data_link/hw/gps_dl_hw_conn_infra.o \
	data_link/hw/gps_dl_hw_semaphore.o \
	data_link/hw/gps_dl_hw_bgf.o \
	data_link/hw/gps_dl_hw_gps.o \
	data_link/hw/gps_dl_hw_power_ctrl.o \
	data_link/hw/gps_dl_hw_usrt_apb.o \
	data_link/hw/gps_dl_hw_util.o \
	data_link/hal/gps_dl_hal.o \
	data_link/hal/gps_dsp_fsm.o \
	data_link/hal/gps_dl_power_ctrl.o \
	data_link/hal/gps_dl_isr.o \
	data_link/hal/gps_dl_dma.o \
	data_link/hal/gps_dl_mcub.o \
	data_link/hal/gps_dl_conn_infra.o \
	data_link/hal/gps_dl_hal_met2_0.o \
	data_link/link/gps_dl_link_event_proc.o \
	data_link/link/gps_dl_link_hal_ctrl.o \
	data_link/link/gps_dl_link_irq_ctrl.o \
	data_link/link/gps_dl_link_state.o \
	data_link/link/gps_dl_link_sync.o \
	data_link/link/gps_dl_link_util.o \
	data_link/link/gps_dl_subsys_reset.o \
	data_link/gps_each_link.o \
	data_link/linux/gps_data_link_devices.o \
	data_link/linux/gps_each_device.o \
	data_link/linux/gps_dl_linux.o \
	data_link/linux/gps_dl_linux_plat_drv.o \
	data_link/linux/gps_dl_linux_reserved_mem.o \
	data_link/linux/gps_dl_emi.o \
	data_link/linux/gps_dl_ctrld.o \
	data_link/linux/gps_dl_procfs.o \
	data_link/linux/gps_dl_osal.o \
	data_link/plat/v010/gps_dl_hw_dep_bgf.o \
	data_link/plat/v010/gps_dl_hw_dep_gps.o \
	data_link/plat/v010/gps_dl_hw_dep_debug.o \
	data_link/plat/v010/gps_dl_hw_dep_met2_0.o

ccflags-y += -DGPS_DL_HAS_CONNINFRA_DRV=1 -DCONFIG_MTK_WCN_ARM64
ccflags-y += -DMTK_WCN_REMOVE_KERNEL_MODULE
ccflags-y += -I$(srctree)/drivers/misc/mediatek/connectivity/compat/include
ccflags-y += -I$(srctree)/drivers/misc/mediatek/connectivity/conninfra/include
ccflags-y += -I$(srctree)/drivers/misc/mediatek/connectivity/conninfra/debug_utility/metlog
ccflags-y += -I$(src)/data_link/inc
ccflags-y += -I$(src)/data_link/linux/inc
ccflags-y += -I$(src)/data_link/link/inc
ccflags-y += -I$(src)/data_link/lib/inc
ccflags-y += -I$(src)/data_link/hal/inc
ccflags-y += -I$(src)/data_link/hw/inc
ccflags-y += -I$(src)/data_link/plat/v010
ccflags-y += -I$(src)/data_link/plat/v010/inc
ccflags-y += -I$(src)/data_link/plat/v010/hw/inc
ccflags-y += -I$(srctree)/drivers/misc/mediatek/connectivity/conninfra/drv_init/include
