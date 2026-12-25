// SPDX-License-Identifier: GPL-2.0-only
//! MTK UFS RPMB ioctl ABI for MiTEE and the legacy keyed data interface.
#![deny(unsafe_op_in_unsafe_fn)]

mod authenticated;
#[path = "../../hw/src/hw_traits.rs"]
pub mod hw_traits;
#[path = "../../kmi/mod.rs"]
mod kmi;
mod metadata;
#[path = "../../hw/src/rpmb.rs"]
pub mod rpmb;
mod ufs;

use core::{
    ffi::c_void,
    ptr, slice,
    sync::atomic::{AtomicPtr, AtomicU32, Ordering},
};
use kernel::{bindings as b, prelude::*};
use kmi::{misc::Misc, sync::Mutex, vendor_hook::*};
use ufs::{ufs_hba, Lun};

module! {
    type: ChopinRpmb,
    name: "chopin_rpmb",
    authors: ["Chopin"],
    description: "MTK MiTEE UFS RPMB transport",
    license: "GPL",
}

struct ChopinRpmb;
type Status<T = ()> = core::result::Result<T, i32>;
const INVALID: i32 = -(b::EINVAL as i32);
const NO_DEVICE: i32 = -(b::ENODEV as i32);
use rpmb::{Frame, Ioctl, COUNTER, FRAME, PROGRAM_KEY, READ, WRITE};

struct Buffer(*mut u8, usize);
impl Buffer {
    fn new(size: usize) -> Status<Self> {
        let p = unsafe { b::__kmalloc_noprof(size, b::GFP_KERNEL | b::__GFP_ZERO) };
        if p.is_null() {
            Err(-(b::ENOMEM as i32))
        } else {
            Ok(Self(p.cast(), size))
        }
    }

    fn frames(&mut self) -> &mut [Frame] {
        // kmalloc alignment suffices for Frame, and every bit pattern is valid.
        unsafe { slice::from_raw_parts_mut(self.0.cast(), self.1 / FRAME) }
    }
}

impl Drop for Buffer {
    fn drop(&mut self) {
        unsafe { b::kfree_sensitive(self.0.cast()) }
    }
}

// Use the inlined GKI uaccess helpers, including arm64 access_ok and masking.
unsafe fn from_user(dst: *mut u8, addr: usize, len: usize) -> Status {
    if unsafe { b::copy_from_user(dst.cast(), addr as *const c_void, len) } == 0 {
        Ok(())
    } else {
        Err(-(b::EFAULT as i32))
    }
}

unsafe fn to_user(addr: usize, src: *const u8, len: usize) -> Status {
    if unsafe { b::copy_to_user(addr as *mut c_void, src.cast(), len) } == 0 {
        Ok(())
    } else {
        Err(-(b::EFAULT as i32))
    }
}

static DEVICE: Misc = Misc::new();
static LOCK: Mutex = Mutex::new();
static HOST: AtomicPtr<c_void> = AtomicPtr::new(ptr::null_mut());
static LIMIT: AtomicU32 = AtomicU32::new(0);

fn transaction(f: impl FnOnce(&Lun) -> Status) -> Status {
    // The devres action drains the entire sequence before host release.
    unsafe {
        LOCK.with(|| {
            let host = HOST.load(Ordering::Relaxed);
            if host.is_null() {
                return Err(NO_DEVICE);
            }
            let lun = Lun::get(host)?;
            f(&lun)
        })
    }
}

fn request(cmd: u32, arg: usize) -> Status {
    let kind = match rpmb::ioctl(cmd)? {
        Ioctl::Noop => return Ok(()),
        Ioctl::Legacy(write) => return authenticated::transfer(write, arg),
        Ioctl::Limit => {
            let limit = LIMIT.load(Ordering::Relaxed);
            return unsafe { to_user(arg, ptr::from_ref(&limit).cast(), 4) };
        }
        Ioctl::Soter(kind) => kind,
    };
    let mut size = 0u32;
    unsafe { from_user(ptr::from_mut(&mut size).cast(), arg, rpmb::PREFIX)? };
    let bytes = rpmb::payload_size(size)?;
    let payload = arg.checked_add(rpmb::PREFIX).ok_or(INVALID)?;
    let mut buf = Buffer::new(bytes)?;
    unsafe { from_user(buf.0, payload, bytes)? };
    let frames = buf.frames();
    transaction(|lun| {
        rpmb::prepare(frames, kind, LIMIT.load(Ordering::Relaxed))?;
        lun.exchange(frames)
    })?;
    if kind == PROGRAM_KEY && frames.first().ok_or(INVALID)?.result != 0 {
        return Err(2); // RPMB_RESULT_ERROR
    }
    unsafe { to_user(payload, buf.0, bytes) }
}

unsafe extern "C" fn ioctl(_: *mut b::file, cmd: u32, arg: usize) -> isize {
    request(cmd, arg).err().unwrap_or(0) as isize
}

unsafe extern "C" fn detach(_: *mut c_void) {
    unsafe {
        LOCK.with(|| {
            DEVICE.unregister();
            metadata::unregister();
            HOST.store(ptr::null_mut(), Ordering::Release);
        });
    }
}

// Called with a powered HBA, either from the hook or with a PM reference.
unsafe fn attach(hba: *mut ufs_hba) {
    // UFS error recovery can re-enter the hook while an ioctl waits for I/O.
    if !HOST.load(Ordering::Acquire).is_null() {
        return;
    }
    unsafe {
        LOCK.with(|| {
            if !HOST.load(Ordering::Relaxed).is_null() {
                return;
            }
            let Ok(limit) = ufs::geometry(hba) else {
                return;
            };
            let dev = (*hba).dev;
            LIMIT.store(limit.into(), Ordering::Relaxed);
            if DEVICE.register(dev) != 0 {
                return;
            }
            // ufshcd's scsi_host_put is an earlier devres action (LIFO).
            if b::__devm_add_action(dev, Some(detach), ptr::null_mut(), c"chopin_rpmb".as_ptr())
                != 0
            {
                DEVICE.unregister();
                return;
            }
            HOST.store((*hba).host, Ordering::Release);
            metadata::register(dev);
        });
    }
}

unsafe extern "C" fn complete_init(_: *mut c_void, hba: *mut ufs_hba) {
    unsafe { attach(hba) }
}

impl kernel::Module for ChopinRpmb {
    fn init(owner: &'static ThisModule) -> Result<Self> {
        unsafe {
            LOCK.init(c"chopin_rpmb");
            DEVICE.init(owner.as_ptr(), c"rpmb0", ioctl);
            restricted(
                owner,
                &raw mut __tracepoint_android_rvh_ufs_complete_init,
                complete_init as *mut c_void,
            )?;
        }
        // Built-in ufshcd-mtk can finish before vendor modules are loaded.
        // Register the hook first, then look for the already-probed board HBA.
        kmi::platform::with_bound(c"mediatek,mt8183-ufshci", |dev| unsafe {
            let d = dev.ptr();
            if b::strcmp((*(*d).driver).name, c"ufshcd-mtk".as_ptr()) != 0 {
                return;
            }
            let hba = (*d).driver_data.cast::<ufs_hba>();
            if let Ok(_lun) = Lun::get((*hba).host) {
                attach(hba);
            }
        });
        Ok(Self)
    }
}
