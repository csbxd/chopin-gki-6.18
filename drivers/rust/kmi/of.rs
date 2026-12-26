// SPDX-License-Identifier: GPL-2.0-only
use super::ffi::Borrowed;
pub(crate) use b::of_property_read_string;
use core::ffi::{c_char, CStr};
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

pub(crate) type DeviceNode<'a> = Borrowed<'a, b::device_node>;

// Both iterators consume prev. Pass null initially and put the last node
// explicitly on early exit. On this static DT build of_node_put is inline.
#[cfg(CONFIG_OF_DYNAMIC)]
compile_error!("Dynamic OF needs a reference-dropping of_node_put binding");

pub(crate) unsafe fn of_node_put(_np: *mut b::device_node) {}

pub(crate) unsafe fn of_get_next_child(
    np: *const b::device_node,
    prev: *mut b::device_node,
) -> *mut b::device_node {
    unsafe { b::of_get_next_child(np, prev) }
}

pub(crate) unsafe fn of_get_next_available_child(
    np: *const b::device_node,
    prev: *mut b::device_node,
) -> *mut b::device_node {
    unsafe { b::of_get_next_available_child(np, prev) }
}

pub(crate) unsafe fn of_match_device(
    matches: *const b::of_device_id,
    dev: *const b::device,
) -> *const b::of_device_id {
    unsafe { b::of_match_device(matches, dev) }
}

pub(crate) unsafe fn of_property_read_bool(
    np: *const b::device_node,
    propname: *const c_char,
) -> bool {
    !unsafe { b::of_find_property(np, propname, core::ptr::null_mut()) }.is_null()
}

#[allow(improper_ctypes)]
unsafe extern "C" {
    pub(crate) fn devm_of_platform_populate(dev: *mut b::device) -> i32;
    pub(crate) fn of_platform_depopulate(dev: *mut b::device);
}

impl<'a> DeviceNode<'a> {
    pub(crate) fn has_property(&self, name: &CStr) -> bool {
        unsafe { of_property_read_bool(self.ptr(), name.as_ptr()) }
    }

    // Child nodes live at least as long as the parent on a static DT.
    pub(crate) fn next_child(&self, prev: Option<Self>) -> Option<Self> {
        self.next_node(prev, of_get_next_child)
    }

    pub(crate) fn next_available_child(&self, prev: Option<Self>) -> Option<Self> {
        self.next_node(prev, of_get_next_available_child)
    }

    fn next_node(
        &self,
        prev: Option<Self>,
        next: unsafe fn(*const b::device_node, *mut b::device_node) -> *mut b::device_node,
    ) -> Option<Self> {
        let node = unsafe { next(self.ptr(), prev.map_or(core::ptr::null_mut(), |n| n.ptr())) };
        (!node.is_null()).then(|| unsafe { Self::new(node) })
    }

    pub(crate) fn compatible(&self, name: &CStr) -> bool {
        unsafe { b::of_device_is_compatible(self.ptr(), name.as_ptr()) != 0 }
    }

    pub(crate) fn read_u32(&self, name: &CStr) -> Result<u32, i32> {
        let mut val = 0;
        let rc = unsafe { of_property_read_u32(self.ptr(), name.as_ptr(), &mut val) };
        if rc < 0 {
            Err(rc)
        } else {
            Ok(val)
        }
    }
}
