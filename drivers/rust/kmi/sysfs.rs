// SPDX-License-Identifier: GPL-2.0-only
use super::{ffi::Borrowed, sync::Storage};
use core::{ffi::CStr, ptr};
use kernel::bindings as b;

impl Borrowed<'_, b::kobject> {
    pub(crate) fn notify(&self, attr: &CStr) {
        unsafe { b::sysfs_notify(self.ptr(), ptr::null(), attr.as_ptr()) }
    }
}

pub(crate) type Show =
    unsafe extern "C" fn(*mut b::device, *mut b::device_attribute, *mut core::ffi::c_char) -> isize;

pub(crate) type Store = unsafe extern "C" fn(
    *mut b::device,
    *mut b::device_attribute,
    *const core::ffi::c_char,
    usize,
) -> isize;

pub(crate) type Entry = (&'static CStr, u16, Show, Option<Store>);

/// A device in its own class. N includes the terminating null.
pub(crate) struct ClassDevice<const N: usize> {
    entries: Storage<[b::device_attribute; N]>,
    attrs: Storage<[*mut b::attribute; N]>,
    group: Storage<b::attribute_group>,
    groups: Storage<[*const b::attribute_group; 2]>,
    class: Storage<*mut b::class>,
    dev: Storage<*mut b::device>,
}

impl<const N: usize> ClassDevice<N> {
    pub(crate) const fn new() -> Self {
        Self {
            entries: Storage::zeroed(),
            attrs: Storage::zeroed(),
            group: Storage::zeroed(),
            groups: Storage::zeroed(),
            class: Storage::zeroed(),
            dev: Storage::zeroed(),
        }
    }

    /// # Safety
    /// Serialize registration/removal. The parent, callbacks and module
    /// backing these attributes must live until unregister returns.
    pub(crate) unsafe fn register(
        &'static self,
        class: &'static CStr,
        parent: *mut b::device,
        name: &'static CStr,
        group: Option<&'static CStr>,
        entries: &[(&'static CStr, Show)],
    ) -> Result<(), i32> {
        unsafe {
            self.register_attrs(
                class,
                parent,
                name,
                group,
                entries
                    .iter()
                    .map(|&(attr, show)| (attr, 0o444, show, None)),
            )
        }
    }

    /// # Safety
    /// Same lifetime and serialization contract as register, including stores.
    pub(crate) unsafe fn register_attrs(
        &'static self,
        class: &'static CStr,
        parent: *mut b::device,
        name: &'static CStr,
        group: Option<&'static CStr>,
        entries: impl ExactSizeIterator<Item = Entry>,
    ) -> Result<(), i32> {
        let count = entries.len();
        if count >= N {
            return Err(-(b::EINVAL as i32));
        }
        unsafe {
            let cls = b::class_create(class.as_ptr());
            if cls as usize >= (-(b::MAX_ERRNO as isize)) as usize {
                return Err(cls as i32);
            }
            let attrs = self.attrs.ptr().cast::<*mut b::attribute>();
            for (i, (attr, mode, show, store)) in (0..count).zip(entries) {
                let entry = self.entries.ptr().cast::<b::device_attribute>().add(i);
                (*entry).attr.name = attr.as_ptr();
                (*entry).attr.mode = mode;
                (*entry).show = Some(show);
                (*entry).store = store;
                *attrs.add(i) = &raw mut (*entry).attr;
            }
            *attrs.add(count) = ptr::null_mut();
            (*self.group.ptr()).attrs = attrs;
            (*self.group.ptr()).name = group.map_or(ptr::null(), CStr::as_ptr);
            let groups = self.groups.ptr().cast::<*const b::attribute_group>();
            *groups = self.group.ptr();
            let dev = b::device_create_with_groups(
                cls,
                parent,
                0,
                ptr::null_mut(),
                groups,
                c"%s".as_ptr(),
                name.as_ptr(),
            );
            if dev as usize >= (-(b::MAX_ERRNO as isize)) as usize {
                b::class_destroy(cls);
                return Err(dev as i32);
            }
            *self.class.ptr() = cls;
            *self.dev.ptr() = dev;
            Ok(())
        }
    }

    /// # Safety
    /// The caller must exclude registration and removal during this call.
    pub(crate) unsafe fn notify(&'static self, name: &CStr) {
        unsafe {
            let dev = self.dev.ptr().read();
            if !dev.is_null() {
                b::sysfs_notify(&raw mut (*dev).kobj, ptr::null(), name.as_ptr());
            }
        }
    }

    /// # Safety
    /// Serialize with register and all other unregister calls.
    pub(crate) unsafe fn unregister(&'static self) {
        unsafe {
            let dev = self.dev.ptr().replace(ptr::null_mut());
            if !dev.is_null() {
                b::device_unregister(dev);
                b::class_destroy(*self.class.ptr());
            }
        }
    }
}
