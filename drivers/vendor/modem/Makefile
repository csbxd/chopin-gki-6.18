UBSAN_SANITIZE := n
KASAN_SANITIZE := n
# SPDX-License-Identifier: GPL-2.0
MOD_SRC := $(srctree)/drivers/misc/mediatek/chopin_modem

obj-m += chopin_modem.o

ccflags-y += -include $(MOD_SRC)/compat_inc/chopin_modem_compat.h
ccflags-y += -I$(MOD_SRC)/compat_inc
ccflags-y += -I$(MOD_SRC)/ccci_util
ccflags-y += -I$(MOD_SRC)/eccci
ccflags-y += -I$(MOD_SRC)/eccci/inc
ccflags-y += -I$(MOD_SRC)/eccci/port
ccflags-y += -I$(MOD_SRC)/eccci/hif
ccflags-y += -I$(MOD_SRC)/eccci/fsm
ccflags-y += -I$(MOD_SRC)/eccci/mt6885
ccflags-y += -I$(MOD_SRC)/eccci/udc
ccflags-y += -I$(MOD_SRC)/eccci/udc/udc_lib_inc
ccflags-y += -I$(MOD_SRC)/ccmni
ccflags-y += -I$(MOD_SRC)/conn_md/include
ccflags-y += -I$(srctree)/drivers/devfreq
ccflags-y += -DCONFIG_MTK_MD1_SUPPORT=25
ccflags-y += -DCONFIG_MTK_ECCCI_DRIVER=1
ccflags-y += -DCONFIG_MTK_NET_CCMNI=1
ccflags-y += -DCONFIG_MACH_MT6893=1
ccflags-y += -DCONFIG_MTK_PLAT_POWER_MT6885=1
ccflags-y += -DCCCI_KMODULE_ENABLE=1
ccflags-y += -Wno-error -Wno-unused-function -Wno-unused-variable -Wno-missing-prototypes -Wno-missing-declarations -Wno-format -Wno-incompatible-pointer-types -Werror=incompatible-function-pointer-types -Werror=implicit-function-declaration -Werror=int-conversion

chopin_modem-y := chopin_modem_main.o chopin_md1_pwr.o

# ccci_util
chopin_modem-y += \
	ccci_util/ccci_util_lib_fo.o \
	ccci_util/ccci_util_lib_load_img.o \
	ccci_util/ccci_util_lib_sys.o \
	ccci_util/ccci_private_log.o \
	ccci_util/ccci_util_lib_time.o \
	ccci_util/ccci_util_lib_main.o \
	ccci_util/ccci_util_ld_md_errno.o \
	ccci_util/ccci_util_broadcast.o \
	ccci_util/ccci_util_pin_broadcast.o \
	ccci_util/ccci_util_sib.o \
	ccci_util/ccci_util_md_rat.o \
	ccci_util/ccci_util_dummy.o

# ccmni
chopin_modem-y += ccmni/ccmni.o

# eccci core
chopin_modem-y += \
	eccci/ccci_core.o \
	eccci/ccci_bm.o \
	eccci/ccci_modem.o \
	eccci/modem_sys1.o

# eccci fsm
chopin_modem-y += \
	eccci/fsm/ccci_fsm.o \
	eccci/fsm/ccci_fsm_ioctl.o \
	eccci/fsm/ccci_fsm_monitor.o \
	eccci/fsm/ccci_fsm_poller.o \
	eccci/fsm/ccci_fsm_scp.o \
	eccci/fsm/ccci_fsm_ee.o \
	eccci/fsm/ccci_fsm_sys.o \
	eccci/fsm/mdee_dumper_v1.o \
	eccci/fsm/mdee_dumper_v2.o \
	eccci/fsm/mdee_dumper_v3.o \
	eccci/fsm/mdee_dumper_v5.o

# eccci hif
chopin_modem-y += \
	eccci/hif/ccci_hif.o \
	eccci/hif/ccci_hif_cldma.o \
	eccci/hif/ccci_hif_dpmaif.o \
	eccci/hif/dpmaif_drv.o \
	eccci/hif/ccci_ringbuf.o \
	eccci/hif/ccci_hif_ccif.o

# eccci port
chopin_modem-y += \
	eccci/port/port_cfg.o \
	eccci/port/port_char.o \
	eccci/port/port_ctlmsg.o \
	eccci/port/port_udc.o \
	eccci/udc/udc.o \
	eccci/port/port_misc.o \
	eccci/port/port_ipc.o \
	eccci/port/port_net.o \
	eccci/port/port_poller.o \
	eccci/port/port_proxy.o \
	eccci/port/port_rpc.o \
	eccci/port/port_smem.o \
	eccci/port/port_sysmsg.o \
	eccci/port/ccci_swtp.o

# eccci platform mt6885
chopin_modem-y += \
	eccci/mt6885/ccci_platform.o \
	eccci/mt6885/ap_md_reg_dump.o \
	eccci/mt6885/md_sys1_platform.o
