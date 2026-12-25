// SPDX-License-Identifier: GPL-2.0-only
#![allow(non_camel_case_types)]
use crate::kmi::i2c::i2c_client;

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub(crate) struct chopin_cp_snapshot {
    pub(crate) present: bool,
    pub(crate) enabled: bool,
    pub(crate) master: bool,
    pub(crate) part: u8,
    pub(crate) vbus_mv: i32,
    pub(crate) vbat_mv: i32,
    pub(crate) ibus_ma: i32,
    pub(crate) ibat_ma: i32,
    pub(crate) vac_mv: i32,
    pub(crate) vout_mv: i32,
    pub(crate) tdie_deci_c: i32,
    pub(crate) tbus_deci_c: i32,
    pub(crate) tbat_deci_c: i32,
    pub(crate) alarm: u8,
    pub(crate) fault: u8,
    pub(crate) status: u8,
    pub(crate) watchdog: u8,
}
const _: () = assert!(core::mem::size_of::<chopin_cp_snapshot>() == 44);

#[allow(improper_ctypes)]
unsafe extern "C" {
    pub(crate) fn chopin_cp_master(client: *mut i2c_client) -> i32;
    pub(crate) fn chopin_cp_control(
        mv: i32,
        vbat: i32,
        dual: bool,
        start: bool,
        max_ibat: i32,
        ibus: *mut i32,
        ibat: *mut i32,
        min_ibus: *mut i32,
        reduce: *mut bool,
    ) -> i32;
    pub(crate) fn chopin_cp_adc(part: u8, reg: u8, word: u16) -> i32;
    pub(crate) fn chopin_cp_enable(master: bool, enable: bool) -> i32;
    pub(crate) fn chopin_cp_get_snapshot(master: bool, out: *mut chopin_cp_snapshot) -> i32;
    pub(crate) fn chopin_cp_faults(master: bool) -> u32;
    pub(crate) fn chopin_cp_reset(master: bool) -> i32;
    pub(crate) fn chopin_cp_shutdown();
}

// Keep every entry point type-checked even in clients importing only a subset.
const _: unsafe extern "C" fn(*mut i2c_client) -> i32 = chopin_cp_master;
const _: unsafe extern "C" fn(
    i32,
    i32,
    bool,
    bool,
    i32,
    *mut i32,
    *mut i32,
    *mut i32,
    *mut bool,
) -> i32 = chopin_cp_control;
const _: unsafe extern "C" fn(u8, u8, u16) -> i32 = chopin_cp_adc;
const _: unsafe extern "C" fn(bool, bool) -> i32 = chopin_cp_enable;
const _: unsafe extern "C" fn(bool, *mut chopin_cp_snapshot) -> i32 = chopin_cp_get_snapshot;
const _: unsafe extern "C" fn(bool) -> u32 = chopin_cp_faults;
const _: unsafe extern "C" fn(bool) -> i32 = chopin_cp_reset;
const _: unsafe extern "C" fn() = chopin_cp_shutdown;
