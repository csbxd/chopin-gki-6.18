// SPDX-License-Identifier: GPL-2.0
/*
 * Linux 6.18 Maple-Tree implementation of kbase_context_get_unmapped_area()
 * preserving exact Arm Mali Valhall r32p1 SAME_VA zone bounds, 2MB alignment,
 * shader-code 4GB avoidance, TILER_ALIGN_TOP, and SAME_4GB_PAGE constraints.
 */
#include <linux/mm.h>
#include <linux/mman.h>
#include <mali_kbase.h>

static unsigned long chopin_unmapped_topdown(struct vm_unmapped_area_info *info,
					     bool is_shader_code,
					     bool is_same_4gb_page)
{
	struct vm_unmapped_area_info cur = *info;
	unsigned long res;
	int tries = 0;

	cur.flags = VM_UNMAPPED_AREA_TOPDOWN;
	while (tries++ < 64) {
		res = vm_unmapped_area(&cur);
		if (IS_ERR_VALUE(res))
			return res;
		if (is_shader_code) {
			if ((res & BASE_MEM_MASK_4GB) &&
			    ((res + cur.length) & BASE_MEM_MASK_4GB))
				return res;
		} else if (is_same_4gb_page) {
			unsigned long mask = ~((unsigned long)U32_MAX);
			if ((res & mask) == ((res + cur.length - 1) & mask))
				return res;
			/* Step below the 4GB boundary and retry */
			cur.high_limit = (res + cur.length - 1) & mask;
			if (cur.high_limit <= cur.low_limit + cur.length)
				return -ENOMEM;
			continue;
		} else {
			return res;
		}
		if (res <= cur.low_limit + PAGE_SIZE)
			return -ENOMEM;
		cur.high_limit = res;
	}
	return -ENOMEM;
}

unsigned long kbase_context_get_unmapped_area(struct kbase_context *const kctx,
		const unsigned long addr, const unsigned long len,
		const unsigned long pgoff, const unsigned long flags)
{
	struct mm_struct *mm = current->mm;
	struct vm_unmapped_area_info info = {};
	unsigned long align_offset = 0;
	unsigned long align_mask = 0;
	unsigned long high_limit = mm->mmap_base;
	unsigned long low_limit = PAGE_SIZE;
	int cpu_va_bits = BITS_PER_LONG;
	int gpu_pc_bits =
		kctx->kbdev->gpu_props.props.core_props.log2_program_counter_size;
	bool is_shader_code = false;
	bool is_same_4gb_page = false;
	unsigned long ret;
	struct kbase_reg_zone *zone =
		kbase_ctx_reg_zone_get_nolock(kctx, KBASE_REG_ZONE_SAME_VA);
	u64 same_va_end_addr = kbase_reg_zone_end_pfn(zone) << PAGE_SHIFT;

	if ((flags & MAP_FIXED) || addr)
		return -EINVAL;

#if IS_ENABLED(CONFIG_64BIT)
	if (len > TASK_SIZE - SZ_2M)
		return -ENOMEM;

	if (!kbase_ctx_flag(kctx, KCTX_COMPAT)) {
		high_limit = min_t(unsigned long, mm->mmap_base, same_va_end_addr);
		if (kctx->kbdev->gpu_props.mmu.va_bits > 33 && len >= SZ_2M) {
			align_offset = SZ_2M;
			align_mask = SZ_2M - 1;
		}
		low_limit = SZ_2M;
	} else {
		cpu_va_bits = 32;
	}
#endif

	if ((PFN_DOWN(BASE_MEM_COOKIE_BASE) <= pgoff) &&
	    (PFN_DOWN(BASE_MEM_FIRST_FREE_ADDRESS) > pgoff)) {
		int cookie = pgoff - PFN_DOWN(BASE_MEM_COOKIE_BASE);
		struct kbase_va_region *reg;

		kbase_gpu_vm_lock(kctx);
		reg = kctx->pending_regions[cookie];
		if (!reg) {
			kbase_gpu_vm_unlock(kctx);
			return -EINVAL;
		}
		if (!(reg->flags & KBASE_REG_GPU_NX)) {
			if (cpu_va_bits > gpu_pc_bits) {
				align_offset = 1ULL << gpu_pc_bits;
				align_mask = align_offset - 1;
				is_shader_code = true;
			}
		} else if (reg->flags & KBASE_REG_TILER_ALIGN_TOP) {
			unsigned long extension_bytes =
				(unsigned long)(reg->extension << PAGE_SHIFT);
			align_mask = extension_bytes - 1;
			align_offset = extension_bytes -
				(reg->initial_commit << PAGE_SHIFT);
		} else if (reg->flags & KBASE_REG_GPU_VA_SAME_4GB_PAGE) {
			is_same_4gb_page = true;
		}
		kbase_gpu_vm_unlock(kctx);
	}

	info.length = len;
	info.low_limit = low_limit;
	info.high_limit = high_limit;
	info.align_offset = align_offset;
	info.align_mask = align_mask;

	ret = chopin_unmapped_topdown(&info, is_shader_code, is_same_4gb_page);
	if (IS_ERR_VALUE(ret) && high_limit == mm->mmap_base &&
	    high_limit < same_va_end_addr) {
		info.low_limit = mm->mmap_base;
		info.high_limit = min_t(u64, TASK_SIZE, same_va_end_addr);
		ret = chopin_unmapped_topdown(&info, is_shader_code, is_same_4gb_page);
	}
	return ret;
}
