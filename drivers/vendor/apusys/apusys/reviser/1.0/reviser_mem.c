/*
 * Copyright (C) 2019 MediaTek Inc.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 */

#include <linux/errno.h>
#include <linux/slab.h>
#include <linux/dma-direction.h>
#include <linux/scatterlist.h>
#include <linux/dma-mapping.h>
#include <linux/highmem.h>
#include <linux/vmalloc.h>
#include <asm/mman.h>

#include "reviser_cmn.h"
#include "reviser_mem.h"
#include "reviser_ioctl.h"
#include "reviser_reg.h"
#include "chopin_apu_iommu.h"

static int __reviser_get_sgt(const char *buf,
		size_t len, struct sg_table *sgt)
{
	struct page **pages = NULL;
	unsigned int nr_pages;
	unsigned int index;
	const char *p;
	int ret;

	nr_pages = DIV_ROUND_UP((unsigned long)buf + len, PAGE_SIZE)
		- ((unsigned long)buf / PAGE_SIZE);
	pages = kmalloc_array(nr_pages, sizeof(struct page *), GFP_KERNEL);
	if (!pages)
		return -ENOMEM;

	p = buf - offset_in_page(buf);
	for (index = 0; index < nr_pages; index++) {
		if (is_vmalloc_addr(p))
			pages[index] = vmalloc_to_page(p);
		else
			pages[index] = kmap_to_page((void *)p);
		if (!pages[index]) {
			kfree(pages);
			LOG_ERR("map failed\n");
			return -EFAULT;
		}
		p += PAGE_SIZE;
	}

	ret = sg_alloc_table_from_pages(sgt, pages, index,
		offset_in_page(buf), len, GFP_KERNEL);
	kfree(pages);
	if (ret) {
		LOG_ERR("sg_alloc_table_from_pages: %d\n", ret);
		return ret;
	}

	return 0;
}

static dma_addr_t __reviser_get_iova(struct device *dev,
		struct sg_table *sgt, size_t len,
		dma_addr_t given_iova)
{
	dma_addr_t full_iova;
	int ret;

	/* Allow 35-bit physical DMA without swiotlb bounce */
	dma_set_mask_and_coherent(dev, DMA_BIT_MASK(35));

	ret = dma_map_sg_attrs(dev, sgt->sgl, sgt->orig_nents,
		DMA_BIDIRECTIONAL, DMA_ATTR_SKIP_CPU_SYNC);
	if (ret <= 0) {
		LOG_ERR("dma_map_sg_attrs: failed with %d\n", ret);
		return 0;
	}
	sgt->nents = ret;

	full_iova = chopin_apu_iommu_map_sgt_fixed(given_iova | BOUNDARY_MASK,
						   sgt, len,
						   IOMMU_READ | IOMMU_WRITE);
	if (!full_iova) {
		LOG_ERR("chopin_apu_iommu_map_sgt_fixed(0x%llx, 0x%zx) failed\n",
			(u64)(given_iova | BOUNDARY_MASK), len);
		dma_unmap_sg_attrs(dev, sgt->sgl, sgt->orig_nents,
				   DMA_BIDIRECTIONAL, DMA_ATTR_SKIP_CPU_SYNC);
		return 0;
	}

	dma_sync_sg_for_device(dev, sgt->sgl, sgt->nents, DMA_TO_DEVICE);

	LOG_INFO("reviser mapped fixed iova: 0x%llx (size: 0x%zx)\n",
		 (u64)full_iova, len);

	return full_iova;
}

int reviser_mem_free(struct reviser_mem *mem)
{
	struct device *dev = chopin_apu_iommu_get_dev();

	if (!mem)
		return 0;
	if (mem->iova && mem->size) {
		chopin_apu_iommu_unmap((u64)mem->iova | BOUNDARY_MASK, mem->size);
		mem->iova = 0;
	}
	if (mem->sgt.sgl) {
		if (dev)
			dma_unmap_sg_attrs(dev, mem->sgt.sgl, mem->sgt.orig_nents,
					   DMA_BIDIRECTIONAL, DMA_ATTR_SKIP_CPU_SYNC);
		sg_free_table(&mem->sgt);
	}
	if (mem->kva) {
		kvfree((void *)(uintptr_t)mem->kva);
		mem->kva = 0;
	}
	LOG_DEBUG("Done\n");
	return 0;
}

int reviser_mem_alloc(struct device *dev, struct reviser_mem *mem)
{
	int ret = 0;
	void *kva;
	dma_addr_t iova;

	kva = kvmalloc(mem->size, GFP_KERNEL | __GFP_ZERO);
	if (!kva) {
		dev_info(dev, "%s: kvmalloc: failed\n", __func__);
		return -ENOMEM;
	}

	if (__reviser_get_sgt(kva, mem->size, &mem->sgt)) {
		dev_info(dev, "%s: __reviser_get_sgt: failed\n", __func__);
		ret = -ENOMEM;
		goto error;
	}

	iova = __reviser_get_iova(dev, &mem->sgt, mem->size, REMAP_DRAM_BASE);
	if ((!iova) || ((uint32_t)iova != REMAP_DRAM_BASE)) {
		LOG_ERR("iova wrong (0x%llx)\n", (u64)iova);
		ret = -ENOMEM;
		goto error_sgt;
	}

	kmemleak_no_scan(kva);

	mem->kva = (uint64_t)(uintptr_t)kva;
	mem->iova = (uint32_t)iova;

	LOG_INFO("mem(0x%x/%d/0x%llx)\n", mem->iova, mem->size, mem->kva);
	return 0;

error_sgt:
	sg_free_table(&mem->sgt);
error:
	kvfree(kva);
	return ret;
}

int reviser_mem_invalidate(struct device *dev, struct reviser_mem *mem)
{
	if (!mem || !mem->sgt.sgl)
		return 0;
	dma_sync_sg_for_cpu(dev, mem->sgt.sgl, mem->sgt.nents,
		DMA_FROM_DEVICE);
	return 0;
}
