// SPDX-License-Identifier: GPL-2.0-only
//! GKI 6.18.67 arm64 BTF views for fields omitted or anonymous in bindgen.
//! Access fields through raw pointers, never borrow the opaque bytes.
use super::*;
#[repr(C)]
pub(super) struct Vma {
    pub start: usize,
    pub end: usize,
    mm: usize,
    pub prot: usize,
    pub flags: usize,
    private: [u8; 40],
    pub pgoff: usize,
    tail: [u8; 168],
}
#[repr(C)]
pub(super) struct Device {
    private: [u8; 688],
    pub dma_parms: *mut DmaParameters,
    tail: [u8; 232],
}
#[repr(C)]
pub(super) struct DmaParameters {
    pub max_segment_size: u32,
    min_align_mask: u32,
    segment_boundary_mask: usize,
}
const _: () = {
    assert!(size_of::<Device>() == 928 && size_of::<b::device>() == 928);
    assert!(mem::offset_of!(Device, dma_parms) == 688);
    assert!(size_of::<DmaParameters>() == 16);
    assert!(mem::offset_of!(DmaParameters, max_segment_size) == 0);
    assert!(mem::offset_of!(DmaParameters, segment_boundary_mask) == 8);
    assert!(size_of::<Vma>() == 256 && size_of::<b::vm_area_struct>() == 256);
    assert!(mem::offset_of!(Vma, start) == 0);
    assert!(mem::offset_of!(Vma, end) == 8);
    assert!(mem::offset_of!(Vma, prot) == 24);
    assert!(mem::offset_of!(Vma, flags) == 32);
    assert!(mem::offset_of!(Vma, pgoff) == 80);
};
