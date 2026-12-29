// SPDX-License-Identifier: GPL-2.0-only
//! Hardware protocols shared by the host tests and Kleaf drivers.
#![no_std]
#![forbid(unsafe_code)]

#[cfg(test)]
extern crate std;

pub mod hw_traits;
#[cfg(test)]
mod mock;

// Tier 0: Core
pub mod bus;
pub mod irq;
pub mod rpmb;

// Tier 1: Platform
pub mod clk;
pub mod clk_afe;
pub mod cpufreq;
pub mod dvfsrc;
pub mod i2c_ap;
pub mod lm36273;
pub mod lpm;
pub mod mfg;
pub mod rtc;
pub mod silicon;
pub mod smi_bwc;
mod soc_thermal;
const THERMAL_98C: bool = cfg!(feature = "thermal_98c");
pub mod thermal;
pub mod wdt;
#[cfg(feature = "lab")]
pub mod wdt_lab;
pub mod wl2866d;

// Tier 2: Power & 67W Charging
pub mod cp;
pub mod gauge;
pub mod pd;
pub mod pmu;

// Tier 3: Input, Peripherals & SCP Co-Processor
pub mod aw8697;
pub mod et7480;
pub mod goodix;
pub mod irtx;
pub mod keypad;
pub mod pmic_keys;
pub mod scp;
pub mod st21nfc;
pub mod st54spi;
const TRACE_TOUCH_BOOT: bool = cfg!(feature = "lab");
pub mod touch;

// Tier 4: Camera Subsystem
pub mod cam_ccu;
pub mod cam_isp;
pub mod cam_sensor;
