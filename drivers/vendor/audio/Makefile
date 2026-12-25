# SPDX-License-Identifier: GPL-2.0-only
AUDIO_SRC := $(patsubst %/,%,$(dir $(abspath $(lastword $(MAKEFILE_LIST)))))
obj-m += chopin_audio.o
chopin_audio-y := $(addprefix mediatek/mt6885/,mt6885-afe-pcm.o mt6885-afe-clk.o mt6885-afe-gpio.o mt6885-dai-adda.o mt6885-afe-control.o mt6885-dai-i2s.o mt6885-dai-hw-gain.o mt6885-dai-src.o mt6885-dai-pcm.o mt6885-dai-tdm.o mt6885-dai-hostless.o mt6885-misc-control.o)
chopin_audio-y += $(addprefix mediatek/common/,mtk-afe-fe-dai.o mtk-afe-platform-driver.o mtk-sram-manager.o mtk-sp-pcm-ops.o)
chopin_audio-y += $(addprefix codecs/cs35l41/,cs35l41-i2c.o cs35l41.o cs35l41-tables.o wm_adsp.o)
chopin_audio-y += codecs/mt6359.o
ccflags-y += -DCONFIG_MTK_PMIC_WRAP=1
ccflags-y += -DCHOPIN -DCONFIG_MTK_PMIC_CHIP_MT6359P=1 -DCONFIG_MACH_MT6893=1 -DCONFIG_SND_SOC_MTK_SRAM=1 -DCONFIG_SND_SOC_MTK_SMART_PHONE=1 -DCONFIG_SND_SOC_CS35L41=1 -DCONFIG_SND_SOC_CS35L41_CHOPIN=1
ccflags-y += -I$(AUDIO_SRC) -include $(AUDIO_SRC)/compat.h
ccflags-y += -Wno-missing-prototypes -Wno-unused-function -Wno-unused-variable -Wno-unused-const-variable -Wno-unused-but-set-variable -Wno-duplicate-decl-specifier
chopin_audio-y += mediatek/mt6885/mt6885-mt6359.o
ccflags-y += -DCHOPIN_AAUDIO -DCONFIG_SND_SOC_MTK_BTCVSD=1
chopin_audio-y += mediatek/common/mtk-mmap-ion.o
ccflags-y += -I$(AUDIO_SRC)/elliptic -DCONFIG_MTK_ULTRASND_PROXIMITY=1
chopin_audio-y += elliptic/elliptic_mixer_controls.o elliptic/transport.o mediatek/scp_ultra/ultra.o
ccflags-y += -I$(AUDIO_SRC)/mediatek/common
chopin_audio-y += codecs/accdet.o mediatek/common/mtk-btcvsd.o

MT := dsp/drivers/misc/mediatek
ccflags-y += -DCONFIG_MTK_AUDIODSP_SUPPORT=1 -DCONFIG_SND_SOC_MTK_AUDIO_DSP=1 -DCONFIG_MTK_AUDIO_IPI=1
ccflags-y += -I$(AUDIO_SRC)/$(MT)/include -I$(AUDIO_SRC)/$(MT)/adsp/common -I$(AUDIO_SRC)/$(MT)/adsp/mt6885
ccflags-y += -I$(AUDIO_SRC)/$(MT)/audio_ipi/common/framework -I$(AUDIO_SRC)/$(MT)/audio_ipi/mt6885
ccflags-y += -I$(AUDIO_SRC)/mediatek/mt6885 -I$(AUDIO_SRC)/mediatek/audio_dsp -I$(AUDIO_SRC)/mediatek/audio_dsp/mt6885
chopin_audio-y += $(addprefix $(MT)/adsp/common/,adsp_core.o adsp_fs.o adsp_semaphore.o adsp_logger.o adsp_feature_table.o)
chopin_audio-y += $(addprefix $(MT)/adsp/mt6885/,adsp_awake.o adsp_clk.o adsp_reserved_mem.o adsp_platform_driver.o adsp_platform.o adsp_mbox.o adsp_excep.o)
chopin_audio-y += $(addprefix $(MT)/audio_ipi/common/framework/,audio_ringbuf.o audio_ipi_dma.o audio_ipi_driver.o audio_ipi_queue.o audio_messenger_ipi.o audio_task_manager.o adsp_ipi_queue.o)
chopin_audio-y += $(MT)/audio_ipi/mt6885/audio_ipi_platform.o dsp/drivers/soc/mediatek/mtk-mbox.o
chopin_audio-y += $(addprefix mediatek/audio_dsp/,audio_buf.o mtk-dsp-dai.o mtk-dsp-pcm.o mtk-dsp-common.o mtk-dsp-platform-driver.o mtk-dsp-mem-control.o mt6885/dsp-platform-mem-control.o)
ccflags-y += -DMTK_ADSP_HW_VER=1 -I$(AUDIO_SRC)/$(MT)/audio_ipi/common/utility -I$(AUDIO_SRC)/$(MT)/audio_ipi/common/tasks/audplayback
ccflags-y += -DCHOPIN_VOW
chopin_audio-y += mediatek/common/mtk-usip.o
