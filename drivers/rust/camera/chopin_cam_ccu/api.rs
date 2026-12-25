// SPDX-License-Identifier: GPL-2.0-only
use crate::{boot::Device, cam_ccu::Request, hw_traits::HwResult, mailbox, DEVICE};
use core::{ffi::c_void, ptr, slice};
use kernel::bindings as b;

fn access(f: impl FnOnce(&mut Device) -> HwResult) -> i32 {
    DEVICE.with(|slot| match slot {
        Some(d) => f(d).map_or_else(|e| e.to_errno(), |()| 0),
        None => -(b::ENODEV as i32),
    })
}
#[no_mangle]
pub(crate) extern "C" fn chopin_cam_ccu_is_ready() -> i32 {
    i32::from(DEVICE.with(|slot| i32::from(slot.as_ref().is_some_and(Device::ready))) > 0)
}
#[no_mangle]
pub(crate) extern "C" fn chopin_cam_ccu_power_on() -> i32 {
    access(Device::boot)
}
#[no_mangle]
pub(crate) extern "C" fn chopin_cam_ccu_power_off() -> i32 {
    access(Device::halt)
}

struct Bounce(*mut c_void);
impl Drop for Bounce {
    fn drop(&mut self) {
        unsafe { b::kfree(self.0) }
    }
}
enum Space {
    User,
    Kernel,
}
// SAFETY: Kernel callers supply valid buffers for the declared lengths.
// Copy in before touching output, including when the caller aliases them.
unsafe fn transfer(
    space: Space,
    fields: [u32; 3],
    input: *const c_void,
    n: u32,
    output: *mut c_void,
    m: u32,
) -> i32 {
    let [feature, slot, command] = fields;
    let q = match Request::new(feature, command, slot, n, m) {
        Ok(q) => q,
        Err(e) => return e.to_errno(),
    };
    if n != 0 && input.is_null() || m != 0 && output.is_null() {
        return -(b::EINVAL as i32);
    }
    unsafe {
        let buf = Bounce(b::__kmalloc_noprof(5120, b::GFP_KERNEL | b::__GFP_ZERO));
        if buf.0.is_null() {
            return -(b::ENOMEM as i32);
        }
        if n != 0 {
            match space {
                Space::User => {
                    if b::copy_from_user(buf.0, input, n as usize) != 0 {
                        return -(b::EFAULT as i32);
                    }
                }
                Space::Kernel => {
                    ptr::copy_nonoverlapping(input.cast::<u8>(), buf.0.cast(), n as usize)
                }
            }
        }
        let rc = access(|d| d.send(q, slice::from_raw_parts_mut(buf.0.cast(), 5120)));
        if rc == 0 && m != 0 {
            match space {
                Space::User => {
                    if b::copy_to_user(output, buf.0, m as usize) != 0 {
                        return -(b::EFAULT as i32);
                    }
                }
                Space::Kernel => {
                    ptr::copy_nonoverlapping(buf.0.cast::<u8>(), output.cast(), m as usize)
                }
            }
        }
        rc
    }
}
#[no_mangle]
pub(crate) unsafe extern "C" fn chopin_cam_ccu_send_cmd(
    feature: u32,
    command: u32,
    slot: u32,
    input: *const c_void,
    input_bytes: u32,
    output: *mut c_void,
    output_bytes: u32,
) -> i32 {
    unsafe {
        transfer(
            Space::Kernel,
            [feature, slot, command],
            input,
            input_bytes,
            output,
            output_bytes,
        )
    }
}

fn read<const N: usize>(arg: usize) -> Result<[u32; N], i32> {
    let mut fields = [0; N];
    if unsafe { b::copy_from_user(fields.as_mut_ptr().cast(), arg as _, 4 * N) } != 0 {
        return Err(-(b::EFAULT as i32));
    }
    Ok(fields)
}
fn request(cmd: u32, arg: usize) -> Result<i32, i32> {
    Ok(match cmd {
        0x4004631b => {
            let ids = read::<200>(arg)?;
            access(|d| d.import(&ids))
        }
        0x40046321 | 0x40046322 => {
            let mem = read::<10>(arg)?;
            let on = cmd == 0x40046321;
            let rc = access(|d| d.allocate(on, mem[6], mem[8]));
            if rc == 0
                && !on
                && unsafe { b::copy_to_user(arg as _, [0u32; 10].as_ptr().cast(), 40) } != 0
            {
                return Err(-(b::EFAULT as i32));
            }
            rc
        }
        0x4004631e => {
            let [which] = read(arg)?;
            access(|d| d.load(which))
        }
        0x40046300 => {
            // control_power.work starts at byte 16, log_iova at byte 96.
            let p = read::<30>(arg)?;
            access(|d| d.power(p[0], [p[24], p[25]]))
        }
        0x4004630b => {
            let args = read::<6>(arg)?;
            access(|d| d.run(args))
        }
        0x80046319 => {
            unsafe extern "C" {
                fn chopin_cam_sensor_name(slot: u32, out: *mut u8) -> i32;
            }
            for slot in 0..4 {
                let mut name = [0u8; 32];
                let rc = unsafe { chopin_cam_sensor_name(slot, name.as_mut_ptr()) };
                if rc < 0 {
                    return Err(rc);
                }
                let len = name
                    .iter()
                    .position(|&v| v == 0)
                    .ok_or(-(b::ERANGE as i32))?;
                let dst = arg
                    .checked_add(slot as usize * 32)
                    .ok_or(-(b::EFAULT as i32))?;
                if unsafe { b::copy_to_user(dst as _, name.as_ptr().cast(), len.saturating_add(1)) }
                    != 0
                {
                    return Err(-(b::EFAULT as i32));
                }
            }
            0
        }
        0xc004630a | 0x40046320 => {
            // Native control_ipc is 48 bytes including explicit padding.
            let f = read::<12>(arg)?;
            let input = f[4] as usize | ((f[5] as usize) << 32);
            let output = f[8] as usize | ((f[9] as usize) << 32);
            unsafe {
                transfer(
                    Space::User,
                    [f[0], f[1], f[2]],
                    input as _,
                    f[6],
                    output as _,
                    f[10],
                )
            }
        }
        0xc0046324 => {
            let count = read::<1>(arg)?[0] as usize;
            if !(1..=6).contains(&count) {
                return Err(-(b::EINVAL as i32));
            }
            let mut sizes = [0; 6];
            let rc = access(|d| {
                sizes = d.sizes()?;
                Ok(())
            });
            if rc < 0 {
                return Err(rc);
            }
            if unsafe { b::copy_to_user(arg as _, sizes.as_ptr().cast(), count * 4) } != 0 {
                return Err(-(b::EFAULT as i32));
            }
            0
        }
        0x40046313 => {
            mailbox::flush();
            0
        }
        0x40046308 | 0x40046309 => {
            let mut event = read::<14>(arg)?;
            let index = if cmd == 0x40046308 {
                event[1] as usize + 1
            } else {
                0
            };
            if let Some(value) = mailbox::wait(index, event[6])? {
                event[13] = value as u32;
            }
            if unsafe { b::copy_to_user(arg as _, event.as_ptr().cast(), 56) } != 0 {
                return Err(-(b::EFAULT as i32));
            }
            0
        }
        _ => -(b::ENOTTY as i32),
    })
}
pub(crate) unsafe extern "C" fn open(_: *mut b::inode, _: *mut b::file) -> i32 {
    access(Device::open)
}
pub(crate) unsafe extern "C" fn release(_: *mut b::inode, _: *mut b::file) -> i32 {
    access(Device::release)
}
pub(crate) unsafe extern "C" fn ioctl(_: *mut b::file, cmd: u32, arg: usize) -> isize {
    request(cmd, arg).unwrap_or_else(|e| e) as isize
}
