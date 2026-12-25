# SPDX-License-Identifier: GPL-2.0
MODULE_NAME := fmradio_drv_connac2x
obj-m += $(MODULE_NAME).o

FM_SRC := $(srctree)/drivers/misc/mediatek/connectivity/fmradio
CONNINFRA_SRC := $(srctree)/drivers/misc/mediatek/connectivity/conninfra

ccflags-y += -DCONFIG_MTK_WCN_ARM64 -DWMT_IDC_SUPPORT=0 -DMTK_WCN_WMT_STP_EXP_SYMBOL_ABSTRACT
ccflags-y += -DMT6635_FM -DFM_DTS_PROBE -DCFG_FM_CONNAC2=1
ccflags-y += -Wno-error -Wno-unused-function -Wno-unused-variable -Wno-missing-prototypes -Wno-missing-declarations -Wno-format
ccflags-y += -I$(srctree)/drivers/misc/mediatek/include
ccflags-y += -I$(srctree)/drivers/misc/mediatek/include/mt-plat
ccflags-y += -I$(FM_SRC)/inc -I$(FM_SRC)/plat/inc -I$(FM_SRC)/chips/mt6635/inc
ccflags-y += -I$(CONNINFRA_SRC)/include

$(MODULE_NAME)-objs += chips/mt6635/pub/mt6635_fm_rds.o
$(MODULE_NAME)-objs += chips/connac2x/pub/connac2x_fm_lib.o
$(MODULE_NAME)-objs += core/fm_module.o
$(MODULE_NAME)-objs += core/fm_main.o
$(MODULE_NAME)-objs += core/fm_config.o
$(MODULE_NAME)-objs += core/fm_rds_parser.o
$(MODULE_NAME)-objs += core/fm_patch.o
$(MODULE_NAME)-objs += core/fm_utils.o
$(MODULE_NAME)-objs += core/fm_link.o
$(MODULE_NAME)-objs += core/fm_eint.o
$(MODULE_NAME)-objs += core/fm_cmd.o
$(MODULE_NAME)-objs += core/fm_reg_utils.o
$(MODULE_NAME)-objs += plat/conn_infra.o
