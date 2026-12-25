// SPDX-License-Identifier: GPL-2.0-only
//! K10A camera controller, serialized with DT bind and teardown.
#![deny(unsafe_op_in_unsafe_fn)]
mod api;
mod boot;
#[path = "../../core/chopin_bus/api.rs"]
mod bus;
#[path = "../../hw/src/cam_ccu.rs"]
pub mod cam_ccu;
#[path = "../../hw/src/hw_traits.rs"]
pub mod hw_traits;
#[path = "../../kmi/mod.rs"]
mod kmi;
mod loader;
mod mailbox;
use kernel::{bindings as b, error, prelude::*};
use kmi::platform as p;

module! {
 type: ChopinCamCcu,
 name: "chopin_cam_ccu",
 authors: ["Chopin"],
 description: "K10A camera control unit",
 license: "GPL",
 alias: ["of:N*T*Cxiaomi,k10a-camera-ccu", "of:N*T*Cxiaomi,k10a-camera-ccuC*", "of:N*T*Cmediatek,ccu","of:N*T*Cmediatek,ccuC*"],
}
// Protect both publication and all device state through removal.
struct CheckedMutex<T> {
    lock: kmi::sync::Mutex,
    value: kmi::sync::Storage<Option<T>>,
    initialized: core::sync::atomic::AtomicBool,
}
impl<T: 'static> CheckedMutex<T> {
    const fn new() -> Self {
        Self {
            lock: kmi::sync::Mutex::new(),
            value: kmi::sync::Storage::zeroed(),
            initialized: core::sync::atomic::AtomicBool::new(false),
        }
    }
    // SAFETY: called once from module init before registration.
    unsafe fn init(&'static self, name: &'static core::ffi::CStr) {
        unsafe {
            self.lock.init(name);
            self.value.ptr().write(None);
        }
        self.initialized
            .store(true, core::sync::atomic::Ordering::Release);
    }
    fn with(&'static self, f: impl FnOnce(&mut Option<T>) -> i32) -> i32 {
        if !self.initialized.load(core::sync::atomic::Ordering::Acquire) {
            return -(b::ENODEV as i32);
        }
        // SAFETY: only a scoped borrow escapes the initialized storage.
        unsafe { self.lock.with(|| f(&mut *self.value.ptr())) }
    }
}
static DEVICE: CheckedMutex<boot::Device> = CheckedMutex::new();
static DRIVER: p::PlatformDriver = p::PlatformDriver::new();
static MATCHES: p::Matches<4> = p::Matches::new([
    c"xiaomi,k10a-camera-ccu",
    c"mediatek,mt6893-ccu",
    c"mediatek,ccu",
    c"",
]);
static MISC: kmi::misc::Misc = kmi::misc::Misc::new();
unsafe extern "C" fn probe(pd: *mut b::platform_device) -> i32 {
    DEVICE.with(|slot| {
        if slot.is_some() {
            return -(b::EBUSY as i32);
        }
        match unsafe { boot::Device::probe(pd) } {
            Ok(device) => {
                *slot = Some(device);
                mailbox::online();
                0
            }
            Err(e) => e.to_errno(),
        }
    })
}
unsafe extern "C" fn remove(_: *mut b::platform_device) {
    DEVICE.with(|slot| {
        if let Some(device) = slot.take() {
            mailbox::offline();
            device.remove()
        }
        0
    });
}
struct ChopinCamCcu;
impl kernel::Module for ChopinCamCcu {
    fn init(owner: &'static ThisModule) -> Result<Self> {
        mailbox::init().map_err(error::Error::from_errno)?;
        unsafe {
            DEVICE.init(c"ccu");
            error::to_result(DRIVER.register(
                owner.as_ptr(),
                c"chopin-cam-ccu",
                MATCHES.as_ptr(),
                probe,
                Some(remove),
            ))?;
            MISC.init_ops(
                owner.as_ptr(),
                c"ccu",
                kmi::misc::Operations {
                    open: Some(api::open),
                    release: Some(api::release),
                    ioctl: Some(api::ioctl),
                    compat_ioctl: Some(b::compat_ptr_ioctl),
                    ..Default::default()
                },
            );
            if let Err(e) = error::to_result(MISC.register(core::ptr::null_mut())) {
                DRIVER.unregister();
                return Err(e);
            }
        }
        Ok(Self)
    }
}
impl Drop for ChopinCamCcu {
    fn drop(&mut self) {
        unsafe {
            MISC.unregister();
            DRIVER.unregister();
        }
    }
}
