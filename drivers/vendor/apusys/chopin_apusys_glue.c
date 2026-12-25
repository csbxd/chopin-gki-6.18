// SPDX-License-Identifier: GPL-2.0
/*
 * MT6893 (chopin) APUSYS GKI 6.18 glue:
 *  - DMA-BUF memory allocator/mapper backed by real MT6893 APU IOMMU (19010000/19015000)
 *  - Shared chopin_apu_buf lifecycle across map_kva + map_iova (zero leak / zero clobber)
 *  - Real non-coherent ARM64 cache flush (dc cvac) & invalidate (dc civac)
 *  - Debug/PMU/trace shims keeping 100% GKI KMI purity (0 missing symbols)
 */

#include <linux/debugfs.h>
#include <linux/dma-buf.h>
#include <linux/dma-mapping.h>
#include <linux/highmem.h>
#include <linux/iosys-map.h>
#include <linux/mm.h>
#include <linux/platform_device.h>
#include <linux/scatterlist.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/vmalloc.h>

#include "mdw_mem_cmn.h"
#include "apusys_power.h"
#include "chopin_apu_iommu.h"

/* ---------- 1. Real APU IOMMU + DMA-BUF Memory Backend ---------- */

struct chopin_apu_buf {
	struct dma_buf *dbuf;
	struct dma_buf_attachment *attach;
	struct sg_table *sgt;
	struct iosys_map map;
	bool kva_mapped;
	bool iova_mapped;

	/* Kernel-allocated buffer path (mdw_mem_alloc) */
	bool is_alloc;
	void *kv;
	struct sg_table alloc_sgt;
	bool alloc_dma_mapped;

	u64 full_iova;
	size_t mapped_size;
};

static int chopin_kva_to_sgt(void *buf, size_t len, struct sg_table *sgt)
{
	struct page **pages;
	unsigned int nr_pages, i;
	const char *p;
	int ret;

	nr_pages = DIV_ROUND_UP((unsigned long)buf + len, PAGE_SIZE) -
		   ((unsigned long)buf / PAGE_SIZE);
	pages = kmalloc_array(nr_pages, sizeof(*pages), GFP_KERNEL);
	if (!pages)
		return -ENOMEM;

	p = (const char *)buf - offset_in_page(buf);
	for (i = 0; i < nr_pages; i++) {
		if (is_vmalloc_addr(p))
			pages[i] = vmalloc_to_page(p);
		else
			pages[i] = virt_to_page(p);
		if (!pages[i]) {
			kfree(pages);
			return -EFAULT;
		}
		p += PAGE_SIZE;
	}

	ret = sg_alloc_table_from_pages(sgt, pages, nr_pages,
					offset_in_page(buf), len, GFP_KERNEL);
	kfree(pages);
	return ret;
}

static void chopin_apu_buf_release_if_unused(struct apusys_kmem *mem,
					     struct chopin_apu_buf *b)
{
	if (!b || b->kva_mapped || b->iova_mapped || b->is_alloc)
		return;

	if (b->dbuf) {
		dma_buf_put(b->dbuf);
		b->dbuf = NULL;
	}
	kfree(b);
	if (mem)
		mem->khandle = 0;
}

static int chopin_apu_mem_alloc(struct apusys_kmem *mem)
{
	struct device *dev = chopin_apu_iommu_get_dev();
	struct chopin_apu_buf *b;
	size_t aligned_sz;
	int ret;

	if (!mem || !mem->size || !dev)
		return -EINVAL;

	aligned_sz = PAGE_ALIGN(mem->size);
	b = kzalloc(sizeof(*b), GFP_KERNEL);
	if (!b)
		return -ENOMEM;

	b->kv = kvmalloc(aligned_sz, GFP_KERNEL | __GFP_ZERO);
	if (!b->kv) {
		kfree(b);
		return -ENOMEM;
	}

	ret = chopin_kva_to_sgt(b->kv, aligned_sz, &b->alloc_sgt);
	if (ret)
		goto err_free_kv;

	if (dma_map_sg_attrs(dev, b->alloc_sgt.sgl, b->alloc_sgt.orig_nents,
			     DMA_BIDIRECTIONAL, DMA_ATTR_SKIP_CPU_SYNC) <= 0) {
		ret = -EIO;
		goto err_free_sgt;
	}
	b->alloc_dma_mapped = true;

	b->full_iova = chopin_apu_iommu_map_sgt_general(&b->alloc_sgt, aligned_sz,
							mem->align,
							IOMMU_READ | IOMMU_WRITE);
	if (!b->full_iova) {
		ret = -ENOMEM;
		goto err_unmap_dma;
	}

	dma_sync_sg_for_device(dev, b->alloc_sgt.sgl, b->alloc_sgt.nents,
			       DMA_TO_DEVICE);

	b->is_alloc = true;
	b->mapped_size = aligned_sz;
	mem->kva = (uint64_t)(uintptr_t)b->kv;
	mem->iova = (uint32_t)b->full_iova;
	mem->iova_size = aligned_sz;
	mem->khandle = (uint64_t)(uintptr_t)b;
	return 0;

err_unmap_dma:
	dma_unmap_sg_attrs(dev, b->alloc_sgt.sgl, b->alloc_sgt.orig_nents,
			   DMA_BIDIRECTIONAL, DMA_ATTR_SKIP_CPU_SYNC);
err_free_sgt:
	sg_free_table(&b->alloc_sgt);
err_free_kv:
	kvfree(b->kv);
	kfree(b);
	return ret;
}

static int chopin_apu_mem_free(struct apusys_kmem *mem)
{
	struct device *dev = chopin_apu_iommu_get_dev();
	struct chopin_apu_buf *b;

	if (!mem || !mem->khandle)
		return 0;

	b = (struct chopin_apu_buf *)(uintptr_t)mem->khandle;
	if (b->full_iova && b->mapped_size)
		chopin_apu_iommu_unmap(b->full_iova, b->mapped_size);
	if (b->alloc_dma_mapped && dev && b->alloc_sgt.sgl)
		dma_unmap_sg_attrs(dev, b->alloc_sgt.sgl, b->alloc_sgt.orig_nents,
				   DMA_BIDIRECTIONAL, DMA_ATTR_SKIP_CPU_SYNC);
	if (b->alloc_sgt.sgl)
		sg_free_table(&b->alloc_sgt);
	if (b->kv)
		kvfree(b->kv);

	kfree(b);
	mem->khandle = 0;
	mem->kva = 0;
	mem->iova = 0;
	mem->iova_size = 0;
	return 0;
}

static struct chopin_apu_buf *chopin_apu_buf_get_or_create(struct apusys_kmem *mem)
{
	struct chopin_apu_buf *b;
	struct dma_buf *db;

	if (mem->khandle)
		return (struct chopin_apu_buf *)(uintptr_t)mem->khandle;

	if (mem->fd < 0)
		return ERR_PTR(-EINVAL);

	db = dma_buf_get(mem->fd);
	if (IS_ERR(db))
		return ERR_CAST(db);

	b = kzalloc(sizeof(*b), GFP_KERNEL);
	if (!b) {
		dma_buf_put(db);
		return ERR_PTR(-ENOMEM);
	}
	b->dbuf = db;
	mem->khandle = (uint64_t)(uintptr_t)b;
	return b;
}

static int chopin_apu_mem_map_kva(struct apusys_kmem *mem)
{
	struct chopin_apu_buf *b;
	int ret;

	if (!mem)
		return -EINVAL;

	b = chopin_apu_buf_get_or_create(mem);
	if (IS_ERR(b))
		return PTR_ERR(b);

	if (!b->kva_mapped) {
		ret = dma_buf_vmap_unlocked(b->dbuf, &b->map);
		if (ret) {
			chopin_apu_buf_release_if_unused(mem, b);
			return ret;
		}
		b->kva_mapped = true;
	}

	mem->kva = (uint64_t)(uintptr_t)b->map.vaddr;
	mem->size = b->dbuf->size;
	return 0;
}

static int chopin_apu_mem_unmap_kva(struct apusys_kmem *mem)
{
	struct chopin_apu_buf *b;

	if (!mem || !mem->khandle)
		return 0;

	b = (struct chopin_apu_buf *)(uintptr_t)mem->khandle;
	if (b->kva_mapped && b->dbuf) {
		dma_buf_vunmap_unlocked(b->dbuf, &b->map);
		b->kva_mapped = false;
	}
	mem->kva = 0;
	chopin_apu_buf_release_if_unused(mem, b);
	return 0;
}

static int chopin_apu_mem_map_iova(struct apusys_kmem *mem)
{
	struct device *dev = chopin_apu_iommu_get_dev();
	struct chopin_apu_buf *b;
	int ret;

	if (!mem || !dev)
		return -EINVAL;

	b = chopin_apu_buf_get_or_create(mem);
	if (IS_ERR(b))
		return PTR_ERR(b);

	if (!b->iova_mapped) {
		b->attach = dma_buf_attach(b->dbuf, dev);
		if (IS_ERR(b->attach)) {
			ret = PTR_ERR(b->attach);
			b->attach = NULL;
			chopin_apu_buf_release_if_unused(mem, b);
			return ret;
		}

		b->sgt = dma_buf_map_attachment_unlocked(b->attach,
							 DMA_BIDIRECTIONAL);
		if (IS_ERR(b->sgt)) {
			ret = PTR_ERR(b->sgt);
			b->sgt = NULL;
			dma_buf_detach(b->dbuf, b->attach);
			b->attach = NULL;
			chopin_apu_buf_release_if_unused(mem, b);
			return ret;
		}

		b->mapped_size = PAGE_ALIGN(b->dbuf->size);
		b->full_iova = chopin_apu_iommu_map_sgt_general(
			b->sgt, b->mapped_size, mem->align,
			IOMMU_READ | IOMMU_WRITE);
		if (!b->full_iova) {
			dma_buf_unmap_attachment_unlocked(b->attach, b->sgt,
							  DMA_BIDIRECTIONAL);
			dma_buf_detach(b->dbuf, b->attach);
			b->sgt = NULL;
			b->attach = NULL;
			b->mapped_size = 0;
			chopin_apu_buf_release_if_unused(mem, b);
			return -ENOMEM;
		}
		b->iova_mapped = true;
	}

	mem->iova = (uint32_t)b->full_iova;
	mem->iova_size = b->mapped_size;
	mem->size = b->dbuf->size;
	return 0;
}

static int chopin_apu_mem_unmap_iova(struct apusys_kmem *mem)
{
	struct chopin_apu_buf *b;

	if (!mem || !mem->khandle)
		return 0;

	b = (struct chopin_apu_buf *)(uintptr_t)mem->khandle;
	if (b->iova_mapped) {
		if (b->full_iova && b->mapped_size)
			chopin_apu_iommu_unmap(b->full_iova, b->mapped_size);
		if (b->attach && b->sgt)
			dma_buf_unmap_attachment_unlocked(b->attach, b->sgt,
							  DMA_BIDIRECTIONAL);
		if (b->attach && b->dbuf)
			dma_buf_detach(b->dbuf, b->attach);
		b->sgt = NULL;
		b->attach = NULL;
		b->full_iova = 0;
		b->mapped_size = 0;
		b->iova_mapped = false;
	}
	mem->iova = 0;
	mem->iova_size = 0;
	chopin_apu_buf_release_if_unused(mem, b);
	return 0;
}

static int chopin_apu_mem_flush(struct apusys_kmem *mem)
{
	struct device *dev = chopin_apu_iommu_get_dev();
	struct chopin_apu_buf *b;

	if (!mem || !mem->khandle)
		return 0;

	b = (struct chopin_apu_buf *)(uintptr_t)mem->khandle;
	if (b->is_alloc && b->alloc_dma_mapped && dev && b->alloc_sgt.sgl) {
		dma_sync_sg_for_device(dev, b->alloc_sgt.sgl,
				       b->alloc_sgt.nents, DMA_TO_DEVICE);
		return 0;
	}
	if (b->sgt && dev) {
		dma_sync_sg_for_device(dev, b->sgt->sgl,
				       b->sgt->nents, DMA_TO_DEVICE);
		return 0;
	}
	if (b->dbuf)
		return dma_buf_end_cpu_access(b->dbuf, DMA_TO_DEVICE);
	return 0;
}

static int chopin_apu_mem_invalidate(struct apusys_kmem *mem)
{
	struct device *dev = chopin_apu_iommu_get_dev();
	struct chopin_apu_buf *b;

	if (!mem || !mem->khandle)
		return 0;

	b = (struct chopin_apu_buf *)(uintptr_t)mem->khandle;
	if (b->is_alloc && b->alloc_dma_mapped && dev && b->alloc_sgt.sgl) {
		dma_sync_sg_for_cpu(dev, b->alloc_sgt.sgl,
				    b->alloc_sgt.nents, DMA_FROM_DEVICE);
		return 0;
	}
	if (b->sgt && dev) {
		dma_sync_sg_for_cpu(dev, b->sgt->sgl,
				    b->sgt->nents, DMA_FROM_DEVICE);
		return 0;
	}
	if (b->dbuf)
		return dma_buf_begin_cpu_access(b->dbuf, DMA_FROM_DEVICE);
	return 0;
}

static void chopin_apu_mem_destroy(void) {}

static struct mdw_mem_ops g_chopin_mem_ops = {
	.alloc = chopin_apu_mem_alloc,
	.free = chopin_apu_mem_free,
	.flush = chopin_apu_mem_flush,
	.invalidate = chopin_apu_mem_invalidate,
	.map_kva = chopin_apu_mem_map_kva,
	.unmap_kva = chopin_apu_mem_unmap_kva,
	.map_iova = chopin_apu_mem_map_iova,
	.unmap_iova = chopin_apu_mem_unmap_iova,
	.destroy = chopin_apu_mem_destroy,
};

struct mdw_mem_ops *mdw_mem_ion_init(void)
{
	return &g_chopin_mem_ops;
}

/* ---------- 2. Debug/PMU/Trace/ION-MDLA Shims ---------- */
int cfg_apusys_trace;
int cfg_eng0, cfg_eng1, cfg_eng2, cfg_eng11, cfg_period, cfg_timer_en;
u32 vpu_klog;
struct dentry *mdw_dbg_root;
struct device *mdw_dbg_device;
void mdw_dbg_aee(const char *s, ...) {}
int mdw_dbg_get_prop(int idx) { return 0; }
int mdw_dbg_init(void) { return 0; }
void mdw_dbg_exit(void) {}
void reviser_dbg_init(void *drv) {}
void reviser_dbg_destroy(void *drv) {}
void mdla_debugfs_init(void) {}
void mdla_debugfs_exit(void) {}
void mdla_dump_dbg(void *dev, struct seq_file *s) {}
void mdla_ion_init(void) {}
void mdla_ion_exit(void) {}
int mdla_profile_init(void) { return 0; }
void mdla_profile_reset(unsigned int core_id, const char *str) {}
int mdla_profile_start(unsigned int core_id) { return 0; }
int mdla_profile_stop(unsigned int core_id, int wait) { return 0; }
void mdla_trace_begin(unsigned int core_id, void *ce) {}
void mdla_trace_end(unsigned int core_id, int preempt, void *ce) {}
void mdla_trace_iter(unsigned int core_id) {}
int pmu_init(unsigned int core_id) { return 0; }
void pmu_reg_save(unsigned int core_id) {}
void pmu_command_prepare(unsigned int core_id, void *ce) {}
void pmu_command_counter_prt(unsigned int core_id, void *ce) {}
void pmu_cmd_handle(unsigned int core_id, void *ce) {}
int pmu_apusys_pmu_addr_check(unsigned int addr) { return 0; }
void pmu_set_reg(unsigned int core_id, u32 reg, u32 val) {}
int vpu_init_debug(void) { return 0; }
void vpu_exit_debug(void) {}
int vpu_init_dev_debug(struct platform_device *pdev, void *vd) { return 0; }
void vpu_exit_dev_debug(struct platform_device *pdev, void *vd) {}
void vpu_debug_state_seq(struct seq_file *s, void *vd) {}
void vpu_debug_cmd_seq(struct seq_file *s, void *vd) {}
void vpu_mesg_seq(struct seq_file *s, void *vd) {}
void vpu_seq_time(struct seq_file *s, u64 t) {}
