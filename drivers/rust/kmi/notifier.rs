// SPDX-License-Identifier: GPL-2.0-only
use super::sync::Storage;
use core::ffi::{CStr, c_void};
use kernel::bindings as b;

pub(crate) struct Blocking(
    Storage<b::blocking_notifier_head>,
    Storage<b::lock_class_key>,
);

impl Blocking {
    pub(crate) const fn new() -> Self {
        Self(Storage::zeroed(), Storage::zeroed())
    }

    /// # Safety
    /// Initialize exactly once before any registration or notification.
    pub(crate) unsafe fn init(&'static self, name: &'static CStr) {
        unsafe { b::__init_rwsem(&raw mut (*self.0.ptr()).rwsem, name.as_ptr(), self.1.ptr()) }
    }

    /// # Safety
    /// Initialized chain; the notifier and its code live through unregister.
    pub(crate) unsafe fn register(&'static self, nb: *mut b::notifier_block) -> i32 {
        unsafe { b::blocking_notifier_chain_register(self.0.ptr(), nb) }
    }

    /// # Safety
    /// Unregister a live notifier outside its callback.
    pub(crate) unsafe fn unregister(&'static self, nb: *mut b::notifier_block) -> i32 {
        unsafe { b::blocking_notifier_chain_unregister(self.0.ptr(), nb) }
    }

    /// # Safety
    /// The payload must match the chain's event ABI for every callback.
    pub(crate) unsafe fn notify(&'static self, event: usize, data: *mut c_void) -> i32 {
        unsafe { b::blocking_notifier_call_chain(self.0.ptr(), event, data) }
    }
}
