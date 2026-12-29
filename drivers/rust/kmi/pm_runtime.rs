// SPDX-License-Identifier: GPL-2.0-only
//! Runtime PM references for platform devices.
use super::ffi::Borrowed;
use kernel::bindings as b;

// include/linux/pm_runtime.h
const RPM_ASYNC: i32 = 0x01;
const RPM_GET_PUT: i32 = 0x04;

#[allow(improper_ctypes)]
unsafe extern "C" {
    pub(crate) fn devm_pm_runtime_enable(dev: *mut b::device) -> i32;
    fn __pm_runtime_resume(dev: *mut b::device, flags: i32) -> i32;
    fn __pm_runtime_idle(dev: *mut b::device, flags: i32) -> i32;
    fn __pm_runtime_suspend(dev: *mut b::device, flags: i32) -> i32;
}

/// # Safety
/// Caller holds a live device in sleepable context until the matching put.
pub(crate) unsafe fn resume_and_get(dev: *mut b::device) -> Result<(), i32> {
    // RPM_GET_PUT increments usage even on error. put_noidle is inline only.
    // The idle path drops usage before rejecting a failed/suspended device.
    let rc = unsafe { __pm_runtime_resume(dev, RPM_GET_PUT) };
    if rc < 0 {
        unsafe { __pm_runtime_idle(dev, RPM_GET_PUT | RPM_ASYNC) };
        return Err(rc);
    }
    Ok(())
}

/// # Safety
/// Consume one successful get on a live device in sleepable context.
pub(crate) unsafe fn put_sync_suspend(dev: *mut b::device) {
    unsafe { __pm_runtime_suspend(dev, RPM_GET_PUT) };
}

#[must_use]
pub(crate) struct ResumeGuard<'a>(Borrowed<'a, b::device>);

impl<'a> ResumeGuard<'a> {
    /// Hold the device active through probe, including nested CCF calls.
    #[inline]
    pub(crate) fn get(dev: Borrowed<'a, b::device>) -> Result<Self, i32> {
        // SAFETY: the borrow covers the guard's matching put.
        unsafe { resume_and_get(dev.ptr())? };
        Ok(Self(dev))
    }
}

impl Drop for ResumeGuard<'_> {
    #[inline]
    fn drop(&mut self) {
        // SAFETY: one owned usage reference. Same flags as pm_runtime_put().
        unsafe { __pm_runtime_idle(self.0.ptr(), RPM_GET_PUT | RPM_ASYNC) };
    }
}
