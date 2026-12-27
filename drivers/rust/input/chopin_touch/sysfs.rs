// SPDX-License-Identifier: GPL-2.0-only
//! Stock Xiaomi touch class. The bus is registered last and drained first.
use super::*;
use kmi::sysfs::{ClassDevice, Show, Store};

pub(super) static DEVICE: ClassDevice<{ touch::ATTRS.len() + 1 }> = ClassDevice::new();

unsafe extern "C" fn show(
    _: *mut b::device,
    attr: *mut b::device_attribute,
    buf: *mut c_char,
) -> isize {
    // SAFETY: kernfs pins the attribute and page for the callback. LOCK
    // serializes reads of the panel with display events and stores.
    unsafe {
        let name = kmi::ffi::c_bytes((*attr).attr.name);
        LOCK.with(|| {
            let st = STATE.ptr().read();
            if st.is_null() {
                return ENODEV as isize;
            }
            match (*st).panel.display.read_attr(name) {
                Ok(touch::Reading::Id(id)) => {
                    b::sysfs_emit(buf, c"%c".as_ptr(), i32::from(id)) as isize
                }
                Ok(touch::Reading::Number(n)) => b::sysfs_emit(buf, c"%d\n".as_ptr(), n) as isize,
                Err(e) => e.to_errno() as isize,
            }
        })
    }
}

unsafe extern "C" fn store(
    dev: *mut b::device,
    attr: *mut b::device_attribute,
    buf: *const c_char,
    count: usize,
) -> isize {
    // SAFETY: device_unregister drains this callback before STATE is cleared.
    unsafe {
        let name = kmi::ffi::c_bytes((*attr).attr.name);
        let input = core::slice::from_raw_parts(buf.cast(), count);
        let changed = LOCK.with(|| {
            let st = STATE.ptr().read();
            if st.is_null() {
                return Err(hw_traits::HwError::NoDev);
            }
            let p = &mut (*st).panel;
            if name == b"palm_sensor" {
                if !p.ready && p.display.mode == touch::PanelMode::Active {
                    return Err(hw_traits::HwError::Again);
                }
                p.display
                    .configure_palm(input, |on| p.chip.set_palm(&mut p.bus, on))
            } else {
                p.display.write_attr(name, input)
            }
        });
        match changed {
            Ok(true) => b::sysfs_notify(&raw mut (*dev).kobj, ptr::null(), (*attr).attr.name),
            Ok(false) => (),
            Err(e) => return e.to_errno() as isize,
        }
        count as isize
    }
}

pub(super) unsafe fn register(dev: *mut b::device) -> core::result::Result<(), i32> {
    let entries = touch::ATTRS.into_iter().map(|(name, mode)| {
        let write = (mode == 0o664).then_some(store as Store);
        (name, mode, show as Show, write)
    });
    unsafe { DEVICE.register_attrs(c"touch", dev, c"touch_dev", None, entries) }
}
