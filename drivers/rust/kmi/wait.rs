// SPDX-License-Identifier: GPL-2.0-only
//! Interruptible waits on a module-static queue. Entries never escape the stack.
use super::sync::Storage;
use core::{
    ffi::CStr,
    mem::MaybeUninit,
    ptr,
    sync::atomic::{AtomicU8, Ordering},
};
use kernel::bindings as b;

layout!(b::wait_queue_entry, 40, flags: 0, private: 8, func: 16, entry: 24);

pub(crate) struct WaitQueue {
    head: Storage<b::wait_queue_head_t>,
    key: Storage<b::lock_class_key>,
    state: AtomicU8,
}

impl WaitQueue {
    pub(crate) const fn new() -> Self {
        Self {
            head: Storage::zeroed(),
            key: Storage::zeroed(),
            state: AtomicU8::new(0),
        }
    }

    /// Initialize before publishing the device. Reprobe cannot reinitialize a live list.
    pub(crate) fn init(&'static self, name: &'static CStr) -> Result<(), i32> {
        match self
            .state
            .compare_exchange(0, 1, Ordering::Acquire, Ordering::Acquire)
        {
            Ok(_) => {
                // SAFETY: exclusive initializer; head and key have stable addresses.
                unsafe { b::__init_waitqueue_head(self.head.ptr(), name.as_ptr(), self.key.ptr()) };
                self.state.store(2, Ordering::Release);
                Ok(())
            }
            Err(2) => Ok(()),
            Err(_) => Err(-(b::EBUSY as i32)),
        }
    }

    pub(crate) fn wake_all(&'static self) {
        if self.state.load(Ordering::Acquire) == 2 {
            unsafe { b::__wake_up(self.head.ptr(), b::TASK_INTERRUPTIBLE, 0, ptr::null_mut()) };
        }
    }

    /// In sleepable task context, check `ready` after enqueueing. The predicate
    /// must not sleep. `None` ticks waits indefinitely; Ok(None) means timeout.
    pub(crate) fn wait<T>(
        &'static self,
        ticks: Option<isize>,
        mut ready: impl FnMut() -> Option<T>,
    ) -> Result<Option<T>, i32> {
        if self.state.load(Ordering::Acquire) != 2 {
            return Err(-(b::EINVAL as i32));
        }
        let mut left = ticks.unwrap_or(isize::MAX);
        let mut storage = MaybeUninit::<b::wait_queue_entry>::uninit();
        let entry = storage.as_mut_ptr();
        let q = self.head.ptr();
        // SAFETY: init installs current, autoremove_wake_function and the
        // self-linked list. Only the kernel accesses storage until finish.
        unsafe { b::init_wait_entry(entry, 0) };
        let result = loop {
            let rc = unsafe { b::prepare_to_wait_event(q, entry, b::TASK_INTERRUPTIBLE as i32) };
            if let Some(value) = ready() {
                break Ok(Some(value));
            }
            if rc < 0 {
                break Err(rc as i32);
            }
            if left <= 0 {
                break Ok(None);
            }
            left = unsafe { b::schedule_timeout(left) };
        };
        unsafe { b::finish_wait(q, entry) };
        result
    }
}
