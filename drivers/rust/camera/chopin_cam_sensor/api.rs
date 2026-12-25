// SPDX-License-Identifier: GPL-2.0-only
use core::ffi::c_void;

use kernel::bindings as b;

pub(crate) const KD_MAGIC: u32 = b'i' as u32;
const LEGACY_OPEN: u32 = (KD_MAGIC << 8) | 0;
const LEGACY_CLOSE: u32 = (KD_MAGIC << 8) | 25;
const LEGACY_ALIVE: u32 = (KD_MAGIC << 8) | 30;

// The paired userspace ABI uses 32-bit words and aligned, little-endian
// 64-bit pointers. Decode the wire format before using any values.
pub(crate) struct Feature {
    pub(crate) slot: u32,
    pub(crate) number: u32,
    pub(crate) result: u64,
    pub(crate) size: u64,
}
fn words<const N: usize>(arg: usize) -> Option<[u32; N]> {
    let mut bytes = [0u32; N];
    unsafe { copy_from_user(bytes.as_mut_ptr().cast(), arg, 4 * N) }.then_some(bytes)
}
fn pointer(lo: u32, hi: u32) -> u64 {
    u64::from(lo) | (u64::from(hi) << 32)
}
const KD_FEATURE: u32 = 0xc018690f;
const CONTROL: u32 = 0xc0186914;
const KD_GET_INFO2: u32 = 0xc018_6941;
const GET_RESOLUTION: u32 = 0xc018_6942;
const SEN_SET_MCLK: u32 = 0xc00c_733c;

pub(crate) fn camera_ioctl(file: *mut b::file, cmd: u32, arg: usize) -> isize {
    if cmd == SEN_SET_MCLK {
        let Some([flags, mhz, tg_word]) = words(arg) else {
            return -(b::EFAULT as isize);
        };
        let on = flags as u8;
        let Some(slot) = [0, 4, 3, 2].iter().position(|&tg| tg == (tg_word as u8)) else {
            return -(b::EINVAL as isize);
        };
        if on > 1 || mhz != 24 {
            return -(b::EINVAL as isize);
        }
        return crate::power::mclk(slot as u32, on != 0, 24_000_000) as isize;
    }
    if cmd == KD_GET_INFO2 || cmd == GET_RESOLUTION {
        let Some([slot, _, il, ih, rl, rh]) = words(arg) else {
            return -(b::EFAULT as isize);
        };
        let info = pointer(il, ih);
        let resolution = pointer(rl, rh);
        if slot >= 4 {
            return -(b::EINVAL as isize);
        }
        let rc = crate::power::identify(slot);
        if rc < 0 {
            return rc as isize;
        }
        let metadata = &crate::sensor_info::SENSOR_METADATA[slot as usize];
        let (dst, src, len) = if cmd == GET_RESOLUTION {
            (resolution, metadata.as_ptr().wrapping_add(296), 148)
        } else {
            (info, metadata.as_ptr(), 296)
        };
        if !unsafe { copy_to_user(dst as usize, src.cast(), len) } {
            return -(b::EFAULT as isize);
        }
        if cmd == KD_GET_INFO2
            && resolution != 0
            && !unsafe {
                copy_to_user(
                    resolution as usize,
                    metadata.as_ptr().wrapping_add(296).cast(),
                    148,
                )
            }
        {
            return -(b::EFAULT as isize);
        }
        return 0;
    }
    if ((cmd >> 8) & 0xff) != KD_MAGIC {
        return -(b::ENOTTY as isize);
    }
    match cmd {
        // Legacy _IO commands carry no pointer. The paired HAL sends its
        // per-slot operations in the KD_FEATURE envelope below.
        LEGACY_OPEN | LEGACY_CLOSE | LEGACY_ALIVE => {
            if arg >= 4 {
                return -(b::EINVAL as isize);
            }
            let slot = arg as u32;
            let rc = match cmd {
                LEGACY_OPEN => crate::power::open(slot, file),
                LEGACY_CLOSE => crate::power::close(slot, file),
                _ => crate::power::identify(slot),
            };
            rc as isize
        }
        KD_FEATURE => {
            let Some([slot, number, rl, rh, sl, sh]) = words(arg) else {
                return -(b::EFAULT as isize);
            };
            let q = Feature {
                slot,
                number,
                result: pointer(rl, rh),
                size: pointer(sl, sh),
            };
            if q.slot >= 4 {
                return -(b::EINVAL as isize);
            }
            crate::sensors::feature(file, &q) as isize
        }
        CONTROL => {
            // ov_request: slot@0, scenario@4, window@8, config@16 (24 bytes).
            let Some([slot, scenario, _, _, _, _]) = words(arg) else {
                return -(b::EFAULT as isize);
            };
            crate::sensors::control(file, slot, scenario) as isize
        }
        _ => -(b::ENOTTY as isize),
    }
}

#[no_mangle]
pub(crate) extern "C" fn chopin_cam_sensor_get_active() -> i32 {
    crate::power::active()
}
#[no_mangle]
pub(crate) extern "C" fn chopin_cam_sensor_mclk_set(slot: u32, on: bool, rate_hz: u32) -> i32 {
    crate::power::mclk(slot, on, rate_hz)
}
#[no_mangle]
pub(crate) extern "C" fn chopin_cam_sensor_power_set(slot: u32, on: bool) -> i32 {
    crate::power::set(slot, on)
}

pub(crate) unsafe fn copy_from_user(dst: *mut c_void, src: usize, len: usize) -> bool {
    unsafe { b::copy_from_user(dst, src as *const c_void, len) == 0 }
}
pub(crate) unsafe fn copy_to_user(dst: usize, src: *const c_void, len: usize) -> bool {
    unsafe { b::copy_to_user(dst as *mut c_void, src, len) == 0 }
}

#[no_mangle]
pub(crate) unsafe extern "C" fn chopin_cam_sensor_name(slot: u32, out: *mut u8) -> i32 {
    if out.is_null() {
        return -(b::EINVAL as i32);
    }
    let sensor = match crate::power::sensor(slot) {
        Ok(s) => s,
        Err(e) => return e,
    };
    let name = sensor.name().as_bytes();
    if name.len() >= 32 {
        return -(b::ERANGE as i32);
    }
    // Caller provides a 32-byte kernel buffer.
    unsafe {
        core::ptr::copy_nonoverlapping(name.as_ptr(), out, name.len());
        out.add(name.len()).write(0);
    }
    0
}
