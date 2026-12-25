// SPDX-License-Identifier: GPL-2.0
/*
 *  mt6885-mt6359.c  --  mt6885 mt6359 ALSA SoC machine driver
 *
 *  Copyright (c) 2019 MediaTek Inc.
 *  Author: Shane Chien <shane.chien@mediatek.com>
 */

#include <linux/of_address.h>
#include <linux/module.h>
#include <linux/pm_runtime.h>
#include <sound/pcm_params.h>
#include <sound/soc.h>

#include "mt6885-afe-common.h"
#include "mt6885-afe-clk.h"
#include "mt6885-afe-gpio.h"
#include "../../codecs/mt6359.h"
#include "../common/mtk-sp-spk-amp.h"

/*
 * if need additional control for the ext spk amp that is connected
 * after Lineout Buffer / HP Buffer on the codec, put the control in
 * mt6885_mt6359_spk_amp_event()
 */
#define EXT_SPK_AMP_W_NAME "Ext_Speaker_Amp"

#include <linux/i2c.h>
#include "bridge.h"
struct mtk_base_afe *get_afe_base(void);
extern struct platform_driver chopin_ultra_driver, dsp_pcm_driver;
int adsp_init(void);
int chopin_usip_init(void);
int adsp_module_init(void);
int adsp_late_init(void);
int audio_ipi_driver_init(void);
extern struct platform_driver chopin_accdet_driver, mtk_btcvsd_snd_driver;
#include <linux/chopin_et7480.h>
extern struct platform_driver mt6885_afe_pcm_driver, mt6359_platform_driver;
extern struct i2c_driver chopin_amp_driver;

static const char *const mt6885_spk_type_str[] = {MTK_SPK_NOT_SMARTPA_STR,
						  MTK_SPK_RICHTEK_RT5509_STR,
						  MTK_SPK_MEDIATEK_MT6660_STR,
						  MTK_SPK_NXP_TFA98XX_STR,
						  MTK_SPK_CS_CS35L41_STR
						  };
static const char *const
	mt6885_spk_i2s_type_str[] = {MTK_SPK_I2S_0_STR,
				     MTK_SPK_I2S_1_STR,
				     MTK_SPK_I2S_2_STR,
				     MTK_SPK_I2S_3_STR,
				     MTK_SPK_I2S_5_STR,
				     MTK_SPK_I2S_6_STR,
				     MTK_SPK_I2S_7_STR,
				     MTK_SPK_I2S_8_STR,
				     MTK_SPK_I2S_9_STR,
				     MTK_SPK_TINYCONN_I2S_0_STR,
				     };

static const struct soc_enum mt6885_spk_type_enum[] = {
	SOC_ENUM_SINGLE_EXT(ARRAY_SIZE(mt6885_spk_type_str),
			    mt6885_spk_type_str),
	SOC_ENUM_SINGLE_EXT(ARRAY_SIZE(mt6885_spk_i2s_type_str),
			    mt6885_spk_i2s_type_str),
};

static int mt6885_spk_type_get(struct snd_kcontrol *kcontrol,
			       struct snd_ctl_elem_value *ucontrol)
{
	int idx = ARRAY_SIZE(mt6885_spk_type_str) - 1;

	pr_debug("%s() = %d\n", __func__, idx);
	ucontrol->value.integer.value[0] = idx;
	return 0;
}

static int mt6885_spk_i2s_out_type_get(struct snd_kcontrol *kcontrol,
				       struct snd_ctl_elem_value *ucontrol)
{
	int idx = MTK_SPK_I2S_3;

	pr_debug("%s() = %d\n", __func__, idx);
	ucontrol->value.integer.value[0] = idx;
	return 0;
}

static int mt6885_spk_i2s_in_type_get(struct snd_kcontrol *kcontrol,
				      struct snd_ctl_elem_value *ucontrol)
{
	int idx = MTK_SPK_I2S_0;

	pr_debug("%s() = %d\n", __func__, idx);
	ucontrol->value.integer.value[0] = idx;
	return 0;
}

static int type_c_hph_direction_get (struct snd_kcontrol *kcontrol,
				      struct snd_ctl_elem_value *ucontrol)
{
	int direction = chopin_et7480_direction();
	if (direction < 0)
		return direction;
	ucontrol->value.integer.value[0] = direction;
	return 0;
}

static int mt6885_mt6359_spk_amp_event(struct snd_soc_dapm_widget *w,
				       struct snd_kcontrol *kcontrol,
				       int event)
{
	struct snd_soc_dapm_context *dapm = w->dapm;
	struct snd_soc_card *card = dapm->card;

	dev_info(card->dev, "%s(), event %d\n", __func__, event);

	switch (event) {
	case SND_SOC_DAPM_POST_PMU:
		/* spk amp on control */
		break;
	case SND_SOC_DAPM_PRE_PMD:
		/* spk amp off control */
		break;
	default:
		break;
	}

	return 0;
};

static const struct snd_soc_dapm_widget mt6885_mt6359_widgets[] = {
	SND_SOC_DAPM_SPK(EXT_SPK_AMP_W_NAME, mt6885_mt6359_spk_amp_event),
};

static const struct snd_soc_dapm_route mt6885_mt6359_routes[] = {
	{EXT_SPK_AMP_W_NAME, NULL, "LINEOUT L"},
	{EXT_SPK_AMP_W_NAME, NULL, "Headphone L Ext Spk Amp"},
	{EXT_SPK_AMP_W_NAME, NULL, "Headphone R Ext Spk Amp"},
};

static const struct snd_kcontrol_new mt6885_mt6359_controls[] = {
	SOC_DAPM_PIN_SWITCH(EXT_SPK_AMP_W_NAME),
	SOC_ENUM_EXT("MTK_SPK_TYPE_GET", mt6885_spk_type_enum[0],
		     mt6885_spk_type_get, NULL),
	SOC_ENUM_EXT("MTK_SPK_I2S_OUT_TYPE_GET", mt6885_spk_type_enum[1],
		     mt6885_spk_i2s_out_type_get, NULL),
	SOC_ENUM_EXT("MTK_SPK_I2S_IN_TYPE_GET", mt6885_spk_type_enum[1],
		     mt6885_spk_i2s_in_type_get, NULL),
	SOC_SINGLE_EXT("USB Headset Direction", SND_SOC_NOPM, 0, 1, 0,
			type_c_hph_direction_get, NULL),
};

/*
 * define mtk_spk_i2s_mck node in dts when need mclk,
 * BE i2s need assign snd_soc_ops = mt6885_mt6359_i2s_ops
 */
static int mt6885_mt6359_i2s_hw_params(struct snd_pcm_substream *substream,
				       struct snd_pcm_hw_params *params)
{
	struct snd_soc_pcm_runtime *rtd = substream->private_data;
	unsigned int rate = params_rate(params);
	unsigned int mclk_fs_ratio = 128;
	unsigned int mclk_fs = rate * mclk_fs_ratio;

	return snd_soc_dai_set_sysclk(snd_soc_rtd_to_cpu(rtd, 0),
				      0, mclk_fs, SND_SOC_CLOCK_OUT);
}

static const struct snd_soc_ops mt6885_mt6359_i2s_ops = {
	.hw_params = mt6885_mt6359_i2s_hw_params,
};

static int mt6885_mt6359_mtkaif_calibration(struct snd_soc_pcm_runtime *rtd)
{
	struct mtk_base_afe *afe = snd_soc_component_get_drvdata(snd_soc_rtd_to_cpu(rtd, 0)->component);
	struct mt6885_afe_private *afe_priv = afe->platform_priv;
	int phase;
	unsigned int monitor;
	int test_done_1, test_done_2, test_done_3;
	int cycle_1, cycle_2, cycle_3;
	int prev_cycle_1, prev_cycle_2, prev_cycle_3;
	int counter;
	int mtkaif_calib_ok;

	dev_info(afe->dev, "%s(), start\n", __func__);

	pm_runtime_get_sync(afe->dev);
	mt6885_afe_gpio_request(afe, true, MT6885_DAI_ADDA, 1);
	mt6885_afe_gpio_request(afe, true, MT6885_DAI_ADDA, 0);
	mt6885_afe_gpio_request(afe, true, MT6885_DAI_ADDA_CH34, 1);
	mt6885_afe_gpio_request(afe, true, MT6885_DAI_ADDA_CH34, 0);

	mt6359_mtkaif_calibration_enable(snd_soc_rtd_to_codec(rtd, 0)->component);

	/* set clock protocol 2 */
	regmap_update_bits(afe->regmap, AFE_AUD_PAD_TOP, 0xff, 0x38);
	regmap_update_bits(afe->regmap, AFE_AUD_PAD_TOP, 0xff, 0x39);

	/* set test type to synchronizer pulse */
	regmap_update_bits(afe_priv->topckgen,
			   CKSYS_AUD_TOP_CFG, 0xffff, 0x4);

	mtkaif_calib_ok = true;
	afe_priv->mtkaif_calibration_num_phase = 42;	/* mt6359: 0 ~ 42 */
	afe_priv->mtkaif_chosen_phase[0] = -1;
	afe_priv->mtkaif_chosen_phase[1] = -1;
	afe_priv->mtkaif_chosen_phase[2] = -1;

	for (phase = 0;
	     phase <= afe_priv->mtkaif_calibration_num_phase &&
	     mtkaif_calib_ok;
	     phase++) {
		mt6359_set_mtkaif_calibration_phase(snd_soc_rtd_to_codec(rtd, 0)->component,
						    phase, phase, phase);

		regmap_update_bits(afe_priv->topckgen,
				   CKSYS_AUD_TOP_CFG, 0x1, 0x1);

		test_done_1 = 0;
		test_done_2 = 0;
		test_done_3 = 0;
		cycle_1 = -1;
		cycle_2 = -1;
		cycle_3 = -1;
		counter = 0;
		while (test_done_1 == 0 ||
		       test_done_2 == 0 ||
		       test_done_3 == 0) {
			regmap_read(afe_priv->topckgen,
				    CKSYS_AUD_TOP_MON, &monitor);

			test_done_1 = (monitor >> 28) & 0x1;
			test_done_2 = (monitor >> 29) & 0x1;
			test_done_3 = (monitor >> 30) & 0x1;
			if (test_done_1 == 1)
				cycle_1 = monitor & 0xf;

			if (test_done_2 == 1)
				cycle_2 = (monitor >> 4) & 0xf;

			if (test_done_3 == 1)
				cycle_3 = (monitor >> 8) & 0xf;

			/* handle if never test done */
			if (++counter > 10000) {
				dev_err(afe->dev, "%s(), test fail, cycle_1 %d, cycle_2 %d, cycle_3 %d, monitor 0x%x\n",
					__func__,
					cycle_1, cycle_2, cycle_3, monitor);
				mtkaif_calib_ok = false;
				break;
			}
		}

		if (phase == 0) {
			prev_cycle_1 = cycle_1;
			prev_cycle_2 = cycle_2;
			prev_cycle_3 = cycle_3;
		}

		if (cycle_1 != prev_cycle_1 &&
		    afe_priv->mtkaif_chosen_phase[0] < 0) {
			afe_priv->mtkaif_chosen_phase[0] = phase - 1;
			afe_priv->mtkaif_phase_cycle[0] = prev_cycle_1;
		}

		if (cycle_2 != prev_cycle_2 &&
		    afe_priv->mtkaif_chosen_phase[1] < 0) {
			afe_priv->mtkaif_chosen_phase[1] = phase - 1;
			afe_priv->mtkaif_phase_cycle[1] = prev_cycle_2;
		}

		if (cycle_3 != prev_cycle_3 &&
		    afe_priv->mtkaif_chosen_phase[2] < 0) {
			afe_priv->mtkaif_chosen_phase[2] = phase - 1;
			afe_priv->mtkaif_phase_cycle[2] = prev_cycle_3;
		}

		regmap_update_bits(afe_priv->topckgen,
				   CKSYS_AUD_TOP_CFG, 0x1, 0x0);

		if (afe_priv->mtkaif_chosen_phase[0] >= 0 &&
		    afe_priv->mtkaif_chosen_phase[1] >= 0 &&
		    afe_priv->mtkaif_chosen_phase[2] >= 0)
			break;
	}

	mt6359_set_mtkaif_calibration_phase(snd_soc_rtd_to_codec(rtd, 0)->component,
		(afe_priv->mtkaif_chosen_phase[0] < 0) ?
		0 : afe_priv->mtkaif_chosen_phase[0],
		(afe_priv->mtkaif_chosen_phase[1] < 0) ?
		0 : afe_priv->mtkaif_chosen_phase[1],
		(afe_priv->mtkaif_chosen_phase[2] < 0) ?
		0 : afe_priv->mtkaif_chosen_phase[2]);

	/* disable rx fifo */
	regmap_update_bits(afe->regmap, AFE_AUD_PAD_TOP, 0xff, 0x38);

	mt6359_mtkaif_calibration_disable(snd_soc_rtd_to_codec(rtd, 0)->component);

	mt6885_afe_gpio_request(afe, false, MT6885_DAI_ADDA, 1);
	mt6885_afe_gpio_request(afe, false, MT6885_DAI_ADDA, 0);
	mt6885_afe_gpio_request(afe, false, MT6885_DAI_ADDA_CH34, 1);
	mt6885_afe_gpio_request(afe, false, MT6885_DAI_ADDA_CH34, 0);
	pm_runtime_put(afe->dev);

	dev_info(afe->dev, "%s(), mtkaif_chosen_phase[0/1/2]:%d/%d/%d\n",
		 __func__,
		 afe_priv->mtkaif_chosen_phase[0],
		 afe_priv->mtkaif_chosen_phase[1],
		 afe_priv->mtkaif_chosen_phase[2]);

	return 0;
}

static int mt6885_mt6359_init(struct snd_soc_pcm_runtime *rtd)
{
	struct mt6359_codec_ops ops;
	struct mtk_base_afe *afe = snd_soc_component_get_drvdata(snd_soc_rtd_to_cpu(rtd, 0)->component);
	struct mt6885_afe_private *afe_priv = afe->platform_priv;
	struct snd_soc_dapm_context *dapm = snd_soc_card_to_dapm(rtd->card);

	ops.enable_dc_compensation = mt6885_enable_dc_compensation;
	ops.set_lch_dc_compensation = mt6885_set_lch_dc_compensation;
	ops.set_rch_dc_compensation = mt6885_set_rch_dc_compensation;
	ops.adda_dl_gain_control = mt6885_adda_dl_gain_control;
	mt6359_set_codec_ops(snd_soc_rtd_to_codec(rtd, 0)->component, &ops);

	/* set mtkaif protocol */
	mt6359_set_mtkaif_protocol(snd_soc_rtd_to_codec(rtd, 0)->component,
				   MT6359_MTKAIF_PROTOCOL_2_CLK_P2);
	afe_priv->mtkaif_protocol = MTKAIF_PROTOCOL_2_CLK_P2;

	/* mtkaif calibration */
	if (afe_priv->mtkaif_protocol == MTKAIF_PROTOCOL_2_CLK_P2)
		mt6885_mt6359_mtkaif_calibration(rtd);

	/* disable ext amp connection */
	snd_soc_dapm_disable_pin(dapm, EXT_SPK_AMP_W_NAME);

	return 0;
}

static int mt6885_i2s_hw_params_fixup(struct snd_soc_pcm_runtime *rtd,
				      struct snd_pcm_hw_params *params)
{
	dev_info(rtd->dev, "%s(), fix format to 32bit\n", __func__);

	/* fix BE i2s format to 32bit, clean param mask first */
	snd_mask_reset_range(hw_param_mask(params, SNDRV_PCM_HW_PARAM_FORMAT),
			     0, SNDRV_PCM_FORMAT_LAST);

	params_set_format(params, SNDRV_PCM_FORMAT_S32_LE);
	return 0;
}

#ifdef CHOPIN_VOW
static const struct snd_pcm_hardware mt6885_mt6359_vow_hardware = {
	.info = (SNDRV_PCM_INFO_MMAP | SNDRV_PCM_INFO_INTERLEAVED |
		 SNDRV_PCM_INFO_MMAP_VALID),
	.period_bytes_min = 256,
	.period_bytes_max = 2 * 1024,
	.periods_min = 2,
	.periods_max = 4,
	.buffer_bytes_max = 2 * 2 * 1024,
};

static int mt6885_mt6359_vow_startup(struct snd_pcm_substream *substream)
{
	int ret = snd_soc_set_runtime_hwparams(substream, &mt6885_mt6359_vow_hardware);

	if (ret)
		return ret;
	return mt6885_afe_gpio_request(get_afe_base(), true, MT6885_DAI_VOW, 0);
}

static void mt6885_mt6359_vow_shutdown(struct snd_pcm_substream *substream)
{
	mt6885_afe_gpio_request(get_afe_base(), false, MT6885_DAI_VOW, 0);
}

static const struct snd_soc_ops mt6885_mt6359_vow_ops = {
	.startup = mt6885_mt6359_vow_startup,
	.shutdown = mt6885_mt6359_vow_shutdown,
};
#endif  // #ifdef CHOPIN_VOW

static struct snd_soc_dai_link mt6885_mt6359_dai_links[] = {
	/* Front End DAI links */
	{
		.name = "Playback_1",
		.stream_name = "Playback_1",
		.trigger = {SND_SOC_DPCM_TRIGGER_PRE,
			    SND_SOC_DPCM_TRIGGER_PRE},
		.dynamic = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("DL1") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.playback_only = 1,
	},
	{
		.name = "Playback_12",
		.stream_name = "Playback_12",
		.trigger = {SND_SOC_DPCM_TRIGGER_PRE,
			    SND_SOC_DPCM_TRIGGER_PRE},
		.dynamic = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("DL12") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.playback_only = 1,
	},
	{
		.name = "Playback_2",
		.stream_name = "Playback_2",
		.trigger = {SND_SOC_DPCM_TRIGGER_PRE,
			    SND_SOC_DPCM_TRIGGER_PRE},
		.dynamic = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("DL2") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.playback_only = 1,
	},
	{
		.name = "Playback_3",
		.stream_name = "Playback_3",
		.trigger = {SND_SOC_DPCM_TRIGGER_PRE,
			    SND_SOC_DPCM_TRIGGER_PRE},
		.dynamic = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("DL3") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.playback_only = 1,
	},
	{
		.name = "Playback_4",
		.stream_name = "Playback_4",
		.trigger = {SND_SOC_DPCM_TRIGGER_PRE,
			    SND_SOC_DPCM_TRIGGER_PRE},
		.dynamic = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("DL4") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.playback_only = 1,
	},
	{
		.name = "Playback_5",
		.stream_name = "Playback_5",
		.trigger = {SND_SOC_DPCM_TRIGGER_PRE,
			    SND_SOC_DPCM_TRIGGER_PRE},
		.dynamic = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("DL5") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.playback_only = 1,
	},
	{
		.name = "Playback_6",
		.stream_name = "Playback_6",
		.trigger = {SND_SOC_DPCM_TRIGGER_PRE,
			    SND_SOC_DPCM_TRIGGER_PRE},
		.dynamic = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("DL6") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.playback_only = 1,
	},
	{
		.name = "Playback_7",
		.stream_name = "Playback_7",
		.trigger = {SND_SOC_DPCM_TRIGGER_PRE,
			    SND_SOC_DPCM_TRIGGER_PRE},
		.dynamic = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("DL7") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.playback_only = 1,
	},
	{
		.name = "Playback_8",
		.stream_name = "Playback_8",
		.trigger = {SND_SOC_DPCM_TRIGGER_PRE,
			    SND_SOC_DPCM_TRIGGER_PRE},
		.dynamic = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("DL8") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.playback_only = 1,
	},
	{
		.name = "Playback_9",
		.stream_name = "Playback_9",
		.trigger = {SND_SOC_DPCM_TRIGGER_PRE,
			    SND_SOC_DPCM_TRIGGER_PRE},
		.dynamic = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("DL9") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.playback_only = 1,
	},
	{
		.name = "Capture_1",
		.stream_name = "Capture_1",
		.trigger = {SND_SOC_DPCM_TRIGGER_PRE,
			    SND_SOC_DPCM_TRIGGER_PRE},
		.dynamic = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("UL1") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.capture_only = 1,
	},
	{
		.name = "Capture_2",
		.stream_name = "Capture_2",
		.trigger = {SND_SOC_DPCM_TRIGGER_PRE,
			    SND_SOC_DPCM_TRIGGER_PRE},
		.dynamic = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("UL2") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.capture_only = 1,
	},
	{
		.name = "Capture_3",
		.stream_name = "Capture_3",
		.trigger = {SND_SOC_DPCM_TRIGGER_PRE,
			    SND_SOC_DPCM_TRIGGER_PRE},
		.dynamic = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("UL3") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.capture_only = 1,
	},
	{
		.name = "Capture_4",
		.stream_name = "Capture_4",
		.trigger = {SND_SOC_DPCM_TRIGGER_PRE,
			    SND_SOC_DPCM_TRIGGER_PRE},
		.dynamic = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("UL4") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.capture_only = 1,
	},
	{
		.name = "Capture_5",
		.stream_name = "Capture_5",
		.trigger = {SND_SOC_DPCM_TRIGGER_PRE,
			    SND_SOC_DPCM_TRIGGER_PRE},
		.dynamic = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("UL5") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.capture_only = 1,
	},
	{
		.name = "Capture_6",
		.stream_name = "Capture_6",
		.trigger = {SND_SOC_DPCM_TRIGGER_PRE,
			    SND_SOC_DPCM_TRIGGER_PRE},
		.dynamic = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("UL6") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.capture_only = 1,
	},
	{
		.name = "Capture_7",
		.stream_name = "Capture_7",
		.trigger = {SND_SOC_DPCM_TRIGGER_PRE,
			    SND_SOC_DPCM_TRIGGER_PRE},
		.dynamic = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("UL7") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.capture_only = 1,
	},
	{
		.name = "Capture_8",
		.stream_name = "Capture_8",
		.trigger = {SND_SOC_DPCM_TRIGGER_PRE,
			    SND_SOC_DPCM_TRIGGER_PRE},
		.dynamic = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("UL8") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.capture_only = 1,
	},
	{
		.name = "Capture_Mono_1",
		.stream_name = "Capture_Mono_1",
		.trigger = {SND_SOC_DPCM_TRIGGER_PRE,
			    SND_SOC_DPCM_TRIGGER_PRE},
		.dynamic = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("UL_MONO_1") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.capture_only = 1,
	},
	{
		.name = "Capture_Mono_2",
		.stream_name = "Capture_Mono_2",
		.trigger = {SND_SOC_DPCM_TRIGGER_PRE,
			    SND_SOC_DPCM_TRIGGER_PRE},
		.dynamic = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("UL_MONO_2") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.capture_only = 1,
	},
	{
		.name = "Capture_Mono_3",
		.stream_name = "Capture_Mono_3",
		.trigger = {SND_SOC_DPCM_TRIGGER_PRE,
			    SND_SOC_DPCM_TRIGGER_PRE},
		.dynamic = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("UL_MONO_3") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.capture_only = 1,
	},
	{
		.name = "Playback_HDMI",
		.stream_name = "Playback_HDMI",
		.trigger = {SND_SOC_DPCM_TRIGGER_PRE,
			    SND_SOC_DPCM_TRIGGER_PRE},
		.dynamic = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("HDMI") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.playback_only = 1,
	},
	{
		.name = "Hostless_LPBK",
		.stream_name = "Hostless_LPBK",
		.trigger = {SND_SOC_DPCM_TRIGGER_PRE,
			    SND_SOC_DPCM_TRIGGER_PRE},
		.dynamic = 1,
		.ignore_suspend = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("Hostless LPBK DAI") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
	},
	{
		.name = "Hostless_FM",
		.stream_name = "Hostless_FM",
		.trigger = {SND_SOC_DPCM_TRIGGER_PRE,
			    SND_SOC_DPCM_TRIGGER_PRE},
		.dynamic = 1,
		.ignore_suspend = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("Hostless FM DAI") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
	},
	{
		.name = "Hostless_Speech",
		.stream_name = "Hostless_Speech",
		.trigger = {SND_SOC_DPCM_TRIGGER_PRE,
			    SND_SOC_DPCM_TRIGGER_PRE},
		.dynamic = 1,
		.ignore_suspend = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("Hostless Speech DAI") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
	},
	{
		.name = "Hostless_Sph_Echo_Ref",
		.stream_name = "Hostless_Sph_Echo_Ref",
		.trigger = {SND_SOC_DPCM_TRIGGER_PRE,
			    SND_SOC_DPCM_TRIGGER_PRE},
		.dynamic = 1,
		.ignore_suspend = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("Hostless_Sph_Echo_Ref_DAI") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
	},
	{
		.name = "Hostless_Spk_Init",
		.stream_name = "Hostless_Spk_Init",
		.trigger = {SND_SOC_DPCM_TRIGGER_PRE,
			    SND_SOC_DPCM_TRIGGER_PRE},
		.dynamic = 1,
		.ignore_suspend = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("Hostless_Spk_Init_DAI") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
	},
	{
		.name = "Hostless_ADDA_DL_I2S_OUT",
		.stream_name = "Hostless_ADDA_DL_I2S_OUT",
		.trigger = {SND_SOC_DPCM_TRIGGER_PRE,
			    SND_SOC_DPCM_TRIGGER_PRE},
		.dynamic = 1,
		.ignore_suspend = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("Hostless_ADDA_DL_I2S_OUT DAI") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.playback_only = 1,
	},
	{
		.name = "Hostless_SRC_1",
		.stream_name = "Hostless_SRC_1",
		.trigger = {SND_SOC_DPCM_TRIGGER_PRE,
			    SND_SOC_DPCM_TRIGGER_PRE},
		.dynamic = 1,
		.ignore_suspend = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("Hostless_SRC_1_DAI") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
	},
	{
		.name = "Hostless_SRC_Bargein",
		.stream_name = "Hostless_SRC_Bargein",
		.trigger = {SND_SOC_DPCM_TRIGGER_PRE,
			    SND_SOC_DPCM_TRIGGER_PRE},
		.dynamic = 1,
		.ignore_suspend = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("Hostless_SRC_Bargein_DAI") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
	},
	/* Back End DAI links */
	{
		.name = "Primary Codec",
		.no_pcm = 1,
		.ignore_suspend = 1,
		.init = mt6885_mt6359_init,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("ADDA") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = (struct snd_soc_dai_link_component[]) { COMP_CODEC("mt6359-sound", "mt6359-snd-codec-aif1") },
		.num_codecs = 1,
	},
	{
		.name = "Primary Codec CH34",
		.no_pcm = 1,
		.ignore_suspend = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("ADDA_CH34") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = (struct snd_soc_dai_link_component[]) { COMP_CODEC("mt6359-sound", "mt6359-snd-codec-aif2") },
		.num_codecs = 1,
	},
	{
		.name = "AP_DMIC",
		.no_pcm = 1,
		.ignore_suspend = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("AP_DMIC") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.capture_only = 1,
	},
	{
		.name = "AP_DMIC_CH34",
		.no_pcm = 1,
		.ignore_suspend = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("AP_DMIC_CH34") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.capture_only = 1,
	},
	{
		.name = "I2S3",
		.no_pcm = 1,
		.ignore_suspend = 1,
		.be_hw_params_fixup = mt6885_i2s_hw_params_fixup,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("I2S3") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.ops = &mt6885_mt6359_i2s_ops,
		.playback_only = 1,
	},
	{
		.name = "I2S0",
		.no_pcm = 1,
		.ignore_suspend = 1,
		.be_hw_params_fixup = mt6885_i2s_hw_params_fixup,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("I2S0") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.ops = &mt6885_mt6359_i2s_ops,
		.capture_only = 1,
	},
	{
		.name = "I2S1",
		.no_pcm = 1,
		.ignore_suspend = 1,
		.be_hw_params_fixup = mt6885_i2s_hw_params_fixup,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("I2S1") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.playback_only = 1,
	},
	{
		.name = "I2S2",
		.no_pcm = 1,
		.ignore_suspend = 1,
		.be_hw_params_fixup = mt6885_i2s_hw_params_fixup,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("I2S2") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.capture_only = 1,
	},
	{
		.name = "I2S5",
		.no_pcm = 1,
		.ignore_suspend = 1,
		.be_hw_params_fixup = mt6885_i2s_hw_params_fixup,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("I2S5") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.playback_only = 1,
	},
	{
		.name = "I2S6",
		.no_pcm = 1,
		.ignore_suspend = 1,
		.be_hw_params_fixup = mt6885_i2s_hw_params_fixup,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("I2S6") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.capture_only = 1,
	},
	{
		.name = "I2S7",
		.no_pcm = 1,
		.ignore_suspend = 1,
		.be_hw_params_fixup = mt6885_i2s_hw_params_fixup,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("I2S7") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.playback_only = 1,
	},
	{
		.name = "I2S8",
		.no_pcm = 1,
		.ignore_suspend = 1,
		.be_hw_params_fixup = mt6885_i2s_hw_params_fixup,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("I2S8") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.capture_only = 1,
	},
	{
		.name = "I2S9",
		.no_pcm = 1,
		.ignore_suspend = 1,
		.be_hw_params_fixup = mt6885_i2s_hw_params_fixup,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("I2S9") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.playback_only = 1,
	},
	{
		.name = "HW Gain 1",
		.no_pcm = 1,
		.ignore_suspend = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("HW Gain 1") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
	},
	{
		.name = "HW Gain 2",
		.no_pcm = 1,
		.ignore_suspend = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("HW Gain 2") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
	},
	{
		.name = "HW_SRC_1",
		.no_pcm = 1,
		.ignore_suspend = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("HW_SRC_1") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
	},
	{
		.name = "HW_SRC_2",
		.no_pcm = 1,
		.ignore_suspend = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("HW_SRC_2") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
	},
	{
		.name = "CONNSYS_I2S",
		.no_pcm = 1,
		.ignore_suspend = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("CONNSYS_I2S") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.capture_only = 1,
	},
	{
		.name = "PCM 1",
		.no_pcm = 1,
		.ignore_suspend = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("PCM 1") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
	},
	{
		.name = "PCM 2",
		.no_pcm = 1,
		.ignore_suspend = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("PCM 2") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
	},
	{
		.name = "TDM",
		.no_pcm = 1,
		.ignore_suspend = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("TDM") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.playback_only = 1,
	},
	{
		.name = "TDM_DPTX",
		.no_pcm = 1,
		.ignore_suspend = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("TDM_DPTX") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.playback_only = 1,
	},
	/* dummy BE for ul memif to record from dl memif */
	{
		.name = "Hostless_UL1",
		.no_pcm = 1,
		.ignore_suspend = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("Hostless_UL1 DAI") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.capture_only = 1,
	},
	{
		.name = "Hostless_UL2",
		.no_pcm = 1,
		.ignore_suspend = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("Hostless_UL2 DAI") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.capture_only = 1,
	},
	{
		.name = "Hostless_UL3",
		.no_pcm = 1,
		.ignore_suspend = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("Hostless_UL3 DAI") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.capture_only = 1,
	},
	{
		.name = "Hostless_UL6",
		.no_pcm = 1,
		.ignore_suspend = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("Hostless_UL6 DAI") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.capture_only = 1,
	},
	{
		.name = "Hostless_DSP_DL",
		.no_pcm = 1,
		.ignore_suspend = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("Hostless_DSP_DL DAI") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.playback_only = 1,
	},
	{
		.name = "Hostless_HW_Gain_AAudio",
		.stream_name = "Hostless_HW_Gain_AAudio",
		.trigger = {SND_SOC_DPCM_TRIGGER_PRE,
			    SND_SOC_DPCM_TRIGGER_PRE},
		.dynamic = 1,
		.ignore_suspend = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("Hostless HW Gain AAudio DAI") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.capture_only = 1,
	},
	{
		.name = "Hostless_SRC_AAudio",
		.stream_name = "Hostless_SRC_AAudio",
		.trigger = {SND_SOC_DPCM_TRIGGER_PRE,
			    SND_SOC_DPCM_TRIGGER_PRE},
		.dynamic = 1,
		.ignore_suspend = 1,
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("Hostless SRC AAudio DAI") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
	},
	/* BTCVSD */
#ifdef CONFIG_SND_SOC_MTK_BTCVSD
	{
		.name = "BTCVSD",
		.stream_name = "BTCVSD",
		.cpus = &snd_soc_dummy_dlc,
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM("18830000.mtk-btcvsd-snd") },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
	},
#endif
#if defined(CONFIG_SND_SOC_MTK_AUDIO_DSP)
	{
		.name = "Offload_Playback",
		.id = 60,
		.stream_name = "Offload_Playback",
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("audio_task_offload_dai") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM("snd_audio_dsp") },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
	},
	{
		.name = "DSP_Playback_Voip",
		.id = 61,
		.stream_name = "DSP_Playback_Voip",
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("audio_task_voip_dai") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM("snd_audio_dsp") },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
	},
	{
		.name = "DSP_Playback_Primary",
		.id = 62,
		.stream_name = "DSP_Playback_Primary",
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("audio_task_primary_dai") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM("snd_audio_dsp") },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
	},
	{
		.name = "DSP_Playback_DeepBuf",
		.id = 63,
		.stream_name = "DSP_Playback_DeepBuf",
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("audio_task_deepbuf_dai") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM("snd_audio_dsp") },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
	},
	{
		.name = "DSP_Playback_Playback",
		.id = 64,
		.stream_name = "DSP_Playback_Playback",
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("audio_task_Playback_dai") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM("snd_audio_dsp") },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
	},
	{
		.name = "DSP_Capture_Ul1",
		.id = 65,
		.stream_name = "DSP_Capture_Ul1",
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("audio_task_capture_ul1_dai") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM("snd_audio_dsp") },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
	},
	{
		.name = "DSP_Call_Final",
		.id = 66,
		.stream_name = "DSP_Call_Final",
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("audio_task_call_final_dai") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM("snd_audio_dsp") },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
	},
	{
		.name = "DSP_Playback_Fast",
		.id = 67,
		.stream_name = "DSP_Playback_Fast",
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("audio_task_fast_dai") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM("snd_audio_dsp") },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
	},
	{
		.name = "DSP_Playback_Ktv",
		.id = 68,
		.stream_name = "DSP_Playback_Ktv",
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("audio_task_ktv_dai") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM("snd_audio_dsp") },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
	},
	{
		.name = "DSP_Capture_Raw",
		.id = 69,
		.stream_name = "DSP_Capture_Raw",
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("audio_task_capture_raw_dai") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM("snd_audio_dsp") },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
	},
	{
		.name = "DSP_Playback_Fm_Adsp",
		.id = 70,
		.stream_name = "DSP_Playback_Fm_Adsp",
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("audio_task_fm_adsp_dai") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM("snd_audio_dsp") },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
	},
	{
		.name = "DSP_Playback_A2DP",
		.id = 71,
		.stream_name = "DSP_Playback_A2DP",
		.cpus = (struct snd_soc_dai_link_component[]) { COMP_CPU("audio_task_a2dp_dai") },
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM("snd_audio_dsp") },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
	},
#endif
#ifdef CHOPIN_VOW
	{
		.name = "VOW_Capture",
		.capture_only = 1,
		.stream_name = "VOW_Capture",
		.ignore_suspend = 1,
		.ops = &mt6885_mt6359_vow_ops,
		.cpus = &snd_soc_dummy_dlc,
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM(NULL) },
		.num_platforms = 1,
		.codecs = (struct snd_soc_dai_link_component[]) { COMP_CODEC("mt6359-sound", "mt6359-snd-codec-vow") },
		.num_codecs = 1,
	},
#endif  // #ifdef CHOPIN_VOW
#if defined(CONFIG_SND_SOC_MTK_SCP_SMARTPA)
	{
		.name = "SCP_SPK_Playback",
		.stream_name = "SCP_SPK_Playback",
		.cpus = &snd_soc_dummy_dlc,
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM("snd_scp_spk") },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
	},
#endif
#if defined(CONFIG_MTK_ULTRASND_PROXIMITY)
	{
		.name = "SCP_ULTRA_Playback",
		.id = 73,
		.stream_name = "SCP_ULTRA_Playback",
		.cpus = &snd_soc_dummy_dlc,
		.num_cpus = 1,
		.platforms = (struct snd_soc_dai_link_component[]) { COMP_PLATFORM("snd_scp_ultra") },
		.num_platforms = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
	},
#endif
};

static_assert(ARRAY_SIZE(mt6885_mt6359_dai_links) == 74);

static struct snd_soc_card mt6885_mt6359_soc_card = {
	.name = "mt6885mt6359",
	.owner = THIS_MODULE,
	.dai_link = mt6885_mt6359_dai_links,
	.num_links = ARRAY_SIZE(mt6885_mt6359_dai_links),


	.controls = mt6885_mt6359_controls,
	.num_controls = ARRAY_SIZE(mt6885_mt6359_controls),
	.dapm_widgets = mt6885_mt6359_widgets,
	.num_dapm_widgets = ARRAY_SIZE(mt6885_mt6359_widgets),
	.dapm_routes = mt6885_mt6359_routes,
	.num_dapm_routes = ARRAY_SIZE(mt6885_mt6359_routes),
};

static int mt6885_mt6359_dev_probe(struct platform_device *pdev)
{
	struct snd_soc_card *card = &mt6885_mt6359_soc_card;
	struct device_node *platform_node, *speakers;
	int ret = 0, i;

	platform_node = of_parse_phandle(pdev->dev.of_node, "mediatek,platform", 0);
	if (!platform_node)
		return -EINVAL;
	speakers = of_get_child_by_name(pdev->dev.of_node, "speaker-codecs");
	if (!speakers) {
		of_node_put(platform_node);
		return -EINVAL;
	}
	for (i = 0; i < card->num_links; ++i) {
		struct snd_soc_dai_link *link = &card->dai_link[i];

		if (!link->platforms->name)
			link->platforms->of_node = platform_node;
		if (!strcmp(link->name, "I2S3") || !strcmp(link->name, "I2S0")) {
			ret = snd_soc_of_get_dai_link_codecs(&pdev->dev, speakers, link);
			if (ret)
				break;
		}
	}
	of_node_put(speakers);
	of_node_put(platform_node);
	if (ret)
		return ret;
	card->dev = &pdev->dev;

	ret = devm_snd_soc_register_card(&pdev->dev, card);
	if (ret)
		dev_err(&pdev->dev, "%s snd_soc_register_card fail %d\n",
			__func__, ret);
	return ret;
}

#ifdef CONFIG_OF
static const struct of_device_id mt6885_mt6359_dt_match[] = {
	{.compatible = "mediatek,mt6885-mt6359-sound",},
	{}
};
#endif

static const struct dev_pm_ops mt6885_mt6359_pm_ops = {
	.poweroff = snd_soc_poweroff,
	.restore = snd_soc_resume,
};

static struct platform_driver mt6885_mt6359_driver = {
	.driver = {
		.name = "mt6885-mt6359",
		.suppress_bind_attrs = true,
#ifdef CONFIG_OF
		.of_match_table = mt6885_mt6359_dt_match,
#endif
		.pm = &mt6885_mt6359_pm_ops,
	},
	.probe = mt6885_mt6359_dev_probe,
};

static struct platform_driver * const chopin_drivers[] = {
	&chopin_accdet_driver, &mtk_btcvsd_snd_driver, &dsp_pcm_driver,
	&mt6359_platform_driver, &chopin_ultra_driver, &mt6885_afe_pcm_driver, &mt6885_mt6359_driver,
};

/* The firmware queues, IRQs and feature timers live for the entire boot.
 * Check the LK handoff before registering any irreversible callbacks.
 */
static int __init chopin_init(void)
{
	struct device_node *np __free(device_node) =
		of_find_compatible_node(NULL, NULL, "mediatek,mediatek,reserve-memory-adsp");
	struct resource res;
	int ret;

	if (!np || !of_property_read_bool(np, "no-map") ||
	    of_address_to_resource(np, 0, &res) || res.start != 0x76000000 ||
	    resource_size(&res) != 0xe30000)
		return -ENODEV;
	ret = elliptic_init();
	if (ret)
		return ret;
	ret = chopin_usip_init();
	if (ret)
		pr_warn("chopin: USIP cache layout unavailable (%d)\n", ret);
	ret = adsp_init();
	if (!ret)
		ret = adsp_late_init();
	if (!ret)
		ret = audio_ipi_driver_init();
	if (!ret)
		ret = adsp_module_init();
	if (!ret)
		ret = i2c_add_driver(&chopin_amp_driver);
	if (!ret)
		ret = platform_register_drivers(chopin_drivers, ARRAY_SIZE(chopin_drivers));
	if (ret) {
		elliptic_exit();
		/* Driver text must remain resident after firmware callbacks exist. */
		pr_err("chopin: audio initialization stopped (%d), no card registered\n", ret);
	}
	return 0;
}
module_init(chopin_init);

/* Module information */
MODULE_DESCRIPTION("MT6885 MT6359 ALSA SoC machine driver");
MODULE_AUTHOR("Shane Chien <shane.chien@mediatek.com>");
MODULE_LICENSE("GPL v2");
MODULE_ALIAS("mt6885 mt6359 soc card");
