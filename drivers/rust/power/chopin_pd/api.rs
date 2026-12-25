// SPDX-License-Identifier: GPL-2.0-only
//! Source-share this file with a DDK consumer which also imports crate::kmi.
#![allow(non_camel_case_types)]
use crate::kmi::i2c::i2c_client;

#[repr(C)]
#[derive(Clone, Copy, Default, PartialEq, Eq)]
pub(crate) struct chopin_tcpm_pd_info {
    pub(crate) attached: bool,
    pub(crate) pd_ready: bool,
    pub(crate) is_sink: bool,
    pub(crate) uvdm_connected: bool,
    pub(crate) nr_source_caps: u8,
    pub(crate) source_caps: [u32; 7],
    pub(crate) partner_vid: u16,
    pub(crate) partner_pid: u16,
    pub(crate) session_seq: u32,
}
const _: () = assert!(core::mem::size_of::<chopin_tcpm_pd_info>() == 44);
pub(crate) type SetVbus = unsafe extern "C" fn(bool, bool) -> i32;

#[allow(improper_ctypes)]
unsafe extern "C" {
    pub(crate) fn chopin_pd_register(pmu: *mut i2c_client, set_vbus: Option<SetVbus>) -> i32;
    pub(crate) fn chopin_pd_unregister();
    pub(crate) fn chopin_pd_shutdown();
    pub(crate) fn chopin_tcpm_session() -> u32;
    pub(crate) fn chopin_tcpm_get_info(info: *mut chopin_tcpm_pd_info) -> i32;
    pub(crate) fn chopin_tcpm_get_source_cap_ext(vid: *mut u16, pid: *mut u16) -> i32;
    pub(crate) fn chopin_tcpm_send_uvdm(
        hdr: u32,
        data: *const u32,
        cnt: i32,
        resp: *mut u32,
        resp_cnt: *mut i32,
        seq: u32,
    ) -> i32;
    pub(crate) fn chopin_tcpm_revoke_pps(seq: u32);
    pub(crate) fn chopin_tcpm_request_source_caps(seq: u32, mi_adapter: bool) -> i32;
}
