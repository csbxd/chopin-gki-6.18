# SPDX-License-Identifier: GPL-2.0
UBSAN_SANITIZE := n
VC_SRC := $(srctree)/drivers/misc/mediatek/chopin_vcodec

obj-m += chopin_vcodec.o

ccflags-y += -include $(VC_SRC)/compat_inc/chopin_vcodec_compat.h
ccflags-y += -I$(VC_SRC)/compat_inc
ccflags-y += -I$(VC_SRC)/mtk-vcu
ccflags-y += -I$(VC_SRC)/mtk-vcodec
ccflags-y += -I$(VC_SRC)/mtk-vcodec/mt6885
ccflags-y += -DCONFIG_MACH_MT6893=1
ccflags-y += -DCONFIG_VIDEO_MEDIATEK_VCU=1
ccflags-y += -DCONFIG_VIDEO_MEDIATEK_VCU_WO_FUSE=1
ccflags-y += -DCONFIG_VIDEO_MEDIATEK_VCODEC=1
ccflags-y += -DCONFIG_MTK_CMDQ=1
ccflags-y += -DCONFIG_MTK_CMDQ_MBOX=1 -DVIDEO_USE_IOVA=1
ccflags-y += -Wno-error -Wno-unused-function -Wno-unused-variable -Wno-missing-prototypes -Wno-missing-declarations -Wno-format
ccflags-y += -Werror=implicit-function-declaration -Werror=incompatible-function-pointer-types

chopin_vcodec-y := chopin_vcodec_main.o chopin_vcodec_pwr.o chopin_mdp_sync.o
chopin_vcodec-y += mtk-vcu/mtk_vcu.o mtk-vcu/mtk_vcodec_mem.o
chopin_vcodec-y += \
	mtk-vcodec/mtk_vcodec_util.o \
	mtk-vcodec/mt6885/mtk_vcodec_intr.o \
	mtk-vcodec/mt6885/vcodec_dvfs.o \
	mtk-vcodec/mt6885/vcodec_bw.o \
	mtk-vcodec/mtk_vcodec_dec_drv.o \
	mtk-vcodec/vdec_drv_if.o \
	mtk-vcodec/mtk_vcodec_dec.o \
	mtk-vcodec/mt6885/mtk_vcodec_dec_pm.o \
	mtk-vcodec/vdec/vdec_common_if.o \
	mtk-vcodec/vdec/vdec_log_if.o \
	mtk-vcodec/vdec_vcu_if.o \
	mtk-vcodec/mtk_vcodec_enc.o \
	mtk-vcodec/mtk_vcodec_enc_drv.o \
	mtk-vcodec/mt6885/mtk_vcodec_enc_pm.o \
	mtk-vcodec/venc_drv_if.o \
	mtk-vcodec/venc/venc_common_if.o \
	mtk-vcodec/venc/venc_log_if.o \
	mtk-vcodec/venc_vcu_if.o
