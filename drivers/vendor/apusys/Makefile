# SPDX-License-Identifier: GPL-2.0
UBSAN_SANITIZE := n
APU_SRC := $(patsubst %/,%,$(dir $(abspath $(lastword $(MAKEFILE_LIST)))))
A := $(APU_SRC)/apusys

obj-m += chopin_apusys.o

ccflags-y += -include $(APU_SRC)/compat_inc/chopin_apusys_compat.h
ccflags-y += -I$(APU_SRC) -I$(APU_SRC)/compat_inc
ccflags-y += -I$(A)/include
ccflags-y += -I$(A)/midware -I$(A)/midware/1.1 -I$(A)/midware/mt6885
ccflags-y += -I$(A)/reviser/1.0 -I$(A)/reviser/mt6885
ccflags-y += -I$(A)/power/2.0 -I$(A)/power/2.0/mt6885
ccflags-y += -I$(A)/vpu -I$(A)/vpu/4.0 -I$(A)/vpu/mt6885 -I$(A)/vpu/p1
ccflags-y += -I$(A)/mdla/old_arch -I$(A)/mdla/old_arch/2.1 -I$(A)/mdla/old_arch/mt6885
ccflags-y += -I$(A)/edma
ccflags-y += -I$(A)/mnoc -I$(A)/mnoc/1.0 -I$(A)/mnoc/mt6885
ccflags-y += -I$(A)/mem/1.0 -I$(A)/pmu/1.0 -I$(A)/pmu/mt6885
ccflags-y += -I$(A)/debug -I$(A)/debug/mt6885 -I$(A)/util
ccflags-y += -DCONFIG_MACH_MT6893=1 -DCONFIG_MTK_IOMMU_PGTABLE_EXT=34
ccflags-y += -DCONFIG_MTK_APUSYS_SUPPORT=1 -DCONFIG_MTK_APUSYS_VPU=1 -DCONFIG_MTK_APUSYS_MDLA_SUPPORT=1
ccflags-y += -DCONFIG_MTK_APUSYS_EDMA_SUPPORT=1 -DCONFIG_MTK_APUSYS_RT_SUPPORT=1
ccflags-y += -DMTK_VPU_SUPPORT -D_XIAOMI_ -D_XIAOMI_CHOPIN_
ccflags-y += -Wno-error -Wno-unused-function -Wno-unused-variable -Wno-missing-prototypes -Wno-missing-declarations -Wno-format -Wno-sign-compare -Wno-switch -Wno-tautological-compare -Wno-enum-conversion
ccflags-y += -Werror=implicit-function-declaration

chopin_apusys-y := \
	chopin_apusys_main.o \
	chopin_apusys_glue.o \
	chopin_apu_power.o \
	chopin_apu_iommu.o \
	apusys/midware/1.1/mdw_cmd.o \
	apusys/midware/1.1/mdw_cmn.o \
	apusys/midware/1.1/mdw_dispr.o \
	apusys/midware/1.1/mdw_drv.o \
	apusys/midware/1.1/mdw_fence.o \
	apusys/midware/1.1/mdw_mem.o \
	apusys/midware/1.1/mdw_queue.o \
	apusys/midware/1.1/mdw_queue_deadline.o \
	apusys/midware/1.1/mdw_queue_norm.o \
	apusys/midware/1.1/mdw_rsc.o \
	apusys/midware/1.1/mdw_sched.o \
	apusys/midware/1.1/mdw_sysfs.o \
	apusys/midware/1.1/mdw_usr.o \
	apusys/reviser/1.0/reviser_drv.o \
	apusys/reviser/1.0/reviser_export.o \
	apusys/reviser/1.0/reviser_hw.o \
	apusys/reviser/1.0/reviser_mem.o \
	apusys/reviser/1.0/reviser_mem_mgt.o \
	apusys/reviser/mt6885/reviser_reg.o \
	apusys/edma/edma_cmd_hnd.o \
	apusys/edma/edma_dbgfs.o \
	apusys/edma/edma_driver.o \
	apusys/edma/edma_plat_device.o \
	apusys/edma/edma_v20.o \
	apusys/edma/edma_v30.o \
	apusys/vpu/4.0/vpu_algo.o \
	apusys/vpu/4.0/vpu_cmd.o \
	apusys/vpu/4.0/vpu_main.o \
	apusys/vpu/mt6885/vpu_cfg.o \
	apusys/vpu/p1/vpu_dump.o \
	apusys/vpu/p1/vpu_hw.o \
	apusys/vpu/p1/vpu_mem.o \
	apusys/vpu/p1/vpu_power.o \
	apusys/mdla/old_arch/2.1/mdla_cmd_proc.o \
	apusys/mdla/old_arch/2.1/mdla_main.o \
	apusys/mdla/old_arch/2.1/mdla_power_ctrl.o \
	apusys/mdla/old_arch/2.1/mdla_util.o \
	apusys/mdla/old_arch/mt6885/mdla_plat.o \
	apusys/mem/1.0/gsm.o \
	apusys/mnoc/1.0/mnoc_dbg.o \
	apusys/mnoc/1.0/mnoc_drv.o \
	apusys/mnoc/1.0/mnoc_pmu.o \
	apusys/mnoc/1.0/mnoc_qos.o \
	apusys/mnoc/1.0/mnoc_qos_sys.o \
	apusys/mnoc/mt6885/mnoc_hw.o \
	apusys/util/apusys_trace.o
