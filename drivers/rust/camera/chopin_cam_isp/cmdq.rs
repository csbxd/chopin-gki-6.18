// SPDX-License-Identifier: GPL-2.0-only
//! Vendor 4.14 mailbox ABI. The mainline CMDQ types are incompatible.
#![allow(non_camel_case_types, improper_ctypes)]
use super::*;

#[repr(C)]
pub(crate) struct cmdq_client {
    // sizeof(struct mbox_client) in Android 17 arm64 BTF.
    client: [u64; 7],
    chan: *mut c_void,
}
#[repr(C)]
pub(crate) struct cmdq_pkt {
    private: [u8; 0],
}
#[repr(C)]
struct cmdq_base {
    private: [u8; 0],
}
const _: () = {
    assert!(mem::offset_of!(cmdq_client, chan) == 56);
    assert!(size_of::<Gce>() == 96);
};
type P = *mut cmdq_pkt;
type C = *mut cmdq_client;
type Event = unsafe extern "C" fn(P, u16) -> i32;
type Access = unsafe extern "C" fn(P, u32, u32, u32) -> i32;

unsafe extern "C" {
    fn cmdq_mbox_create(dev: *mut b::device, index: i32) -> C;
    fn cmdq_mbox_destroy(cl: C);
    fn cmdq_mbox_enable(chan: *mut c_void);
    fn cmdq_mbox_disable(chan: *mut c_void);
    pub(crate) fn cmdq_mbox_stop(cl: C);
    fn cmdq_pkt_create(cl: C) -> P;
    fn cmdq_pkt_destroy(pkt: P);
    fn cmdq_pkt_write(pkt: P, base: *mut cmdq_base, addr: u64, v: u32, mask: u32) -> i32;
    fn cmdq_pkt_poll(pkt: P, base: *mut cmdq_base, v: u32, addr: u32, mask: u32, gpr: u8) -> i32;
    fn cmdq_pkt_wfe(pkt: P, ev: u16) -> i32;
    fn cmdq_pkt_wait_no_clear(pkt: P, ev: u16) -> i32;
    fn cmdq_pkt_clear_event(pkt: P, ev: u16) -> i32;
    pub(crate) fn cmdq_pkt_set_event(pkt: P, ev: u16) -> i32;
    pub(crate) fn cmdq_pkt_acquire_event(pkt: P, ev: u16) -> i32;
    fn cmdq_pkt_flush(pkt: P) -> i32;
    fn cmdq_pkt_mem_move(pkt: P, base: *mut cmdq_base, src: u64, dst: u64, swap: u16) -> i32;
    pub(crate) fn alloc_workqueue_noprof(
        name: *const c_char,
        flags: u32,
        max_active: i32,
        ...
    ) -> *mut b::workqueue_struct;
    pub(crate) fn destroy_workqueue(wq: *mut b::workqueue_struct);
    pub(crate) fn dma_alloc_attrs(
        dev: *mut b::device,
        len: usize,
        pa: *mut u64,
        gfp: u32,
        attrs: usize,
    ) -> *mut c_void;
    pub(crate) fn dma_free_attrs(
        dev: *mut b::device,
        len: usize,
        va: *mut c_void,
        pa: u64,
        attrs: usize,
    );
}
pub(crate) unsafe fn device(cl: C) -> *mut b::device {
    unsafe {
        // mbox_chan.mbox and mbox_controller.dev are both first members.
        **(*cl).chan.cast::<*mut *mut b::device>()
    }
}
pub(crate) unsafe fn move_word(pkt: P, src: u32, dst: u64) -> i32 {
    // GCE-M has four thread-local SPRs. The address helper clobbers
    // SPR0, so use CMDQ_THR_SPR_IDX1 for the value, as the VCU does.
    unsafe { cmdq_pkt_mem_move(pkt, null_mut(), src as u64, dst, 1) }
}
unsafe extern "C" fn enable(cl: C) {
    unsafe { cmdq_mbox_enable((*cl).chan) }
}
unsafe extern "C" fn disable(cl: C) {
    unsafe { cmdq_mbox_disable((*cl).chan) }
}
unsafe extern "C" fn write(pkt: P, addr: u32, v: u32, mask: u32) -> i32 {
    unsafe { cmdq_pkt_write(pkt, null_mut(), addr as u64, v, mask) }
}
unsafe extern "C" fn poll(pkt: P, addr: u32, v: u32, mask: u32) -> i32 {
    unsafe { cmdq_pkt_poll(pkt, null_mut(), v & mask, addr, mask, 0x14) }
}
// chopin-mdp-gce.h, including the C tags used in the indirect calls.
#[repr(C)]
pub(crate) struct Gce {
    pub create: unsafe extern "C" fn(*mut b::device, i32) -> C,
    pub destroy: unsafe extern "C" fn(C),
    pub enable: unsafe extern "C" fn(C),
    pub disable: unsafe extern "C" fn(C),
    pub alloc: unsafe extern "C" fn(C) -> P,
    pub free: unsafe extern "C" fn(P),
    pub write: Access,
    pub poll: Access,
    pub wait: Event,
    pub wait_no_clear: Event,
    pub clear: Event,
    pub flush: unsafe extern "C" fn(P) -> i32,
}
static GCE: Gce = Gce {
    create: cmdq_mbox_create,
    destroy: cmdq_mbox_destroy,
    enable,
    disable,
    alloc: cmdq_pkt_create,
    free: cmdq_pkt_destroy,
    write,
    poll,
    wait: cmdq_pkt_wfe,
    wait_no_clear: cmdq_pkt_wait_no_clear,
    clear: cmdq_pkt_clear_event,
    flush: cmdq_pkt_flush,
};
static PROVIDER: Storage<bus::Mdp> = Storage::zeroed();
pub(crate) unsafe fn register(owner: *mut b::module) -> Ret {
    unsafe {
        PROVIDER.ptr().write(bus::Mdp {
            owner,
            gce: (&raw const GCE).cast(),
        });
        check(bus::chopin_bus_mdp_register_ops(PROVIDER.ptr()))
    }
}
pub(crate) unsafe fn unregister() {
    unsafe {
        bus::chopin_bus_mdp_unregister_ops(PROVIDER.ptr());
    }
}
