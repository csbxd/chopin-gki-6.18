// SPDX-License-Identifier: GPL-2.0-only
use super::sync::Storage;
use core::ffi::CStr;
use kernel::bindings as b;

pub(crate) type Ioctl = unsafe extern "C" fn(*mut b::file, u32, usize) -> isize;
layout!(b::miscdevice, 80, name: 8, fops: 16);
layout!(b::file_operations, 272, owner: 0, llseek: 16, read: 24, write: 32, poll: 72,
    unlocked_ioctl: 80, compat_ioctl: 88, open: 104, release: 120);

/// Supply a separate compat handler for commands with a different 32-bit ABI.
#[derive(Default)]
pub(crate) struct Operations {
    pub(crate) read: Option<
        unsafe extern "C" fn(*mut b::file, *mut core::ffi::c_char, usize, *mut b::loff_t) -> isize,
    >,
    pub(crate) write: Option<
        unsafe extern "C" fn(
            *mut b::file,
            *const core::ffi::c_char,
            usize,
            *mut b::loff_t,
        ) -> isize,
    >,
    pub(crate) poll:
        Option<unsafe extern "C" fn(*mut b::file, *mut b::poll_table_struct) -> b::__poll_t>,
    pub(crate) open: Option<unsafe extern "C" fn(*mut b::inode, *mut b::file) -> i32>,
    pub(crate) release: Option<unsafe extern "C" fn(*mut b::inode, *mut b::file) -> i32>,
    pub(crate) ioctl: Option<Ioctl>,
    pub(crate) compat_ioctl: Option<Ioctl>,
}

pub(crate) struct Misc(Storage<b::miscdevice>, Storage<b::file_operations>);

impl Misc {
    pub(crate) const fn new() -> Self {
        Self(Storage::zeroed(), Storage::zeroed())
    }

    /// # Safety
    /// Initialize once before registration. Ioctl must accept compat pointers.
    pub(crate) unsafe fn init(
        &'static self,
        owner: *mut b::module,
        name: &'static CStr,
        ioctl: Ioctl,
    ) {
        unsafe {
            self.init_ops(
                owner,
                name,
                Operations {
                    ioctl: Some(ioctl),
                    compat_ioctl: Some(b::compat_ptr_ioctl),
                    ..Operations::default()
                },
            )
        }
    }

    /// # Safety
    /// Initialize once before publication. Keep callback state live through
    /// the last file release, including files open across deregistration.
    pub(crate) unsafe fn init_ops(
        &'static self,
        owner: *mut b::module,
        name: &'static CStr,
        callbacks: Operations,
    ) {
        unsafe {
            let ops = self.1.ptr();
            (*ops).owner = owner;
            (*ops).read = callbacks.read;
            (*ops).write = callbacks.write;
            (*ops).poll = callbacks.poll;
            (*ops).open = callbacks.open;
            (*ops).release = callbacks.release;
            (*ops).unlocked_ioctl = callbacks.ioctl;
            (*ops).compat_ioctl = callbacks.compat_ioctl;
            let dev = self.0.ptr();
            (*dev).minor = b::MISC_DYNAMIC_MINOR as i32;
            (*dev).name = name.as_ptr();
            (*dev).mode = 0o600;
            (*dev).fops = ops;
        }
    }

    /// # Safety
    /// Set only after init_ops and before publishing the device.
    pub(crate) unsafe fn set_llseek(
        &'static self,
        seek: unsafe extern "C" fn(*mut b::file, b::loff_t, i32) -> b::loff_t,
    ) {
        unsafe {
            (*self.1.ptr()).llseek = Some(seek);
        }
    }

    /// # Safety
    /// Device is initialized and unregistered. Parent outlives registration.
    pub(crate) unsafe fn register(&'static self, parent: *mut b::device) -> i32 {
        unsafe {
            (*self.0.ptr()).parent = parent;
            b::misc_register(self.0.ptr())
        }
    }

    /// # Safety
    /// Must have registered successfully.
    pub(crate) unsafe fn unregister(&'static self) {
        unsafe { b::misc_deregister(self.0.ptr()) }
    }
}
