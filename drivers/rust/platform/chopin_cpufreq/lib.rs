// SPDX-License-Identifier: GPL-2.0-only
//! Linux CPUFreq, CPU PM, modem and regulator bindings for MT6893.
#![deny(unsafe_op_in_unsafe_fn)]

#[path = "../../core/chopin_bus/api.rs"]
mod chopin_bus;
mod controls;
#[path = "../../hw/src/cpufreq.rs"]
pub mod cpufreq;
#[path = "../../hw/src/dvfsrc.rs"]
pub mod dvfsrc;
mod efficiency;
mod ffi;
#[path = "../../hw/src/hw_traits.rs"]
pub mod hw_traits;
mod idle;
#[path = "../../kmi/mod.rs"]
mod kmi;
mod modem;
mod opp;
mod pll;
mod rails;
#[path = "../../hw/src/silicon.rs"]
pub mod silicon;
#[path = "../../hw/src/soc_thermal.rs"]
#[allow(dead_code)]
mod soc_thermal;
#[path = "../tuning.rs"]
mod tuning;

use core::{
    ffi::c_void,
    mem, ptr,
    sync::atomic::{AtomicPtr, Ordering},
};
use cpufreq::{A78Sample, Dvfs, PmifBus};
use dvfsrc::Dvfsrc;
use hw_traits::{HwError, HwResult};
use kernel::{bindings as b, prelude::*};
use kmi::{platform as p, sync};
use kmi::{proc::Tree, work::FreezableWork};
use pll::{DelayUs, IrqLock, Window};

module! {
    type: ChopinCpufreq,
    name: "chopin_cpufreq",
    authors: ["Chopin"],
    description: "MT6893 A55/A78/CCI CPU frequency and rail control",
    license: "GPL",
    alias: ["of:N*T*Cxiaomi,chopin-cpu-observe", "of:N*T*Cxiaomi,chopin-cpu-observeC*"],
}

// Linux 6.18 include/linux/cpufreq.h driver flags (BIT macros omitted by bindgen).
// A temporary max under schedutil can change policy->cur without changing
// sg_policy->next_freq. Reapply the first request after limits are lifted.
// __target_index() already filters requests that match policy->cur.
const CPUFREQ_NEED_UPDATE_LIMITS: u16 = 1 << 0;
const CPUFREQ_CONST_LOOPS: u16 = 1 << 1;
const CPUFREQ_HAVE_GOVERNOR_PER_POLICY: u16 = 1 << 3;
const CPUFREQ_NEED_INITIAL_FREQ_CHECK: u16 = 1 << 5;

struct ChopinCpufreq;
static MATCHES: p::Matches<2> = p::Matches::new([c"xiaomi,chopin-cpu-observe", c""]);
static DRIVER: sync::Storage<b::platform_driver> = sync::Storage::zeroed();
static PM_OPS: b::dev_pm_ops = b::dev_pm_ops {
    suspend: Some(suspend),
    resume: Some(resume),
    // SAFETY: all remaining callbacks are optional and left null.
    ..unsafe { mem::zeroed() }
};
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
    efficiency: efficiency::Policy,
    ddr: Dvfsrc<Window>,
    idle: FreezableWork,
    boot_latency: b::pm_qos_request,
    boot_expiry: FreezableWork,
    samples: [A78Sample; 4],
    running: bool,
    controls: [Tree; 3],
}

struct Firmware;
impl hw_traits::Smc for Firmware {
    fn call(&mut self, fid: u32, args: [u64; 7]) -> HwResult<[u64; 4]> {
        let [a, b, c, d, e, f, g] = args.map(|v| v as usize);
        let mut r = b::arm_smccc_res::default();
        // SAFETY: the MT6893 VCOREFS service takes scalar arguments only.
        unsafe { b::__arm_smccc_smc(fid as _, a, b, c, d, e, f, g, &mut r, ptr::null_mut()) };
        Ok([r.a0 as u64, r.a1 as u64, r.a2 as u64, r.a3 as u64])
    }
}

fn status(result: HwResult) -> i32 {
    result.map_or_else(|err| err.to_errno(), |()| 0)
}

// All sleepable users, including exported modem calls, load LIVE inside LOCK.
// Unpublish waits for any in-flight access before devres frees the mappings.
fn with_live<T>(op: impl FnOnce(&mut Controller) -> HwResult<T>) -> HwResult<T> {
    with_domains(|ctl, _| op(ctl))
}
fn with_domains<T>(
    op: impl FnOnce(&mut Controller, &mut Dvfsrc<Window>) -> HwResult<T>,
) -> HwResult<T> {
    // SAFETY: module init initializes LOCK before registering the driver.
    unsafe {
        LOCK.with(|| {
            let state = LIVE.load(Ordering::Acquire);
            if state.is_null() {
                return Err(HwError::NoDev);
            }
            op(&mut (*state).controller, &mut (*state).ddr)
        })
    }
}

unsafe extern "C" fn suspend(_dev: *mut b::device) -> i32 {
    let result = with_domains(|ctl, ddr| {
        // SAFETY: with_domains holds LOCK, and the worker is freezable.
        let policy = unsafe { &mut (*LIVE.load(Ordering::Acquire)).efficiency };
        policy.suspend(ctl)?;
        if let Err(err) = ddr.set_suspended(true) {
            pr_err!("DDR suspend failed {}\n", err.to_errno());
        }
        Ok(())
    });
    match result {
        Ok(()) | Err(HwError::NoDev) => 0,
        Err(err) => err.to_errno(),
    }
}

unsafe extern "C" fn resume(_dev: *mut b::device) -> i32 {
    if let Err(err) = update_ddr(|ddr| {
        // SAFETY: update_ddr pins LIVE under LOCK. Re-sample on CPU0
        // after thaw before considering any new voltage reduction.
        unsafe {
            let s = LIVE.load(Ordering::Acquire);
            (*s).efficiency.resume();
            idle::queue(s);
        }
        ddr.set_suspended(false)
    }) {
        if err != HwError::NoDev {
            pr_err!("DDR resume failed {}\n", err.to_errno());
        }
    }
    0
}

/// Verify the two GPU DA monitors under the PMIF/PWRAP transaction lock.
#[no_mangle]
pub extern "C" fn chopin_cpufreq_verify_gpu(vgpu_uv: u32, vsram_uv: u32) -> i32 {
    status(with_live(|ctl| {
        cpufreq::VgpuRail::verify(&mut ctl.bus, &mut ctl.pmic, vgpu_uv, vsram_uv)
    }))
}

fn request_ddr(opp: i32) -> HwResult {
    update_ddr(|ddr| ddr.request(opp))
}

fn update_ddr(op: impl FnOnce(&mut Dvfsrc<Window>) -> HwResult) -> HwResult {
    with_domains(|_, ddr| {
        op(ddr)?;
        if ddr.pending() {
            // SAFETY: with_domains holds LOCK and pins LIVE.
            unsafe { idle::queue(LIVE.load(Ordering::Acquire)) };
        }
        Ok(())
    })
}

fn with_transition(
    thermal: Option<(cpufreq::Cluster, i32)>,
    op: impl FnOnce(&mut Controller, bool) -> HwResult,
) -> HwResult {
    with_domains(|ctl, ddr| {
        // SAFETY: with_domains holds LOCK through the transition, vote and requeue.
        let s = LIVE.load(Ordering::Acquire);
        let running = unsafe { (*s).running };
        if let Some((c, limit)) = thermal {
            ctl.record_cap(c, limit)?;
        }
        let result = unsafe { (*s).efficiency.before(ctl) }.and_then(|()| op(ctl, running));
        unsafe {
            let rates = ctl.current();
            if let Err(e) = ddr.cpu(running, rates) {
                pr_err!("DDR floor update failed {}\n", e.to_errno());
            }
            if ddr.pending()
                || ctl.pending()
                || (*s).efficiency.track_little(rates[0])
                || rates[1] > cpufreq::BIG[0].khz
                || rates[2] > cpufreq::PRIME[0].khz
            {
                idle::queue(s);
            }
        }
        result
    })
}

unsafe fn unpublish(state: *mut State) {
    // SAFETY: CPUFreq has drained ->get. Stop the independent IRQ callback
    // before allowing Linux to release the devres allocation.
    unsafe {
        LOCK.with(|| {
            modem::set_crystal(true);
            LIVE.store(ptr::null_mut(), Ordering::Release);
            let _ = (*state).ddr.release();
        });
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
        let Some(ddr) = Window::map(dev, 0x1001_2000, 0x1000) else {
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
        (&raw mut (*s).efficiency).write(efficiency::Policy::new());
        (*s).pm_nb.notifier_call = Some(pll::chopin_cpu_pm_notify);
        let d = &mut (*s).driver;
        d.name = *b"chopin\0\0\0\0\0\0\0\0\0\0";
        d.flags = CPUFREQ_NEED_UPDATE_LIMITS
            | CPUFREQ_CONST_LOOPS
            | CPUFREQ_HAVE_GOVERNOR_PER_POLICY
            | CPUFREQ_NEED_INITIAL_FREQ_CHECK;
        d.init = Some(opp::init);
        d.exit = Some(opp::exit);
        d.verify = Some(opp::verify);
        d.get = Some(pll::get);
        d.target_index = Some(opp::target);
        d.register_em = Some(opp::register_em);
        FreezableWork::init(&raw mut (*s).idle, idle::sample);

        // devm_regulator_register can synchronously call VGPU operations.
        if let Err(err) = rails::register(dev, s) {
            return err.to_errno();
        }
        let rc = ffi::cpu_pm_register_notifier(&raw mut (*s).pm_nb);
        if rc != 0 {
            return rc;
        }
        // Serialize singleton ownership before touching shared DVFSRC.
        let init = LOCK.with(|| {
            if !LIVE.load(Ordering::Acquire).is_null() {
                return Err(HwError::Busy);
            }
            let memory = Dvfsrc::start(ddr, &mut Firmware)?;
            (&raw mut (*s).ddr).write(memory);
            modem::set_crystal(cpufreq::ModemPower::crystal_present(
                &mut (*s).controller.pmic,
            ));
            LIVE.store(s, Ordering::Release);
            Ok(())
        });
        if let Err(err) = init {
            ffi::cpu_pm_unregister_notifier(&raw mut (*s).pm_nb);
            return err.to_errno();
        }
        let rc = ffi::cpufreq_register_driver(&raw mut (*s).driver);
        if rc != 0 {
            unpublish(s);
            return rc;
        }
        let controls = match controls::register() {
            Ok(trees) => trees,
            Err(rc) => {
                ffi::cpufreq_unregister_driver(&raw mut (*s).driver);
                unpublish(s);
                return rc;
            }
        };
        let rc = pll::breadcrumbs(dev, true);
        if rc != 0 {
            drop(controls);
            ffi::cpufreq_unregister_driver(&raw mut (*s).driver);
            unpublish(s);
            return rc;
        }
        let rc = chopin_bus::chopin_bus_cpu_register_ops(&opp::OPS);
        if rc != 0 {
            pll::breadcrumbs(dev, false);
            drop(controls);
            ffi::cpufreq_unregister_driver(&raw mut (*s).driver);
            unpublish(s);
            return rc;
        }
        (&raw mut (*s).controls).write(controls);
        LOCK.with(|| {
            (*s).running = true;
            if let Err(e) = (*s).ddr.cpu(true, (*s).controller.current()) {
                pr_err!("DDR handoff failed {}\n", e.to_errno());
            }
            idle::queue(s);
        });
        // Final, non-failing step. QoS notifiers can synchronously wake
        // other CPUs. Never call them under LOCK or mux_lock.
        idle::boot_begin(s);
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
        pll::breadcrumbs(&raw mut (*pd).dev, false);
        ptr::drop_in_place(&raw mut (*state).controls);
        idle::boot_end(state);
        idle::stop(state);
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
            let drv = DRIVER.ptr();
            (*drv).driver.name = c"chopin-cpu".as_ptr();
            (*drv).driver.of_match_table = MATCHES.as_ptr();
            (*drv).driver.pm = &raw const PM_OPS;
            (*drv).probe = Some(probe);
            (*drv).remove = Some(remove);
            kernel::error::to_result(p::__platform_driver_register(drv, owner.as_ptr()))?;
        }
        Ok(Self)
    }
}

impl Drop for ChopinCpufreq {
    fn drop(&mut self) {
        // SAFETY: module init successfully registered this driver.
        unsafe { p::platform_driver_unregister(DRIVER.ptr()) };
    }
}
