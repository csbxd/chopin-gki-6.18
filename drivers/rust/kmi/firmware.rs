// SPDX-License-Identifier: GPL-2.0-only
//! Synchronous firmware requests. The loader owns the buffer until release.
use super::ffi::Borrowed;
use core::{ffi::CStr, ptr, slice};
use kernel::bindings as b;

// GKI bindgen supplies the #[repr(C)] firmware and both KMI declarations.
// Re-export them so legacy drivers with local externs need no duplicate
// declarations in their crate. Android 17 arm64 vmlinux BTF, in bytes:
pub(crate) use b::{firmware, release_firmware, request_firmware};
layout!(firmware, 24, size: 0, data: 8, priv_: 16);

pub(crate) enum FirmwareStage {
    EarlyRamdisk,
    VendorRoot,
}
pub(crate) struct FirmwareSpec {
    pub name: &'static CStr,
    pub stage: FirmwareStage,
}

macro_rules! firmware_registry {
    ($($id:ident, $module:literal, $stage:ident, $name:literal;)*) => {
        $(pub(crate) const $id: FirmwareSpec = FirmwareSpec {
            name: $name,
            stage: FirmwareStage::$stage,
        };)*
    };
}
include!("firmware_registry.rs");

pub(crate) struct FirmwareGuard(*const firmware);

impl FirmwareGuard {
    /// May sleep. The returned bytes remain valid independently of `dev`.
    #[inline]
    pub(crate) fn request(dev: Borrowed<'_, b::device>, spec: FirmwareSpec) -> Result<Self, i32> {
        let mut fw = ptr::null();
        // SAFETY: `dev` is live for the call and `spec.name` is NUL-terminated.
        let err = unsafe { request_firmware(&mut fw, spec.name.as_ptr(), dev.ptr()) };
        if err < 0 {
            return Err(err);
        }
        if fw.is_null() {
            return Err(-(b::EIO as i32));
        }
        let guard = Self(fw);
        // SAFETY: success transferred a reference to the immutable firmware.
        let buf = unsafe { &*fw };
        if buf.size > isize::MAX as usize || (buf.size != 0 && buf.data.is_null()) {
            return Err(-(b::EIO as i32));
        }
        Ok(guard)
    }

    pub(crate) fn as_slice(&self) -> &[u8] {
        // SAFETY: request checked the length and pointer. Drop cannot release
        // the loader reference while this slice is borrowed.
        let fw = unsafe { &*self.0 };
        if fw.size == 0 {
            &[]
        } else {
            unsafe { slice::from_raw_parts(fw.data, fw.size) }
        }
    }
}

impl Drop for FirmwareGuard {
    // Do not emit a standalone Drop shim (and an import of release_firmware)
    // in DDK crates that never construct a guard.
    #[inline]
    fn drop(&mut self) {
        // SAFETY: this non-cloneable guard owns one successful request.
        unsafe { release_firmware(self.0) }
    }
}
