// SPDX-License-Identifier: GPL-2.0-only
use crate::{
    boot::Bank,
    cam_ccu,
    hw_traits::{HwError, HwResult},
    kmi,
};
use core::{
    ffi::c_void,
    sync::atomic::{AtomicBool, AtomicU32, Ordering},
};
use kernel::bindings as b;

struct Rings(Bank, Bank);
static RECEIVING: AtomicBool = AtomicBool::new(false);
static PROBED: AtomicBool = AtomicBool::new(false);
// Only removal invalidates a sleeping waiter, even if reprobe races its wake.
static GENERATION: AtomicU32 = AtomicU32::new(0);
static WAIT: kmi::wait::WaitQueue = kmi::wait::WaitQueue::new();
static EVENTS: cam_ccu::Events = cam_ccu::Events::new();
pub(crate) fn online() {
    reset();
    PROBED.store(true, Ordering::Release);
}
pub(crate) fn offline() {
    PROBED.store(false, Ordering::Release);
    GENERATION.fetch_add(1, Ordering::AcqRel);
    WAIT.wake_all();
}
pub(crate) fn reset() {
    EVENTS.clear();
}
pub(crate) fn init() -> Result<(), i32> {
    WAIT.init(c"ccu_events")
}
fn post(index: usize, event: i32) {
    if EVENTS.post(index, event) {
        WAIT.wake_all();
    }
}
pub(crate) fn flush() {
    post(0, -3)
}
pub(crate) fn wait(index: usize, ms: u32) -> Result<Option<i32>, i32> {
    let generation = GENERATION.load(Ordering::Acquire);
    let ticks = (ms != 0).then(|| (u64::from(ms) * u64::from(b::HZ)).div_ceil(1000) as isize);
    // HAL starts its AP worker before acquiring the power vote.
    WAIT.wait(ticks, || {
        let online =
            PROBED.load(Ordering::Acquire) && GENERATION.load(Ordering::Acquire) == generation;
        EVENTS.poll(index, online).transpose()
    })?
    .transpose()
    .map_err(|e| e.to_errno())
}
unsafe extern "C" fn irq(_: i32, data: *mut c_void) -> b::irqreturn_t {
    // SAFETY: immutable mapping handles allocated before the managed IRQ.
    let rings = unsafe { &*data.cast::<Rings>() };
    let (mut regs, mut ram) = (rings.0, rings.1);
    if cam_ccu::drain(&mut regs, &mut ram, RECEIVING.load(Ordering::Acquire), post).is_err() {
        post(0, -1)
    }
    b::irqreturn_t(1)
}
pub(crate) unsafe fn register(
    pd: *mut b::platform_device,
    regs: Bank,
    data: Bank,
) -> HwResult<u32> {
    unsafe {
        let dev = &raw mut (*pd).dev;
        let num = b::platform_get_irq(pd, 0);
        if num < 0 {
            return Err(HwError::Errno(num));
        }
        let rings = kmi::platform::devm_kzalloc(dev, core::mem::size_of::<Rings>(), b::GFP_KERNEL)
            .cast::<Rings>();
        if rings.is_null() {
            return Err(HwError::Errno(-12));
        }
        rings.write(Rings(regs, data));
        let rc = kmi::irq::devm_request_irq(
            dev,
            num as _,
            Some(irq),
            (b::IRQF_NO_AUTOEN | b::IRQF_TRIGGER_HIGH) as _,
            c"chopin-ccu".as_ptr(),
            rings.cast(),
        );
        if rc < 0 {
            return Err(HwError::Errno(rc));
        }
        Ok(num as _)
    }
}

// The lease is acquired just before RUN. Failed handshakes drop it before
// reset. On success the live state owns it until shutdown.
pub(crate) struct Lease(u32);
impl Lease {
    pub(crate) fn new(num: u32) -> Self {
        reset();
        unsafe { kmi::irq::enable_irq(num) }
        Self(num)
    }
    pub(crate) fn receive(&self) {
        RECEIVING.store(true, Ordering::Release)
    }
}
impl Drop for Lease {
    fn drop(&mut self) {
        unsafe { kmi::irq::disable_irq(self.0) }
        RECEIVING.store(false, Ordering::Release);
    }
}
