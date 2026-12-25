/*
 * mtk-afe-platform-driver.h  --  Mediatek afe platform driver definition
 *
 * Copyright (c) 2016 MediaTek Inc.
 * Author: Garlic Tseng <garlic.tseng@mediatek.com>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 and
 * only version 2 as published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 */

#ifndef _MTK_AFE_PLATFORM_DRIVER_H_
#define _MTK_AFE_PLATFORM_DRIVER_H_

int mtk_afe_pcm_new(struct snd_soc_component *, struct snd_soc_pcm_runtime *);
int mtk_afe_pcm_mmap(struct snd_soc_component *component,
		     struct snd_pcm_substream *substream, struct vm_area_struct *vma);
int mtk_afe_pcm_ack(struct snd_soc_component *, struct snd_pcm_substream *);
snd_pcm_uframes_t mtk_afe_pcm_pointer(struct snd_soc_component *, struct snd_pcm_substream *);
int mtk_afe_combine_sub_dai(struct mtk_base_afe *afe);
int mtk_afe_add_sub_dai_control(struct snd_soc_component *platform);

unsigned int word_size_align(unsigned int in_size);
#endif
