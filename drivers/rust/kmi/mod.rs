// SPDX-License-Identifier: GPL-2.0-only
//! Source-shared Android 17 arm64 KMI. Each DDK crate links only the calls it uses.
//! Raw calls follow the C headers: check ERR_PTR and negative errno returns,
//! keep registered objects pinned until teardown, and drain asynchronous users
//! before freeing driver data. C tag names also participate in arm64 kCFI.
#![allow(dead_code, unused_imports, non_camel_case_types)]

// Android 17 6.18.67 arm64 4K, kernel_aarch64/vmlinux .BTF, byte offsets.
// These assertions tie Rust's layout (including embedded bindgen types) to
// that image. Recheck the constants against BTF whenever changing GKI.
macro_rules! layout {
    ($ty:ty, $size:expr, $($field:ident: $off:expr),+ $(,)?) => {
        const _: () = assert!(core::mem::size_of::<$ty>() == $size);
        $(const _: () = assert!(core::mem::offset_of!($ty, $field) == $off);)+
    };
}

// Private subsystem state. Keep the C tag and complete size even when a
// driver only needs a pointer, or the object is embedded (rtc_device.cdev).
macro_rules! opaque {
    ($ty:ident, $size:literal) => {
        #[repr(C)]
        pub(crate) struct $ty {
            _private: [core::mem::MaybeUninit<u64>; $size / 8],
        }
        const _: () = assert!(core::mem::size_of::<$ty>() == $size);
    };
}

pub(crate) mod clk;
pub(crate) mod dma;
pub(crate) mod ffi;
pub(crate) mod firmware;
pub(crate) mod gpio;
pub(crate) mod i2c;
pub(crate) mod input;
pub(crate) mod input_ff;
pub(crate) mod io;
pub(crate) mod iommu;
pub(crate) mod irq;
pub(crate) mod led;
pub(crate) mod misc;
pub(crate) mod mm;
pub(crate) mod notifier;
pub(crate) mod of;
pub(crate) mod platform;
pub(crate) mod pm_runtime;
pub(crate) mod power_supply;
pub(crate) mod proc;
// Only Bazel's selected source tree has a unique module path.
#[rustfmt::skip]
#[allow(unreachable_pub)] // Public profile API shared by private DDK modules.
pub(crate) mod profile;
pub(crate) mod regmap;
pub(crate) mod regulator;
pub(crate) mod rtc;
pub(crate) mod spi;
pub(crate) mod sync;
pub(crate) mod sysfs;
pub(crate) mod thermal;
#[rustfmt::skip]
#[allow(unreachable_pub)]
pub(crate) mod thermal_mode;
pub(crate) mod typec;
pub(crate) mod vendor_hook;
pub(crate) mod wait;
pub(crate) mod wdt;
pub(crate) mod work;

/// Android 17 UFS hook and SCSI arguments missing from bindgen.
pub(crate) mod storage {
    use core::ffi::c_void;
    use kernel::bindings as b;

    // BTF ufs_hba: preserve the complete extent and C tag for kCFI. The
    // driver only reads host and dev through a borrowed raw pointer.
    #[repr(C)]
    pub(crate) struct ufs_hba {
        prefix: [u64; 7],
        pub(crate) host: *mut c_void,
        pub(crate) dev: *mut b::device,
        tail: [u8; 5480],
    }
    layout!(ufs_hba, 5552, host: 56, dev: 64);

    #[repr(C)]
    pub(crate) struct ScsiExecArgs {
        pub(crate) sense: *mut u8,
        pub(crate) sense_len: u32,
        pub(crate) sshdr: *mut [u8; 8],
        pub(crate) req_flags: u32,
        pub(crate) scmd_flags: i32,
        pub(crate) resid: *mut i32,
        pub(crate) failures: *mut c_void,
    }
    layout!(ScsiExecArgs, 48, sense: 0, sense_len: 8, sshdr: 16, req_flags: 24,
        scmd_flags: 28, resid: 32, failures: 40);

    // Native 64-bit 4.14 rpmb_ioc_param UAPI, independent of GKI BTF.
    #[repr(C)]
    pub(crate) struct Params {
        pub(crate) key: usize,
        pub(crate) data: usize,
        pub(crate) len: u32,
        pub(crate) addr: u16,
        hmac: usize,
        hmac_len: u32,
    }
    layout!(Params, 40, key: 0, data: 8, len: 16, addr: 20, hmac: 24, hmac_len: 32);
}
