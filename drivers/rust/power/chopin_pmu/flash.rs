// SPDX-License-Identifier: GPL-2.0-only
//! flashlights-mt6360.c SINGLE_FLASH_DUAL_LED and mt6360_pmu_fled.c.
use super::*;

pub(super) static TIMEOUT: Storage<work::FreezableWork> = Storage::zeroed();
static MISC: Storage<b::miscdevice> = Storage::zeroed();
static OPS: Storage<b::file_operations> = Storage::zeroed();
static REGISTERED: Storage<bool> = Storage::zeroed();
static COUNT: Storage<usize> = Storage::zeroed();
const NAMES: [&CStr; 10] = [
    c"led:torch_0",
    c"led:torch_1",
    c"led:switch_0",
    c"led:switch_1",
    c"torch-light0",
    c"torch-light1",
    c"torch-light2",
    c"chopin:torch",
    c"flash-light0",
    c"flash-light1",
];

// The enum tag is part of kCFI. LED core passes intermediate levels too;
// every possible brightness up to max_brightness must be a valid discriminant.
#[repr(C)]
#[allow(non_camel_case_types)]
#[rustfmt::skip]
pub enum led_brightness {
    b00,b01,b02,b03,b04,b05,b06,b07,b08,b09,b0a,b0b,b0c,b0d,b0e,b0f,
    b10,b11,b12,b13,b14,b15,b16,b17,b18,b19,b1a,b1b,b1c,b1d,b1e,b1f,
    b20,b21,b22,b23,b24,b25,b26,b27,b28,b29,b2a,b2b,b2c,b2d,b2e,b2f,
    b30,b31,b32,b33,b34,b35,b36,b37,b38,b39,b3a,b3b,b3c,b3d,b3e,b3f,
    b40,b41,b42,b43,b44,b45,b46,b47,b48,b49,b4a,b4b,b4c,b4d,b4e,b4f,
    b50,b51,b52,b53,b54,b55,b56,b57,b58,b59,b5a,b5b,b5c,b5d,b5e,b5f,
    b60,b61,b62,b63,b64,b65,b66,b67,b68,b69,b6a,b6b,b6c,b6d,b6e,b6f,
    b70,b71,b72,b73,b74,b75,b76,b77,b78,b79,b7a,b7b,b7c,b7d,b7e,b7f,
    b80,b81,b82,b83,b84,b85,b86,b87,b88,b89,b8a,b8b,b8c,b8d,b8e,b8f,
    b90,b91,b92,b93,b94,b95,b96,b97,b98,b99,b9a,b9b,b9c,b9d,b9e,b9f,
    ba0,ba1,ba2,ba3,ba4,ba5,ba6,ba7,ba8,ba9,baa,bab,bac,bad,bae,baf,
    bb0,bb1,bb2,bb3,bb4,bb5,bb6,bb7,bb8,bb9,bba,bbb,bbc,bbd,bbe,bbf,
    bc0,bc1,bc2,bc3,bc4,bc5,bc6,bc7,bc8,bc9,bca,bcb,bcc,bcd,bce,bcf,
    bd0,bd1,bd2,bd3,bd4,bd5,bd6,bd7,bd8,bd9,bda,bdb,bdc,bdd,bde,bdf,
    be0,be1,be2,be3,be4,be5,be6,be7,be8,be9,bea,beb,bec,bed,bee,bef,
    bf0,bf1,bf2,bf3,bf4,bf5,bf6,bf7,bf8,bf9,bfa,bfb,bfc,bfd,bfe,bff
}
#[repr(C)]
#[allow(non_camel_case_types)]
struct led_classdev {
    name: *const c_char,
    brightness: u32,
    max_brightness: u32,
    reserved: [u64; 3],
    set: Option<unsafe extern "C" fn(*mut led_classdev, led_brightness) -> i32>,
    tail: [u64; 50],
}
const _: () = assert!(
    core::mem::size_of::<led_classdev>() == 448 && core::mem::offset_of!(led_classdev, set) == 40
);
static LEDS: Storage<[led_classdev; NAMES.len()]> = Storage::zeroed();
#[allow(improper_ctypes)]
unsafe extern "C" {
    fn led_classdev_register_ext(
        dev: *mut b::device,
        led: *mut led_classdev,
        init: *mut c_void,
    ) -> i32;
    fn led_classdev_unregister(led: *mut led_classdev);
}
unsafe extern "C" fn timeout(_: *mut b::work_struct) {
    hw(|h| h.timeout());
}
unsafe extern "C" fn brightness(led: *mut led_classdev, level: led_brightness) -> i32 {
    let idx = unsafe { led.offset_from(LEDS.ptr().cast()) };
    let value = level as u8;
    errno(hw(|h| {
        if !h.live {
            // LED core requests off again during led_classdev_unregister().
            return if value == 0 { Ok(()) } else { Err(ENODEV) };
        }
        h.brightness(idx as usize, value)
    }))
}

#[repr(C)]
#[derive(Default)]
struct Request {
    kind: i32,
    ct: i32,
    arg: i32,
}
const _: () = assert!(core::mem::size_of::<Request>() == 12);
unsafe extern "C" fn open(_: *mut b::inode, file: *mut b::file) -> i32 {
    hw(|h| {
        if !h.live {
            return ENODEV;
        }
        unsafe {
            (*file).private_data = h.generation as *mut c_void;
        }
        h.open();
        0
    })
}
unsafe extern "C" fn release(_: *mut b::inode, file: *mut b::file) -> i32 {
    hw(|h| {
        if h.live && unsafe { (*file).private_data } as usize == h.generation {
            return errno(h.release());
        }
        0
    })
}
unsafe extern "C" fn ioctl(file: *mut b::file, cmd: u32, arg: usize) -> isize {
    let nr = cmd as u8;
    let rw = matches!(nr, 30 | 215 | 225 | 230 | 235 | 240);
    if cmd & !255 != if rw { 0xc0045300 } else { 0x80045300 } {
        return -(b::ENOTTY as isize);
    }
    let mut req = Request::default();
    let data = arg as *mut c_void;
    if unsafe { b::copy_from_user((&raw mut req).cast(), data, 12) } != 0 {
        return -(b::EFAULT as isize);
    }
    if req.kind != 1 || !matches!(req.ct, 1 | 2) {
        return EINVAL as isize;
    }
    let result = hw(|h| -> Io<Option<i32>> {
        if !h.live || unsafe { (*file).private_data } as usize != h.generation {
            return Err(ENODEV);
        }
        h.ioctl(nr, req.arg)
    });
    match result {
        Err(e) => e as isize,
        Ok(None) => {
            if nr == 190 {
                2
            } else {
                0
            }
        }
        Ok(Some(v)) => {
            req.arg = v;
            if unsafe { b::copy_to_user(data, (&raw const req).cast(), 12) } != 0 {
                -(b::EFAULT as isize)
            } else {
                0
            }
        }
    }
}

pub(super) unsafe fn init(owner: *mut b::module) {
    unsafe {
        work::FreezableWork::init(TIMEOUT.ptr(), timeout);
        let ops = OPS.ptr();
        (*ops).owner = owner;
        (*ops).open = Some(open);
        (*ops).release = Some(release);
        (*ops).unlocked_ioctl = Some(ioctl);
        (*ops).compat_ioctl = Some(b::compat_ptr_ioctl);
    }
}
pub(super) fn register(dev: *mut b::device) -> Io {
    unsafe {
        for (i, name) in NAMES.iter().enumerate() {
            let led = LEDS.ptr().cast::<led_classdev>().add(i);
            led.write_bytes(0, 1);
            (*led).name = name.as_ptr();
            (*led).max_brightness = 255;
            (*led).set = Some(brightness);
            check(led_classdev_register_ext(dev, led, ptr::null_mut()))?;
            COUNT.ptr().write(i.wrapping_add(1));
        }
        let misc = MISC.ptr();
        misc.write_bytes(0, 1);
        (*misc).minor = b::MISC_DYNAMIC_MINOR as i32;
        (*misc).parent = dev;
        (*misc).name = c"flashlight".as_ptr();
        (*misc).mode = 0o660;
        (*misc).fops = OPS.ptr();
        check(b::misc_register(misc))?;
        REGISTERED.ptr().write(true);
    }
    Ok(())
}
pub(super) fn unregister() {
    unsafe {
        if REGISTERED.ptr().replace(false) {
            b::misc_deregister(MISC.ptr());
        }
        for i in (0..COUNT.ptr().replace(0)).rev() {
            led_classdev_unregister(LEDS.ptr().cast::<led_classdev>().add(i));
        }
    }
}
