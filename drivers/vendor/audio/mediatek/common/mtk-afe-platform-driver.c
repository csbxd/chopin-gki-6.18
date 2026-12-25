/*
 * mtk-afe-platform-driver.c  --  Mediatek afe platform driver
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

#include <linux/module.h>
#include <linux/mm.h>
#include <linux/vmalloc.h>
#include <linux/dma-mapping.h>
#include <sound/soc.h>

#include "mtk-afe-platform-driver.h"
#include "mtk-base-afe.h"
#include "mtk-mmap-ion.h"

int mtk_afe_combine_sub_dai(struct mtk_base_afe *afe)
{
	struct mtk_base_afe_dai *dai;
	size_t num_dai_drivers = 0, dai_idx = 0;

	/* calculate total dai driver size */
	list_for_each_entry(dai, &afe->sub_dais, list) {
		num_dai_drivers += dai->num_dai_drivers;
	}

	dev_info(afe->dev, "%s(), num of dai %zd\n", __func__, num_dai_drivers);

	/* combine sub_dais */
	afe->num_dai_drivers = num_dai_drivers;
	afe->dai_drivers = devm_kcalloc(afe->dev,
					num_dai_drivers,
					sizeof(struct snd_soc_dai_driver),
					GFP_KERNEL);
	if (!afe->dai_drivers)
		return -ENOMEM;

	list_for_each_entry(dai, &afe->sub_dais, list) {
		/* dai driver */
		memcpy(&afe->dai_drivers[dai_idx],
		       dai->dai_drivers,
		       dai->num_dai_drivers *
		       sizeof(struct snd_soc_dai_driver));
		dai_idx += dai->num_dai_drivers;
	}

	return 0;
}

int mtk_afe_add_sub_dai_control(struct snd_soc_component *platform)
{
	struct mtk_base_afe *afe = snd_soc_component_get_drvdata(platform);
	struct mtk_base_afe_dai *dai;

	list_for_each_entry(dai, &afe->sub_dais, list) {
		if (dai->controls)
			snd_soc_add_component_controls(platform,
						      dai->controls,
						      dai->num_controls);

		if (dai->dapm_widgets)
			snd_soc_dapm_new_controls(snd_soc_component_to_dapm(platform),
						  dai->dapm_widgets,
						  dai->num_dapm_widgets);
	}
	/* add routes after all widgets are added */
	list_for_each_entry(dai, &afe->sub_dais, list) {
		if (dai->dapm_routes)
			snd_soc_dapm_add_routes(snd_soc_component_to_dapm(platform),
						dai->dapm_routes,
						dai->num_dapm_routes);
	}

	snd_soc_dapm_new_widgets(platform->card);

	return 0;

}

unsigned int word_size_align(unsigned int in_size)
{
	unsigned int align_size;

	/* MTK memif access need 16 bytes alignment */
	align_size = in_size & 0xFFFFFFF0;
	return align_size;
}

int mtk_afe_pcm_mmap(struct snd_soc_component *component,
		     struct snd_pcm_substream *substream, struct vm_area_struct *vma)
{
	struct snd_soc_pcm_runtime *rtd = substream->private_data;
	struct snd_soc_dai *cpu = snd_soc_rtd_to_cpu(rtd, 0);
	struct mtk_base_afe *afe = snd_soc_component_get_drvdata(component);
	struct snd_pcm_runtime *runtime = substream->runtime;
	struct snd_dma_buffer *dmab = snd_pcm_get_dma_buf(substream);
	struct mtk_base_afe_memif *memif;
	unsigned long size = vma->vm_end - vma->vm_start;

	if (cpu->component != component || cpu->id < 0 || cpu->id >= afe->memif_size)
		return -EINVAL;
	memif = &afe->memif[cpu->id];
	if (!runtime->dma_area)
		return -ENXIO;
	if (size > PAGE_ALIGN(runtime->dma_bytes) ||
	    vma->vm_pgoff > (PAGE_ALIGN(runtime->dma_bytes) - size) >> PAGE_SHIFT)
		return -EINVAL;

	vm_flags_set(vma, VM_DONTEXPAND | VM_DONTDUMP);
#if defined(CHOPIN_AAUDIO)
	if (memif->using_mmap_share_mem) {
		if (vma->vm_pgoff || runtime->dma_bytes > MMAP_BUFFER_SIZE ||
		    size > MMAP_BUFFER_SIZE)
			return -EINVAL;
		return dma_mmap_coherent(afe->dev, vma, runtime->dma_area,
					 runtime->dma_addr, MMAP_BUFFER_SIZE);
	}
#endif
	if (memif->using_sram) {
		/* Match the kernel Normal-NC mapping from devm_ioremap_wc(). */
		if (!PAGE_ALIGNED(runtime->dma_addr))
			return -ENXIO;
		vma->vm_page_prot = pgprot_writecombine(vma->vm_page_prot);
		return vm_iomap_memory(vma, runtime->dma_addr, runtime->dma_bytes);
	}

	/* Default mmap installs a virt_to_page fault handler on DMA mmap
	 * failure, even for SNDRV_DMA_TYPE_DEV. Propagate errors instead.
	 */
	if (dmab) {
		if (dmab->area != runtime->dma_area || dmab->bytes < runtime->dma_bytes)
			return -ENXIO;
		return snd_dma_buffer_mmap(dmab, vma);
	}
	if (memif->using_adsp_share_mem || is_vmalloc_or_module_addr(runtime->dma_area) ||
	    !virt_addr_valid(runtime->dma_area))
		return -ENXIO;
	return snd_pcm_lib_default_mmap(substream, vma);
}

snd_pcm_uframes_t mtk_afe_pcm_pointer(struct snd_soc_component *component, struct snd_pcm_substream *substream)
{
	struct snd_soc_pcm_runtime *rtd = substream->private_data;
	struct mtk_base_afe *afe = snd_soc_component_get_drvdata(component);
	struct snd_soc_dai *cpu = snd_soc_rtd_to_cpu(rtd, 0);

	if (cpu->component != component || cpu->id < 0 || cpu->id >= afe->memif_size)
		return 0;
	struct mtk_base_afe_memif *memif = &afe->memif[cpu->id];
	const struct mtk_base_memif_data *memif_data = memif->data;
	struct regmap *regmap = afe->regmap;
	struct device *dev = afe->dev;
	int reg_ofs_base = memif_data->reg_ofs_base;
	int reg_ofs_base_msb = memif_data->reg_ofs_base_msb;
	int reg_ofs_cur = memif_data->reg_ofs_cur;
	int reg_ofs_cur_msb = memif_data->reg_ofs_cur_msb;
	unsigned int hw_ptr = 0, hw_base = 0;
	unsigned int hw_ptr_msb = 0, hw_base_msb = 0;
	u64 hw_ptr_64 =0, hw_base_64 = 0;
	int ret, pcm_ptr_bytes;

	ret = regmap_read(regmap, reg_ofs_cur, &hw_ptr);
	if (ret) {
		dev_err(dev, "%s regmap_read hw_ptr err, ret = %d\n", __func__, ret);
		pcm_ptr_bytes = 0;
		goto POINTER_RETURN_FRAMES;
	}

	ret = regmap_read(regmap, reg_ofs_cur_msb, &hw_ptr_msb);
	if (ret || (hw_ptr == 0 && hw_ptr_msb == 0)) {
		dev_err(dev, "%s hw_ptr err\n", __func__);
		pcm_ptr_bytes = 0;
		goto POINTER_RETURN_FRAMES;
	}
	hw_ptr_64 = hw_ptr_msb;
	hw_ptr_64 <<= 32;
	hw_ptr_64 |= hw_ptr;

	ret = regmap_read(regmap, reg_ofs_base, &hw_base);
	if (ret) {
		dev_err(dev, "%s regmap_read hw_base err, ret = %d\n", __func__, ret);
		pcm_ptr_bytes = 0;
		goto POINTER_RETURN_FRAMES;
	}

	ret = regmap_read(regmap, reg_ofs_base_msb, &hw_base_msb);
	if (ret || (hw_base == 0 && hw_base_msb == 0)) {
		dev_err(dev, "%s hw_base err\n", __func__);
		pcm_ptr_bytes = 0;
		goto POINTER_RETURN_FRAMES;
	}
	hw_base_64 = hw_base_msb;
	hw_base_64 <<= 32;
	hw_base_64 |= hw_base;

	pcm_ptr_bytes = hw_ptr_64 - hw_base_64;

POINTER_RETURN_FRAMES:
	pcm_ptr_bytes = word_size_align(pcm_ptr_bytes);
	return bytes_to_frames(substream->runtime, pcm_ptr_bytes);
}

int mtk_afe_pcm_ack(struct snd_soc_component *component, struct snd_pcm_substream *substream)
{
	struct snd_soc_pcm_runtime *rtd = substream->private_data;
	struct mtk_base_afe *afe = snd_soc_component_get_drvdata(component);
	struct snd_soc_dai *cpu = snd_soc_rtd_to_cpu(rtd, 0);

	if (cpu->component != component || cpu->id < 0 || cpu->id >= afe->memif_size)
		return 0;
	struct mtk_base_afe_memif *memif = &afe->memif[cpu->id];

	if (!memif->ack_enable)
		return 0;

	if (memif->ack)
		memif->ack(substream);
	else
		dev_warn(afe->dev, "%s(), ack_enable but ack == NULL\n",
			 __func__);

	return 0;
}

int mtk_afe_pcm_new(struct snd_soc_component *component, struct snd_soc_pcm_runtime *rtd)
{
	size_t size = 0;
	struct snd_pcm *pcm = rtd->pcm;
	struct mtk_base_afe *afe = snd_soc_component_get_drvdata(component);
	int ret = 0;

	if (snd_soc_rtd_to_cpu(rtd, 0)->component == component &&
	    snd_soc_rtd_to_cpu(rtd, 0)->id >= 0 &&
	    snd_soc_rtd_to_cpu(rtd, 0)->id < afe->memif_size) { /* DL and UL memif pcm */
		size = afe->mtk_afe_hardware->buffer_bytes_max;
		snd_pcm_lib_preallocate_pages_for_all(pcm,
							    SNDRV_DMA_TYPE_DEV,
							    afe->dev,
							    size, size);
	}

	dev_info(afe->dev, "%s(), dai_link_name : %s, memif_id : %d, size : %zu, ret : %d\n",
		 __func__,
		 rtd->dai_link->name,
		 snd_soc_rtd_to_cpu(rtd, 0)->id,
		 size, ret);
	return ret;
}
