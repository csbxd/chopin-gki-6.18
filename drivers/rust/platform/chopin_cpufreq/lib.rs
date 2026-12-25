// SPDX-License-Identifier: GPL-2.0-only
//! Linux CPUFreq, CPU PM, modem and regulator bindings for MT6893.
#![deny(unsafe_op_in_unsafe_fn)]

#[path = "../../core/chopin_bus/api.rs"]
mod chopin_bus;
#[path = "../../hw/src/cpufreq.rs"]
pub mod cpufreq;
mod ffi;
#[path = "../../hw/src/hw_traits.rs"]
pub mod hw_traits;
#[path = "../../kmi/mod.rs"]
mod kmi;
mod modem;
mod opp;
mod pll;
mod rails;

use core::{
    ffi::c_void,
    mem, ptr,
    sync::atomic::{AtomicPtr, Ordering},
};
use cpufreq::{Dvfs, PmifBus};
use hw_traits::{HwError, HwResult};
use kernel::{bindings as b, prelude::*};
use kmi::{platform as p, sync};
use pll::{DelayUs, IrqLock, Window};

module! {
    type: ChopinCpufreq,
    name: "chopin_cpufreq",
    authors: ["Chopin"],
    description: "MT6893 A55/A78/CCI CPU frequency and rail control",
    license: "GPL",
    alias: ["of:N*T*Cxiaomi,chopin-cpu-observe", "of:N*T*Cxiaomi,chopin-cpu-observeC*"],
}

struct ChopinCpufreq;
static MATCHES: p::Matches<2> = p::Matches::new([c"xiaomi,chopin-cpu-observe", c""]);
static DRIVER: p::PlatformDriver = p::PlatformDriver::new();
static LOCK: sync::Mutex = sync::Mutex::new();
static LIVE: AtomicPtr<State> = AtomicPtr::new(ptr::null_mut());
type Controller = Dvfs<Window, DelayUs, IrqLock, Window, rails::Pmic>;

// Pinned devres allocation. Only borrow `controller` mutably under LOCK.
// CPU_PM and ->get use independent mapping handles and only take mux_lock.
struct State {
    driver: b::cpufreq_driver,
    pm_nb: b::notifier_block,
    mux_lock: b::raw_spinlock_t,
    pll: Window,
    mux: Window,
    controller: Controller,
}

fn status(result: HwResult) -> i32 {
    result.map_or_else(|err| err.to_errno(), |()| 0)
}

// All sleepable users, including exported modem calls, load LIVE inside LOCK.
// Unpublish waits for any in-flight access before devres frees the mappings.
fn with_live<T>(op: impl FnOnce(&mut Controller) -> HwResult<T>) -> HwResult<T> {
    // SAFETY: module init initializes LOCK before registering the driver.
    unsafe {
        LOCK.with(|| {
            let state = LIVE.load(Ordering::Acquire);
            if state.is_null() {
                return Err(HwError::NoDev);
            }
            op(&mut (*state).controller)
        })
    }
}

unsafe fn unpublish(state: *mut State) {
    // SAFETY: CPUFreq has drained ->get. Stop the independent IRQ callback
    // before allowing Linux to release the devres allocation.
    unsafe {
        LOCK.with(|| LIVE.store(ptr::null_mut(), Ordering::Release));
        let rc = ffi::cpu_pm_unregister_notifier(&raw mut (*state).pm_nb);
        if rc != 0 {
            pr_err!("CPU PM unregister failed: {}\n", rc);
        }
    }
}

unsafe extern "C" fn probe(pd: *mut b::platform_device) -> i32 {
    // SAFETY: probe owns the devres allocation until callback registration.
    // Initialize the spinlock in place; the controller keeps its address.
    unsafe {
        let dev = &raw mut (*pd).dev;
        let s = p::devm_kzalloc(dev, mem::size_of::<State>(), b::GFP_KERNEL).cast::<State>();
        if s.is_null() {
            return -(b::ENOMEM as i32);
        }
        let Some(pll) = Window::map(dev, 0x1000_c000, 0xe00) else {
            return -(b::ENOMEM as i32);
        };
        let Some(mux) = Window::map(dev, 0x0c53_a000, 0x1000) else {
            return -(b::ENOMEM as i32);
        };
        let Some(pmif) = Window::map(dev, 0x1002_7000, 0xe00) else {
            return -(b::ENOMEM as i32);
        };
        let pmic = match rails::Pmic::get(dev) {
            Ok(map) => map,
            Err(err) => return err.to_errno(),
        };
        (*s).pll = pll;
        (*s).mux = mux;
        ffi::chopin_cpufreq_spin_init(&raw mut (*s).mux_lock);
        let bus = PmifBus::new(pmif, DelayUs);
        let controller = match Controller::probe(pll::bank(s), bus, pmic) {
            Ok(controller) => controller,
            Err(err) if cpufreq::transient(err) => return -(b::EPROBE_DEFER as i32),
            Err(err) => {
                pr_err!("boot clock/PMIC snapshot failed: {}\n", err.to_errno());
                return err.to_errno();
            }
        };
        let [little, big, prime] = controller.current();
        (&raw mut (*s).controller).write(controller);
        (*s).pm_nb.notifier_call = Some(pll::chopin_cpu_pm_notify);
        let d = &mut (*s).driver;
        d.name = *b"chopin\0\0\0\0\0\0\0\0\0\0";
        d.flags = 0x1 | 0x2 | 0x8;
        d.init = Some(opp::init);
        d.verify = Some(opp::verify);
        d.get = Some(pll::get);
        d.target_index = Some(opp::target);

        // devm_regulator_register can synchronously call VGPU operations.
        if let Err(err) = rails::register(dev, s) {
            return err.to_errno();
        }
        let rc = ffi::cpu_pm_register_notifier(&raw mut (*s).pm_nb);
        if rc != 0 {
            return rc;
        }
        if LIVE
            .compare_exchange(ptr::null_mut(), s, Ordering::AcqRel, Ordering::Acquire)
            .is_err()
        {
            ffi::cpu_pm_unregister_notifier(&raw mut (*s).pm_nb);
            return -(b::EBUSY as i32);
        }
        let rc = ffi::cpufreq_register_driver(&raw mut (*s).driver);
        if rc != 0 {
            unpublish(s);
            return rc;
        }
        let rc = chopin_bus::chopin_bus_cpu_register_ops(&opp::OPS);
        if rc != 0 {
            ffi::cpufreq_unregister_driver(&raw mut (*s).driver);
            unpublish(s);
            return rc;
        }
        p::platform_set_drvdata(pd, s.cast::<c_void>());
        pr_info!(
            "MT6893 boot kHz: little={} big={} prime={}; PP/SP and modem defaults verified\n",
            little,
            big,
            prime
        );
        0
    }
}

unsafe extern "C" fn remove(pd: *mut b::platform_device) {
    // SAFETY: the service drains synchronous cap calls first. No driver mutex
    // is held while unregistering CPUFreq or the CPU PM notifier.
    unsafe {
        let state = p::platform_get_drvdata(pd).cast::<State>();
        let rc = chopin_bus::chopin_bus_cpu_unregister_ops(&opp::OPS);
        if rc != 0 {
            pr_err!("CPU bus unregister failed: {}\n", rc);
        }
        ffi::cpufreq_unregister_driver(&raw mut (*state).driver);
        unpublish(state);
    }
}

impl kernel::Module for ChopinCpufreq {
    fn init(owner: &'static ThisModule) -> Result<Self> {
        // SAFETY: initialize once, before any synchronous platform probe.
        unsafe {
            LOCK.init(c"chopin_cpufreq");
            rails::init(owner);
            kernel::error::to_result(DRIVER.register(
                owner.as_ptr(),
                c"chopin-cpu",
                MATCHES.as_ptr(),
                probe,
                Some(remove),
            ))?;
        }
        Ok(Self)
    }
}

impl Drop for ChopinCpufreq {
    fn drop(&mut self) {
        // SAFETY: module init successfully registered this driver.
        unsafe { DRIVER.unregister() };
    }
}
