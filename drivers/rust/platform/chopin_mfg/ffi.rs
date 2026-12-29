// SPDX-License-Identifier: GPL-2.0-only
//! Ordered, bounded word accesses and short waits.
use crate::{
    hw_traits::{Delay, HwError, HwResult, Mmio},
    kmi::io::MmioRegion,
};
use kernel::bindings as b;

unsafe extern "C" {
    /// Serialized PMIF and PWRAP hardware feedback in chopin_cpufreq.
    pub(super) fn chopin_cpufreq_verify_gpu(vgpu_uv: u32, vsram_uv: u32) -> i32;
}

pub(crate) struct Wait;

impl Delay for Wait {
    fn delay_us(&mut self, us: u32) {
        unsafe { b::__udelay(us as _) }
    }
}

impl Mmio for MmioRegion<'_> {
    fn read32(&mut self, off: usize) -> HwResult<u32> {
        MmioRegion::read32(self, off).map_err(HwError::Errno)
    }
    fn write32(&mut self, off: usize, val: u32) -> HwResult {
        MmioRegion::write32(self, off, val).map_err(HwError::Errno)
    }
}
