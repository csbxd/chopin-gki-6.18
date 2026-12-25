// SPDX-License-Identifier: GPL-2.0-only
pub(crate) use b::sysfs_emit;
use core::ffi::c_void;
use kernel::bindings as b;

pub(crate) const STOP_ON_REBOOT: usize = 1 << 2;
pub(crate) const STOP_ON_UNREGISTER: usize = 1 << 4;
pub(crate) const NO_PING_ON_SUSPEND: usize = 1 << 5;

/// # Safety
/// `wdd` is a live watchdog. Linux updates WDOG_ACTIVE via atomic bitops.
pub(crate) unsafe fn watchdog_active(wdd: *mut watchdog_device) -> bool {
    use core::sync::atomic::{AtomicUsize, Ordering};
    unsafe { AtomicUsize::from_ptr(&raw mut (*wdd).status).load(Ordering::Relaxed) & 1 != 0 }
}

pub(crate) unsafe fn watchdog_set_drvdata(wdd: *mut watchdog_device, data: *mut c_void) {
    unsafe { (*wdd).driver_data = data }
}

pub(crate) unsafe fn watchdog_get_drvdata(wdd: *const watchdog_device) -> *mut c_void {
    unsafe { (*wdd).driver_data }
}

opaque!(watchdog_core_data, 1248);
opaque!(watchdog_governor, 32);

#[repr(C)]
pub(crate) struct watchdog_device {
    pub(crate) id: i32,
    pub(crate) parent: *mut b::device,
    pub(crate) groups: *mut *const b::attribute_group,
    pub(crate) info: *const watchdog_info,
    pub(crate) ops: *const watchdog_ops,
    pub(crate) gov: *const watchdog_governor,
    pub(crate) bootstatus: u32,
    pub(crate) timeout: u32,
    pub(crate) pretimeout: u32,
    pub(crate) min_timeout: u32,
    pub(crate) max_timeout: u32,
    pub(crate) min_hw_heartbeat_ms: u32,
    pub(crate) max_hw_heartbeat_ms: u32,
    pub(crate) reboot_nb: b::notifier_block,
    pub(crate) restart_nb: b::notifier_block,
    pub(crate) pm_nb: b::notifier_block,
    pub(crate) driver_data: *mut c_void,
    pub(crate) wd_data: *mut watchdog_core_data,
    pub(crate) status: usize,
    pub(crate) deferred: b::list_head,
}
layout!(watchdog_device, 192, id: 0, parent: 8, groups: 16, info: 24, ops: 32,
    gov: 40, bootstatus: 48, timeout: 52, pretimeout: 56, min_timeout: 60,
    max_timeout: 64, min_hw_heartbeat_ms: 68, max_hw_heartbeat_ms: 72, reboot_nb: 80,
    restart_nb: 104, pm_nb: 128, driver_data: 152, wd_data: 160, status: 168,
    deferred: 176,);

#[repr(C)]
pub(crate) struct watchdog_ops {
    pub(crate) owner: *mut b::module,
    pub(crate) start: Option<unsafe extern "C" fn(*mut watchdog_device) -> i32>,
    pub(crate) stop: Option<unsafe extern "C" fn(*mut watchdog_device) -> i32>,
    pub(crate) ping: Option<unsafe extern "C" fn(*mut watchdog_device) -> i32>,
    pub(crate) status: Option<unsafe extern "C" fn(*mut watchdog_device) -> u32>,
    pub(crate) set_timeout: Option<unsafe extern "C" fn(*mut watchdog_device, u32) -> i32>,
    pub(crate) set_pretimeout: Option<unsafe extern "C" fn(*mut watchdog_device, u32) -> i32>,
    pub(crate) get_timeleft: Option<unsafe extern "C" fn(*mut watchdog_device) -> u32>,
    pub(crate) restart:
        Option<unsafe extern "C" fn(*mut watchdog_device, usize, *mut c_void) -> i32>,
    pub(crate) ioctl: Option<unsafe extern "C" fn(*mut watchdog_device, u32, usize) -> isize>,
}
layout!(watchdog_ops, 80, owner: 0, start: 8, stop: 16, ping: 24, status: 32,
    set_timeout: 40, set_pretimeout: 48, get_timeleft: 56, restart: 64, ioctl: 72,);

#[repr(C)]
pub(crate) struct watchdog_info {
    pub(crate) options: u32,
    pub(crate) firmware_version: u32,
    pub(crate) identity: [u8; 32],
}
layout!(watchdog_info, 40, options: 0, firmware_version: 4, identity: 8,);

#[allow(improper_ctypes)]
unsafe extern "C" {
    pub(crate) fn kernel_restart(cmd: *mut core::ffi::c_char);
    pub(crate) fn watchdog_init_timeout(
        wdd: *mut watchdog_device,
        timeout: u32,
        dev: *mut b::device,
    ) -> i32;
    pub(crate) fn watchdog_set_restart_priority(wdd: *mut watchdog_device, priority: i32);
    pub(crate) fn devm_watchdog_register_device(
        dev: *mut b::device,
        wdd: *mut watchdog_device,
    ) -> i32;
}
