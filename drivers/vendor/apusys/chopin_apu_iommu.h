/* SPDX-License-Identifier: GPL-2.0 */
#ifndef CHOPIN_APU_IOMMU_H
#define CHOPIN_APU_IOMMU_H

#include <linux/iommu.h>
#include <linux/scatterlist.h>
#include <linux/types.h>

/*
 * MT6893 APU IOMMU Bank 3 (12GB..16GB, boundary=3) IOVA layout
 * verified from 4.14 mt_iommu_plat.h:
 *   0x3_0400_0000 .. 0x3_0800_0000 : Reviser VLM DRAM remap (64 MB, fixed)
 *   0x3_1000_0000 .. 0x3_2000_0000 : Reserved (APU MMIO / TCM / VLM / SRAM)
 *   0x3_2000_0000 .. 0x3_7000_0000 : General DMA-BUF dynamic pool (1.28 GB)
 *   0x3_7000_0000 .. 0x3_8260_0000 : VPU code / fw / work / cmd (294 MB)
 *   0x3_8260_0000 .. 0x3_FC00_0000 : Secondary DMA-BUF dynamic pool (1.90 GB)
 */
#define CHOPIN_APU_IOVA_BANK		0x300000000ULL
#define CHOPIN_APU_IOVA_DYN_START	0x320000000ULL
#define CHOPIN_APU_IOVA_DYN_END		0x370000000ULL
#define CHOPIN_APU_IOVA_DYN2_START	0x382600000ULL
#define CHOPIN_APU_IOVA_DYN2_END	0x3FC000000ULL

#define CHOPIN_APU_VPU_DYN_START	0x37F600000ULL
#define CHOPIN_APU_VPU_DYN_END		0x382600000ULL
#define CHOPIN_APU_VPU_DYN2_START	0x370000000ULL
#define CHOPIN_APU_VPU_DYN2_END		0x37DA00000ULL

int chopin_apu_iommu_init(void);
void chopin_apu_iommu_exit(void);

struct device *chopin_apu_iommu_get_dev(void);
bool chopin_apu_iommu_ready(void);

/* Fixed-IOVA mapping (reviser 0x304000000, VPU firmware / static segments) */
u64 chopin_apu_iommu_map_phys_fixed(u64 iova, phys_addr_t pa, size_t size, int prot);
u64 chopin_apu_iommu_map_sgt_fixed(u64 iova, struct sg_table *sgt, size_t size, int prot);

/* Dynamic-IOVA mapping (general DMA-BUF & VPU dynamic buffers) */
u64 chopin_apu_iommu_map_sgt_dyn(u64 min_iova, u64 max_iova, size_t align,
				 struct sg_table *sgt, size_t size, int prot);
u64 chopin_apu_iommu_map_sgt_general(struct sg_table *sgt, size_t size,
				     size_t align, int prot);
u64 chopin_apu_iommu_map_sgt_vpu_dyn(struct sg_table *sgt, size_t size,
				     size_t align, int prot);

/* Unmap & TLB invalidation */
void chopin_apu_iommu_unmap(u64 iova, size_t size);
phys_addr_t chopin_apu_iommu_iova_to_phys(u64 iova);
void chopin_apu_iommu_tlb_flush_all(void);

#endif /* CHOPIN_APU_IOMMU_H */
