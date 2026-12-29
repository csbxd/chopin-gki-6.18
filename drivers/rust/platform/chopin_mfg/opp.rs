// SPDX-License-Identifier: GPL-2.0-only
//! Device-managed regulator handles used by the OPP sequencer.
use crate::{
    ffi,
    hw_traits::{HwError, HwResult},
    kmi::regulator,
    mfg::Supply,
};
use core::ffi::CStr;
use kernel::bindings as b;

pub(crate) struct Rail(*mut b::regulator);

fn checked(rc: i32) -> HwResult<i32> {
    if rc < 0 {
        Err(HwError::Errno(rc))
    } else {
        Ok(rc)
    }
}

impl Rail {
    /// Keep this handle inside the device's lifetime.
    pub(crate) unsafe fn get(dev: *mut b::device, name: &CStr) -> kernel::error::Result<Self> {
        unsafe {
            kernel::error::from_err_ptr(regulator::devm_regulator_get(dev, name.as_ptr())).map(Self)
        }
    }
}

// SAFETY: only bound handles are constructed; all uses are serialized by LIVE.
impl Supply for Rail {
    fn set_uv(&mut self, uv: u32) -> HwResult {
        let uv = i32::try_from(uv).map_err(|_| HwError::Range)?;
        checked(unsafe { regulator::regulator_set_voltage(self.0, uv, uv) }).map(|_| ())
    }
    fn sync_uv(&mut self) -> HwResult {
        // 6.18 regulator_sync_voltage bypasses the consumer's equal-vote
        // shortcut. The sequencer rechecks the physical selector afterwards.
        checked(unsafe { b::regulator_sync_voltage(self.0) }).map(|_| ())
    }
    fn uv(&mut self) -> HwResult<u32> {
        checked(unsafe { regulator::regulator_get_voltage(self.0) }).map(|v| v as u32)
    }
    fn enable(&mut self) -> HwResult {
        checked(unsafe { regulator::regulator_enable(self.0) }).map(|_| ())
    }
    fn disable(&mut self) -> HwResult {
        checked(unsafe { regulator::regulator_disable(self.0) }).map(|_| ())
    }
    fn enabled(&mut self) -> HwResult<bool> {
        checked(unsafe { b::regulator_is_enabled(self.0) }).map(|v| v != 0)
    }
    fn verify_pair(&mut self, gpu_uv: u32, sram_uv: u32) -> HwResult {
        // No regulator lock is held while sampling both PMICs.
        checked(unsafe { ffi::chopin_cpufreq_verify_gpu(gpu_uv, sram_uv) }).map(|_| ())
    }
}
