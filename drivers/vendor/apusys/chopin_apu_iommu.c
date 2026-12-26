// SPDX-License-Identifier: GPL-2.0
/*
 * MT6893 (chopin) Self-Contained Real APU IOMMU Driver for GKI 6.18
 *
 * Binds exclusively to the two APU IOMMU hardware instances in DT:
 *   - iommu2: m4u@19010000 (cell-index = 2, GIC_SPI 393, South / EMI 1)
 *   - iommu3: m4u@19015000 (cell-index = 3, GIC_SPI 398, North / EMI 0)
 * Leaves MM IOMMUs (1411a000 / 1f027000) untouched (-ENODEV).
 *
 * Allocates a shared 34-bit IOVA / 35-bit PA ARM_V7S page table using
 * upstream io-pgtable-arm-v7s (IO_PGTABLE_QUIRK_ARM_MTK_EXT), programs both
 * hardware units via the IOMMU power-on callback (guaranteed to run before
 * REVISOR and MNOC on every APU TOP wakeup), uses MNOC's EMI-hash-valid
 * get_apu_iommu_tfrp() for REG_MMU_TFRP_PADDR, handles translation-fault
 * interrupts cleanly, and manages fixed + dynamic IOVA apertures in Bank 3.
 */

#include <linux/device.h>
#include <linux/dma-mapping.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/io-pgtable.h>
#include <linux/iommu.h>
#include <linux/iopoll.h>
#include <linux/list.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/scatterlist.h>
#include <linux/sizes.h>
#include <linux/slab.h>
#include <linux/spinlock.h>

#include "apusys_power.h"
#include "mnoc_api.h"
#include "chopin_apu_iommu.h"

#define APU_IOMMU0_PA			0x19010000UL
#define APU_IOMMU1_PA			0x19015000UL
#define APU_IOMMU_CNT			2

/* Verified MT6893/MT6885 M4U register offsets (4.14 mt_iommu_plat.h & 6.18 mtk_iommu.c) */
#define REG_MMU_PT_BASE_ADDR		0x000
#define REG_MMU_INVLDT			0x020
#define F_MMU_INVLDT_RNG		BIT(0)
#define F_MMU_INVLDT_ALL		BIT(1)

#define REG_MMU_INVLD_START_A		0x024
#define REG_MMU_INVLD_END_A		0x028

#define REG_INVLID_SEL			0x02c
#define F_MMU_INV_EN_L1			BIT(0)
#define F_MMU_INV_EN_L2			BIT(1)

#define REG_MMU_MISC_CTRL		0x048
#define F_MMU_COHERENCE_EN_BOTH		(BIT(0) | BIT(16))
#define F_MMU_IN_ORDER_WR_EN_BOTH	(BIT(1) | BIT(17))

#define REG_MMU_DCM_DIS			0x050
#define REG_MMU_WR_LEN_CTRL		0x054
#define F_MMU_WR_THROT_DIS_BOTH		(BIT(5) | BIT(21))

#define REG_MMU_CTRL_REG		0x110
#define F_MMU_CTRL_PFH_DIS		BIT(0)
#define F_MMU_CTRL_MONITOR_EN		BIT(1)
#define F_MMU_CTRL_MONITOR_CLR		BIT(2)
#define F_MMU_CTRL_INT_FREEZE_EN	BIT(6)

#define REG_MMU_TFRP_PADDR		0x114
#define REG_MMU_INT_CONTROL0		0x120
#define F_INT_CTL0_INT_CLR		BIT(12)
#define REG_MMU_INT_MAIN_CONTROL	0x124
#define REG_MMU_CPE_DONE		0x12c
#define REG_MMU_L2_FAULT_ST		0x130
#define REG_MMU_FAULT_ST1		0x134
#define REG_MMU_TBWALK_FAULT_VA		0x138
#define REG_MMU0_FAULT_VA		0x13c
#define REG_MMU0_INVLD_PA		0x140
#define REG_MMU1_FAULT_VA		0x144
#define REG_MMU1_INVLD_PA		0x148
#define REG_MMU0_INT_ID			0x150
#define REG_MMU1_INT_ID			0x154

static inline u32 mmu_tfrp_encode(phys_addr_t pa)
{
	return (u32)(((u64)pa & GENMASK_ULL(31, 7)) |
		     (((u64)pa >> 32) & 0x7ULL));
}

static inline u32 mmu_invld_addr_encode(u64 iova)
{
	return (u32)((iova & GENMASK_ULL(31, 12)) |
		     ((iova >> 32) & 0x3ULL));
}

struct apu_iova_node {
	u64 start;
	u64 end; /* exclusive */
	struct list_head list;
};

struct apu_iommu_unit {
	struct device *dev;
	void __iomem *base;
	int irq;
	int idx; /* 0 = 19010000, 1 = 19015000 */
	phys_addr_t tfrp_pa;
	void *tfrp_fallback_va;
	dma_addr_t tfrp_fallback_da;
	bool present;
	u32 fault_cnt;
};

struct chopin_apu_iommu_mgr {
	struct mutex map_lock;
	spinlock_t reg_lock;
	struct apu_iommu_unit units[APU_IOMMU_CNT];
	struct io_pgtable_cfg pgtbl_cfg;
	struct io_pgtable_ops *iop;
	u32 ttbr;
	bool pgtbl_ready;
	bool power_on;
	bool cb_registered;
	struct list_head regions; /* sorted by start */
	u32 map_cnt;
	u32 unmap_cnt;
	u32 tlb_flush_cnt;
};

static struct chopin_apu_iommu_mgr g_iommu = {
	.regions = LIST_HEAD_INIT(g_iommu.regions),
};

static bool g_iommu_locks_init;

static void ensure_locks_init(void)
{
	if (!g_iommu_locks_init) {
		mutex_init(&g_iommu.map_lock);
		spin_lock_init(&g_iommu.reg_lock);
		INIT_LIST_HEAD(&g_iommu.regions);
		g_iommu_locks_init = true;
	}
}

/* ---------- Hardware Register & TLB Operations (hold reg_lock) ---------- */

static void apu_iommu_hw_flush_all_unit(struct apu_iommu_unit *u)
{
	if (!u->present || !u->base)
		return;
	writel_relaxed(F_MMU_INV_EN_L1 | F_MMU_INV_EN_L2,
		       u->base + REG_INVLID_SEL);
	writel_relaxed(F_MMU_INVLDT_ALL, u->base + REG_MMU_INVLDT);
	wmb();
}

static void apu_iommu_hw_flush_range_unit(struct apu_iommu_unit *u,
					  u64 start, size_t size)
{
	u64 end;
	u32 cpe;

	if (!u->present || !u->base || !size)
		return;

	if (size >= SZ_16M) {
		apu_iommu_hw_flush_all_unit(u);
		return;
	}

	end = start + size - 1;
	writel_relaxed(F_MMU_INV_EN_L1 | F_MMU_INV_EN_L2,
		       u->base + REG_INVLID_SEL);
	writel_relaxed(mmu_invld_addr_encode(start),
		       u->base + REG_MMU_INVLD_START_A);
	writel_relaxed(mmu_invld_addr_encode(end),
		       u->base + REG_MMU_INVLD_END_A);
	writel_relaxed(F_MMU_INVLDT_RNG, u->base + REG_MMU_INVLDT);
	if (readl_poll_timeout_atomic(u->base + REG_MMU_CPE_DONE, cpe,
				      cpe != 0, 1, 1000)) {
		apu_iommu_hw_flush_all_unit(u);
	}
	writel_relaxed(0, u->base + REG_MMU_CPE_DONE);
	wmb();
}

static void apu_iommu_hw_program_unit(struct apu_iommu_unit *u)
{
	u32 val;

	if (!u->present || !u->base || !g_iommu.iop)
		return;

	/* Program L1 page table base (34-bit/35-bit MTK format: pa[31:14] | pa[34:32]) */
	writel_relaxed(g_iommu.ttbr, u->base + REG_MMU_PT_BASE_ADDR);

	/* CTRL_REG: enable monitor, keep prefetch enabled */
	val = readl_relaxed(u->base + REG_MMU_CTRL_REG);
	val &= ~(F_MMU_CTRL_PFH_DIS | F_MMU_CTRL_MONITOR_CLR |
		 F_MMU_CTRL_INT_FREEZE_EN);
	val |= F_MMU_CTRL_MONITOR_EN;
	writel_relaxed(val, u->base + REG_MMU_CTRL_REG);

	/* MISC_CTRL: enable coherence + in-order write (mandatory for APU IOMMU) */
	val = readl_relaxed(u->base + REG_MMU_MISC_CTRL);
	val |= F_MMU_COHERENCE_EN_BOTH | F_MMU_IN_ORDER_WR_EN_BOTH;
	writel_relaxed(val, u->base + REG_MMU_MISC_CTRL);

	/* WR_LEN_CTRL: enable write throttling (clear THROT_DIS) */
	val = readl_relaxed(u->base + REG_MMU_WR_LEN_CTRL);
	val &= ~F_MMU_WR_THROT_DIS_BOTH;
	writel_relaxed(val, u->base + REG_MMU_WR_LEN_CTRL);

	/* Translation fault read/write protect address (EMI-hash compliant) */
	writel_relaxed(mmu_tfrp_encode(u->tfrp_pa), u->base + REG_MMU_TFRP_PADDR);

	/* DCM_DIS = 0x100 (matches 4.14 mtk_iommu_hw_init) */
	writel_relaxed(0x100, u->base + REG_MMU_DCM_DIS);

	/* Enable L2 and Main translation fault interrupts */
	writel_relaxed(0x6f, u->base + REG_MMU_INT_CONTROL0);
	writel_relaxed(0xffffffffU, u->base + REG_MMU_INT_MAIN_CONTROL);

	apu_iommu_hw_flush_all_unit(u);
}

void chopin_apu_iommu_tlb_flush_all(void)
{
	unsigned long flags;
	int i;

	spin_lock_irqsave(&g_iommu.reg_lock, flags);
	if (g_iommu.power_on) {
		for (i = 0; i < APU_IOMMU_CNT; i++)
			apu_iommu_hw_flush_all_unit(&g_iommu.units[i]);
		g_iommu.tlb_flush_cnt++;
	}
	spin_unlock_irqrestore(&g_iommu.reg_lock, flags);
}

static void apu_iommu_tlb_flush_range(u64 iova, size_t size)
{
	unsigned long flags;
	int i;

	spin_lock_irqsave(&g_iommu.reg_lock, flags);
	if (g_iommu.power_on) {
		for (i = 0; i < APU_IOMMU_CNT; i++)
			apu_iommu_hw_flush_range_unit(&g_iommu.units[i], iova, size);
		g_iommu.tlb_flush_cnt++;
	}
	spin_unlock_irqrestore(&g_iommu.reg_lock, flags);
}

/* io-pgtable TLB flush callbacks (only active when APU is powered on) */
static void chopin_tlb_flush_all_cb(void *cookie)
{
	chopin_apu_iommu_tlb_flush_all();
}

static void chopin_tlb_flush_walk_cb(unsigned long iova, size_t size,
				     size_t granule, void *cookie)
{
	apu_iommu_tlb_flush_range(iova, size);
}

static void chopin_tlb_add_page_cb(struct iommu_iotlb_gather *gather,
				   unsigned long iova, size_t granule,
				   void *cookie)
{
	/* We flush ranges explicitly after batch map/unmap */
}

static const struct iommu_flush_ops chopin_apu_tlb_ops = {
	.tlb_flush_all = chopin_tlb_flush_all_cb,
	.tlb_flush_walk = chopin_tlb_flush_walk_cb,
	.tlb_add_page = chopin_tlb_add_page_cb,
};

/* ---------- APU Power Callbacks (IOMMU = index 0, runs before REVISOR/MNOC) ---------- */

static void chopin_apu_iommu_power_on_cb(void *para)
{
	unsigned long flags;
	int i;

	spin_lock_irqsave(&g_iommu.reg_lock, flags);
	g_iommu.power_on = true;
	for (i = 0; i < APU_IOMMU_CNT; i++)
		apu_iommu_hw_program_unit(&g_iommu.units[i]);
	spin_unlock_irqrestore(&g_iommu.reg_lock, flags);
}

static void chopin_apu_iommu_power_off_cb(void *para)
{
	unsigned long flags;

	spin_lock_irqsave(&g_iommu.reg_lock, flags);
	g_iommu.power_on = false;
	spin_unlock_irqrestore(&g_iommu.reg_lock, flags);
}

/* ---------- Translation Fault ISR ---------- */

static irqreturn_t chopin_apu_iommu_isr(int irq, void *dev_id)
{
	struct apu_iommu_unit *u = dev_id;
	unsigned long flags;
	u32 l2_st, st1, va0, pa0, id0, va1, pa1, id1, ctrl0;
	u64 fva0, fva1;

	spin_lock_irqsave(&g_iommu.reg_lock, flags);
	if (!g_iommu.power_on || !u->present || !u->base) {
		spin_unlock_irqrestore(&g_iommu.reg_lock, flags);
		return IRQ_NONE;
	}

	l2_st = readl_relaxed(u->base + REG_MMU_L2_FAULT_ST);
	st1   = readl_relaxed(u->base + REG_MMU_FAULT_ST1);
	if (!l2_st && !st1) {
		spin_unlock_irqrestore(&g_iommu.reg_lock, flags);
		return IRQ_NONE;
	}

	va0 = readl_relaxed(u->base + REG_MMU0_FAULT_VA);
	pa0 = readl_relaxed(u->base + REG_MMU0_INVLD_PA);
	id0 = readl_relaxed(u->base + REG_MMU0_INT_ID);
	va1 = readl_relaxed(u->base + REG_MMU1_FAULT_VA);
	pa1 = readl_relaxed(u->base + REG_MMU1_INVLD_PA);
	id1 = readl_relaxed(u->base + REG_MMU1_INT_ID);

	fva0 = ((u64)(va0 & GENMASK(31, 12))) |
	       (((u64)(va0 & GENMASK(11, 9))) << 23);
	fva1 = ((u64)(va1 & GENMASK(31, 12))) |
	       (((u64)(va1 & GENMASK(11, 9))) << 23);

	u->fault_cnt++;
	/* Clear interrupt and flush TLB to prevent stall / IRQ storm */
	ctrl0 = readl_relaxed(u->base + REG_MMU_INT_CONTROL0);
	writel_relaxed(ctrl0 | F_INT_CTL0_INT_CLR, u->base + REG_MMU_INT_CONTROL0);
	apu_iommu_hw_flush_all_unit(u);
	spin_unlock_irqrestore(&g_iommu.reg_lock, flags);

	dev_err_ratelimited(u->dev,
		"APU IOMMU%d FAULT #%u: l2=0x%x st1=0x%x "
		"mmu0(va=0x%llx pa=0x%x id=0x%x %s L%u) "
		"mmu1(va=0x%llx pa=0x%x id=0x%x %s L%u)\n",
		u->idx, u->fault_cnt, l2_st, st1,
		fva0, pa0, id0, (va0 & BIT(1)) ? "W" : "R", va0 & 1,
		fva1, pa1, id1, (va1 & BIT(1)) ? "W" : "R", va1 & 1);

	return IRQ_HANDLED;
}

/* ---------- Sorted IOVA Interval Allocator (hold map_lock) ---------- */

static int iova_region_insert_fixed_locked(u64 start, u64 end)
{
	struct apu_iova_node *cur, *node;
	struct list_head *insert_before = &g_iommu.regions;

	list_for_each_entry(cur, &g_iommu.regions, list) {
		if (end <= cur->start) {
			insert_before = &cur->list;
			break;
		}
		if (start < cur->end) {
			pr_err("chopin-apu-iommu: fixed IOVA [0x%llx..0x%llx) overlaps [0x%llx..0x%llx)\n",
			       start, end, cur->start, cur->end);
			return -EEXIST;
		}
	}

	node = kmalloc(sizeof(*node), GFP_KERNEL);
	if (!node)
		return -ENOMEM;
	node->start = start;
	node->end = end;
	list_add_tail(&node->list, insert_before);
	return 0;
}

static u64 iova_region_alloc_dyn_locked(u64 min_iova, u64 max_iova,
					size_t size, size_t align)
{
	struct apu_iova_node *cur, *node;
	struct list_head *insert_before = &g_iommu.regions;
	u64 cand = ALIGN(min_iova, align);

	if (!size || cand + size > max_iova)
		return 0;

	list_for_each_entry(cur, &g_iommu.regions, list) {
		if (cur->end <= cand)
			continue;
		if (cand + size <= cur->start) {
			insert_before = &cur->list;
			break;
		}
		cand = ALIGN(cur->end, align);
		if (cand + size > max_iova)
			return 0;
	}

	if (cand + size > max_iova)
		return 0;

	node = kmalloc(sizeof(*node), GFP_KERNEL);
	if (!node)
		return 0;
	node->start = cand;
	node->end = cand + size;
	list_add_tail(&node->list, insert_before);
	return cand;
}

static void iova_region_remove_locked(u64 start, u64 end)
{
	struct apu_iova_node *cur, *tmp;

	list_for_each_entry_safe(cur, tmp, &g_iommu.regions, list) {
		if (cur->start == start && cur->end == end) {
			list_del(&cur->list);
			kfree(cur);
			return;
		}
	}
}

/* ---------- Page Table Map / Unmap Helpers (hold map_lock) ---------- */

static int pgtbl_map_phys_locked(u64 iova, phys_addr_t pa, size_t size, int prot)
{
	struct io_pgtable_ops *iop = g_iommu.iop;
	size_t rem = size;
	u64 cur_va = iova;
	phys_addr_t cur_pa = pa;
	int ret;

	while (rem > 0) {
		size_t mapped = 0;

		ret = iop->map_pages(iop, cur_va, cur_pa, PAGE_SIZE,
				     rem >> PAGE_SHIFT, prot, GFP_KERNEL, &mapped);
		if (ret || !mapped) {
			pr_err("chopin-apu-iommu: map_pages failed va=0x%llx pa=%pa rem=0x%zx ret=%d\n",
			       cur_va, &cur_pa, rem, ret);
			return ret ? ret : -ENOMEM;
		}
		cur_va += mapped;
		cur_pa += mapped;
		rem -= mapped;
	}
	return 0;
}

static void pgtbl_unmap_locked(u64 iova, size_t size)
{
	struct io_pgtable_ops *iop = g_iommu.iop;
	u64 cur_va = iova;
	size_t rem = size;

	if (!iop || !size)
		return;

	while (rem > 0) {
		size_t u = iop->unmap_pages(iop, cur_va, PAGE_SIZE,
					    rem >> PAGE_SHIFT, NULL);
		if (!u) {
			cur_va += PAGE_SIZE;
			rem -= PAGE_SIZE;
		} else {
			cur_va += u;
			rem -= u;
		}
	}
}

static int pgtbl_map_sgt_locked(u64 iova, struct sg_table *sgt,
				size_t size, int prot)
{
	struct scatterlist *sg;
	unsigned int i;
	u64 cur_va = iova;
	size_t mapped_total = 0;
	int ret;

	for_each_sg(sgt->sgl, sg, sgt->orig_nents, i) {
		phys_addr_t pa;
		size_t len, chunk;

		if (mapped_total >= size)
			break;
		if (!sg_page(sg)) {
			pr_err("chopin-apu-iommu: sg[%u] has NULL page\n", i);
			ret = -EINVAL;
			goto err_unmap;
		}
		pa = sg_phys(sg) & PAGE_MASK;
		len = PAGE_ALIGN((sg_phys(sg) & ~PAGE_MASK) + sg->length);
		chunk = min(len, size - mapped_total);

		ret = pgtbl_map_phys_locked(cur_va, pa, chunk, prot);
		if (ret)
			goto err_unmap;

		cur_va += chunk;
		mapped_total += chunk;
	}

	if (mapped_total < size) {
		pr_err("chopin-apu-iommu: sgt shorter than requested (0x%zx < 0x%zx)\n",
		       mapped_total, size);
		ret = -EINVAL;
		goto err_unmap;
	}

	return 0;

err_unmap:
	if (mapped_total)
		pgtbl_unmap_locked(iova, mapped_total);
	return ret;
}

/* ---------- Public APU IOMMU API ---------- */

struct device *chopin_apu_iommu_get_dev(void)
{
	if (g_iommu.units[0].present)
		return g_iommu.units[0].dev;
	if (g_iommu.units[1].present)
		return g_iommu.units[1].dev;
	return NULL;
}

bool chopin_apu_iommu_ready(void)
{
	return smp_load_acquire(&g_iommu.pgtbl_ready);
}

u64 chopin_apu_iommu_map_phys_fixed(u64 iova, phys_addr_t pa, size_t size, int prot)
{
	size_t aligned_sz = PAGE_ALIGN((pa & ~PAGE_MASK) + size);
	phys_addr_t aligned_pa = pa & PAGE_MASK;
	int ret;

	if (!chopin_apu_iommu_ready() || !aligned_sz)
		return 0;

	if (iova < CHOPIN_APU_IOVA_BANK)
		iova |= CHOPIN_APU_IOVA_BANK;
	iova &= PAGE_MASK;

	mutex_lock(&g_iommu.map_lock);
	if (!g_iommu.pgtbl_ready) {
		mutex_unlock(&g_iommu.map_lock);
		return 0;
	}
	ret = iova_region_insert_fixed_locked(iova, iova + aligned_sz);
	if (ret) {
		mutex_unlock(&g_iommu.map_lock);
		return 0;
	}
	ret = pgtbl_map_phys_locked(iova, aligned_pa, aligned_sz,
				    prot ? prot : (IOMMU_READ | IOMMU_WRITE));
	if (ret) {
		iova_region_remove_locked(iova, iova + aligned_sz);
		mutex_unlock(&g_iommu.map_lock);
		return 0;
	}
	g_iommu.map_cnt++;
	mutex_unlock(&g_iommu.map_lock);

	apu_iommu_tlb_flush_range(iova, aligned_sz);
	return iova + (pa & ~PAGE_MASK);
}

u64 chopin_apu_iommu_map_sgt_fixed(u64 iova, struct sg_table *sgt,
				   size_t size, int prot)
{
	size_t aligned_sz = PAGE_ALIGN(size);
	int ret;

	if (!chopin_apu_iommu_ready() || !sgt || !sgt->sgl || !aligned_sz)
		return 0;

	if (iova < CHOPIN_APU_IOVA_BANK)
		iova |= CHOPIN_APU_IOVA_BANK;
	iova &= PAGE_MASK;

	mutex_lock(&g_iommu.map_lock);
	if (!g_iommu.pgtbl_ready) {
		mutex_unlock(&g_iommu.map_lock);
		return 0;
	}
	ret = iova_region_insert_fixed_locked(iova, iova + aligned_sz);
	if (ret) {
		mutex_unlock(&g_iommu.map_lock);
		return 0;
	}
	ret = pgtbl_map_sgt_locked(iova, sgt, aligned_sz,
				   prot ? prot : (IOMMU_READ | IOMMU_WRITE));
	if (ret) {
		iova_region_remove_locked(iova, iova + aligned_sz);
		mutex_unlock(&g_iommu.map_lock);
		return 0;
	}
	g_iommu.map_cnt++;
	mutex_unlock(&g_iommu.map_lock);

	apu_iommu_tlb_flush_range(iova, aligned_sz);
	return iova;
}

u64 chopin_apu_iommu_map_sgt_dyn(u64 min_iova, u64 max_iova, size_t align,
				 struct sg_table *sgt, size_t size, int prot)
{
	size_t aligned_sz = PAGE_ALIGN(size);
	size_t req_align = max_t(size_t, PAGE_SIZE,
				 is_power_of_2(align) ? align : PAGE_SIZE);
	u64 iova;
	int ret;

	if (!chopin_apu_iommu_ready() || !sgt || !sgt->sgl || !aligned_sz)
		return 0;

	mutex_lock(&g_iommu.map_lock);
	if (!g_iommu.pgtbl_ready) {
		mutex_unlock(&g_iommu.map_lock);
		return 0;
	}
	iova = iova_region_alloc_dyn_locked(min_iova, max_iova,
					    aligned_sz, req_align);
	if (!iova) {
		mutex_unlock(&g_iommu.map_lock);
		return 0;
	}
	ret = pgtbl_map_sgt_locked(iova, sgt, aligned_sz,
				   prot ? prot : (IOMMU_READ | IOMMU_WRITE));
	if (ret) {
		iova_region_remove_locked(iova, iova + aligned_sz);
		mutex_unlock(&g_iommu.map_lock);
		return 0;
	}
	g_iommu.map_cnt++;
	mutex_unlock(&g_iommu.map_lock);

	apu_iommu_tlb_flush_range(iova, aligned_sz);
	return iova;
}

u64 chopin_apu_iommu_map_sgt_general(struct sg_table *sgt, size_t size,
				     size_t align, int prot)
{
	u64 iova;

	iova = chopin_apu_iommu_map_sgt_dyn(CHOPIN_APU_IOVA_DYN_START,
					    CHOPIN_APU_IOVA_DYN_END,
					    align, sgt, size, prot);
	if (!iova)
		iova = chopin_apu_iommu_map_sgt_dyn(CHOPIN_APU_IOVA_DYN2_START,
						    CHOPIN_APU_IOVA_DYN2_END,
						    align, sgt, size, prot);
	return iova;
}

u64 chopin_apu_iommu_map_sgt_vpu_dyn(struct sg_table *sgt, size_t size,
				     size_t align, int prot)
{
	u64 iova;

	iova = chopin_apu_iommu_map_sgt_dyn(CHOPIN_APU_VPU_DYN_START,
					    CHOPIN_APU_VPU_DYN_END,
					    align, sgt, size, prot);
	if (!iova)
		iova = chopin_apu_iommu_map_sgt_dyn(CHOPIN_APU_VPU_DYN2_START,
						    CHOPIN_APU_VPU_DYN2_END,
						    align, sgt, size, prot);
	return iova;
}

/* Keep the table alive across unbind until outstanding mappings drain. */
static void apu_iommu_drop_table_locked(void)
{
	if (!g_iommu.iop || !list_empty(&g_iommu.regions))
		return;
	free_io_pgtable_ops(g_iommu.iop);
	g_iommu.iop = NULL;
	put_device(g_iommu.pgtbl_cfg.iommu_dev);
}

void chopin_apu_iommu_unmap(u64 iova, size_t size)
{
	size_t aligned_sz;

	if (!iova || !size)
		return;

	if (iova < CHOPIN_APU_IOVA_BANK)
		iova |= CHOPIN_APU_IOVA_BANK;
	aligned_sz = PAGE_ALIGN((iova & ~PAGE_MASK) + size);
	iova &= PAGE_MASK;

	mutex_lock(&g_iommu.map_lock);
	if (!g_iommu.iop) {
		mutex_unlock(&g_iommu.map_lock);
		return;
	}
	pgtbl_unmap_locked(iova, aligned_sz);
	iova_region_remove_locked(iova, iova + aligned_sz);
	g_iommu.unmap_cnt++;
	if (!g_iommu.cb_registered)
		apu_iommu_drop_table_locked();
	mutex_unlock(&g_iommu.map_lock);

	apu_iommu_tlb_flush_range(iova, aligned_sz);
}

phys_addr_t chopin_apu_iommu_iova_to_phys(u64 iova)
{
	phys_addr_t pa = 0;

	if (!chopin_apu_iommu_ready())
		return 0;
	if (iova < CHOPIN_APU_IOVA_BANK)
		iova |= CHOPIN_APU_IOVA_BANK;

	mutex_lock(&g_iommu.map_lock);
	if (g_iommu.iop)
		pa = g_iommu.iop->iova_to_phys(g_iommu.iop, iova);
	mutex_unlock(&g_iommu.map_lock);
	return pa;
}

/* ---------- Sysfs Diagnostic Status ---------- */

static ssize_t iommu_status_show(struct device *dev,
				 struct device_attribute *attr, char *buf)
{
	struct apu_iommu_unit *u = dev_get_drvdata(dev);
	struct apu_iova_node *n;
	unsigned int active = 0;
	u64 mapped_bytes = 0;

	mutex_lock(&g_iommu.map_lock);
	list_for_each_entry(n, &g_iommu.regions, list) {
		active++;
		mapped_bytes += (n->end - n->start);
	}
	mutex_unlock(&g_iommu.map_lock);

	return sysfs_emit(buf,
		"unit=%d ttbr=0x%08x tfrp=%pa power_on=%d faults=%u "
		"maps=%u unmaps=%u active_regions=%u mapped_kb=%llu tlb_flushes=%u\n",
		u->idx, g_iommu.ttbr, &u->tfrp_pa, READ_ONCE(g_iommu.power_on),
		u->fault_cnt, g_iommu.map_cnt, g_iommu.unmap_cnt,
		active, mapped_bytes >> 10, g_iommu.tlb_flush_cnt);
}
static DEVICE_ATTR_RO(iommu_status);

/* ---------- Platform Driver Probe / Remove ---------- */

static int chopin_apu_iommu_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct resource *res;
	struct apu_iommu_unit *u;
	int idx, ret;

	ensure_locks_init();

	res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	if (!res)
		return -ENODEV;

	/* ONLY claim the two APU IOMMUs (19010000 and 19015000); leave MM IOMMUs untouched */
	if (res->start == APU_IOMMU0_PA)
		idx = 0;
	else if (res->start == APU_IOMMU1_PA)
		idx = 1;
	else
		return -ENODEV;

	if (!apusys_power_check())
		return -EPROBE_DEFER;

	ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(35));
	if (ret)
		dev_warn(dev, "dma_set_mask_and_coherent(35) failed: %d\n", ret);

	u = &g_iommu.units[idx];
	u->dev = dev;
	u->idx = idx;
	u->base = devm_ioremap_resource(dev, res);
	if (IS_ERR(u->base))
		return PTR_ERR(u->base);

	u->irq = platform_get_irq(pdev, 0);
	if (u->irq < 0)
		return u->irq;

	/* Obtain EMI-hash-valid Translation Fault Protect PA from MNOC helper */
	u->tfrp_pa = get_apu_iommu_tfrp(idx);
	if (!u->tfrp_pa) {
		u->tfrp_fallback_va = dmam_alloc_coherent(dev, PAGE_SIZE,
							  &u->tfrp_fallback_da,
							  GFP_KERNEL);
		if (!u->tfrp_fallback_va)
			return -ENOMEM;
		u->tfrp_pa = ALIGN((phys_addr_t)u->tfrp_fallback_da, 256);
	}

	ret = devm_request_irq(dev, u->irq, chopin_apu_iommu_isr, 0,
			       dev_name(dev), u);
	if (ret) {
		dev_err(dev, "request_irq(%d) failed: %d\n", u->irq, ret);
		return ret;
	}

	/* Allocate shared 34-bit IOVA / 35-bit PA ARM_V7S page table once */
	mutex_lock(&g_iommu.map_lock);
	if (!g_iommu.iop) {
		memset(&g_iommu.pgtbl_cfg, 0, sizeof(g_iommu.pgtbl_cfg));
		g_iommu.pgtbl_cfg.quirks = IO_PGTABLE_QUIRK_ARM_NS |
					   IO_PGTABLE_QUIRK_NO_PERMS |
					   IO_PGTABLE_QUIRK_ARM_MTK_EXT;
		g_iommu.pgtbl_cfg.pgsize_bitmap = SZ_4K | SZ_64K | SZ_1M | SZ_16M;
		g_iommu.pgtbl_cfg.ias = 34;
		g_iommu.pgtbl_cfg.oas = 35;
		g_iommu.pgtbl_cfg.coherent_walk = false;
		g_iommu.pgtbl_cfg.tlb = &chopin_apu_tlb_ops;
		g_iommu.pgtbl_cfg.iommu_dev = dev;

		g_iommu.iop = alloc_io_pgtable_ops(ARM_V7S, &g_iommu.pgtbl_cfg,
						   &g_iommu);
		if (!g_iommu.iop) {
			mutex_unlock(&g_iommu.map_lock);
			dev_err(dev, "alloc_io_pgtable_ops(ARM_V7S) failed\n");
			return -ENOMEM;
		}
		g_iommu.ttbr = g_iommu.pgtbl_cfg.arm_v7s_cfg.ttbr;
		get_device(dev);
	}

	if (!g_iommu.cb_registered) {
		ret = apu_power_callback_device_register(IOMMU,
				chopin_apu_iommu_power_on_cb,
				chopin_apu_iommu_power_off_cb);
		if (ret) {
			apu_iommu_drop_table_locked();
			mutex_unlock(&g_iommu.map_lock);
			return ret;
		}
		g_iommu.cb_registered = true;
	}

	{
		unsigned long flags;

		spin_lock_irqsave(&g_iommu.reg_lock, flags);
		u->present = true;
		if (g_iommu.power_on)
			apu_iommu_hw_program_unit(u);
		spin_unlock_irqrestore(&g_iommu.reg_lock, flags);
	}
	smp_store_release(&g_iommu.pgtbl_ready, true);
	mutex_unlock(&g_iommu.map_lock);

	platform_set_drvdata(pdev, u);
	device_create_file(dev, &dev_attr_iommu_status);

	dev_info(dev, "MT6893 APU IOMMU%d (%pa, irq=%d) ready (ttbr=0x%08x tfrp=%pa)\n",
		 idx, &res->start, u->irq, g_iommu.ttbr, &u->tfrp_pa);
	return 0;
}

static void chopin_apu_iommu_remove(struct platform_device *pdev)
{
	struct apu_iommu_unit *u = platform_get_drvdata(pdev);
	unsigned long flags;

	device_remove_file(&pdev->dev, &dev_attr_iommu_status);
	if (u) {
		mutex_lock(&g_iommu.map_lock);
		spin_lock_irqsave(&g_iommu.reg_lock, flags);
		u->present = false;
		u->base = NULL;
		spin_unlock_irqrestore(&g_iommu.reg_lock, flags);
		if (!g_iommu.units[0].present && !g_iommu.units[1].present) {
			smp_store_release(&g_iommu.pgtbl_ready, false);
			apu_power_callback_device_unregister(IOMMU);
			g_iommu.cb_registered = false;
			g_iommu.power_on = false;
			apu_iommu_drop_table_locked();
		}
		mutex_unlock(&g_iommu.map_lock);
	}
}

static const struct of_device_id chopin_apu_iommu_of_match[] = {
	{ .compatible = "mediatek,iommu_v0" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, chopin_apu_iommu_of_match);

static struct platform_driver chopin_apu_iommu_driver = {
	.probe = chopin_apu_iommu_probe,
	.remove = chopin_apu_iommu_remove,
	.driver = {
		.name = "chopin_apu_iommu",
		.of_match_table = chopin_apu_iommu_of_match,
	},
};

int chopin_apu_iommu_init(void)
{
	ensure_locks_init();
	return platform_driver_register(&chopin_apu_iommu_driver);
}

void chopin_apu_iommu_exit(void)
{
	struct apu_iova_node *cur, *tmp;

	platform_driver_unregister(&chopin_apu_iommu_driver);

	mutex_lock(&g_iommu.map_lock);
	list_for_each_entry_safe(cur, tmp, &g_iommu.regions, list) {
		pgtbl_unmap_locked(cur->start, cur->end - cur->start);
		list_del(&cur->list);
		kfree(cur);
	}
	apu_iommu_drop_table_locked();
	g_iommu.pgtbl_ready = false;
	mutex_unlock(&g_iommu.map_lock);
}
