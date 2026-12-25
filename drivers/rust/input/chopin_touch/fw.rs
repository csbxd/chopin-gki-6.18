// SPDX-License-Identifier: GPL-2.0-only
use crate::{
    kmi::{
        ffi::Borrowed,
        firmware::{self, FirmwareGuard},
    },
    touch::{FW_DIGEST, FW_SIZE},
    Panel,
};
use kernel::bindings as b;

// SAFETY: probe or I/O mutex owns the panel, its device and FW_SIZE allocation.
pub(super) unsafe fn load(p: &mut Panel) -> Result<(), i32> {
    if p.fw_size == 0 {
        let dev = unsafe { Borrowed::new(&raw mut (*p.bus.spi).dev) };
        let fw = FirmwareGuard::request(dev, firmware::TOUCH)?;
        let image = fw.as_slice();
        if image.len() != FW_SIZE {
            return Err(-(b::EBADMSG as i32));
        }
        // FW02 is panel-specific. Check the digest once, never on wake.
        let mut digest = [0u8; 32];
        unsafe { b::sha256(image.as_ptr(), image.len(), digest.as_mut_ptr()) }
        if digest != FW_DIGEST {
            return Err(-(b::EBADMSG as i32));
        }
        unsafe {
            p.fw_buf
                .copy_from_nonoverlapping(image.as_ptr(), image.len())
        }
        p.fw_size = image.len();
    }
    let image = unsafe { core::slice::from_raw_parts(p.fw_buf, p.fw_size) };
    p.chip.start(&mut p.bus, image).map_err(|e| e.to_errno())
}
