// SPDX-License-Identifier: GPL-2.0-only
use core::ffi::c_char;
use kernel::bindings as b;

pub(crate) type gpiod_flags = u32;
pub(crate) const GPIOD_ASIS: gpiod_flags = 0;
pub(crate) const GPIOD_IN: gpiod_flags = 1;
pub(crate) const GPIOD_OUT_LOW: gpiod_flags = 3;
pub(crate) const GPIOD_OUT_HIGH: gpiod_flags = 7;
pub(crate) const GPIOD_OUT_LOW_OPEN_DRAIN: gpiod_flags = 11;
pub(crate) const GPIOD_OUT_HIGH_OPEN_DRAIN: gpiod_flags = 15;
#[allow(improper_ctypes)]
unsafe extern "C" {
    pub(crate) fn devm_gpiod_get(
        dev: *mut b::device,
        con_id: *const c_char,
        flags: gpiod_flags,
    ) -> *mut b::gpio_desc;
    pub(crate) fn devm_gpiod_get_optional(
        dev: *mut b::device,
        con_id: *const c_char,
        flags: gpiod_flags,
    ) -> *mut b::gpio_desc;
    // Android 17 6.18.67 consumer.h:122,144 and gpiolib.c:3906,4350
    // declare int. Keep that ABI at the boundary even for fire-and-forget users.
    #[link_name = "gpiod_set_value"]
    fn set_value(desc: *mut b::gpio_desc, value: i32) -> i32;
    #[link_name = "gpiod_set_value_cansleep"]
    fn set_value_cansleep(desc: *mut b::gpio_desc, value: i32) -> i32;
    pub(crate) fn gpiod_get_value(desc: *const b::gpio_desc) -> i32;
    pub(crate) fn gpiod_get_value_cansleep(desc: *const b::gpio_desc) -> i32;
    pub(crate) fn gpiod_direction_output(desc: *mut b::gpio_desc, value: i32) -> i32;
    pub(crate) fn gpiod_direction_input(desc: *mut b::gpio_desc) -> i32;
    pub(crate) fn gpiod_to_irq(desc: *const b::gpio_desc) -> i32;
}

/// Caller supplies a live non-sleeping output descriptor.
pub(crate) unsafe fn gpiod_set_value(desc: *mut b::gpio_desc, value: i32) {
    unsafe { set_value(desc, value) };
}

/// Caller supplies a live output descriptor and a sleepable context.
pub(crate) unsafe fn gpiod_set_value_cansleep(desc: *mut b::gpio_desc, value: i32) {
    unsafe { set_value_cansleep(desc, value) };
}
