// SPDX-License-Identifier: GPL-2.0-only
//! MT6893 GPU clock provider and Mali runtime power references.
#![deny(unsafe_op_in_unsafe_fn)]

mod ffi;
mod fhctl;
#[path = "../../hw/src/hw_traits.rs"]
pub mod hw_traits;
#[path = "../../kmi/mod.rs"]
mod kmi;
#[path = "../../hw/src/mfg.rs"]
pub mod mfg;
mod mtcmos;
mod opp;

use core::{
    mem,
    sync::atomic::{AtomicU32, Ordering},
};
use hw_traits::HwResult;
use kernel::{bindings as b, prelude::*};
use kmi::{clk, platform as p, sync::InitMutex};
use mtcmos::Controller;

module! {
    type: ChopinMfg,
    name: "chopin_mfg",
    authors: ["Chopin"],
    description: "MT6893 MFG FHCTL DVFS and MTCMOS provider",
    license: "GPL",
    alias: ["of:N*T*Cxiaomi,chopin-mfg", "of:N*T*Cxiaomi,chopin-mfgC*"],
}

struct ChopinMfg;
static MATCHES: p::Matches<2> = p::Matches::new([c"xiaomi,chopin-mfg", c""]);
static DRIVER: p::PlatformDriver = p::PlatformDriver::new();
struct State(Option<Controller>);

// SAFETY: MMIO mappings and regulator handles are device-owned, usable from
// any task under LIVE, and removed under that lock before devres teardown.
unsafe impl Send for State {}

static LIVE: InitMutex<State> = InitMutex::new(State(None));
static REQUESTED: AtomicU32 = AtomicU32::new(0);
static FREQ: AtomicU32 = AtomicU32::new(0);
static VOLT: AtomicU32 = AtomicU32::new(0);

fn with_controller(f: impl FnOnce(&mut Controller) -> HwResult) -> i32 {
    LIVE.lock_with(|state| {
        let Some(m) = state.0.as_mut() else {
            return -(b::EPROBE_DEFER as i32);
        };
        let result = f(m);
        let (khz, uv) = m.live();
        REQUESTED.store(m.target_khz(), Ordering::Release);
        FREQ.store(khz, Ordering::Release);
        VOLT.store(uv, Ordering::Release);
        result.map_or_else(|e| e.to_errno(), |()| 0)
    })
    .unwrap_or_else(|rc| rc)
}

/// Acquire one Mali power reference.
#[no_mangle]
pub extern "C" fn chopin_mfg_power_on() -> i32 {
    with_controller(Controller::power_on)
}

/// Release one Mali power reference.
#[no_mangle]
pub extern "C" fn chopin_mfg_power_off() -> i32 {
    with_controller(Controller::power_off)
}

/// Active kHz. Mali reads this under a hardware spinlock.
#[no_mangle]
pub extern "C" fn chopin_mfg_get_cur_freq() -> u32 {
    FREQ.load(Ordering::Acquire)
}

/// Active microvolts. Never acquire a sleeping lock here.
#[no_mangle]
pub extern "C" fn chopin_mfg_get_cur_volt() -> u32 {
    VOLT.load(Ordering::Acquire)
}

unsafe fn bind(pd: *mut b::platform_device) -> Result {
    // SAFETY: remove revokes the controller before devres frees its resources.
    unsafe {
        let dev = &raw mut (*pd).dev;
        let hw = p::devm_kzalloc(dev, mem::size_of::<clk::clk_hw>(), b::GFP_KERNEL)
            .cast::<clk::clk_hw>();
        if hw.is_null() {
            return Err(ENOMEM);
        }
        let m = mtcmos::bind(pd)?;
        REQUESTED.store(m.target_khz(), Ordering::Release);
        fhctl::register(dev, hw)?;
        LIVE.lock_with(|state| state.0 = Some(m))
            .map_err(|_| EINVAL)?;
    }
    Ok(())
}

unsafe extern "C" fn probe(pd: *mut b::platform_device) -> i32 {
    unsafe { bind(pd) }.map_or_else(|err| err.to_errno(), |()| 0)
}

unsafe extern "C" fn remove(_: *mut b::platform_device) {
    if let Err(rc) = LIVE.lock_with(|state| {
        let Some(mut m) = state.0.take() else { return };
        if let Err(err) = m.shutdown() {
            pr_err!("chopin-mfg: failed to quiesce GPU: {}\n", err.to_errno());
        }
        FREQ.store(0, Ordering::Release);
        VOLT.store(0, Ordering::Release);
    }) {
        pr_err!("chopin-mfg: remove before initialization: {}\n", rc);
    }
}

impl kernel::Module for ChopinMfg {
    fn init(owner: &'static ThisModule) -> Result<Self> {
        unsafe {
            LIVE.init(c"chopin_mfg");
            kernel::error::to_result(DRIVER.register(
                owner.as_ptr(),
                c"chopin-mfg",
                MATCHES.as_ptr(),
                probe,
                Some(remove),
            ))?;
        }
        Ok(Self)
    }
}

impl Drop for ChopinMfg {
    fn drop(&mut self) {
        unsafe { DRIVER.unregister() }
    }
}
