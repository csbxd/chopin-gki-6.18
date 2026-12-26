// SPDX-License-Identifier: GPL-2.0-only
//! ISP mapping policy. The address and permission checks precede this call.
use super::{b, kmi::mm};

pub(super) unsafe fn map_registers(
    v: *mut b::vm_area_struct,
    start: usize,
    size: usize,
    flags: usize,
) -> i32 {
    unsafe {
        // arm64 pgprot_noncached: MT_DEVICE_nGnRnE, PXN, UXN.
        let mut prot = (*v).vm_page_prot;
        prot.pgprot = (prot.pgprot & !0x1c) | (3 << 2) | (3 << 53);
        (*v).vm_page_prot = prot;
        mm::set_flags(v, (flags & !0x40) | 0x4044000);
        mm::remap_pfn_range(v, start, (*v).vm_pgoff, size, prot)
    }
}
