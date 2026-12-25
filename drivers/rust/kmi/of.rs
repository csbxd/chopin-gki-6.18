// SPDX-License-Identifier: GPL-2.0-only
use super::ffi::Borrowed;
pub(crate) use b::{of_property_read_bool, of_property_read_string};
use core::ffi::{CStr, c_char};
use kernel::bindings as b;

pub(crate) unsafe fn of_property_read_u32(
    np: *const b::device_node,
    name: *const c_char,
    val: *mut u32,
) -> i32 {
    let rc = unsafe { b::of_property_read_variable_u32_array(np, name, val, 1, 1) };
    rc.min(0)
}

pub(crate) unsafe fn of_parse_phandle(
    np: *const b::device_node,
    name: *const c_char,
    index: i32,
) -> *mut b::device_node {
    let mut args = b::of_phandle_args::default();
    let rc = unsafe {
        b::__of_parse_phandle_with_args(np, name, core::ptr::null(), 0, index, &mut args)
    };
    if rc != 0 {
        core::ptr::null_mut()
    } else {
        args.np
    }
}

impl Borrowed<'_, b::device_node> {
    pub(crate) fn compatible(&self, name: &CStr) -> bool {
        unsafe { b::of_device_is_compatible(self.ptr(), name.as_ptr()) != 0 }
    }

    pub(crate) fn read_u32(&self, name: &CStr) -> Result<u32, i32> {
        let mut val = 0;
        let rc = unsafe { of_property_read_u32(self.ptr(), name.as_ptr(), &mut val) };
        if rc < 0 { Err(rc) } else { Ok(val) }
    }
}
