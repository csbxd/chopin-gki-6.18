// SPDX-License-Identifier: GPL-2.0-only
//! Native 4.14 rpmb_ioc_param operations 3 and 4.
use super::*;

use kmi::storage::Params;

unsafe extern "C" {
    fn __crypto_memneq(a: *const c_void, b: *const c_void, len: usize) -> usize;
}

const DATA: usize = 256;
const BLOCKS: usize = 16;
const SIGNED: usize = FRAME - core::mem::offset_of!(Frame, data);

fn mac(key: &Buffer, frames: &[Frame]) -> [u8; 32] {
    let mut ctx = core::mem::MaybeUninit::<b::hmac_sha256_ctx>::uninit();
    let mut digest = [0; 32];
    // The authenticated region is data through req_resp, concatenated
    // without the stuffing and MAC of each subsequent frame.
    unsafe {
        let ctx = ctx.as_mut_ptr();
        b::hmac_sha256_init_usingrawkey(ctx, key.0, 32);
        for frame in frames {
            let start = ptr::from_ref(frame).cast::<u8>().add(FRAME - SIGNED);
            // include/crypto/sha2.h: hmac_sha256_update is this inline call.
            b::__sha256_update(&raw mut (*ctx).ctx.sha_ctx, start, SIGNED);
        }
        b::hmac_sha256_final(ctx, digest.as_mut_ptr());
    }
    digest
}

fn verify(key: &Buffer, frames: &[Frame], nonce: Option<[u8; 16]>, kind: u16) -> Status {
    let last = frames.last().ok_or(INVALID)?;
    let digest = mac(key, frames);
    if unsafe { __crypto_memneq(digest.as_ptr().cast(), last.mac.as_ptr().cast(), 32) } != 0 {
        return Err(1); // RPMB_HMAC_ERROR
    }
    if last.result != 0 || u16::from_be(last.request) != kind << 8 {
        return Err(2);
    }
    if nonce.is_some_and(|n| n != last.nonce) {
        return Err(4);
    }
    Ok(())
}

fn receive(lun: &Lun, key: &Buffer, frames: &mut [Frame], addr: u16, kind: u16) -> Status {
    let count = frames.len() as u16;
    let first = frames.first_mut().ok_or(INVALID)?;
    first.request = kind.to_be();
    if kind == READ {
        first.address = addr.to_be();
        first.count = count.to_be();
    }
    unsafe { b::get_random_bytes(first.nonce.as_mut_ptr().cast(), 16) };
    let nonce = first.nonce;
    lun.exchange(frames)?;
    verify(key, frames, Some(nonce), kind)
}

fn send(lun: &Lun, key: &Buffer, frames: &mut [Frame], addr: u16) -> Status {
    let mut counter = Frame::EMPTY;
    receive(lun, key, slice::from_mut(&mut counter), 0, COUNTER)?;
    let count = frames.len() as u16;
    for frame in frames.iter_mut() {
        frame.request = WRITE.to_be();
        frame.address = addr.to_be();
        frame.count = count.to_be();
        frame.counter = counter.counter;
    }
    let digest = mac(key, frames);
    frames.last_mut().ok_or(INVALID)?.mac = digest;
    lun.exchange(frames)?;
    let response = frames.first().ok_or(INVALID)?;
    verify(key, slice::from_ref(response), None, WRITE)?;
    if u32::from_be(response.counter) != u32::from_be(counter.counter).wrapping_add(1) {
        return Err(3); // RPMB_WC_ERROR
    }
    Ok(())
}

pub(super) fn transfer(write: bool, arg: usize) -> Status {
    let mut p = core::mem::MaybeUninit::<Params>::uninit();
    let p = unsafe {
        from_user(p.as_mut_ptr().cast(), arg, core::mem::size_of::<Params>())?;
        p.assume_init()
    };
    let key = Buffer::new(32)?;
    unsafe { from_user(key.0, p.key, 32)? };
    let mut addr = p.addr;
    let mut cursor = p.data;
    let mut remaining = p.len as usize;
    // Do not wrap back to block zero on a multi-chunk transfer.
    if remaining > (65536 - addr as usize) * DATA {
        return Err(INVALID);
    }
    while remaining != 0 {
        let limit = LIMIT.load(Ordering::Relaxed) as usize;
        let max = if write && limit != 0 {
            limit.min(BLOCKS)
        } else {
            BLOCKS
        };
        let bytes = remaining.min(max * DATA);
        let blocks = bytes.div_ceil(DATA);
        let mut buf = Buffer::new(blocks * FRAME)?;
        let frames = buf.frames();
        if !write {
            transaction(|lun| receive(lun, &key, frames, addr, READ))?;
        }
        let mut left = bytes;
        for frame in frames.iter_mut() {
            let n = left.min(DATA);
            if write {
                unsafe { from_user(frame.data.as_mut_ptr(), cursor, n)? };
            } else {
                unsafe { to_user(cursor, frame.data.as_ptr(), n)? };
            }
            cursor = cursor.wrapping_add(n);
            left -= n;
        }
        if write {
            transaction(|lun| send(lun, &key, frames, addr))?;
        }
        remaining -= bytes;
        addr = addr.wrapping_add(blocks as u16);
    }
    Ok(())
}
