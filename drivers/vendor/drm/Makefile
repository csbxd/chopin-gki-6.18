# SPDX-License-Identifier: GPL-2.0
UBSAN_SANITIZE := n

# Work identically for both out-of-tree M=... builds and in-tree staging builds
DRM_SRC := $(patsubst %/,%,$(dir $(abspath $(lastword $(MAKEFILE_LIST)))))

obj-m += chopin_drm.o

ccflags-y += -include $(DRM_SRC)/compat_inc/chopin_drm_compat.h
ccflags-y += -I$(DRM_SRC)/compat_inc
ccflags-y += -I$(DRM_SRC)/compat_inc/uapi
ccflags-y += -I$(DRM_SRC)/mediatek
ccflags-y += -I$(DRM_SRC)/mediatek/mi_disp
ccflags-y += -I$(DRM_SRC)/mediatek/mtk_corner_pattern

# Exact stock Chopin MT6893 display feature flags (without HDMI/DP/SVP/legacy ION)
ccflags-y += -DCONFIG_MACH_MT6893=1
ccflags-y += -DCONFIG_DRM_MEDIATEK=1
ccflags-y += -DCONFIG_DRM_MEDIATEK_DEBUG_FS=1
ccflags-y += -DCONFIG_MTK_CMDQ=1
ccflags-y += -DCONFIG_MTK_CMDQ_MBOX=1
ccflags-y += -DCONFIG_MTK_SMI=1
ccflags-y += -DCONFIG_MTK_SMI_EXT=1
ccflags-y += -DCONFIG_MTK_DISPLAY_M4U=1
ccflags-y += -DCONFIG_MTK_PANEL_EXT=1
ccflags-y += -DCONFIG_MTK_AAL_SUPPORT=1
ccflags-y += -DCONFIG_MTK_DRE30_SUPPORT=1
ccflags-y += -DCONFIG_MTK_ROUND_CORNER_SUPPORT=1
ccflags-y += -DCONFIG_MI_ESD_CHECK=1
ccflags-y += -DCONFIG_DRM_PANEL_K10A_42_02_0B_DSC_VDO=1
ccflags-y += -DCONFIG_DRM_PANEL_K10A_36_02_0A_DSC_VDO=1
ccflags-y += -DCONFIG_LEDS_MTK_DISP=1
ccflags-y += -DCONFIG_MTK_LEDS=1
ccflags-y += -DDRM_MMPATH
ccflags-y += -DNOT_SUPPORT_CABC_HW
ccflags-y += -DDISP_MDP_COLOR_ON
ccflags-y += -DCCORR_SUPPORT

ccflags-y += -Wno-error -Wno-unused-function -Wno-unused-variable -Wno-missing-prototypes \
             -Wno-missing-declarations -Wno-format -Wno-sign-compare -Wno-switch \
             -Wno-tautological-compare -Wno-enum-conversion -Wno-pointer-sign \
             -Wno-sometimes-uninitialized -Wno-unused-but-set-variable -Wno-macro-redefined
ccflags-y += -Werror=implicit-function-declaration -Werror=incompatible-function-pointer-types

chopin_drm-y := \
	chopin_drm_main.o \
	chopin_disp_clk_pwr.o \
	chopin_lm36273.o \
	mediatek/mtk_drm_drv.o \
	mediatek/mtk_disp_color.o \
	mediatek/mtk_disp_ccorr.o \
	mediatek/mtk_disp_gamma.o \
	mediatek/mtk_disp_aal.o \
	mediatek/mtk_disp_dither.o \
	mediatek/mtk_disp_ovl.o \
	mediatek/mtk_disp_rdma.o \
	mediatek/mtk_disp_rsz.o \
	mediatek/mtk_disp_wdma.o \
	mediatek/mtk_drm_crtc.o \
	mediatek/mtk_drm_ddp.o \
	mediatek/mtk_drm_ddp_addon.o \
	mediatek/mtk_drm_ddp_comp.o \
	mediatek/mtk_drm_fb.o \
	mediatek/mtk_drm_fbdev.o \
	mediatek/mtk_drm_gem.o \
	mediatek/mtk_drm_plane.o \
	mediatek/mtk_dsi.o \
	mediatek/mtk_mipi_tx.o \
	mediatek/mtk_writeback.o \
	mediatek/mtk_sync.o \
	mediatek/mtk_fence.o \
	mediatek/mtk_drm_session.o \
	mediatek/mtk_dump.o \
	mediatek/mtk_debug.o \
	mediatek/mtk_drm_debugfs.o \
	mediatek/mtk_layering_rule.o \
	mediatek/mtk_layering_rule_base.o \
	mediatek/mtk_rect.o \
	mediatek/mtk_drm_mmp.o \
	mediatek/mtk_drm_trace.o \
	mediatek/mtk_panel_ext.o \
	mediatek/mtk_drm_helper.o \
	mediatek/mtk_drm_lowpower.o \
	mediatek/mtk_disp_postmask.o \
	mediatek/mtk_drm_assert.o \
	mediatek/mtk_drm_fbconsole.o \
	mediatek/mtk_disp_recovery.o \
	mediatek/mtk_disp_pmqos.o \
	mediatek/mtk_disp_dsc.o \
	mediatek/mtk_drm_arr.o \
	mediatek/mtk_disp_merge.o \
	mediatek/mtk_dmdp_aal.o \
	mediatek/mtk_fbconfig_kdebug.o \
	mediatek/mi_disp/mi_disp_sysfs.o \
	mediatek/mi_disp/mi_dsi_display.o \
	mediatek/mi_disp/mi_dsi_panel.o \
	mediatek/mi_disp/mi_disp_notifier.o \
	mediatek/mi_disp/mi_disp_core.o \
	mediatek/mi_disp/mi_disp_feature.o \
	mediatek/mi_disp/mi_disp_log.o \
	mediatek/mi_disp/mi_disp_procfs.o \
	mediatek/mi_disp/mi_disp_file.o \
	mediatek/mi_disp/mi_disp_print.o \
	mediatek/mi_disp/mi_disp_debugfs.o \
	mediatek/mi_disp/mi_cooler_brightness_clone.o \
	mediatek/mi_disp/mi_disp_calib.o \
	mediatek/mi_disp/mi_disp_esd_check.o \
	mediatek/mi_disp/mi_dsi_panel_count.o \
	mediatek/mi_disp/mi_drm_crtc.o \
	panel/panel-k10a-42-02-0b-dsc-vdo.o \
	panel/panel-k10a-36-02-0a-dsc-vdo.o
