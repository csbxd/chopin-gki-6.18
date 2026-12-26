// SPDX-License-Identifier: GPL-2.0-only
use core::ffi::{c_char, c_void};
use kernel::bindings as b;

#[allow(improper_ctypes)]
unsafe extern "C" {
    pub(crate) fn device_node_to_regmap(np: *mut b::device_node) -> *mut b::regmap;
    pub(crate) fn dev_get_regmap(dev: *mut b::device, name: *const c_char) -> *mut b::regmap;
    pub(crate) fn regmap_read(map: *mut b::regmap, reg: u32, val: *mut u32) -> i32;
    pub(crate) fn regmap_write(map: *mut b::regmap, reg: u32, val: u32) -> i32;
    pub(crate) fn regmap_update_bits_base(
        map: *mut b::regmap,
        reg: u32,
        mask: u32,
        val: u32,
        change: *mut bool,
        async_: bool,
        force: bool,
    ) -> i32;
    pub(crate) fn regmap_bulk_read(
        map: *mut b::regmap,
        reg: u32,
        val: *mut c_void,
        val_count: usize,
    ) -> i32;
    pub(crate) fn regmap_bulk_write(
        map: *mut b::regmap,
        reg: u32,
        val: *const c_void,
        val_count: usize,
    ) -> i32;
}
