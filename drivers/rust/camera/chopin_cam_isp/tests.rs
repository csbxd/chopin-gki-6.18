// SPDX-License-Identifier: GPL-2.0-only
//! Standalone host runner for the same cases exercised by cargo test -p chopin-hw.
#![forbid(unsafe_code)]
#[path = "../../hw/src/cam_isp.rs"]
pub mod cam_isp;
#[path = "../../hw/src/hw_traits.rs"]
pub mod hw_traits;
