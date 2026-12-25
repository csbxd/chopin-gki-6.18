// SPDX-License-Identifier: GPL-2.0-only
use super::ffi::Borrowed;
pub(crate) use b::{cancel_delayed_work_sync, delayed_work};
use kernel::bindings as b;
layout!(delayed_work, 104, work: 0, timer: 32);
layout!(b::work_struct, 32, data: 0, entry: 8, func: 24);

/// INIT_DELAYED_WORK for this GKI (no lockdep or debug objects).
/// # Safety
/// Initialize once at the final address. Prevent requeue and synchronously
/// cancel before releasing storage or unloading the callback's module.
pub(crate) unsafe fn init_delayed_work(
    dw: *mut delayed_work,
    func: unsafe extern "C" fn(*mut b::work_struct),
) {
    unsafe {
        b::init_work_with_key(
            &raw mut (*dw).work,
            Some(func),
            false,
            c"chopin_delayed_work".as_ptr(),
            core::ptr::null_mut(),
        );
        b::timer_init_key(
            &raw mut (*dw).timer,
            Some(b::delayed_work_timer_fn),
            b::TIMER_IRQSAFE,
            core::ptr::null(),
            core::ptr::null_mut(),
        );
    }
}

const CPU: i32 = b::wq_misc_consts_WORK_CPU_UNBOUND as i32;

/// # Safety
/// `dw` must be initialized, pinned and live until cancellation or completion.
pub(crate) unsafe fn queue_freezable_delayed_work(dw: *mut delayed_work, delay: usize) -> bool {
    unsafe { b::queue_delayed_work_on(CPU, b::system_freezable_wq, dw, delay) }
}

/// Compatibility entry point for drivers awaiting conversion.
pub(crate) unsafe fn schedule_delayed_work(dw: *mut delayed_work, delay: usize) -> bool {
    unsafe { queue_freezable_delayed_work(dw, delay) }
}

/// # Safety
/// Same lifetime requirements as `queue_freezable_delayed_work`.
pub(crate) unsafe fn mod_freezable_delayed_work(dw: *mut delayed_work, delay: usize) -> bool {
    unsafe { b::mod_delayed_work_on(CPU, b::system_freezable_wq, dw, delay) }
}

/// # Safety
/// The initialized, pinned item must live until completion or cancellation.
pub(crate) unsafe fn queue_freezable_work(w: *mut b::work_struct) -> bool {
    unsafe { b::queue_work_on(CPU, b::system_freezable_wq, w) }
}

/// Pinned delayed work. All delays are in jiffies, including zero.
pub(crate) struct FreezableWork {
    pub(crate) delayed: delayed_work,
}

impl FreezableWork {
    /// # Safety
    /// Initialize in place once, then drain before releasing the storage.
    pub(crate) unsafe fn init(this: *mut Self, func: unsafe extern "C" fn(*mut b::work_struct)) {
        unsafe { init_delayed_work(&raw mut (*this).delayed, func) }
    }

    /// # Safety
    /// `this` must remain initialized and pinned through the final drain.
    pub(crate) unsafe fn schedule(this: *mut Self, delay: usize) {
        unsafe { mod_freezable_delayed_work(&raw mut (*this).delayed, delay) };
    }

    /// # Safety
    /// Same as `schedule`, but leave an earlier pending invocation in place.
    pub(crate) unsafe fn queue(this: *mut Self, delay: usize) {
        unsafe { queue_freezable_delayed_work(&raw mut (*this).delayed, delay) };
    }

    /// # Safety
    /// `this` is initialized. A running callback must handle a stale wakeup.
    pub(crate) unsafe fn cancel(this: *mut Self) {
        unsafe { b::cancel_delayed_work(&raw mut (*this).delayed) };
    }

    /// # Safety
    /// Prevent requeue first. May sleep; never call from the work itself.
    pub(crate) unsafe fn drain(this: *mut Self) {
        unsafe { cancel_delayed_work_sync(&raw mut (*this).delayed) };
    }
}

/// Opt-in for callbacks required for progress while freezable queues are frozen.
pub(crate) struct UnfreezableWork;

impl UnfreezableWork {
    /// # Safety
    /// The pinned work must remain live and safe to run during suspend.
    pub(crate) unsafe fn queue(w: *mut b::work_struct) -> bool {
        unsafe { b::queue_work_on(CPU, b::system_percpu_wq, w) }
    }
}

/// # Safety
/// As for `UnfreezableWork::queue`. Document the suspend dependency at the call.
pub(crate) unsafe fn queue_unfreezable_work(w: *mut b::work_struct) -> bool {
    unsafe { UnfreezableWork::queue(w) }
}

impl Borrowed<'_, b::work_struct> {
    pub(crate) fn flush(&self) -> bool {
        unsafe { b::flush_work(self.ptr()) }
    }

    pub(crate) fn cancel_sync(&self) -> bool {
        unsafe { b::cancel_work_sync(self.ptr()) }
    }
}
