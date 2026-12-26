// SPDX-License-Identifier: GPL-2.0-only
//! DMA buffers, attachments and scatterlists. Import the DMA_BUF namespace in consumers.
pub(crate) use b::{
    dma_buf_attach, dma_buf_begin_cpu_access, dma_buf_detach, dma_buf_end_cpu_access, dma_buf_get,
    dma_buf_map_attachment_unlocked, dma_buf_put, dma_buf_unmap_attachment_unlocked,
    dma_heap_buffer_alloc, dma_heap_find, dma_heap_put, dma_set_coherent_mask, dma_set_mask,
};
use kernel::bindings as b;

pub(crate) const BIDIRECTIONAL: b::dma_data_direction = b::dma_data_direction::DMA_BIDIRECTIONAL;

layout!(b::device, 928, dma_parms: 688);
layout!(b::device_dma_parameters, 16, max_segment_size: 0, min_align_mask: 4, segment_boundary_mask: 8);
layout!(b::dma_buf, 256, size: 0, file: 8);
layout!(b::sg_table, 16, sgl: 0, nents: 8, orig_nents: 12);
layout!(b::scatterlist, 32, page_link: 0, offset: 8, length: 12,
    dma_address: 16, dma_length: 24, dma_flags: 28);

/// Like sg_next, requires a live, well-formed scatterlist.
pub(crate) unsafe fn sg_next(sg: *mut b::scatterlist) -> *mut b::scatterlist {
    unsafe {
        if (*sg).page_link & 2 != 0 {
            return core::ptr::null_mut();
        }
        let next = sg.add(1);
        let link = (*next).page_link;
        if link & 1 != 0 {
            (link & !3) as *mut b::scatterlist
        } else {
            next
        }
    }
}
