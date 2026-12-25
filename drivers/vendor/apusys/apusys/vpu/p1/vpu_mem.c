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

#include <linux/of.h>
#include <linux/kernel.h>
#include <linux/slab.h>
#include <linux/dma-direction.h>
#include <linux/dma-mapping.h>
#include <linux/scatterlist.h>
#include <linux/highmem.h>
#include <linux/io.h>
#include <linux/mm.h>
#include <linux/vmalloc.h>
#include <mt-plat/aee.h>

#include "vpu_cfg.h"
#include "vpu_cmn.h"
#include "vpu_mem.h"
#include "vpu_debug.h"
#include "chopin_apu_iommu.h"

static int vpu_map_kva_to_sgt(
	const char *buf, size_t len, struct sg_table *sgt);

static dma_addr_t vpu_map_sg_to_iova(
	struct platform_device *pdev, struct vpu_iova *vi,
	size_t len, dma_addr_t given_iova);

static int
vpu_mem_alloc(struct platform_device *pdev,
	struct vpu_iova *i, dma_addr_t given_iova)
{
	int ret = 0;
	void *kva;
	dma_addr_t iova;

	if (!i)
		return -EINVAL;

	vpu_mem_debug("%s: size: 0x%x, given iova: 0x%llx (%s alloc)\n",
		__func__, i->size, (u64)given_iova,
		(given_iova == VPU_IOVA_END) ? "dynamic" : "static");

	kva = kvmalloc(i->size, GFP_KERNEL | __GFP_ZERO);
	if (!kva) {
		dev_info(&pdev->dev, "%s: kvmalloc(0x%x) failed\n",
			__func__, i->size);
		return -ENOMEM;
	}

	ret = vpu_map_kva_to_sgt(kva, i->size, &i->sgt);
	if (ret)
		goto error;

	iova = vpu_map_sg_to_iova(pdev, i, i->size, given_iova);
	if (!iova) {
		ret = -ENOMEM;
		goto error_sgt;
	}

	i->m.va = (unsigned long)kva;
	i->m.pa = (uint32_t)iova;
	i->m.length = i->size;
	return 0;

error_sgt:
	sg_free_table(&i->sgt);
	i->sgt.sgl = NULL;
error:
	kvfree(kva);
	return ret;
}

void vpu_mem_free(struct vpu_mem *m)
{
	if (m && m->va) {
		kvfree((void *)m->va);
		m->va = 0;
	}
}

static int
vpu_map_kva_to_sgt(const char *buf, size_t len, struct sg_table *sgt)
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
			pr_err("%s: map failed\n", __func__);
			ret = -EFAULT;
			goto out;
		}
		p += PAGE_SIZE;
	}

	ret = sg_alloc_table_from_pages(sgt, pages, index,
		offset_in_page(buf), len, GFP_KERNEL);
out:
	kfree(pages);
	return ret;
}

static dma_addr_t
vpu_map_sg_to_iova(
	struct platform_device *pdev, struct vpu_iova *vi,
	size_t len, dma_addr_t given_iova)
{
	struct sg_table *sgt = &vi->sgt;
	dma_addr_t iova = 0;
	bool dyn_alloc = (given_iova >= VPU_IOVA_END);
	int ret;

	if (!sgt || !sgt->sgl)
		return 0;

	/* Allow 35-bit physical DMA addresses without swiotlb bounce */
	dma_set_mask_and_coherent(&pdev->dev, DMA_BIT_MASK(35));

	ret = dma_map_sg_attrs(&pdev->dev, sgt->sgl, sgt->orig_nents,
		DMA_BIDIRECTIONAL, DMA_ATTR_SKIP_CPU_SYNC);
	if (ret <= 0) {
		dev_err(&pdev->dev, "%s: dma_map_sg_attrs failed: %d\n",
			__func__, ret);
		return 0;
	}
	sgt->nents = ret;
	vi->dma_mapped = true;

	if (dyn_alloc) {
		iova = chopin_apu_iommu_map_sgt_vpu_dyn(sgt, len, PAGE_SIZE,
							IOMMU_READ | IOMMU_WRITE);
	} else {
		iova = chopin_apu_iommu_map_sgt_fixed(given_iova | VPU_IOVA_BANK,
						      sgt, len,
						      IOMMU_READ | IOMMU_WRITE);
	}

	if (!iova) {
		dma_unmap_sg_attrs(&pdev->dev, sgt->sgl, sgt->orig_nents,
				   DMA_BIDIRECTIONAL, DMA_ATTR_SKIP_CPU_SYNC);
		vi->dma_mapped = false;
		dev_err(&pdev->dev, "%s: APU IOMMU map failed (given=0x%llx len=0x%zx)\n",
			__func__, (u64)given_iova, len);
		return 0;
	}

	vi->mapped_iova = iova;
	vi->mapped_size = len;

	dev_info(&pdev->dev,
		"%s: size: 0x%zx, mapped iova: 0x%llx (%s)\n",
		__func__, len, (u64)iova,
		dyn_alloc ? "dynamic" : "static");

	return iova;
}

dma_addr_t vpu_iova_alloc(struct platform_device *pdev,
	struct vpu_iova *i)
{
	int ret = 0;
	dma_addr_t iova = 0;

	if (!pdev || !i || !i->size)
		return 0;

	iova = i->addr ? i->addr : VPU_IOVA_END;

	i->sgt.sgl = NULL;
	i->m.handle = NULL;
	i->m.va = 0;
	i->m.pa = 0;
	i->m.length = 0;
	i->mapped_iova = 0;
	i->mapped_size = 0;
	i->dma_mapped = false;

	if (i->bin == VPU_MEM_ALLOC) {
		ret = vpu_mem_alloc(pdev, i, iova);
		if (ret)
			return 0;
		iova = i->m.pa;
	} else if (i->size && vpu_drv && vpu_drv->bin_pa) {
		phys_addr_t fw_pa = (phys_addr_t)vpu_drv->bin_pa + i->bin;
		dma_addr_t target = (iova >= VPU_IOVA_END)
				    ? 0 : (iova | VPU_IOVA_BANK);

		if (target) {
			iova = chopin_apu_iommu_map_phys_fixed(
				target, fw_pa, i->size,
				IOMMU_READ | IOMMU_WRITE);
		} else {
			/* Dynamic mapping of firmware slice (e.g. algo region) */
			if (vpu_drv->bin_va &&
			    !vpu_map_kva_to_sgt((const char *)vpu_drv->bin_va + i->bin,
						i->size, &i->sgt)) {
				iova = vpu_map_sg_to_iova(pdev, i, i->size, VPU_IOVA_END);
			} else {
				/* Contiguous physical fallback inside VPU dynamic window */
				iova = chopin_apu_iommu_map_phys_fixed(
					CHOPIN_APU_VPU_DYN2_START, fw_pa, i->size,
					IOMMU_READ | IOMMU_WRITE);
			}
		}
		if (iova) {
			i->mapped_iova = iova;
			i->mapped_size = i->size;
			dev_info(&pdev->dev,
				 "%s: fw slice pa=%pa -> iova=0x%llx (size=0x%x)\n",
				 __func__, &fw_pa, (u64)iova, i->size);
		}
	} else {
		dev_warn(&pdev->dev,
			 "%s: unable to map (addr=0x%x bin=0x%x size=0x%x bin_pa=0x%lx)\n",
			 __func__, i->addr, i->bin, i->size,
			 vpu_drv ? vpu_drv->bin_pa : 0UL);
		iova = 0;
	}

	return iova;
}

void vpu_iova_free(struct device *dev, struct vpu_iova *i)
{
	if (!i)
		return;
	if (i->mapped_iova && i->mapped_size) {
		chopin_apu_iommu_unmap(i->mapped_iova, i->mapped_size);
		i->mapped_iova = 0;
		i->mapped_size = 0;
	}
	if (i->sgt.sgl) {
		if (i->dma_mapped && dev)
			dma_unmap_sg_attrs(dev, i->sgt.sgl,
					   i->sgt.orig_nents, DMA_BIDIRECTIONAL,
					   DMA_ATTR_SKIP_CPU_SYNC);
		sg_free_table(&i->sgt);
		i->sgt.sgl = NULL;
		i->dma_mapped = false;
	}
	vpu_mem_free(&i->m);
}

void vpu_iova_sync_for_device(struct device *dev,
	struct vpu_iova *i)
{
	if (!dev || !i || !i->sgt.sgl || !i->dma_mapped)
		return;
	dma_sync_sg_for_device(dev, i->sgt.sgl, i->sgt.nents,
		DMA_TO_DEVICE);
}

void vpu_iova_sync_for_cpu(struct device *dev,
	struct vpu_iova *i)
{
	if (!dev || !i || !i->sgt.sgl || !i->dma_mapped)
		return;
	dma_sync_sg_for_cpu(dev, i->sgt.sgl, i->sgt.nents,
		DMA_FROM_DEVICE);
}

int vpu_iova_dts(struct platform_device *pdev,
	const char *name, struct vpu_iova *i)
{
	if (of_property_read_u32_array(pdev->dev.of_node,
			name, &i->addr, 3)) {
		dev_info(&pdev->dev, "%s: vpu: unable to get %s\n",
			__func__, name);
		return -ENODEV;
	}

	dev_info(&pdev->dev, "%s: %s: addr: %08xh, size: %08xh, bin: %08xh\n",
		__func__, name, i->addr, i->size, i->bin);

	return 0;
}

void *vpu_vmap(phys_addr_t start, size_t size,
	unsigned int memtype)
{
	struct page **pages = NULL;
	phys_addr_t page_start = 0;
	unsigned int page_count = 0;
	pgprot_t prot;
	unsigned int i;
	void *vaddr = NULL;

	if (!size) {
		pr_warn("%s: input size should not be zero\n", __func__);
		return NULL;
	}

	page_start = start - offset_in_page(start);
	page_count = DIV_ROUND_UP(size + offset_in_page(start), PAGE_SIZE);

	/* Safely handle LK no-map reserved-memory regions without struct page */
	if (!pfn_is_map_memory(page_start >> PAGE_SHIFT)) {
		vaddr = memremap(start, size, memtype ? MEMREMAP_WT : MEMREMAP_WC);
		if (!vaddr)
			pr_err("%s: memremap(%pa, 0x%zx) failed\n",
			       __func__, &start, size);
		return vaddr;
	}

	if (memtype)
		prot = pgprot_noncached(PAGE_KERNEL);
	else
		prot = pgprot_writecombine(PAGE_KERNEL);

	pages = kmalloc_array(page_count, sizeof(struct page *), GFP_KERNEL);
	if (!pages)
		return NULL;

	for (i = 0; i < page_count; i++) {
		phys_addr_t addr = page_start + i * PAGE_SIZE;

		pages[i] = pfn_to_page(addr >> PAGE_SHIFT);
	}

	vaddr = vmap(pages, page_count, VM_MAP, prot);
	kfree(pages);
	if (!vaddr) {
		pr_err("%s: failed to get vaddr from vmap\n", __func__);
		return NULL;
	}

	return vaddr + offset_in_page(start);
}
