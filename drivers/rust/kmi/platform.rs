// SPDX-License-Identifier: GPL-2.0-only
use super::ffi::{self, Borrowed};
use super::sync::Storage;
use core::{
    ffi::{c_void, CStr},
    ptr,
};
use kernel::bindings as b;

pub(crate) use b::{
    __platform_driver_register, dev_get_drvdata, dev_set_drvdata, devm_ioremap_resource,
    devm_platform_ioremap_resource, platform_driver_unregister, platform_get_irq_byname,
    platform_get_irq_byname_optional, platform_get_resource,
};

layout!(b::device, 928, driver_data: 152);
layout!(b::device_driver, 176, name: 0, owner: 16, of_match_table: 40, pm: 120);
layout!(b::platform_device, 1016, dev: 16);
layout!(b::platform_driver, 240, probe: 0, remove: 8, driver: 40);
layout!(b::of_device_id, 200, compatible: 64, data: 192);

/// Use `of_match(c"")` for the final sentinel.
pub(crate) const fn of_match(compat: &'static CStr) -> b::of_device_id {
    let mut id = b::of_device_id {
        name: [0; 32],
        type_: [0; 32],
        compatible: [0; 128],
        data: ptr::null(),
    };
    let bytes = compat.to_bytes();
    assert!(bytes.len() < id.compatible.len());
    let mut i = 0;
    while i < bytes.len() {
        id.compatible[i] = bytes[i] as _;
        i += 1;
    }
    id
}

/// Immutable, null-terminated match table suitable for static storage.
pub(crate) struct Matches<const N: usize>([b::of_device_id; N]);
// SAFETY: constructed only from C strings with null `data`, never mutated.
unsafe impl<const N: usize> Sync for Matches<N> {}

impl<const N: usize> Matches<N> {
    pub(crate) const fn new(names: [&'static CStr; N]) -> Self {
        assert!(N > 0 && names[N - 1].to_bytes().is_empty());
        let mut ids = [of_match(c""); N];
        let mut i = 0;
        while i < N {
            ids[i] = of_match(names[i]);
            i += 1;
        }
        Self(ids)
    }

    pub(crate) fn as_ptr(&'static self) -> *const b::of_device_id {
        self.0.as_ptr()
    }
}

pub(crate) struct PlatformDriver(Storage<b::platform_driver>);
impl PlatformDriver {
    pub(crate) const fn new() -> Self {
        Self(Storage::zeroed())
    }

    /// # Safety
    /// Register once with the owning module, a static terminated table (or
    /// null), and callbacks ready for synchronous probing. Unregister on exit.
    pub(crate) unsafe fn register(
        &'static self,
        owner: *mut b::module,
        name: &'static CStr,
        matches: *const b::of_device_id,
        probe: unsafe extern "C" fn(*mut b::platform_device) -> i32,
        remove: Option<unsafe extern "C" fn(*mut b::platform_device)>,
    ) -> i32 {
        unsafe { self.register_pm(owner, name, matches, probe, remove, ptr::null()) }
    }

    /// # Safety
    /// Same as register. A non-null PM table must remain valid until unregister.
    pub(crate) unsafe fn register_pm(
        &'static self,
        owner: *mut b::module,
        name: &'static CStr,
        matches: *const b::of_device_id,
        probe: unsafe extern "C" fn(*mut b::platform_device) -> i32,
        remove: Option<unsafe extern "C" fn(*mut b::platform_device)>,
        pm: *const b::dev_pm_ops,
    ) -> i32 {
        let drv = self.0.ptr();
        unsafe {
            (*drv).driver.name = name.as_ptr();
            (*drv).driver.of_match_table = matches;
            (*drv).driver.pm = pm;
            (*drv).probe = Some(probe);
            (*drv).remove = remove;
            __platform_driver_register(drv, owner)
        }
    }

    /// # Safety
    /// Call once after successful registration, in sleepable context.
    pub(crate) unsafe fn unregister(&'static self) {
        unsafe { platform_driver_unregister(self.0.ptr()) }
    }
}

pub(crate) unsafe fn platform_set_drvdata(dev: *mut b::platform_device, data: *mut c_void) {
    unsafe { dev_set_drvdata(&raw mut (*dev).dev, data) }
}

pub(crate) unsafe fn platform_get_drvdata(dev: *const b::platform_device) -> *mut c_void {
    unsafe { dev_get_drvdata(&raw const (*dev).dev) }
}

pub(crate) unsafe fn devm_kzalloc(
    dev: *mut b::device,
    size: usize,
    flags: b::gfp_t,
) -> *mut c_void {
    unsafe { b::devm_kmalloc(dev, size, flags | b::__GFP_ZERO) }
}

impl Borrowed<'_, b::platform_device> {
    pub(crate) fn irq(&self, index: u32) -> i32 {
        unsafe { b::platform_get_irq(self.ptr(), index) }
    }
}

/// Visit a bound DT platform device with a reference and its device lock.
pub(crate) fn with_bound(compatible: &CStr, f: impl FnOnce(Borrowed<'_, b::device>)) {
    // The arm64 GKI has CONFIG_OF_DYNAMIC=n (of_node_put is a no-op).
    unsafe {
        let np = b::of_find_compatible_node(ptr::null_mut(), ptr::null(), compatible.as_ptr());
        if np.is_null() {
            return;
        }
        let pdev = ffi::of_find_device_by_node(np);
        if pdev.is_null() {
            return;
        }
        let dev = &raw mut (*pdev).dev;
        b::mutex_lock(&raw mut (*dev).mutex);
        if b::device_is_bound(dev) {
            f(Borrowed::new(dev));
        }
        b::mutex_unlock(&raw mut (*dev).mutex);
        b::put_device(dev);
    }
}
