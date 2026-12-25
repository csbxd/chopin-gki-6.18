// SPDX-License-Identifier: GPL-2.0-only
#![allow(non_camel_case_types)]
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub(crate) struct chopin_gauge_snapshot {
    pub(crate) ready: bool,
    pub(crate) authenticated: bool,
    pub(crate) charging: bool,
    pub(crate) fastcharge_mode: bool,
    pub(crate) voltage_mv: i32,
    pub(crate) current_ma: i32,
    pub(crate) temperature_decic: i32,
    pub(crate) capacity: i32,
    pub(crate) raw_soc: i32,
    pub(crate) full_charge_capacity_mah: i32,
    pub(crate) remaining_capacity_mah: i32,
    pub(crate) cycle_count: i32,
    pub(crate) soh: i32,
}
const _: () = assert!(core::mem::size_of::<chopin_gauge_snapshot>() == 40);
