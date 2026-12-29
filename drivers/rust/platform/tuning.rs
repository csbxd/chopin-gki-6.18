// SPDX-License-Identifier: GPL-2.0-only
//! Board qualification shared by Chopin CPUFreq and MFG. Never infer a
//! silicon profile from a model string or a default-constructed DT value.
use crate::kmi::thermal as th;
use crate::silicon;
use core::{ffi::CStr, slice};
use kernel::bindings as b;

/// Match the bin, EEM and leakage calibration fields used by the 4.14
/// 26G26G tables. The bootloader's tag contains 220 little-endian words
/// preceded by their count. In particular, do not use a device identifier.
pub(crate) fn characterized() -> bool {
    // SAFETY: the static chosen node and its properties live for the whole
    // boot. Validate the exact byte count before reading any unaligned word.
    unsafe {
        if b::of_chosen.is_null() {
            return false;
        }
        let mut len = 0;
        let data =
            b::of_get_property(b::of_chosen, c"atag,devinfo".as_ptr(), &mut len).cast::<u8>();
        if data.is_null() || len != silicon::TAG_BYTES as i32 {
            return false;
        }
        silicon::characterized(slice::from_raw_parts(data, silicon::TAG_BYTES))
    }
}

pub(crate) fn boot_ready() -> bool {
    // SAFETY: CLOCK_BOOTTIME has a fixed kernel offset and no pointer arguments.
    (unsafe { b::ktime_get_with_offset(b::tk_offsets_TK_OFFS_BOOT) }) >= 90_000_000_000
}

/// Call from process context outside rail, clock and policy locks. Resolve
/// each time so that a missing or failed provider cannot leave a stale vote.
pub(crate) fn temperature(name: &'static CStr) -> Option<i32> {
    // SAFETY: these LVTS zones have boot lifetime on this platform. The
    // thermal core validates the read and fills the supplied stack value.
    unsafe {
        let zone = th::thermal_zone_get_zone_by_name(name.as_ptr());
        if zone.is_null() || b::IS_ERR(zone.cast()) {
            return None;
        }
        let mut mc = 0;
        (th::thermal_zone_get_temp(zone, &mut mc) == 0).then_some(mc)
    }
}
