// SPDX-License-Identifier: GPL-2.0-only
//! Borrowed driver objects and KMI declarations missing from GKI bindgen.
use core::{marker::PhantomData, ptr::NonNull};
use kernel::bindings as b;

/// Borrow a kernel C string without constructing a length that includes the NUL.
///
/// # Safety
/// The caller guarantees a readable NUL-terminated string, immutable for 'a.
pub(crate) unsafe fn c_bytes<'a>(s: *const core::ffi::c_char) -> &'a [u8] {
    unsafe extern "C" {
        fn strlen(s: *const core::ffi::c_char) -> usize;
    }
    unsafe { core::slice::from_raw_parts(s.cast(), strlen(s)) }
}

/// A live kernel object. Unlike `&T`, this does not promise immutable storage.
pub(crate) struct Borrowed<'a, T>(NonNull<T>, PhantomData<&'a T>);

impl<'a, T> Borrowed<'a, T> {
    /// # Safety
    /// `ptr` must be non-null and usable by this driver for `'a`. The caller
    /// must hold the subsystem's required reference/lock for that interval.
    pub(crate) unsafe fn new(ptr: *mut T) -> Self {
        Self(unsafe { NonNull::new_unchecked(ptr) }, PhantomData)
    }

    pub(crate) fn ptr(&self) -> *mut T {
        self.0.as_ptr()
    }
}

// Preserve the original paths for users of the borrowed API.
pub(crate) use super::{
    i2c::{i2c_client, i2c_smbus_read_byte_data, i2c_smbus_write_byte_data},
    input::{input_dev, input_event},
    power_supply::{power_supply, power_supply_changed},
    spi::{spi_device, spi_write_then_read},
    thermal::{thermal_zone_device, thermal_zone_get_temp},
};

unsafe extern "C" {
    // Bindgen's pointed-to structures contain a zero-sized lockdep_map.
    #[allow(improper_ctypes)]
    pub(crate) fn of_find_device_by_node(node: *mut b::device_node) -> *mut b::platform_device;
}
