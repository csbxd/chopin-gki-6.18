// SPDX-License-Identifier: GPL-2.0-only
//! Sysfs transport for the pack's challenge and userspace verdict.
use super::{bq27z561::Sleep, with_data, State};
use core::ffi::c_char;
use kernel::bindings as b;

pub(super) unsafe extern "C" fn show(
    dev: *mut b::device,
    _: *mut b::device_attribute,
    buf: *mut c_char,
) -> isize {
    unsafe {
        let state = b::dev_get_drvdata(dev).cast::<State>();
        with_data(state, |data| {
            let Some(digest) = data.gauge.read_digest() else {
                return -(b::ENODATA as isize);
            };
            b::sysfs_emit(buf, c"%*phN".as_ptr(), 32i32, digest.as_ptr()) as isize
        })
    }
}

pub(super) unsafe extern "C" fn challenge(
    dev: *mut b::device,
    _: *mut b::device_attribute,
    buf: *const c_char,
    n: usize,
) -> isize {
    unsafe {
        let state = b::dev_get_drvdata(dev).cast::<State>();
        let input = core::slice::from_raw_parts(buf.cast::<u8>(), n);
        with_data(state, |data| {
            data.gauge
                .challenge(&mut data.bus, &mut Sleep, input)
                .map_or_else(|e| e.to_errno() as isize, |()| n as isize)
        })
    }
}

pub(super) unsafe extern "C" fn verdict(
    dev: *mut b::device,
    _: *mut b::device_attribute,
    buf: *const c_char,
    n: usize,
) -> isize {
    unsafe {
        let state = b::dev_get_drvdata(dev).cast::<State>();
        let input = core::slice::from_raw_parts(buf.cast::<u8>(), n);
        let value = match crate::hw_traits::sysfs_text(input) {
            b"1" => true,
            b"0" => false,
            _ => return -(b::EINVAL as isize),
        };
        with_data(state, |data| {
            if data.gauge.set_authentic(value) {
                n as isize
            } else {
                -(b::ESTALE as isize)
            }
        })
    }
}
