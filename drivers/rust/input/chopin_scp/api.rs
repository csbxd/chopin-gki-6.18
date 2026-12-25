// SPDX-License-Identifier: GPL-2.0-only
//! C ABI implementations for the stock SCP audio bridge.
use crate::{errno, wire, with_state, DEBUG, ULTRA};
use core::ffi::c_void;
use kernel::bindings as b;

unsafe extern "C" {
    fn chopin_scp_notifier_register(nb: *mut b::notifier_block) -> i32;
    fn chopin_scp_notifier_unregister(nb: *mut b::notifier_block) -> i32;
    fn chopin_scp_notifier_call(event: usize, data: *mut c_void) -> i32;
}

const EINVAL: i32 = -(b::EINVAL as i32);
const EAGAIN: i32 = -(b::EAGAIN as i32);
#[no_mangle]
unsafe extern "C" fn chopin_scp_audio_register(nb: *mut b::notifier_block) -> i32 {
    if nb.is_null() {
        return EINVAL;
    }
    unsafe { chopin_scp_notifier_register(nb) }
}

#[no_mangle]
unsafe extern "C" fn chopin_scp_audio_unregister(nb: *mut b::notifier_block) -> i32 {
    if nb.is_null() {
        return EINVAL;
    }
    unsafe { chopin_scp_notifier_unregister(nb) }
}

#[no_mangle]
extern "C" fn chopin_scp_elliptic_fusion_enable(enable: bool) -> i32 {
    errno(with_state(|s| s.elliptic(enable)))
}

#[no_mangle]
unsafe extern "C" fn chopin_scp_audio_region(
    debug: bool,
    base: *mut b::phys_addr_t,
    size: *mut usize,
) -> i32 {
    if base.is_null() || size.is_null() {
        return EINVAL;
    }
    unsafe {
        errno(with_state(|_| {
            base.write(if debug { DEBUG } else { ULTRA } as b::phys_addr_t);
            size.write(if debug { 0x8000 } else { 0x19000 });
            Ok(())
        }))
    }
}

#[no_mangle]
unsafe extern "C" fn chopin_scp_audio_send(id: u32, data: *const c_void, len: usize) -> i32 {
    if data.is_null() || !wire::audio_tx(id, len) {
        return EINVAL;
    }
    unsafe {
        errno(with_state(|s| {
            s.audio_send(id, core::slice::from_raw_parts(data.cast(), len))
        }))
    }
}

#[no_mangle]
unsafe extern "C" fn chopin_scp_audio_receive(id: u32, words: *mut u32, count: usize) -> i32 {
    if words.is_null() || wire::audio_rx(id, count).is_none() {
        return EINVAL;
    }
    unsafe {
        errno(with_state(|s| {
            if !s.audio_ready() {
                return Err(EAGAIN);
            }
            // Caller supplies writable memory for exactly two or five words.
            // Copy from initialized scratch so the caller may pass uninitialized output.
            let mut data = [0u32; 5];
            let out = data.get_mut(..count).ok_or(EINVAL)?;
            wire::receive_audio(&mut s.m1.base, &mut s.m1.rx, &mut s.cfg, id, out)
                .map_err(|e| e.to_errno())?;
            core::ptr::copy_nonoverlapping(out.as_ptr(), words, count);
            Ok(())
        }))
    }
}

pub(crate) fn notify_elliptic(len: usize, data: *mut u8) {
    unsafe {
        chopin_scp_notifier_call(len, data.cast());
    }
}
