// SPDX-License-Identifier: GPL-2.0-only
//! Xiaomi Chopin BQ27Z561 fuel gauge.
#![deny(unsafe_op_in_unsafe_fn)]

mod api;
mod auth;
mod bq27z561;
#[path = "../../hw/src/gauge.rs"]
pub mod gauge;
#[path = "../../hw/src/hw_traits.rs"]
pub mod hw_traits;
#[path = "../../kmi/mod.rs"]
mod kmi;
mod psy;

use bq27z561::{Client, Sleep};
use core::{
    ffi::{c_char, CStr},
    ptr,
    sync::atomic::{AtomicBool, Ordering},
};
use gauge::{Gauge, ADDR};
use kernel::{bindings as b, error, prelude::*};
use kmi::{
    i2c::{self, i2c_client, i2c_driver},
    platform,
    power_supply::*,
    sync::{Mutex, Storage},
    work::FreezableWork,
};

module! {
    type: ChopinGauge,
    name: "chopin_gauge",
    authors: ["Chopin"],
    description: "Chopin BQ27Z561 fuel gauge",
    license: "GPL",
    alias: ["of:N*T*Cti,bq27z561", "of:N*T*Cti,bq27z561C*"],
}
struct ChopinGauge;
static DRIVER: Storage<i2c_driver> = Storage::zeroed();
static LIFE: Mutex = Mutex::new();
static DATA: Mutex = Mutex::new();
static LIVE: Storage<*mut State> = Storage::zeroed();
static READY: AtomicBool = AtomicBool::new(false);
static MATCHES: platform::Matches<5> = platform::Matches::new([
    c"ti,bq27z561",
    c"ti,bq28z610",
    c"ti,bq27z561_i2c0",
    c"ti,bq27z561_i2c9",
    c"",
]);

struct Data {
    bus: Client,
    gauge: Gauge,
    design_uah: i32,
    pack: gauge::Pack,
}

// Pinned by devres until sysfs, both power supplies and work have drained.
struct State {
    refresh: FreezableWork,
    battery: *mut power_supply,
    bms: *mut power_supply,
    data: Data,
}

// SAFETY: a registered callback or LIFE must pin state throughout this call.
// Borrow only data, never the work item that Linux mutates concurrently.
unsafe fn with_data<R>(state: *mut State, f: impl FnOnce(&mut Data) -> R) -> R {
    unsafe { DATA.with(|| f(&mut (*state).data)) }
}

// Lock order is LIFE then DATA. Teardown unpublishes before draining work
// and unregistering the supplies, neither of which runs with a mutex held.
fn with_live<R>(absent: R, f: impl FnOnce(&mut Data) -> R) -> R {
    unsafe {
        LIFE.with(|| {
            let state = LIVE.ptr().read();
            if state.is_null() {
                absent
            } else {
                with_data(state, f)
            }
        })
    }
}

fn now_ms() -> u64 {
    unsafe { b::ktime_get_boottime() as u64 / 1_000_000 }
}

unsafe extern "C" fn refresh(work: *mut b::work_struct) {
    unsafe {
        let state = kernel::container_of!(work, State, refresh.delayed.work);
        LIFE.with(|| {
            if LIVE.ptr().read() != state {
                return;
            }
            let changed = with_data(state, |data| {
                let changed = data.gauge.refresh(&mut data.bus, &mut Sleep, now_ms());
                READY.store(data.gauge.ready, Ordering::Release);
                changed
            });
            if changed {
                power_supply_changed((*state).battery);
                power_supply_changed((*state).bms);
            }
            FreezableWork::queue(&raw mut (*state).refresh, b::__msecs_to_jiffies(10_000));
        });
    }
}

unsafe extern "C" fn show(
    dev: *mut b::device,
    attr: *mut b::device_attribute,
    buf: *mut c_char,
) -> isize {
    unsafe {
        let state = b::dev_get_drvdata(dev).cast::<State>();
        let key = kmi::ffi::c_bytes((*attr).attr.name);
        with_data(state, |data| {
            let r = &data.gauge.reading;
            let value = match key {
                b"raw_soc" => r.raw_soc,
                b"soc_decimal" => r.display_decimal(&mut data.bus),
                b"soc_decimal_rate" => r.display_decimal_rate(&mut data.bus),
                b"shutdown_delay" => i32::from(r.shutdown_delay),
                b"Qmax" => r.qmax_mah,
                b"fcc" => r.full_charge_capacity_mah,
                b"rm" => r.remaining_capacity_mah,
                b"soh" => r.soh,
                b"authentic" => i32::from(r.authentic),
                b"fastcharge_mode" => i32::from(r.fastcharge),
                _ => return -(b::EINVAL as isize),
            };
            b::sysfs_emit(buf, c"%d\n".as_ptr(), value) as isize
        })
    }
}

static ATTRS: Storage<[b::device_attribute; 11]> = Storage::zeroed();
static ATTR_PTRS: Storage<[*mut b::attribute; 12]> = Storage::zeroed();
static GROUP: Storage<b::attribute_group> = Storage::zeroed();

unsafe fn init_attrs() {
    let names = [
        c"raw_soc",
        c"soc_decimal",
        c"soc_decimal_rate",
        c"shutdown_delay",
        c"Qmax",
        c"fcc",
        c"rm",
        c"soh",
        c"fastcharge_mode",
        c"authentic",
        c"verify_digest",
    ];
    unsafe {
        let attrs = ATTRS.ptr().cast::<b::device_attribute>();
        let pointers = ATTR_PTRS.ptr().cast::<*mut b::attribute>();
        for (i, name) in names.iter().enumerate() {
            let entry = attrs.add(i);
            (*entry).attr.name = name.as_ptr();
            (*entry).show = Some(if *name == c"verify_digest" {
                auth::show
            } else {
                show
            });
            (*entry).store = match kmi::ffi::c_bytes(name.as_ptr()) {
                b"authentic" => Some(auth::verdict),
                b"verify_digest" => Some(auth::challenge),
                _ => None,
            };
            (*entry).attr.mode = if (*entry).store.is_some() {
                0o660
            } else {
                0o444
            };
            *pointers.add(i) = &raw mut (*entry).attr;
        }
        *pointers.add(names.len()) = ptr::null_mut();
        (*GROUP.ptr()).attrs = pointers;
    }
}
#[allow(improper_ctypes)]
unsafe extern "C" {
    fn power_supply_register(
        parent: *mut b::device,
        desc: *const power_supply_desc,
        cfg: *const power_supply_config,
    ) -> *mut power_supply;
    fn power_supply_unregister(p: *mut power_supply);
    fn of_find_node_opts_by_path(
        path: *const c_char,
        opts: *mut *const c_char,
    ) -> *mut b::device_node;
}

fn parent<T>(path: &CStr, fallback: *mut b::device, f: impl FnOnce(*mut b::device) -> T) -> T {
    // CONFIG_OF_DYNAMIC=n. Only of_find_device_by_node takes a device ref.
    unsafe {
        let np = of_find_node_opts_by_path(path.as_ptr(), ptr::null_mut());
        if np.is_null() {
            return f(fallback);
        }
        let pd = kmi::ffi::of_find_device_by_node(np);
        if pd.is_null() {
            return f(fallback);
        }
        let dev = &raw mut (*pd).dev;
        let out = f(dev);
        b::put_device(dev);
        out
    }
}

unsafe extern "C" fn probe(client: *mut i2c_client) -> i32 {
    // SAFETY: the I²C core pins the client. The managed BMS and attribute
    // group are released before state. The platform battery is ours to drop.
    unsafe {
        if (*client).addr != ADDR {
            return -(b::ENODEV as i32);
        }
        let dev = &raw mut (*client).dev;
        let state = platform::devm_kzalloc(dev, core::mem::size_of::<State>(), b::GFP_KERNEL)
            .cast::<State>();
        if state.is_null() {
            return -(b::ENOMEM as i32);
        }
        let node = (*dev).of_node;
        let mut design = 5_000_000;
        let mut recharge = 0;
        let mut gauge = Gauge::default();
        gauge.shutdown_delay_enabled =
            node.is_null() || b::of_property_read_bool(node, c"bq,shutdown-delay-enable".as_ptr());
        if !node.is_null() {
            let _ =
                kmi::of::of_property_read_u32(node, c"bq,recharge-voltage".as_ptr(), &mut recharge);
            let _ =
                kmi::of::of_property_read_u32(node, c"bq,charge-full-design".as_ptr(), &mut design);
        }
        let mut bus = Client(client);
        let pack = gauge::Pack::read(&mut bus, &mut Sleep, recharge);
        gauge.refresh(&mut bus, &mut Sleep, now_ms());
        state.write(State {
            refresh: core::mem::zeroed(),
            battery: ptr::null_mut(),
            bms: ptr::null_mut(),
            data: Data {
                bus,
                gauge,
                design_uah: design as i32,
                pack,
            },
        });
        FreezableWork::init(&raw mut (*state).refresh, refresh);
        i2c::i2c_set_clientdata(client, state.cast());
        let mut cfg = power_supply_config {
            fwnode: ptr::null_mut(),
            drv_data: state.cast(),
            attr_grp: psy::groups(false),
            supplied_to: ptr::null_mut(),
            num_supplicants: 0,
            no_wakeup_source: false,
            __kabi_reserved1: 0,
        };
        // Keep /devices/platform/battery/power_supply/battery for SELinux.
        // The PMU attaches input_suspend and ChargingControl to this supply.
        let battery = parent(c"/battery", dev, |p| {
            power_supply_register(p, psy::DESC.ptr(), &cfg)
        });
        if let Err(e) = error::from_err_ptr(battery) {
            return e.to_errno();
        }
        (*state).battery = battery;
        cfg.attr_grp = psy::groups(true);
        let bms = devm_power_supply_register(dev, psy::BMS_DESC.ptr(), &cfg);
        if let Err(e) = error::from_err_ptr(bms) {
            power_supply_unregister(battery);
            return e.to_errno();
        }
        (*state).bms = bms;
        let rc = b::devm_device_add_group(dev, GROUP.ptr());
        if rc < 0 {
            power_supply_unregister(battery);
            return rc;
        }
        LIFE.with(|| {
            LIVE.ptr().write(state);
            READY.store(with_data(state, |d| d.gauge.ready), Ordering::Release);
            FreezableWork::queue(&raw mut (*state).refresh, b::__msecs_to_jiffies(10_000));
        });
        0
    }
}

unsafe fn quiesce(client: *mut i2c_client) -> *mut State {
    unsafe {
        let state = i2c::i2c_get_clientdata(client).cast::<State>();
        if state.is_null() {
            return state;
        }
        LIFE.with(|| {
            if LIVE.ptr().read() == state {
                LIVE.ptr().write(ptr::null_mut());
                READY.store(false, Ordering::Release);
            }
        });
        FreezableWork::drain(&raw mut (*state).refresh);
        state
    }
}

unsafe extern "C" fn shutdown(client: *mut i2c_client) {
    // The PMU may still hold the battery reference and its sysfs group.
    unsafe { quiesce(client) };
}

unsafe extern "C" fn remove(client: *mut i2c_client) {
    unsafe {
        let state = quiesce(client);
        if state.is_null() {
            return;
        }
        let battery = ptr::replace(&raw mut (*state).battery, ptr::null_mut());
        if !battery.is_null() {
            power_supply_unregister(battery);
        }
    }
}

const ENODEV: i32 = -(b::ENODEV as i32);

#[no_mangle]
pub(crate) unsafe extern "C" fn chopin_gauge_get_snapshot(
    out: *mut api::chopin_gauge_snapshot,
) -> i32 {
    unsafe { snapshot(out, false) }
}

#[no_mangle]
pub(crate) unsafe extern "C" fn chopin_gauge_get_pps_snapshot(
    out: *mut api::chopin_gauge_snapshot,
) -> i32 {
    unsafe { snapshot(out, true) }
}

// SAFETY: both entry points require one writable snapshot. The same LIFE
// and DATA locks serialize the short feedback read with gauge refreshes.
unsafe fn snapshot(out: *mut api::chopin_gauge_snapshot, fresh: bool) -> i32 {
    if out.is_null() {
        return -(b::EINVAL as i32);
    }
    with_live(ENODEV, |data| {
        let r = if fresh {
            match data.gauge.pps_reading(&mut data.bus) {
                Ok(sample) => sample,
                Err(e) => return e.to_errno(),
            }
        } else {
            data.gauge.reading
        };
        unsafe {
            out.write(api::chopin_gauge_snapshot {
                ready: data.gauge.ready,
                authenticated: r.authentic,
                charging: data.gauge.charging,
                fastcharge_mode: r.fastcharge,
                voltage_mv: r.voltage_mv,
                current_ma: r.current.to_psy_ma(),
                temperature_decic: r.temperature_decic,
                capacity: r.charge_capacity(),
                raw_soc: r.raw_soc,
                full_charge_capacity_mah: r.full_charge_capacity_mah,
                remaining_capacity_mah: r.remaining_capacity_mah,
                cycle_count: r.cycle_count,
                soh: r.soh,
            })
        };
        0
    })
}

#[no_mangle]
pub(crate) extern "C" fn chopin_gauge_is_ready() -> bool {
    READY.load(Ordering::Acquire)
}

#[no_mangle]
pub(crate) extern "C" fn chopin_battery_authenticated() -> bool {
    with_live(false, |data| data.gauge.reading.authentic)
}

#[no_mangle]
pub(crate) unsafe extern "C" fn chopin_battery_sample(
    mv: *mut i32,
    ma: *mut i32,
    soc: *mut i32,
    temp: *mut i32,
) -> i32 {
    if mv.is_null() || ma.is_null() || soc.is_null() || temp.is_null() {
        return -(b::EINVAL as i32);
    }
    with_live(ENODEV, |data| {
        if !data.gauge.ready {
            return -(b::EAGAIN as i32);
        }
        let r = &data.gauge.reading;
        unsafe {
            mv.write(r.voltage_mv);
            ma.write(r.current.to_psy_ma());
            soc.write(r.capacity);
            temp.write(r.temperature_decic);
        }
        0
    })
}

#[no_mangle]
pub(crate) extern "C" fn chopin_gauge_set_fastcharge_mode(enable: bool) -> i32 {
    with_live(ENODEV, |data| {
        data.gauge
            .set_fastcharge(&mut data.bus, enable)
            .map_or_else(|e| e.to_errno(), |()| 0)
    })
}

#[no_mangle]
pub(crate) extern "C" fn chopin_gauge_set_charging_state(charging: bool) -> i32 {
    with_live(ENODEV, |data| {
        data.gauge.charging = charging;
        0
    })
}

impl kernel::Module for ChopinGauge {
    fn init(owner: &'static ThisModule) -> Result<Self> {
        unsafe {
            LIFE.init(c"chopin_gauge_life");
            DATA.init(c"chopin_gauge_data");
            psy::init_desc();
            init_attrs();
            let d = DRIVER.ptr();
            (*d).probe = Some(probe);
            (*d).remove = Some(remove);
            (*d).shutdown = Some(shutdown);
            (*d).driver.name = c"chopin_gauge".as_ptr();
            (*d).driver.of_match_table = MATCHES.as_ptr();
            error::to_result(i2c::i2c_register_driver(owner.as_ptr(), d))?;
        }
        Ok(Self)
    }
}
impl Drop for ChopinGauge {
    fn drop(&mut self) {
        unsafe { i2c::i2c_del_driver(DRIVER.ptr()) }
    }
}
