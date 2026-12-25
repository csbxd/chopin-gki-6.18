// SPDX-License-Identifier: GPL-2.0-only
use super::ffi::Borrowed;
use core::ffi::{c_char, c_void};
use kernel::bindings as b;

opaque!(thermal_zone_device, 1496);

#[repr(C)]
pub(crate) struct thermal_zone_device_ops {
    pub(crate) should_bind: *const c_void,
    pub(crate) get_temp: Option<unsafe extern "C" fn(*mut thermal_zone_device, *mut i32) -> i32>,
    pub(crate) set_trips: Option<unsafe extern "C" fn(*mut thermal_zone_device, i32, i32) -> i32>,
    pub(crate) change_mode: *const c_void,
    pub(crate) set_trip_temp: *const c_void,
    pub(crate) get_crit_temp:
        Option<unsafe extern "C" fn(*mut thermal_zone_device, *mut i32) -> i32>,
    pub(crate) set_emul_temp: Option<unsafe extern "C" fn(*mut thermal_zone_device, i32) -> i32>,
    pub(crate) get_trend: *const c_void,
    pub(crate) hot: Option<unsafe extern "C" fn(*mut thermal_zone_device)>,
    pub(crate) critical: Option<unsafe extern "C" fn(*mut thermal_zone_device)>,
    pub(crate) __kabi_reserved1: u64,
}
layout!(thermal_zone_device_ops, 88, should_bind: 0, get_temp: 8, set_trips: 16,
    change_mode: 24, set_trip_temp: 32, get_crit_temp: 40, set_emul_temp: 48,
    get_trend: 56, hot: 64, critical: 72, __kabi_reserved1: 80,);
// SAFETY: Static thermal_zone_device_ops tables hold only immutable function pointers or null.
unsafe impl Sync for thermal_zone_device_ops {}

#[repr(C)]
pub(crate) struct thermal_cooling_device {
    pub(crate) id: i32,
    pub(crate) type_: *const c_char,
    pub(crate) max_state: usize,
    pub(crate) device: b::device,
    pub(crate) np: *mut b::device_node,
    pub(crate) devdata: *mut c_void,
    pub(crate) stats: *mut c_void,
    pub(crate) ops: *const thermal_cooling_device_ops,
    pub(crate) updated: bool,
    pub(crate) lock: b::mutex,
    pub(crate) thermal_instances: b::list_head,
    pub(crate) node: b::list_head,
    pub(crate) __kabi_reserved1: u64,
}
layout!(thermal_cooling_device, 1072, id: 0, type_: 8, max_state: 16, device: 24,
    np: 952, devdata: 960, stats: 968, ops: 976, updated: 984, lock: 992,
    thermal_instances: 1032, node: 1048, __kabi_reserved1: 1064,);

#[repr(C)]
pub(crate) struct thermal_cooling_device_ops {
    pub(crate) get_max_state:
        Option<unsafe extern "C" fn(*mut thermal_cooling_device, *mut usize) -> i32>,
    pub(crate) get_cur_state:
        Option<unsafe extern "C" fn(*mut thermal_cooling_device, *mut usize) -> i32>,
    pub(crate) set_cur_state:
        Option<unsafe extern "C" fn(*mut thermal_cooling_device, usize) -> i32>,
    pub(crate) get_requested_power:
        Option<unsafe extern "C" fn(*mut thermal_cooling_device, *mut u32) -> i32>,
    pub(crate) state2power:
        Option<unsafe extern "C" fn(*mut thermal_cooling_device, usize, *mut u32) -> i32>,
    pub(crate) power2state:
        Option<unsafe extern "C" fn(*mut thermal_cooling_device, u32, *mut usize) -> i32>,
    pub(crate) __kabi_reserved1: u64,
}
layout!(thermal_cooling_device_ops, 56, get_max_state: 0, get_cur_state: 8,
    set_cur_state: 16, get_requested_power: 24, state2power: 32, power2state: 40,
    __kabi_reserved1: 48,);

#[allow(improper_ctypes)]
unsafe extern "C" {
    pub(crate) fn thermal_zone_get_zone_by_name(name: *const c_char) -> *mut thermal_zone_device;
    pub(crate) fn thermal_zone_get_temp(tz: *mut thermal_zone_device, temp: *mut i32) -> i32;
    pub(crate) fn thermal_zone_device_register_with_trips(
        type_: *const c_char,
        trips: *const c_void,
        num_trips: i32,
        devdata: *mut c_void,
        ops: *const thermal_zone_device_ops,
        tzp: *const c_void,
        passive_delay: u32,
        polling_delay: u32,
    ) -> *mut thermal_zone_device;
    pub(crate) fn thermal_zone_device_enable(tz: *mut thermal_zone_device) -> i32;
    pub(crate) fn thermal_zone_device_unregister(tz: *mut thermal_zone_device);
    pub(crate) fn thermal_of_cooling_device_register(
        np: *mut b::device_node,
        type_: *const c_char,
        devdata: *mut c_void,
        ops: *const thermal_cooling_device_ops,
    ) -> *mut thermal_cooling_device;
    pub(crate) fn thermal_cooling_device_unregister(cdev: *mut thermal_cooling_device);
}

impl Borrowed<'_, thermal_zone_device> {
    pub(crate) fn temperature_mc(&self) -> Result<i32, i32> {
        let mut temp = 0;
        match unsafe { thermal_zone_get_temp(self.ptr(), &mut temp) } {
            0 => Ok(temp),
            err => Err(err),
        }
    }
}
