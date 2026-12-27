// SPDX-License-Identifier: GPL-2.0-only
#![deny(unsafe_op_in_unsafe_fn)]
use crate::{
    kmi::{
        ffi::Borrowed,
        firmware::{self, FirmwareGuard},
        profile,
    },
    touch::Firmware,
    Panel,
};
use kernel::bindings as b;

#[allow(improper_ctypes)]
unsafe extern "C" {
    fn of_find_node_opts_by_path(
        path: *const core::ffi::c_char,
        opts: *mut *const core::ffi::c_char,
    ) -> *mut b::device_node;
}

fn panel_firmware() -> Firmware {
    // Static OF tree. Both variants are present in the board DTS, only
    // /chosen identifies which display the bootloader actually selected.
    unsafe {
        let node = of_find_node_opts_by_path(c"/chosen".as_ptr(), core::ptr::null_mut());
        let mut args = core::ptr::null();
        if node.is_null() || b::of_property_read_string(node, c"bootargs".as_ptr(), &mut args) != 0
        {
            return Firmware::DefaultFirst;
        }
        Firmware::select(crate::kmi::ffi::c_bytes(args))
    }
}

// SAFETY: probe or I/O mutex owns the panel, device and cached image.
pub(super) unsafe fn load(p: &mut Panel) -> Result<(), i32> {
    if p.fw_size == 0 {
        let dev = unsafe { Borrowed::new(&raw mut (*p.bus.spi).dev) };
        let panel = panel_firmware();
        p.chip.firmware = panel;
        let spec = match panel {
            Firmware::Second => firmware::TOUCH,
            Firmware::First | Firmware::DefaultFirst => firmware::FirmwareSpec {
                name: if panel == Firmware::First {
                    c"novatek_nt36672c_k10a_fw01.bin"
                } else {
                    c"novatek_ts_fw01.bin"
                },
                stage: firmware::FirmwareStage::VendorRoot,
            },
        };
        let fw = FirmwareGuard::request(dev, spec).map_err(|rc| {
            // The first-panel variants may appear only after vendor mount.
            if panel != Firmware::Second && rc == -(b::ENOENT as i32) {
                -(b::EPROBE_DEFER as i32)
            } else {
                rc
            }
        })?;
        let image = fw.as_slice();
        // Check the selected digest once, never on wake.
        let mut digest = [0u8; 32];
        unsafe { b::sha256(image.as_ptr(), image.len(), digest.as_mut_ptr()) }
        if digest != panel.digest() {
            return Err(-(b::EBADMSG as i32));
        }
        unsafe {
            p.fw_buf =
                b::devm_kmalloc(&raw mut (*p.bus.spi).dev, image.len(), b::GFP_KERNEL).cast();
            if p.fw_buf.is_null() {
                return Err(-(b::ENOMEM as i32));
            }
            p.fw_buf
                .copy_from_nonoverlapping(image.as_ptr(), image.len())
        }
        p.fw_size = image.len();
    }
    let image = unsafe { core::slice::from_raw_parts(p.fw_buf, p.fw_size) };
    let _start = if profile::LAB {
        unsafe { b::ktime_get() }
    } else {
        0
    };
    let mut result = p.bus.start(&mut p.chip, image);
    if result.is_err() && !p.bus.retried {
        super::spi_ops::diagnose(&p.chip);
        p.bus.failed = true;
        result = p
            .chip
            .engineering_reset(&mut p.bus)
            .and_then(|_| p.chip.start(&mut p.bus, image));
    }
    super::spi_ops::diagnose(&p.chip);
    let result = result.map_err(|e| e.to_errno());
    profile::lab_info!(
        "NT36672C firmware start took {} ms\n",
        unsafe { b::ktime_get() }.saturating_sub(_start) / 1_000_000
    );
    result
}
