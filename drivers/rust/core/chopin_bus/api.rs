// SPDX-License-Identifier: GPL-2.0-only
//! Shared Rust declarations for linux/chopin_bus.h. Include this file in
//! downstream DDK srcs and depend on the chopin_bus ddk_module for CRCs.
use core::ffi::c_void;
use kernel::bindings as b;

#[repr(C)]
pub(crate) struct Touch {
    pub(crate) gesture_enabled: Option<unsafe extern "C" fn() -> bool>,
    pub(crate) doubleclick_enabled: Option<unsafe extern "C" fn() -> bool>,
    pub(crate) display_notify: Option<unsafe extern "C" fn(bool, u64, bool)>,
    pub(crate) retention: Option<unsafe extern "C" fn(bool)>,
}

#[repr(C)]
pub(crate) struct Thermal {
    pub(crate) scene: Option<unsafe extern "C" fn() -> i32>,
    pub(crate) display_notify: Option<unsafe extern "C" fn(bool)>,
}

#[repr(C)]
pub(crate) struct Cpu {
    pub(crate) set_cluster_max: Option<unsafe extern "C" fn(i32, i32) -> i32>,
}

#[repr(C)]
pub(crate) struct Camera {
    pub(crate) owner: unsafe extern "C" fn() -> *mut b::module,
    pub(crate) ccu_power: unsafe extern "C" fn(bool) -> i32,
    pub(crate) ccu_lookup: unsafe extern "C" fn(i32, *mut *mut c_void, *mut usize, *mut u32) -> i32,
    pub(crate) ccu_put: unsafe extern "C" fn(*mut c_void),
    pub(crate) prepare_codec: unsafe extern "C" fn() -> i32,
}

#[repr(C)]
pub(crate) struct Mdp {
    pub(crate) owner: *mut b::module,
    pub(crate) gce: *const c_void,
}

// Bindgen kernel objects contain zero-sized lockdep fields. All are passed
// by pointer. See the public header for callback and registration lifetimes.
// Check the function pointer types in every consumer without emitting calls
// or requiring a consumer to import services it does not use.
macro_rules! imports {
    ($(pub(crate) fn $name:ident($($arg:ident: $ty:ty),*) $(-> $ret:ty)?;)+) => {
        #[allow(improper_ctypes)]
        unsafe extern "C" {
            $(pub(crate) fn $name($($arg: $ty),*) $(-> $ret)?;)+
        }
        $(const _: unsafe extern "C" fn($($ty),*) $(-> $ret)? = $name;)+
    };
}
imports! {
    pub(crate) fn chopin_bus_disp_register_notifier(nb: *mut b::notifier_block) -> i32;
    pub(crate) fn chopin_bus_disp_unregister_notifier(nb: *mut b::notifier_block) -> i32;
    pub(crate) fn chopin_bus_disp_notify(event: usize, data: *mut c_void) -> i32;
    pub(crate) fn mi_disp_register_client(nb: *mut b::notifier_block) -> i32;
    pub(crate) fn mi_disp_unregister_client(nb: *mut b::notifier_block) -> i32;
    pub(crate) fn chopin_bus_touch_register_ops(ops: *const Touch) -> i32;
    pub(crate) fn chopin_bus_touch_unregister_ops(ops: *const Touch) -> i32;
    pub(crate) fn chopin_bus_touch_gesture_enabled() -> bool;
    pub(crate) fn chopin_bus_touch_doubleclick_enabled() -> bool;
    pub(crate) fn chopin_bus_touch_display_notify(on: bool);
    pub(crate) fn chopin_bus_touch_retention(retained:bool);
    pub(crate) fn chopin_bus_thermal_register_ops(ops: *const Thermal) -> i32;
    pub(crate) fn chopin_bus_thermal_unregister_ops(ops: *const Thermal) -> i32;
    pub(crate) fn chopin_bus_thermal_scene() -> i32;
    pub(crate) fn chopin_bus_thermal_display_notify(on: bool);
    pub(crate) fn chopin_bus_cpu_register_ops(ops: *const Cpu) -> i32;
    pub(crate) fn chopin_bus_cpu_unregister_ops(ops: *const Cpu) -> i32;
    pub(crate) fn chopin_bus_cpu_set_cluster_max(cluster: i32, max_khz: i32) -> i32;
    pub(crate) fn chopin_bus_cam_register_ops(ops: *const Camera) -> i32;
    pub(crate) fn chopin_bus_cam_unregister_ops(ops: *const Camera) -> i32;
    pub(crate) fn chopin_bus_cam_get() -> *const Camera;
    pub(crate) fn chopin_bus_cam_put(ops: *const Camera);
    pub(crate) fn chopin_bus_cam_prepare_codec() -> i32;
    pub(crate) fn chopin_bus_mdp_register_ops(ops: *const Mdp) -> i32;
    pub(crate) fn chopin_bus_mdp_unregister_ops(ops: *const Mdp) -> i32;
    pub(crate) fn chopin_bus_mdp_get() -> *const Mdp;
    pub(crate) fn chopin_bus_mdp_put(ops: *const Mdp);
    pub(crate) fn chopin_bus_codec_transition_mutex() -> *mut b::mutex;
    pub(crate) fn chopin_bus_codec_transition_lock();
    pub(crate) fn chopin_bus_codec_transition_unlock();
}
