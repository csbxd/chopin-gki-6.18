// SPDX-License-Identifier: GPL-2.0-only
//! Live VMAs only. The free-list arm of the range union is never active in mmap.
pub(crate) use b::remap_pfn_range;
use kernel::bindings as b;

layout!(b::vm_area_struct, 256, vm_mm: 16, vm_page_prot: 24, vm_pgoff: 80);
const _: () = {
    assert!(core::mem::align_of::<b::vm_area_struct>() == 64);
    assert!(
        core::mem::offset_of!(
            b::vm_area_struct,
            __bindgen_anon_1.__bindgen_anon_1.vm_start
        ) == 0
    );
    assert!(
        core::mem::offset_of!(b::vm_area_struct, __bindgen_anon_1.__bindgen_anon_1.vm_end) == 8
    );
    assert!(core::mem::offset_of!(b::vm_area_struct, __bindgen_anon_2.vm_flags) == 32);
};

pub(crate) unsafe fn range(v: *const b::vm_area_struct) -> (usize, usize) {
    let range = unsafe { (*v).__bindgen_anon_1.__bindgen_anon_1 };
    (range.vm_start, range.vm_end)
}

pub(crate) unsafe fn flags(v: *const b::vm_area_struct) -> usize {
    unsafe { (*v).__bindgen_anon_2.vm_flags }
}

/// Caller holds the mmap write lock for this VMA.
pub(crate) unsafe fn set_flags(v: *mut b::vm_area_struct, flags: usize) {
    unsafe { (*v).__bindgen_anon_2.__vm_flags = flags };
}
