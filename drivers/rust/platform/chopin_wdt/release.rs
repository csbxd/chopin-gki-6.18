// SPDX-License-Identifier: GPL-2.0-only
//! Stock watchdog ownership. No private timer, work or sysfs state.
use super::*;

const _: () = assert!(!profile::LAB);
pub(super) struct Policy;

pub(super) unsafe fn setup(_: *mut b::platform_driver) {}
pub(super) unsafe fn teardown() {}

pub(super) unsafe fn probe(state: *mut State, _: *mut b::device) -> i32 {
    // SAFETY: the mapping is private to probe. Stop the timer inherited from LK.
    unsafe {
        (*state).policy = Policy;
        status(stop(state))
    }
}

pub(super) unsafe fn start(state: *mut State, sec: u32) -> HwResult {
    unsafe { controller(state).start(sec) }
}

pub(super) unsafe fn stop(state: *mut State) -> HwResult {
    unsafe { controller(state).stop() }
}

pub(super) unsafe fn ping(state: *mut State) -> HwResult {
    unsafe { controller(state).ping() }
}

pub(super) unsafe fn set_timeout(state: *mut State, sec: u32) -> HwResult {
    unsafe { controller(state).set_timeout(sec) }
}

unsafe extern "C" fn suspend(dev: *mut b::device) -> i32 {
    unsafe {
        let state = p::dev_get_drvdata(dev).cast::<State>();
        if watchdog_active(&raw mut (*state).wdd) {
            return status(stop(state));
        }
    }
    0
}

unsafe extern "C" fn resume(dev: *mut b::device) -> i32 {
    unsafe {
        let state = p::dev_get_drvdata(dev).cast::<State>();
        if watchdog_active(&raw mut (*state).wdd) {
            return status(start(state, (*state).wdd.timeout));
        }
    }
    0
}

pub(super) unsafe extern "C" fn shutdown(pdev: *mut b::platform_device) {
    unsafe { suspend(&raw mut (*pdev).dev) };
}

pub(super) static PM: b::dev_pm_ops = b::dev_pm_ops {
    suspend: Some(suspend),
    resume: Some(resume),
    freeze: Some(suspend),
    thaw: Some(resume),
    poweroff: Some(suspend),
    restore: Some(resume),
    // SAFETY: remaining callbacks and reserved words may be zero.
    ..unsafe { mem::zeroed() }
};
