// SPDX-License-Identifier: GPL-2.0-only
use core::sync::atomic::{AtomicU8, Ordering};
use core::{cell::UnsafeCell, ffi::CStr, mem::MaybeUninit};
use kernel::bindings as b;

layout!(b::raw_spinlock, 4, raw_lock: 0);

/// Android 17 arm64 uses an all-zero unlocked qspinlock, with neither
/// DEBUG_SPINLOCK nor lockdep state. Suitable for short noirq MMIO sequences.
pub(crate) struct IrqLock<T> {
    lock: b::raw_spinlock,
    value: T,
}

impl<T> IrqLock<T> {
    pub(crate) fn new(value: T) -> Self {
        Self {
            lock: b::raw_spinlock::default(),
            value,
        }
    }

    /// # Safety
    /// `this` must be pinned and initialized. All access to the value must
    /// use this lock. Do not sleep or acquire this lock recursively in `f`.
    pub(crate) unsafe fn with<R>(this: *mut Self, f: impl FnOnce(&mut T) -> R) -> R {
        unsafe {
            let lock = &raw mut (*this).lock;
            let flags = b::_raw_spin_lock_irqsave(lock);
            let result = f(&mut (*this).value);
            b::_raw_spin_unlock_irqrestore(lock, flags);
            result
        }
    }
}

/// Address-stable storage for kernel objects initialized in module init.
pub(crate) struct Storage<T>(UnsafeCell<MaybeUninit<T>>);

// SAFETY: only raw pointers are exposed. Users supply initialization and locking.
unsafe impl<T> Sync for Storage<T> {}

impl<T> Storage<T> {
    pub(crate) const fn zeroed() -> Self {
        Self(UnsafeCell::new(MaybeUninit::zeroed()))
    }

    pub(crate) fn ptr(&'static self) -> *mut T {
        self.0.get().cast()
    }
}

pub(crate) struct Mutex {
    inner: Storage<b::mutex>,
    key: Storage<b::lock_class_key>,
    // 0 = uninitialized, 1 = initializing, 2 = ready (terminal).
    state: AtomicU8,
}

impl Mutex {
    pub(crate) const fn new() -> Self {
        Self {
            inner: Storage::zeroed(),
            key: Storage::zeroed(),
            state: AtomicU8::new(0),
        }
    }

    /// Initialize once in sleepable context. A concurrent caller waits for
    /// publication without spinning on a potentially preempted initializer.
    pub(crate) fn init(&'static self, name: &'static CStr) {
        match self
            .state
            .compare_exchange(0, 1, Ordering::Acquire, Ordering::Acquire)
        {
            Ok(_) => {
                // SAFETY: the sole initializer owns both address-stable objects.
                unsafe { b::__mutex_init(self.inner.ptr(), name.as_ptr(), self.key.ptr()) };
                self.state.store(2, Ordering::Release);
            }
            Err(2) => (),
            Err(_) => {
                while self.state.load(Ordering::Acquire) != 2 {
                    unsafe { b::msleep(1) };
                }
            }
        }
    }

    pub(crate) fn raw(&'static self) -> *mut b::mutex {
        if self.state.load(Ordering::Acquire) != 2 {
            self.init(c"chopin_mutex");
        }
        self.inner.ptr()
    }

    /// Reject early callbacks without running the closure or touching the lock.
    pub(crate) fn try_with<R>(&'static self, f: impl FnOnce() -> R) -> Result<R, i32> {
        if self.state.load(Ordering::Acquire) != 2 {
            return Err(-(b::EINVAL as i32));
        }
        // SAFETY: ready is terminal and this call requires sleepable context.
        Ok(unsafe { self.with(f) })
    }

    /// # Safety
    /// Call in sleepable context, without recursively acquiring this mutex.
    pub(crate) unsafe fn with<R>(&'static self, f: impl FnOnce() -> R) -> R {
        let lock = self.raw();
        unsafe { b::mutex_lock(lock) };
        let result = f();
        unsafe { b::mutex_unlock(lock) };
        result
    }
}

/// Static, explicitly initialized mutex. The value is only borrowed by a
/// closure under the lock, never returned by reference.
pub(crate) struct InitMutex<T> {
    lock: Mutex,
    value: UnsafeCell<T>,
}

// SAFETY: the mutex serializes all access, including replacement across tasks.
unsafe impl<T: Send> Sync for InitMutex<T> {}

impl<T> InitMutex<T> {
    pub(crate) const fn new(value: T) -> Self {
        Self {
            lock: Mutex::new(),
            value: UnsafeCell::new(value),
        }
    }

    pub(crate) fn init(&'static self, name: &'static CStr) {
        self.lock.init(name);
    }

    /// Sleepable context only. Do not reenter from the closure.
    pub(crate) fn lock_with<R>(&'static self, f: impl FnOnce(&mut T) -> R) -> Result<R, i32> {
        // SAFETY: try_with grants exclusive access for the closure's lifetime.
        self.lock.try_with(|| f(unsafe { &mut *self.value.get() }))
    }
}

/// Single published table. Unregistration drains callbacks before returning.
pub(crate) struct Service<T> {
    sem: Storage<b::rw_semaphore>,
    key: Storage<b::lock_class_key>,
    ops: Storage<*const T>,
}

impl<T: 'static> Service<T> {
    pub(crate) const fn new() -> Self {
        Self {
            sem: Storage::zeroed(),
            key: Storage::zeroed(),
            ops: Storage::zeroed(),
        }
    }

    /// # Safety
    /// Initialize once before use.
    pub(crate) unsafe fn init(&'static self, name: &'static CStr) {
        unsafe { b::__init_rwsem(self.sem.ptr(), name.as_ptr(), self.key.ptr()) }
    }

    /// # Safety
    /// After init, publish immutable, concurrently callable ops that live
    /// through unregister. Pass the same pointer to unregister.
    pub(crate) unsafe fn update(&'static self, ops: *const T, register: bool) -> i32 {
        unsafe {
            b::down_write(self.sem.ptr());
            let slot = &mut *self.ops.ptr();
            let rc = if register && !slot.is_null() {
                -(b::EBUSY as i32)
            } else if !register && *slot != ops {
                -(b::ENOENT as i32)
            } else {
                *slot = if register { ops } else { core::ptr::null() };
                0
            };
            b::up_write(self.sem.ptr());
            rc
        }
    }

    /// # Safety
    /// After init, in sleepable context. No recursive entry to the same service.
    pub(crate) unsafe fn call<R>(&'static self, default: R, f: impl FnOnce(&T) -> R) -> R {
        unsafe {
            b::down_read(self.sem.ptr());
            let result = (*self.ops.ptr()).as_ref().map_or_else(|| default, f);
            b::up_read(self.sem.ptr());
            result
        }
    }
}
