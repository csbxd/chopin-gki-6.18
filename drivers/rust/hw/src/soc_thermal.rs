// SPDX-License-Identifier: GPL-2.0-only
//! CPU die feedback shared by the thermal and charging policies.
use core::ffi::CStr;

pub(crate) const TRIP_MC: i32 = 98_000;
pub(crate) const HYSTERESIS_MC: i32 = 3_000;

pub(crate) const LVTS: [&CStr; 8] = [
    c"lvts-big0",
    c"lvts-big1",
    c"lvts-big2",
    c"lvts-big3",
    c"lvts-little0",
    c"lvts-little1",
    c"lvts-little2",
    c"lvts-little3",
];

/// CPU die feedback only. Never use a skin/default sample to lift a die cap.
pub(crate) fn peak(mut read: impl FnMut(&'static CStr) -> Option<i32>) -> Option<i32> {
    LVTS.into_iter()
        .filter_map(&mut read)
        .filter(|&mc| mc >= 0)
        .max()
}
