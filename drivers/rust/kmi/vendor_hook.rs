// SPDX-License-Identifier: GPL-2.0-only
use core::{ffi::c_void, ptr};
use kernel::{bindings as b, prelude::*};

unsafe extern "C" {
    fn android_rvh_probe_register(
        tp: *mut b::tracepoint,
        probe: *mut c_void,
        data: *mut c_void,
    ) -> i32;
    pub(crate) static mut __tracepoint_android_rvh_gic_v3_set_affinity: b::tracepoint;
    pub(crate) static mut __tracepoint_android_rvh_ufs_complete_init: b::tracepoint;
}

/// # Safety
/// The probe must have the tracepoint's exact C prototype and be ready to
/// run. This must be the last fallible step of owner module initialization.
pub(crate) unsafe fn restricted(
    owner: &'static ThisModule,
    tp: *mut b::tracepoint,
    probe: *mut c_void,
) -> Result {
    let rc = unsafe { android_rvh_probe_register(tp, probe, ptr::null_mut()) };
    // android17-6.18 rvh_func_add returns *positive* ENOMEM on allocation failure.
    if rc == b::ENOMEM as i32 {
        return Err(ENOMEM);
    }
    kernel::error::to_result(rc)?;
    // Restricted hooks have no unregister API. Init still holds a reference.
    unsafe { b::__module_get(owner.as_ptr()) };
    Ok(())
}
