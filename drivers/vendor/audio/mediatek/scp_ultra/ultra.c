// SPDX-License-Identifier: GPL-2.0
// Copyright (C) 2018 MediaTek Inc.
// MT6885 SCP ultrasound, component API and bounded Core0 transport.
#include <linux/pm_runtime.h>
#include <linux/pm_wakeup.h>
#include "bridge.h"
#include "mtk-scp-ultra-common.h"
#include "mtk-base-scp-ultra.h"
#include "mtk-scp-ultra-mem-control.h"
#include "mtk-base-afe.h"
#include "../mt6885/mt6885-afe-common.h"
#include "mtk-afe-fe-dai.h"
#include "mtk-sram-manager.h"
#include "audio_ultra_msg_id.h"
#include "elliptic_data_io.h"
#include "elliptic_mixer_controls.h"

static DEFINE_MUTEX(engine_lock);
static struct wakeup_source *ultra_ws;
/* don't use this directly if not necessary */
static struct mtk_base_scp_ultra *local_base_scp_ultra;
static struct mtk_base_afe *local_scp_ultra_afe;

int ultra_set_afe_base(struct mtk_base_afe *afe)
{
	if (!afe) {
		pr_err("%s(), afe is NULL", __func__);
		return -1;
	}

	local_scp_ultra_afe = afe;
	return 0;
}

struct mtk_base_afe *ultra_get_afe_base(void)
{
	if (!local_scp_ultra_afe)
		pr_err("%s(), local_scp_ultra_afe is NULL", __func__);

	return local_scp_ultra_afe;
}

int set_scp_ultra_base(struct mtk_base_scp_ultra *scp_ultra)
{
	if (!scp_ultra) {
		pr_err("%s(), scp_ultra is NULL", __func__);
		return -1;
	}

	local_base_scp_ultra = scp_ultra;
	return 0;

}

void *get_scp_ultra_base(void)
{
	if (!local_base_scp_ultra)
		pr_err("%s(), local_base_scp_ultra is NULL", __func__);

	return local_base_scp_ultra;
}

void set_afe_dl_irq_target(int scp_enable)
{
	struct mtk_base_afe *afe = ultra_get_afe_base();
	struct mtk_base_scp_ultra *scp_ultra = get_scp_ultra_base();
	struct mtk_base_afe_memif *memif =
		&afe->memif[scp_ultra->ultra_mem.ultra_dl_memif_id];
	struct mtk_base_afe_irq *irqs = &afe->irqs[memif->irq_usage];
	const struct mtk_base_irq_data *irq_data = irqs->irq_data;

	if (scp_enable) {
		regmap_update_bits(afe->regmap,
				irq_data->irq_ap_en_reg,
				0x1 << irq_data->irq_ap_en_shift,
				0x0);
		regmap_update_bits(afe->regmap,
				irq_data->irq_scp_en_reg,
				0x1 << irq_data->irq_scp_en_shift,
				0x1 << irq_data->irq_scp_en_shift);
	} else {
		regmap_update_bits(afe->regmap,
				irq_data->irq_scp_en_reg,
				0x1 << irq_data->irq_scp_en_shift,
				0);
		regmap_update_bits(afe->regmap,
				   irq_data->irq_ap_en_reg,
				   0x1 << irq_data->irq_ap_en_shift,
				   0x1 << irq_data->irq_ap_en_shift);
	}
	pr_debug("%s(), scp_en=%d,memif=%d,ap_en_reg:0x%x,scp_en_reg:0x%x\n",
		 __func__,
		 scp_enable,
		 scp_ultra->ultra_mem.ultra_dl_memif_id,
		 irq_data->irq_ap_en_reg,
		 irq_data->irq_scp_en_reg);
}
void set_afe_ul_irq_target(int scp_enable)
{
	struct mtk_base_afe *afe = ultra_get_afe_base();
	struct mtk_base_scp_ultra *scp_ultra = get_scp_ultra_base();
	struct mtk_base_afe_memif *memif =
		&afe->memif[scp_ultra->ultra_mem.ultra_ul_memif_id];
	struct mtk_base_afe_irq *irqs = &afe->irqs[memif->irq_usage];
	const struct mtk_base_irq_data *irq_data = irqs->irq_data;

	if (scp_enable) {
		regmap_update_bits(afe->regmap,
				   irq_data->irq_ap_en_reg,
				   0x1 << irq_data->irq_ap_en_shift,
				   0x0);

		regmap_update_bits(afe->regmap,
				   irq_data->irq_scp_en_reg,
				   0x1 << irq_data->irq_scp_en_shift,
				   0x1 << irq_data->irq_scp_en_shift);
	} else {
		regmap_update_bits(afe->regmap,
				   irq_data->irq_scp_en_reg,
				   0x1 << irq_data->irq_scp_en_shift,
				   0);

		regmap_update_bits(afe->regmap,
				   irq_data->irq_ap_en_reg,
				   0x1 << irq_data->irq_ap_en_shift,
				   0x1 << irq_data->irq_ap_en_shift);
	}
	pr_debug("%s(),scp_en=%d,memif=%d,ap_en_reg:0x%x,scp_en_reg:0x%x\n",
		 __func__,
		 scp_enable,
		 scp_ultra->ultra_mem.ultra_ul_memif_id,
		 irq_data->irq_ap_en_reg,
		 irq_data->irq_scp_en_reg);
}
int mtk_scp_ultra_free_mem(struct snd_pcm_substream *substream,
			   struct mtk_base_afe *afe)
{
	struct snd_soc_pcm_runtime *rtd = substream->private_data;
	int id = snd_soc_rtd_to_cpu(rtd, 0)->id;
	struct mtk_base_afe_memif *memif = &afe->memif[id];
	struct mtk_base_scp_ultra *scp_ultra = get_scp_ultra_base();

	dev_info(scp_ultra->dev, "%s(), %s\n", __func__, memif->data->name);

	if (memif->using_sram) {
		memif->using_sram = 0;
		mtk_audio_sram_free(afe->sram, substream);
	}

	return 0;
}

int mtk_scp_ultra_allocate_mem(struct snd_pcm_substream *substream,
			       dma_addr_t *phys_addr,
			       unsigned char **virt_addr,
			       unsigned int size,
			       snd_pcm_format_t format,
			       struct mtk_base_afe *afe)
{
	struct snd_soc_pcm_runtime *rtd = substream->private_data;
	struct mtk_base_scp_ultra *scp_ultra = get_scp_ultra_base();
	struct mtk_base_scp_ultra_mem *ultra_mem = &scp_ultra->ultra_mem;
	struct audio_ultra_dram *ultra_resv_mem = &scp_ultra->ultra_reserve_dram;
	int id = snd_soc_rtd_to_cpu(rtd, 0)->id;
	struct mtk_base_afe_memif *memif = &afe->memif[id];
	struct snd_dma_buffer *ultra_dma_buf = NULL;
	int buf_offset;
	int ret;

	if (id == scp_ultra->scp_ultra_dl_memif_id) {
		ultra_dma_buf = &ultra_mem->ultra_dl_dma_buf;
		buf_offset = ULTRA_BUF_OFFSET;
	} else if (id == scp_ultra->scp_ultra_ul_memif_id) {
		ultra_dma_buf = &ultra_mem->ultra_ul_dma_buf;
		buf_offset = ULTRA_BUF_OFFSET * 2;
	}  else {
		dev_err(scp_ultra->dev, "%s(), wrong memif id\n", __func__);
		return -EINVAL;
	}

	ultra_dma_buf->bytes = size;
	if (memif->use_dram_only == 0 &&
	    mtk_audio_sram_allocate(afe->sram,
				    &ultra_dma_buf->addr,
				    &ultra_dma_buf->area,
				    ultra_dma_buf->bytes,
				    substream,
				    format,
				    false) == 0) {
		memif->using_sram = 1;
	} else {
		memif->using_sram = 0;
		if (size > ultra_resv_mem->size - buf_offset)
			return -ENOMEM;
		ultra_dma_buf->addr =
			ultra_resv_mem->phy_addr + buf_offset;
		ultra_dma_buf->area =
			ultra_resv_mem->vir_addr + buf_offset;
	}

	*phys_addr = ultra_dma_buf->addr;
	*virt_addr = ultra_dma_buf->area;
	memset_io(ultra_dma_buf->area, 0, ultra_dma_buf->bytes);

	/* set memif addr */
	ret = mtk_memif_set_addr(afe, id,
				 ultra_dma_buf->area,
				 ultra_dma_buf->addr,
				 ultra_dma_buf->bytes);
	if (ret) {
		dev_err(afe->dev, "%s(), error, id %d, set addr, ret %d\n",
			__func__, id, ret);
		return ret;
	}

	dev_info(scp_ultra->dev,
		 "%s(), ultra VA:0x%p,PA:0x%llx,size:%zu,using_sram=%d\n",
		 __func__,
		 ultra_dma_buf->area,
		 ultra_dma_buf->addr,
		 ultra_dma_buf->bytes,
		 memif->using_sram);

	if (!memif->using_sram && afe->request_dram_resource)
		afe->request_dram_resource(afe->dev);

	return 0;
}
#define MTK_PCM_RATES (SNDRV_PCM_RATE_8000_48000 |\
			SNDRV_PCM_RATE_88200 |\
			SNDRV_PCM_RATE_96000 |\
			SNDRV_PCM_RATE_176400 |\
			SNDRV_PCM_RATE_192000)

#define MTK_PCM_FORMATS (SNDRV_PCM_FMTBIT_S16_LE |\
			SNDRV_PCM_FMTBIT_S24_LE |\
			SNDRV_PCM_FMTBIT_S32_LE)

static const struct snd_pcm_hardware scp_ultra_hardware = {
	.info = (SNDRV_PCM_INFO_MMAP |
			SNDRV_PCM_INFO_NO_PERIOD_WAKEUP |
			SNDRV_PCM_INFO_INTERLEAVED |
			SNDRV_PCM_INFO_RESUME |
			SNDRV_PCM_INFO_MMAP_VALID),
	.formats = (SNDRV_PCM_FMTBIT_S16_LE |
			SNDRV_PCM_FMTBIT_S24_LE |
			SNDRV_PCM_FMTBIT_S32_LE),
	.rates = MTK_PCM_RATES,
	.period_bytes_min = 256,
	.period_bytes_max = 0xC000,
	.periods_min = 2,
	.periods_max = 4096,
	.buffer_bytes_max = 0xC000,
	.fifo_size = 0,
};
static struct ultra_param_config param_config = {
	.rate_in = 48000,
	.rate_out = 48000,
	.channel_in = 2,
	.channel_out = 2,
	.format_in = HAL_FORMAT_S16_LE,
	.format_out = HAL_FORMAT_S16_LE,
	.period_in_size = DEFAULT_UL_PERIOD_SIZE,
	.period_out_size = DEFAULT_DL_PERIOD_SIZE,
	.target_out_channel = ULTRASOUND_TARGET_OUT_CHANNEL_LEFT
};

static struct ultra_gain_config gain_config = {
	.mic_gain = 0,
	.receiver_gain = 0
};

static int ultra_send(u8 id, const u32 *payload, u32 n, bool ack)
{
	u32 frame[9] = { id | (ack ? BIT(8) : 0), n };
	u32 response[2], event[5];
	int ret, i;

	if (n > 7)
		return -EMSGSIZE;
	if (n)
		memcpy(frame + 2, payload, n * sizeof(*payload));
	/* Clear only a prior completed response, before submitting the command. */
	chopin_scp_audio_receive(27, response, 2);
	ret = chopin_scp_audio_send(26, frame, sizeof(frame));
	if (ret || !ack)
		return ret;
	for (i = 0; i < 20; ++i) {
		chopin_scp_audio_receive(28, event, 5);
		ret = chopin_scp_audio_receive(27, response, 2);
		if (!ret && (response[0] & 0xffff) == (id | 0x200))
			return 0;
		if (ret && ret != -EAGAIN)
			return ret;
		usleep_range(500, 800);
	}
	return -ETIMEDOUT;
}

static int ultra_stream_refs;
static DEFINE_SPINLOCK(ultra_trigger_lock);

static int engine_set(struct snd_kcontrol *k, struct snd_ctl_elem_value *v)
{
	struct mtk_base_scp_ultra *u = get_scp_ultra_base();
	struct mtk_base_afe *afe = ultra_get_afe_base();
	struct ultra_param_config *p = &param_config;
	u32 cmd = v->value.integer.value[0];
	u32 prev_state;
	unsigned long flags;
	int ret;
	bool on;

	guard(mutex)(&engine_lock);
	prev_state = u->usnd_state;
	if (cmd == prev_state)
		return 0;
	on = prev_state != SCP_ULTRA_STATE_OFF;
	switch (cmd) {
	case SCP_ULTRA_STATE_ON: {
		u32 payload[] = { p->rate_out, p->channel_out, p->period_out_size,
				  p->rate_in, p->channel_in, p->period_in_size,
				  p->target_out_channel };
		if (on)
			return -EBUSY;
		ret = pm_runtime_resume_and_get(afe->dev);
		if (ret < 0)
			return ret;
		__pm_stay_awake(ultra_ws);
		ret = ultra_send(AUDIO_TASK_USND_MSG_ID_ON, payload, 7, true);
		if (ret) {
			__pm_relax(ultra_ws);
			pm_runtime_put(afe->dev);
			return ret;
		}
		afe->memif[u->scp_ultra_dl_memif_id].scp_ultra_enable = true;
		afe->memif[u->scp_ultra_ul_memif_id].scp_ultra_enable = true;
		break;
	}
	case SCP_ULTRA_STATE_START:
	case SCP_ULTRA_STATE_STOP:
		if (!on)
			return -EINVAL;
		ret = ultra_send(cmd == SCP_ULTRA_STATE_START ?
				 AUDIO_TASK_USND_MSG_ID_START : AUDIO_TASK_USND_MSG_ID_STOP,
				 NULL, 0, true);
		if (ret)
			return ret;
		break;
	case SCP_ULTRA_STATE_OFF:
	case SCP_ULTRA_STATE_RECOVERY:
		if (!on)
			return 0;
		/* Refuse shutdown while PCM trigger holds active stream refs; publish OFF
		 * under ultra_trigger_lock before releasing runtime PM so no concurrent
		 * trigger START can touch AFE registers during/after shutdown.
		 */
		spin_lock_irqsave(&ultra_trigger_lock, flags);
		if (ultra_stream_refs > 0) {
			spin_unlock_irqrestore(&ultra_trigger_lock, flags);
			return -EBUSY;
		}
		u->usnd_state = SCP_ULTRA_STATE_OFF;
		spin_unlock_irqrestore(&ultra_trigger_lock, flags);
		if (prev_state == SCP_ULTRA_STATE_START)
			ultra_send(AUDIO_TASK_USND_MSG_ID_STOP, NULL, 0, true);
		ret = ultra_send(AUDIO_TASK_USND_MSG_ID_OFF, NULL, 0, true);
		afe->memif[u->scp_ultra_dl_memif_id].scp_ultra_enable = false;
		afe->memif[u->scp_ultra_ul_memif_id].scp_ultra_enable = false;
		__pm_relax(ultra_ws);
		pm_runtime_put(afe->dev);
		return ret;
	default:
		return -EINVAL;
	}
	spin_lock_irqsave(&ultra_trigger_lock, flags);
	u->usnd_state = cmd;
	spin_unlock_irqrestore(&ultra_trigger_lock, flags);
	return ret;
}

int elliptic_open_port(int portid)
{
	/* Match stock 4.14 elliptic.c: enable SCP ID_ELLIPTIC_FUSION via nanohub */
	return chopin_scp_elliptic_fusion_enable(true);
}

int elliptic_close_port(int portid)
{
	/* Match stock 4.14 elliptic.c: disable SCP ID_ELLIPTIC_FUSION via nanohub */
	return chopin_scp_elliptic_fusion_enable(false);
}

static int mtk_scp_ultra_param_config_get(struct snd_kcontrol *k, unsigned int __user *data,
					  unsigned int size)
{
	guard(mutex)(&engine_lock);
	if (size < sizeof(param_config))
		return -EINVAL;
	return copy_to_user(data, &param_config, sizeof(param_config)) ? -EFAULT : 0;
}

static int mtk_scp_ultra_param_config_set(struct snd_kcontrol *k, const unsigned int __user *data,
					  unsigned int size)
{
	struct ultra_param_config p;

	if (size < sizeof(p) || copy_from_user(&p, data, sizeof(p)))
		return -EFAULT;
	if (!p.period_in_size || !p.period_out_size || p.period_in_size > 0xffff ||
	    p.period_out_size > 0xffff || p.target_out_channel > 2 ||
	    !p.channel_in || !p.channel_out || p.channel_in > 2 || p.channel_out > 2 ||
	    p.rate_in < 8000 || p.rate_out < 8000 || p.rate_in > 192000 || p.rate_out > 192000)
		return -EINVAL;
	guard(mutex)(&engine_lock);
	param_config = p;
	return 0;
}

static int mtk_scp_ultra_gain_config_get(struct snd_kcontrol *k, unsigned int __user *data,
					 unsigned int size)
{
	guard(mutex)(&engine_lock);
	if (size < sizeof(gain_config))
		return -EINVAL;
	return copy_to_user(data, &gain_config, sizeof(gain_config)) ? -EFAULT : 0;
}

static int mtk_scp_ultra_gain_config_set(struct snd_kcontrol *k, const unsigned int __user *data,
					 unsigned int size)
{
	struct ultra_gain_config g;
	int ret;

	if (size < sizeof(g) || copy_from_user(&g, data, sizeof(g)))
		return -EFAULT;
	guard(mutex)(&engine_lock);
	ret = ultra_send(AUDIO_TASK_USND_MSG_ID_ANALOG_GAIN, (u32 *)&g, 2, false);
	if (!ret)
		gain_config = g;
	return ret;
}
static int mtk_scp_ultra_engine_state_get(struct snd_kcontrol *kcontrol,
					  struct snd_ctl_elem_value *ucontrol)
{
	struct mtk_base_scp_ultra *scp_ultra = get_scp_ultra_base();

	ucontrol->value.integer.value[0] = scp_ultra->usnd_state;
	return 0;
}
static const struct snd_kcontrol_new ultra_platform_kcontrols[] = {
	SND_SOC_BYTES_TLV("mtk_scp_ultra_param_config",
			  sizeof(struct ultra_param_config),
			  mtk_scp_ultra_param_config_get,
			  mtk_scp_ultra_param_config_set),
	SND_SOC_BYTES_TLV("mtk_scp_ultra_gain_config",
			  sizeof(struct ultra_gain_config),
			  mtk_scp_ultra_gain_config_get,
			  mtk_scp_ultra_gain_config_set),
	SOC_SINGLE_EXT("mtk_scp_ultra_engine_state",
		     SND_SOC_NOPM, 0, 0xff, 0,
		     mtk_scp_ultra_engine_state_get,
		     engine_set),
};
static int mtk_scp_ultra_pcm_start(struct snd_pcm_substream *substream)
{
	struct snd_soc_pcm_runtime *rtd = substream->private_data;
	struct mtk_base_scp_ultra *scp_ultra =
			get_scp_ultra_base();
	struct mtk_base_scp_ultra_mem *ultra_mem = &scp_ultra->ultra_mem;
	struct mtk_base_afe *afe = ultra_get_afe_base();
	struct mtk_base_afe_memif *memif =
		&afe->memif[ultra_mem->ultra_dl_memif_id];
	struct mtk_base_afe_memif *memiful =
		&afe->memif[ultra_mem->ultra_ul_memif_id];
	int irq_id_dl = memif->irq_usage;
	struct mtk_base_afe_irq *irqs_dl = &afe->irqs[irq_id_dl];
	const struct mtk_base_irq_data *irq_data_dl = irqs_dl->irq_data;
	int irq_id_ul = memiful->irq_usage;
	struct mtk_base_afe_irq *irqs_ul = &afe->irqs[irq_id_ul];
	const struct mtk_base_irq_data *irq_data_ul = irqs_ul->irq_data;
	int counter;
	int fs;
	/* Set dl&ul irq target to scp */
	set_afe_dl_irq_target(true);
	set_afe_ul_irq_target(true);

	/* set dl irq counter */
	counter = param_config.period_out_size;
	regmap_update_bits(afe->regmap, irq_data_dl->irq_cnt_reg,
			irq_data_dl->irq_cnt_maskbit
			<< irq_data_dl->irq_cnt_shift,
			counter << irq_data_dl->irq_cnt_shift);

	/* set dl irq fs */
	fs = mt6885_general_rate_transform(afe->dev, param_config.rate_out);
	if (fs < 0) {
		dev_info(scp_ultra->dev, "%s() dl fs fail, rate=%d, fs=%d\n",
			 __func__,
			 param_config.rate_out,
			 fs);
		return -EINVAL;
	}
	regmap_update_bits(afe->regmap, irq_data_dl->irq_fs_reg,
			irq_data_dl->irq_fs_maskbit
			<< irq_data_dl->irq_fs_shift,
			fs << irq_data_dl->irq_fs_shift);

	/* start dl memif */
	regmap_update_bits(afe->regmap,
			memif->data->enable_reg,
			1 << memif->data->enable_shift,
			1 << memif->data->enable_shift);

	/* set ul irq counter */
	counter = param_config.period_in_size;
	regmap_update_bits(afe->regmap, irq_data_ul->irq_cnt_reg,
			   irq_data_ul->irq_cnt_maskbit
			   << irq_data_ul->irq_cnt_shift,
			   counter << irq_data_ul->irq_cnt_shift);

	/* set ul irq fs */
	fs = mt6885_general_rate_transform(afe->dev, param_config.rate_in);
	if (fs < 0) {
		dev_info(scp_ultra->dev, "%s() ul fs fail, rate=%d, fs=%d\n",
			 __func__,
			 param_config.rate_out,
			 fs);
		return -EINVAL;
	}
	regmap_update_bits(afe->regmap, irq_data_ul->irq_fs_reg,
			  irq_data_ul->irq_fs_maskbit
			  << irq_data_ul->irq_fs_shift,
			  fs << irq_data_ul->irq_fs_shift);

	/* Start ul memif */
	regmap_update_bits(afe->regmap,
			   memiful->data->enable_reg,
			   1 << memiful->data->enable_shift,
			   1 << memiful->data->enable_shift);

	/* start ul irq */
	regmap_update_bits(afe->regmap, irq_data_ul->irq_en_reg,
			1 << irq_data_ul->irq_en_shift,
			1 << irq_data_ul->irq_en_shift);
	return 0;
}

static int mtk_scp_ultra_pcm_stop(struct snd_pcm_substream *substream)
{
	struct snd_soc_pcm_runtime *rtd = substream->private_data;
	struct mtk_base_scp_ultra *scp_ultra =
			get_scp_ultra_base();
	struct mtk_base_scp_ultra_mem *ultra_mem = &scp_ultra->ultra_mem;
	struct mtk_base_afe *afe = ultra_get_afe_base();
	struct mtk_base_afe_memif *memif =
		&afe->memif[ultra_mem->ultra_dl_memif_id];
	struct mtk_base_afe_memif *memiful =
		&afe->memif[ultra_mem->ultra_ul_memif_id];
	int irq_id_dl = memif->irq_usage;
	struct mtk_base_afe_irq *irqs_dl = &afe->irqs[irq_id_dl];
	const struct mtk_base_irq_data *irq_data_dl = irqs_dl->irq_data;
	int irq_id_ul = memiful->irq_usage;
	struct mtk_base_afe_irq *irqs_ul = &afe->irqs[irq_id_ul];
	const struct mtk_base_irq_data *irq_data_ul = irqs_ul->irq_data;

	dev_info(scp_ultra->dev, "%s() dl_if=%d,ul_if=%d\n",
		 __func__,
		 ultra_mem->ultra_dl_memif_id,
		 ultra_mem->ultra_ul_memif_id);

	if (scp_ultra->usnd_state == SCP_ULTRA_STATE_OFF) {
		dev_info(scp_ultra->dev, "%s() ignore, state is off\n",
			 __func__);
		return 0;
	}

	/* stop dl memif */
	regmap_update_bits(afe->regmap,
			   memif->data->enable_reg,
			   1 << memif->data->enable_shift,
			   0);
	/* stop ul memif */
	regmap_update_bits(afe->regmap,
			   memiful->data->enable_reg,
			   1 << memiful->data->enable_shift,
			   0);
	/* stop dl irq */
	regmap_update_bits(afe->regmap,
			   irq_data_dl->irq_en_reg,
			   1 << irq_data_dl->irq_en_shift,
			   0);

	/* stop ul irq */
	regmap_update_bits(afe->regmap, irq_data_ul->irq_en_reg,
			   1 << irq_data_ul->irq_en_shift,
			   0);

	/* clear pending dl irq */
	regmap_write(afe->regmap, irq_data_dl->irq_clr_reg,
		     1 << irq_data_dl->irq_clr_shift);

	/* clear pending ul irq */
	regmap_write(afe->regmap, irq_data_ul->irq_clr_reg,
		     1 << irq_data_ul->irq_clr_shift);

	/* Set dl&ul irq to ap */
	set_afe_dl_irq_target(false);
	set_afe_ul_irq_target(false);
	return 0;
}

static int ultra_trigger(struct snd_soc_component *c, struct snd_pcm_substream *s, int cmd)
{
	struct mtk_base_scp_ultra *u = get_scp_ultra_base();
	struct mtk_base_afe *afe = ultra_get_afe_base();
	int dl = afe->memif[u->scp_ultra_dl_memif_id].irq_usage;
	int ul = afe->memif[u->scp_ultra_ul_memif_id].irq_usage;
	unsigned long flags;
	int ret = 0;

	if (dl < 0 || dl >= afe->irqs_size || ul < 0 || ul >= afe->irqs_size)
		return -EINVAL;
	spin_lock_irqsave(&ultra_trigger_lock, flags);
	switch (cmd) {
	case SNDRV_PCM_TRIGGER_START:
	case SNDRV_PCM_TRIGGER_RESUME:
		if (u->usnd_state == SCP_ULTRA_STATE_OFF) {
			ret = -EPIPE;
			break;
		}
		if (++ultra_stream_refs == 1) {
			ret = mtk_scp_ultra_pcm_start(s);
			if (ret)
				ultra_stream_refs--;
		}
		break;
	case SNDRV_PCM_TRIGGER_STOP:
	case SNDRV_PCM_TRIGGER_SUSPEND:
		if (ultra_stream_refs > 0 && --ultra_stream_refs == 0)
			ret = mtk_scp_ultra_pcm_stop(s);
		break;
	default:
		ret = -EINVAL;
		break;
	}
	spin_unlock_irqrestore(&ultra_trigger_lock, flags);
	return ret;
}

static int ultra_open(struct snd_soc_component *c, struct snd_pcm_substream *s)
{
	return snd_soc_set_runtime_hwparams(s, &scp_ultra_hardware);
}

static const struct snd_soc_component_driver ultra_component = {
	.name = "snd_scp_ultra",
	.open = ultra_open,
	.trigger = ultra_trigger,
	.controls = ultra_platform_kcontrols,
	.num_controls = ARRAY_SIZE(ultra_platform_kcontrols),
	.use_dai_pcm_id = 1,
};

static void release_ws(void *ws)
{
	wakeup_source_unregister(ws);
}

static int ultra_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct mtk_base_scp_ultra *u;
	phys_addr_t base;
	size_t size;
	int ret;

	u = devm_kzalloc(dev, sizeof(*u), GFP_KERNEL);
	if (!u)
		return -ENOMEM;
	ret = chopin_scp_audio_region(false, &base, &size);
	if (ret || size != 0x19000)
		return ret ?: -EINVAL;
	u->ultra_reserve_dram.vir_addr = (void __force *)devm_ioremap_wc(dev, base, size);
	if (!u->ultra_reserve_dram.vir_addr)
		return -ENOMEM;
	u->ultra_reserve_dram.phy_addr = base;
	u->ultra_reserve_dram.size = size;
	if (device_property_read_u32(dev, "scp_ultra_dl_memif_id", &u->scp_ultra_dl_memif_id) ||
	    device_property_read_u32(dev, "scp_ultra_ul_memif_id", &u->scp_ultra_ul_memif_id) ||
	    u->scp_ultra_dl_memif_id != 7 || u->scp_ultra_ul_memif_id != 15)
		return -EINVAL;
	u->ultra_mem.ultra_dl_memif_id = u->scp_ultra_dl_memif_id;
	u->ultra_mem.ultra_ul_memif_id = u->scp_ultra_ul_memif_id;
	u->dev = dev;
	u->usnd_state = SCP_ULTRA_STATE_OFF;
	ultra_ws = wakeup_source_register(dev, "chopin-ultrasound");
	if (!ultra_ws)
		return -ENOMEM;
	ret = devm_add_action_or_reset(dev, release_ws, ultra_ws);
	if (ret)
		return ret;
	set_scp_ultra_base(u);
	platform_set_drvdata(pdev, u);
	return devm_snd_soc_register_component(dev, &ultra_component, NULL, 0);
}

static const struct of_device_id ultra_match[] = {
	{ .compatible = "mediatek,snd_scp_ultra" }, {}
};
struct platform_driver chopin_ultra_driver = {
	.driver = { .name = "chopin-ultra", .of_match_table = ultra_match },
	.probe = ultra_probe,
};
