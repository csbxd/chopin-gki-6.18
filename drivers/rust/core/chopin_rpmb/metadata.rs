// SPDX-License-Identifier: GPL-2.0-only
//! BOOT and rpmb_dummy metadata read by the vendor storage service.
use super::{b, kmi::sysfs::ClassDevice, AtomicU32, Ordering, LIMIT};
use core::{ffi::c_char, ptr};

static BOOT: ClassDevice<3> = ClassDevice::new();
static GEOMETRY: ClassDevice<2> = ClassDevice::new();
static MODE: AtomicU32 = AtomicU32::new(0);
static TYPE: AtomicU32 = AtomicU32::new(0);

macro_rules! show {
    ($name:ident, $value:ident) => {
        unsafe extern "C" fn $name(
            _: *mut b::device,
            _: *mut b::device_attribute,
            buf: *mut c_char,
        ) -> isize {
            unsafe { b::sysfs_emit(buf, c"%u\n".as_ptr(), $value.load(Ordering::Relaxed)) as isize }
        }
    };
}
show!(boot_mode, MODE);
show!(boot_type, TYPE);
show!(reliable_wr_cnt, LIMIT);

pub(super) unsafe fn register(parent: *mut b::device) {
    // Metadata is optional and its absence must not disable RPMB.
    unsafe {
        let _ = GEOMETRY.register(
            c"rpmb_dummy",
            parent,
            c"rpmb_dummy0",
            None,
            &[(c"reliable_wr_cnt", reliable_wr_cnt)],
        );
        let mut len = 0;
        let tag = b::of_get_property(b::of_chosen, c"atag,boot".as_ptr(), &mut len).cast::<u32>();
        if !tag.is_null() && len >= 16 && tag.add(1).read_unaligned() == 0x41000802 {
            MODE.store(tag.add(2).read_unaligned(), Ordering::Relaxed);
            TYPE.store(tag.add(3).read_unaligned(), Ordering::Relaxed);
            let _ = BOOT.register(
                c"BOOT",
                ptr::null_mut(),
                c"BOOT",
                Some(c"boot"),
                &[(c"boot_type", boot_type), (c"boot_mode", boot_mode)],
            );
        }
    }
}

pub(super) unsafe fn unregister() {
    unsafe {
        BOOT.unregister();
        GEOMETRY.unregister();
    }
}
