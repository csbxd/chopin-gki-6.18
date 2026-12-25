// SPDX-License-Identifier: GPL-2.0-only
//! One bounded calibration transfer under a single power vote.
use kernel::bindings as b;
fn transfer(slot: u32, offset: u32, len: u32, dst: u64) -> i32 {
    unsafe {
        let buf = b::__kmalloc_noprof(len as usize, b::GFP_KERNEL | b::__GFP_ZERO);
        if buf.is_null() {
            return -(b::ENOMEM as i32);
        }
        let mut rc = crate::power::calibration(
            slot,
            offset,
            core::slice::from_raw_parts_mut(buf.cast(), len as usize),
        );
        if rc == 0 && b::copy_to_user(dst as _, buf, len as usize) != 0 {
            rc = -(b::EFAULT as i32)
        }
        b::kfree(buf);
        rc
    }
}

use crate::kmi::misc::{Misc, Operations};
static NODES: [Misc; 4] = [const { Misc::new() }; 4];
#[allow(improper_ctypes)]
unsafe extern "C" {
    fn fixed_size_llseek(
        file: *mut b::file,
        off: b::loff_t,
        whence: i32,
        size: b::loff_t,
    ) -> b::loff_t;
}
unsafe extern "C" fn open<const SLOT: u32>(_: *mut b::inode, file: *mut b::file) -> i32 {
    if let Err(e) = crate::power::sensor(SLOT) {
        return e;
    }
    unsafe {
        (*file).private_data = (SLOT as usize + 1) as _;
    }
    0
}
unsafe extern "C" fn release(_: *mut b::inode, file: *mut b::file) -> i32 {
    unsafe {
        (*file).private_data = core::ptr::null_mut();
    }
    0
}
unsafe extern "C" fn seek(file: *mut b::file, off: b::loff_t, whence: i32) -> b::loff_t {
    unsafe { fixed_size_llseek(file, off, whence, crate::cam_sensor::EEPROM_SIZE) }
}
unsafe extern "C" fn ioctl(file: *mut b::file, cmd: u32, arg: usize) -> isize {
    const CAL_SET_ID: u32 = 0x4004_690a;
    if cmd != CAL_SET_ID {
        return -(b::ENOTTY as isize);
    }
    let mut id = 0u32;
    if !unsafe { crate::api::copy_from_user((&raw mut id).cast(), arg, 4) } {
        return -(b::EFAULT as isize);
    }
    let slot = unsafe { ((*file).private_data as u32).wrapping_sub(1) };
    match crate::power::sensor(slot) {
        Ok(s) if u32::from(s.descriptor().0) == id => 0,
        _ => -(b::ENODEV as isize),
    }
}
unsafe extern "C" fn fetch(
    file: *mut b::file,
    dst: *mut core::ffi::c_char,
    len: usize,
    pos: *mut b::loff_t,
) -> isize {
    let offset = unsafe { *pos };
    if !crate::cam_sensor::eeprom_range(offset, len) {
        return -(b::EINVAL as isize);
    }
    if len == 0 {
        return 0;
    }
    let slot = unsafe { ((*file).private_data as u32).wrapping_sub(1) };
    let rc = transfer(slot, offset as u32, len as u32, dst as u64);
    if rc < 0 {
        return rc as isize;
    }
    unsafe {
        *pos = offset + len as i64;
    }
    len as isize
}
pub(crate) unsafe fn register(owner: *mut b::module) -> i32 {
    let opens: [unsafe extern "C" fn(*mut b::inode, *mut b::file) -> i32; 4] =
        [open::<0>, open::<1>, open::<2>, open::<3>];
    let names = [
        c"camera_eeprom0",
        c"camera_eeprom1",
        c"camera_eeprom2",
        c"camera_eeprom3",
    ];
    for (i, ((node, name), open)) in (0..4).zip(NODES.iter().zip(names).zip(opens)) {
        unsafe {
            node.init_ops(
                owner,
                name,
                Operations {
                    open: Some(open),
                    release: Some(release),
                    read: Some(fetch),
                    ioctl: Some(ioctl),
                    compat_ioctl: Some(b::compat_ptr_ioctl),
                    ..Default::default()
                },
            );
            node.set_llseek(seek);
            let rc = node.register(core::ptr::null_mut());
            if rc < 0 {
                for n in NODES.iter().take(i) {
                    n.unregister()
                }
                return rc;
            }
        }
    }
    0
}
pub(crate) unsafe fn unregister() {
    for node in &NODES {
        unsafe { node.unregister() }
    }
}
