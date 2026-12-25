// SPDX-License-Identifier: GPL-2.0-only
pub const LAB: bool = false;

/// Discard lab diagnostics, including argument evaluation.
#[macro_export]
macro_rules! lab_info {
    ($($args:tt)*) => {};
}
pub(crate) use lab_info;

/// Expand only the items for the Bazel-selected build profile.
#[macro_export]
macro_rules! select_profile {
    (lab { $($lab:item)* } release { $($release:item)* }) => { $($release)* };
}
pub(crate) use select_profile;
