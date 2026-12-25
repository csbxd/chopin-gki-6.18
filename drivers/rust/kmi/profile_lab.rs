// SPDX-License-Identifier: GPL-2.0-only
pub const LAB: bool = true;

/// Emit a diagnostic in lab builds only.
#[macro_export]
macro_rules! lab_info {
    ($($args:tt)*) => { kernel::pr_info!($($args)*) };
}
pub(crate) use lab_info;

/// Expand only the items for the Bazel-selected build profile.
#[macro_export]
macro_rules! select_profile {
    (lab { $($lab:item)* } release { $($release:item)* }) => { $($lab)* };
}
pub(crate) use select_profile;
