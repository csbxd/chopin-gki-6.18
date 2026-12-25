// SPDX-License-Identifier: GPL-2.0-only
//! Ordered register mappings and the raw spinlock shared with CPU PM.
use crate::{
    cpufreq::{MuxLock, PllBank},
    ffi,
    hw_traits::{Delay, HwError, HwResult, Mmio},
    kmi::io::MmioRegion,
    State, LIVE,
};
use core::{ffi::c_void, sync::atomic::Ordering};
use kernel::{bindings as b, prelude::*};

#[derive(Clone, Copy)]
pub(super) struct Window {
    base: *mut c_void,
    size: usize,
}

impl Window {
    pub(super) unsafe fn map(dev: *mut b::device, addr: usize, size: usize) -> Option<Self> {
        // SAFETY: fixed MT6893 mappings, held until all users are unregistered.
        let base = unsafe { b::devm_ioremap(dev, addr as _, size as _) };
        (!base.is_null()).then_some(Self { base, size })
    }

    fn region(&self) -> MmioRegion<'_> {
        // SAFETY: access is serialized by mux_lock (clocks) or LOCK (PMIF).
        unsafe { MmioRegion::new(self.base, self.size) }
    }
}

impl Mmio for Window {
    fn read32(&mut self, off: usize) -> HwResult<u32> {
        self.region().read32(off).map_err(HwError::Errno)
    }

    fn write32(&mut self, off: usize, val: u32) -> HwResult {
        self.region().write32(off, val).map_err(HwError::Errno)
    }
}

pub(super) struct DelayUs;
impl Delay for DelayUs {
    fn delay_us(&mut self, us: u32) {
        // SAFETY: bounded hardware delays, including IRQ-disabled PLL changes.
        unsafe { b::__udelay(us as _) };
    }
}

pub(super) struct IrqLock(*mut b::raw_spinlock_t);
impl MuxLock for IrqLock {
    fn with<T>(&self, op: impl FnOnce() -> T) -> T {
        // SAFETY: initialized and pinned in State. Clock operations never sleep.
        unsafe {
            let flags = ffi::_raw_spin_lock_irqsave(self.0);
            let result = op();
            ffi::_raw_spin_unlock_irqrestore(self.0, flags);
            result
        }
    }
}

pub(super) unsafe fn bank(state: *mut State) -> PllBank<Window, DelayUs, IrqLock> {
    // SAFETY: caller holds the binding live. Never borrow the controller here.
    unsafe {
        PllBank::new(
            (*state).pll,
            (*state).mux,
            DelayUs,
            IrqLock(&raw mut (*state).mux_lock),
        )
    }
}

pub(super) unsafe extern "C" fn get(cpu: u32) -> u32 {
    let state = LIVE.load(Ordering::Acquire);
    if state.is_null() || cpu >= 8 {
        return 0;
    }
    // SAFETY: CPUFreq drains this callback before unpublish.
    unsafe { bank(state) }
        .rate_khz(cpu.saturating_sub(3) as usize)
        .unwrap_or(0)
}

pub(super) unsafe extern "C" fn chopin_cpu_pm_notify(
    nb: *mut b::notifier_block,
    event: usize,
    _: *mut c_void,
) -> i32 {
    const CPU_PM_ENTER_FAILED: usize = 1;
    const CPU_PM_EXIT: usize = 2;
    if matches!(event, CPU_PM_ENTER_FAILED | CPU_PM_EXIT) {
        // SAFETY: registered embedded notifier, called on the waking CPU.
        unsafe {
            let state = kernel::container_of!(nb, State, pm_nb);
            if let Err(err) = bank(state).restore_cpu_mux(ffi::chopin_cpufreq_smp_id()) {
                pr_err!("CPU PM mux restore failed: {}\n", err.to_errno());
            }
        }
    }
    1 // NOTIFY_OK
}
