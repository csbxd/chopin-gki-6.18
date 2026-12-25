// SPDX-License-Identifier: GPL-2.0-only
//! CCU trigger control for the camera firmware driver. On a chopin_i2c_ap
//! adapter, i2c_get_adapdata() returns a pointer to this immutable table.
//! The camera driver holds the adapter reference across the session, serializes
//! sessions for that adapter and stops firmware triggers before disable.
//! Both calls sleep. Pair every successful enable with one disable, including
//! on firmware startup failure. Disable releases the clocks even on timeout.
use core::ffi::c_void;

#[repr(C)]
pub(crate) struct CcuOps {
    pub(crate) context: *mut c_void,
    pub(crate) enable: unsafe extern "C" fn(*mut c_void) -> i32,
    pub(crate) disable: unsafe extern "C" fn(*mut c_void) -> i32,
}
