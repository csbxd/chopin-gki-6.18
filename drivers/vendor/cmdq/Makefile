# SPDX-License-Identifier: GPL-2.0-only
UBSAN_SANITIZE := n
CMDQ_SRC := $(srctree)/chopin/drivers/vendor/cmdq
obj-m += mtk_cmdq.o
ccflags-y += -include $(CMDQ_SRC)/compat_inc/chopin_vcodec_compat.h
ccflags-y += -include $(CMDQ_SRC)/compat_inc/cmdq-kernel-compat.h
ccflags-y += -I$(CMDQ_SRC)/compat_inc -I$(CMDQ_SRC)/compat_inc/mailbox
ccflags-y += -DCONFIG_MACH_MT6893=1 -DCONFIG_MTK_CMDQ=1 -DCONFIG_MTK_CMDQ_MBOX=1
ccflags-y += -Wno-error -Wno-unused-function -Wno-unused-variable -Wno-error=missing-prototypes -Wno-missing-prototypes -Wno-missing-declarations -Wno-format -Wno-missing-prototypes
ccflags-y += -Werror=implicit-function-declaration -Werror=incompatible-function-pointer-types
mtk_cmdq-y := cmdq/mtk-cmdq-mailbox.o cmdq/mtk-cmdq-helper.o
