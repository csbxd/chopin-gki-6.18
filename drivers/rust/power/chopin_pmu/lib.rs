// SPDX-License-Identifier: GPL-2.0-only
//! Chopin MT6360 PMU, charger, K10A direct charging and dual flashlight.
#![deny(unsafe_op_in_unsafe_fn)]
#[path = "../../hw/src/hw_traits.rs"]
pub mod hw_traits;
#[path = "../../hw/src/pmu.rs"]
#[doc(hidden)]
pub mod pmu;

mod adapter;
#[path = "../../core/chopin_bus/api.rs"]
mod bus;
mod charger;
#[path = "../chopin_cp/api.rs"]
mod cp;
#[doc(hidden)]
pub mod flash;
#[path = "../chopin_gauge/api.rs"]
mod gauge;
#[path = "../../kmi/mod.rs"]
mod kmi;
#[path = "../chopin_pd/api.rs"]
mod pd;
#[path = "../../hw/src/soc_thermal.rs"]
mod soc_thermal;

mod supply;

type Hardware = pmu::Hardware<charger::Bus>;
type Engine = pmu::Engine<charger::Linux>;
use core::{
    ffi::{c_char, c_void, CStr},
    ptr,
    sync::atomic::{AtomicBool, Ordering},
};
use gauge::chopin_gauge_snapshot as Battery;
use kernel::{bindings as b, error, prelude::*};
use kmi::{
    i2c::*,
    power_supply::*,
    sync::{Mutex, Storage},
    work,
};
use pd::chopin_tcpm_pd_info as Info;

const THERMAL_98C: bool = kmi::thermal_mode::THERMAL_98C;

module! {
    type: ChopinPmu,
    name: "chopin_pmu",
    authors: ["Chopin"],
    description: "MT6360 charger, dual FLED and Xiaomi K10A PPS policy",
    license: "GPL",
    alias: ["of:N*T*Cxiaomi,chopin-mt6360-observe","of:N*T*Cxiaomi,chopin-mt6360-observeC*",
            "of:N*T*Cxm,xmusb350-charger","of:N*T*Cxm,xmusb350-chargerC*"],
}

type Io<T = ()> = core::result::Result<T, i32>;
const ENODEV: i32 = -(b::ENODEV as i32);
const EINVAL: i32 = -(b::EINVAL as i32);

const EBUSY: i32 = -(b::EBUSY as i32);

#[allow(improper_ctypes)]
unsafe extern "C" {
    // The gauge api.rs shares the snapshot layout; prototypes are in chopin_gauge.h.
    fn chopin_gauge_get_snapshot(out: *mut Battery) -> i32;
    fn chopin_gauge_get_pps_snapshot(out: *mut Battery) -> i32;
    fn chopin_gauge_set_charging_state(on: bool) -> i32;
    fn chopin_gauge_set_fastcharge_mode(enable: bool) -> i32;
    fn ktime_get_boot_fast_ns() -> u64;
    fn scnprintf(buf: *mut c_char, size: usize, fmt: *const c_char, ...) -> i32;
}
fn check(rc: i32) -> Io {
    if rc < 0 {
        Err(rc)
    } else {
        Ok(())
    }
}
fn errno(r: Io) -> i32 {
    r.err().unwrap_or(0)
}
fn checked<T>(p: *mut T) -> Io<*mut T> {
    if p.is_null() {
        Err(ENODEV)
    } else if p as usize >= (-(b::MAX_ERRNO as isize)) as usize {
        Err(p as i32)
    } else {
        Ok(p)
    }
}
fn now() -> u64 {
    unsafe { ktime_get_boot_fast_ns() / 1_000_000 }
}
fn sleep(us: usize) {
    unsafe { b::usleep_range_state(us, us.saturating_add(100), b::TASK_UNINTERRUPTIBLE) }
}
fn session() -> u32 {
    unsafe { pd::chopin_tcpm_session() }
}
fn info() -> pmu::Info {
    let mut i = Info::default();
    if unsafe { pd::chopin_tcpm_get_info(&mut i) } == 0 && i.session_seq == session() {
        pmu::Info {
            attached: i.attached,
            pd_ready: i.pd_ready,
            is_sink: i.is_sink,
            uvdm_connected: i.uvdm_connected,
            nr_source_caps: i.nr_source_caps,
            source_caps: i.source_caps,
            partner_vid: i.partner_vid,
            partner_pid: i.partner_pid,
            session_seq: i.session_seq,
        }
    } else {
        pmu::Info::default()
    }
}
fn battery() -> Io<pmu::Battery> {
    read_battery(false)
}

fn read_battery(pps: bool) -> Io<pmu::Battery> {
    let mut g = Battery::default();
    check(unsafe {
        if pps {
            chopin_gauge_get_pps_snapshot(&mut g)
        } else {
            chopin_gauge_get_snapshot(&mut g)
        }
    })?;
    if g.ready && g.voltage_mv > 0 {
        Ok(pmu::Battery {
            authenticated: g.authenticated,
            voltage_mv: g.voltage_mv,
            current_ma: g.current_ma,
            temperature_decic: g.temperature_decic,
            capacity: g.capacity,
            cycle_count: g.cycle_count,
        })
    } else {
        Err(ENODEV)
    }
}

static DRIVER: Storage<i2c_driver> = Storage::zeroed();
static MATCHES: kmi::platform::Matches<3> =
    kmi::platform::Matches::new([c"xiaomi,chopin-mt6360-observe", c"xm,xmusb350-charger", c""]);
static CLAIMED: AtomicBool = AtomicBool::new(false);
static HW: Storage<Hardware> = Storage::zeroed();
static LOCK: Mutex = Mutex::new();
static TX: Mutex = Mutex::new();
static ENGINE: Storage<Engine> = Storage::zeroed();
static POLL: Storage<work::FreezableWork> = Storage::zeroed();
static PD_NAME: Storage<[c_char; 64]> = Storage::zeroed();

// Only the serialized policy worker and adapter sysfs take TX. Lock order:
// TX -> PD -> LOCK (synchronous callback) or TX -> LOCK. No PD transaction
// under LOCK. Each physical action after a transaction revalidates the session.
fn hw<T>(f: impl FnOnce(&mut Hardware) -> T) -> T {
    // SAFETY: storage is pinned for module lifetime; all access is serialized.
    unsafe { LOCK.with(|| f(&mut *HW.ptr())) }
}
fn transaction<T>(f: impl FnOnce(&mut Engine) -> Io<T>) -> Io<T> {
    unsafe {
        TX.with(|| {
            if !hw(|h| h.live && !h.bus.suspended) {
                return Err(ENODEV);
            }
            (*ENGINE.ptr()).transaction(f)
        })
    }
}
fn queue(dw: &'static Storage<work::FreezableWork>, ms: u32) {
    unsafe {
        work::FreezableWork::schedule(dw.ptr(), b::__msecs_to_jiffies(ms));
    }
}
fn kick() {
    hw(|h| {
        if h.live {
            queue(&POLL, 0)
        }
    });
}

unsafe extern "C" fn set_vbus(source: bool, sink: bool) -> i32 {
    hw(|h| {
        let result = h.role(source, sink);
        if h.live {
            queue(&POLL, 0);
        }
        errno(result)
    })
}
// DDK selects the lab source at analysis time. No trace state in release.
kmi::profile::select_profile! {
    lab {
        fn tick(e: &mut Engine) -> Io<u32> {
            // The transaction mutex serializes all policy ticks.
            static LAST: Storage<(bool, bool, bool, i32)> = Storage::zeroed();
            let result = e.tick();
            let (active, running, dual) = e.pps_state();
            let rc = result.err().unwrap_or(0);
            let state = (active, running, dual, rc);
            if unsafe { LAST.ptr().replace(state) } != state {
                pr_info!("67W pps seq={} active={} running={} dual={} rc={}\n",
                    e.seq, active, running, dual, rc);
            }
            result
        }
    }
    release {
        fn tick(e: &mut Engine) -> Io<u32> {
            e.tick()
        }
    }
}

unsafe extern "C" fn poll(_: *mut b::work_struct) {
    let delay = transaction(|e| {
        supply::attach_battery();
        let result = tick(e);
        supply::notify();
        result
    })
    .unwrap_or(500);
    hw(|h| {
        if h.live {
            // Don't overwrite an immediate requeue from a role/thermal change.
            unsafe {
                work::FreezableWork::queue(POLL.ptr(), b::__msecs_to_jiffies(delay));
            }
        }
    });
}

fn bind(client: *mut i2c_client) -> Io {
    let dev = unsafe { &raw mut (*client).dev };
    hw(|h| {
        h.bus.client = client;
        h.bus.suspended = false;
        h.init()
    })?;
    unsafe {
        scnprintf(
            PD_NAME.ptr().cast(),
            64,
            c"tcpm-source-psy-%s".as_ptr(),
            (*dev).kobj.name,
        );
        TX.with(|| ENGINE.ptr().write(Engine::default()));
        check(pd::chopin_pd_register(client, Some(set_vbus)))?;
    }
    hw(|h| h.registered = true);
    supply::register(dev)?;
    flash::register(dev)?;
    hw(|h| {
        h.live = true;
        queue(&POLL, 0);
    });
    Ok(())
}
unsafe extern "C" fn probe(client: *mut i2c_client) -> i32 {
    // Optional stock I2C0 APSD companion. No bus scan or dummy address.
    if unsafe { (*client).addr } == pmu::XM {
        if unsafe {
            b::of_device_is_compatible((*client).dev.of_node, c"xm,xmusb350-charger".as_ptr())
        } == 0
        {
            return ENODEV;
        }
        return errno(hw(|h| {
            if !h.bus.xm.is_null() {
                return Err(EBUSY);
            }
            h.bus.xm = client;
            h.bus.xm_suspended = false;
            let result = h.bind_xm();
            if result.is_err() {
                h.bus.xm = ptr::null_mut();
            }
            result
        }));
    }
    if unsafe { (*client).addr } != pmu::PMU {
        return ENODEV;
    }
    if CLAIMED.swap(true, Ordering::AcqRel) {
        return EBUSY;
    }
    if let Err(e) = bind(client) {
        pr_warn!(
            "chopin_pmu: bind 0x{:x} returned {}\n",
            u32::from(pmu::PMU),
            e
        );
        unbind(false);
        return e;
    }
    0
}
fn unbind(shutdown: bool) {
    let registered = hw(|h| {
        h.live = false;
        h.closing = true;
        h.registered
    });
    unsafe {
        work::FreezableWork::drain(POLL.ptr());
        work::FreezableWork::drain(flash::TIMEOUT.ptr());
        // Drain in-flight sysfs transactions. set_vbus stays usable for detach.
        TX.with(|| {
            hw(|h| {
                if h.initialized {
                    if h.off().is_err() {
                        pr_err!("PMU power path disable failed\n");
                    }
                    if h.dark().is_err() {
                        pr_err!("FLED disable failed\n");
                    }
                }
            });
        });
        if shutdown {
            // Keep PMU interfaces registered regardless of gauge shutdown order.
            if registered {
                pd::chopin_pd_shutdown();
            }
        } else {
            flash::unregister();
            supply::unregister();
            if registered {
                pd::chopin_pd_unregister();
            }
        }
    }
    hw(|h| {
        h.bus.client = ptr::null_mut();
        h.initialized = false;
        h.registered = false;
    });
    CLAIMED.store(false, Ordering::Release);
}
unsafe fn retire(c: *mut i2c_client, shutdown: bool) {
    if unsafe { (*c).addr } == pmu::XM {
        hw(|h| {
            if h.bus.xm == c {
                h.unbind_xm();
                h.bus.xm = ptr::null_mut();
            }
        });
    } else {
        unbind(shutdown)
    }
}
unsafe extern "C" fn remove(c: *mut i2c_client) {
    unsafe { retire(c, false) }
}
unsafe extern "C" fn shutdown(c: *mut i2c_client) {
    unsafe { retire(c, true) }
}

// The 0x34 client owns the IRQ requested by PD. Its worker is freezable,
// but the threaded handler runs independently. Synchronize outside LOCK:
// the handler may be waiting for set_vbus. Leave irq_set_irq_wake intact.
// IRQ disable depth nests with the TCPC fault-recovery mask.
struct ClientPower {
    addr: u16,
    irq: u32,
}
impl ClientPower {
    unsafe fn from_device(dev: *mut b::device) -> Self {
        // SAFETY: driver PM callbacks receive the embedded i2c_client.dev.
        unsafe {
            let c = kernel::container_of!(dev, i2c_client, dev);
            Self {
                addr: (*c).addr,
                irq: (*c).irq as u32,
            }
        }
    }
}
impl pmu::ClientPower for ClientPower {
    fn irq_enabled(&self, on: bool) {
        unsafe {
            if on {
                kmi::irq::enable_irq(self.irq)
            } else {
                kmi::irq::disable_irq(self.irq)
            }
        }
    }
    fn block_bus(&self, blocked: bool) {
        hw(|h| {
            if self.addr == pmu::XM {
                h.bus.xm_suspended = blocked
            } else {
                h.bus.suspended = blocked
            }
        });
    }
    fn poll_now(&self) {
        kick()
    }
}
unsafe extern "C" fn suspend(dev: *mut b::device) -> i32 {
    let client = unsafe { ClientPower::from_device(dev) };
    pmu::suspend(&client, client.addr);
    0
}
unsafe extern "C" fn resume(dev: *mut b::device) -> i32 {
    let client = unsafe { ClientPower::from_device(dev) };
    pmu::resume(&client, client.addr);
    0
}
static PM: b::dev_pm_ops = b::dev_pm_ops {
    suspend: Some(suspend),
    resume: Some(resume),
    freeze: Some(suspend),
    thaw: Some(resume),
    poweroff: Some(suspend),
    restore: Some(resume),
    ..unsafe { core::mem::zeroed() }
};
struct ChopinPmu;
impl kernel::Module for ChopinPmu {
    fn init(owner: &'static ThisModule) -> Result<Self> {
        unsafe {
            LOCK.init(c"chopin_pmu");
            TX.init(c"chopin_pmu_transactions");
            HW.ptr().write(Hardware::default());
            work::FreezableWork::init(POLL.ptr(), poll);
            flash::init(owner.as_ptr());
            let d = DRIVER.ptr();
            (*d).probe = Some(probe);
            (*d).remove = Some(remove);
            (*d).shutdown = Some(shutdown);
            (*d).driver.pm = &PM;
            (*d).driver.name = c"chopin_pmu".as_ptr();
            (*d).driver.of_match_table = MATCHES.as_ptr();
            error::to_result(i2c_register_driver(owner.as_ptr(), d))?;
        }
        Ok(Self)
    }
}
impl Drop for ChopinPmu {
    fn drop(&mut self) {
        unsafe { i2c_del_driver(DRIVER.ptr()) }
    }
}
