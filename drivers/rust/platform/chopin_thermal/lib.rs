// SPDX-License-Identifier: GPL-2.0-only
//! Linux thermal zones, cooling devices and Xiaomi thermal_message bridge.
#![deny(unsafe_op_in_unsafe_fn)]

#[path = "../../core/chopin_bus/api.rs"]
mod chopin_bus;
#[path = "../../hw/src/hw_traits.rs"]
pub mod hw_traits;
#[path = "../../kmi/mod.rs"]
mod kmi;
#[path = "../../hw/src/soc_thermal.rs"]
mod soc_thermal;
#[path = "../../hw/src/thermal.rs"]
pub mod thermal;

use core::{
    ffi::{c_char, CStr},
    mem, ptr,
    sync::atomic::{AtomicBool, AtomicI32, AtomicPtr, Ordering},
};
use hw_traits::{HwError, HwResult};
use kernel::{bindings as b, prelude::*};
use kmi::{
    power_supply as psy,
    sync::{Mutex, Storage},
    thermal as th,
    work::FreezableWork,
};
use thermal::{CoolingState, Policy, Text, COOLING_DEVICES};

const THERMAL_98C: bool = kmi::thermal_mode::THERMAL_98C;

module! {
    type: ChopinThermal,
    name: "chopin_thermal",
    authors: ["Chopin"],
    description: "Chopin thermal zones, CPU cooling and Xiaomi scene bridge",
    license: "GPL",
}

struct ChopinThermal;
static LOCK: Mutex = Mutex::new();
static POLICY: Storage<Policy> = Storage::zeroed();
static SAMPLER: Storage<FreezableWork> = Storage::zeroed();
static RUNNING: AtomicBool = AtomicBool::new(false);
static DEVICE: AtomicPtr<b::device> = AtomicPtr::new(ptr::null_mut());
static ZONES: Storage<[*mut th::thermal_zone_device; 2]> = Storage::zeroed();
static CDEVS: Storage<[*mut th::thermal_cooling_device; COOLING_DEVICES.len()]> = Storage::zeroed();
static STATES: [CoolingState; COOLING_DEVICES.len()] =
    [const { CoolingState::new() }; COOLING_DEVICES.len()];

fn read_zone(name: &'static CStr) -> Option<i32> {
    // Resolve each time: providers may be registered later during boot.
    unsafe {
        let zone = th::thermal_zone_get_zone_by_name(name.as_ptr());
        if zone.is_null() || b::IS_ERR(zone.cast()) {
            return None;
        }
        let mut mc = 0;
        (th::thermal_zone_get_temp(zone, &mut mc) == 0).then_some(mc)
    }
}

fn set_cap(cluster: i32, khz: i32) -> HwResult {
    let rc = unsafe { chopin_bus::chopin_bus_cpu_set_cluster_max(cluster, khz) };
    if rc < 0 {
        Err(HwError::Errno(rc))
    } else {
        Ok(())
    }
}

static CPU_TEMP_MC: AtomicI32 = AtomicI32::new(35000);
static BATT_TEMP_MC: AtomicI32 = AtomicI32::new(30000);
static PM: Storage<b::notifier_block> = Storage::zeroed();
unsafe extern "C" {
    fn register_pm_notifier(nb: *mut b::notifier_block) -> i32;
    fn unregister_pm_notifier(nb: *mut b::notifier_block) -> i32;
}
unsafe extern "C" fn thaw(
    _: *mut b::notifier_block,
    event: usize,
    _: *mut core::ffi::c_void,
) -> i32 {
    // POST_HIBERNATION, POST_SUSPEND, POST_RESTORE. Unregister before drain.
    if matches!(event, 2 | 4 | 6) {
        unsafe { FreezableWork::schedule(SAMPLER.ptr(), 0) };
    }
    0
}

fn publish() -> Option<i32> {
    let peak = thermal::peak(read_zone);
    CPU_TEMP_MC.store(thermal::virtual_cpu(peak, read_zone), Ordering::Release);
    BATT_TEMP_MC.store(thermal::mtktsbattery(read_zone), Ordering::Release);
    peak
}

unsafe extern "C" fn sample(_: *mut b::work_struct) {
    let peak = publish();
    let lcd = if THERMAL_98C {
        None
    } else {
        read_zone(thermal::CHASSIS_ZONE)
    };
    // SAFETY: no zone lock is held while taking the bridge mutex. Stop sets
    // RUNNING under the same mutex before synchronously draining this work.
    unsafe {
        LOCK.with(|| {
            if RUNNING.load(Ordering::Acquire) {
                (*POLICY.ptr()).skin.sensors(|_| lcd);
                let ms = (*POLICY.ptr()).sample(peak, set_cap);
                FreezableWork::queue(SAMPLER.ptr(), b::__msecs_to_jiffies(ms));
            }
        });
    }
}

unsafe extern "C" fn cpu_temp(_: *mut th::thermal_zone_device, out: *mut i32) -> i32 {
    unsafe { *out = CPU_TEMP_MC.load(Ordering::Acquire) };
    0
}
unsafe extern "C" fn battery_temp(_: *mut th::thermal_zone_device, out: *mut i32) -> i32 {
    unsafe { *out = BATT_TEMP_MC.load(Ordering::Acquire) };
    0
}
static CPU_OPS: th::thermal_zone_device_ops = th::thermal_zone_device_ops {
    get_temp: Some(cpu_temp),
    ..unsafe { mem::zeroed() }
};
static BATTERY_OPS: th::thermal_zone_device_ops = th::thermal_zone_device_ops {
    get_temp: Some(battery_temp),
    ..unsafe { mem::zeroed() }
};

unsafe extern "C" fn max_state(_: *mut th::thermal_cooling_device, out: *mut usize) -> i32 {
    unsafe { *out = 1 };
    0
}
unsafe extern "C" fn get_state(c: *mut th::thermal_cooling_device, out: *mut usize) -> i32 {
    // SAFETY: devdata points to this device's static STATES entry.
    unsafe { *out = (*(*c).devdata.cast::<CoolingState>()).get() };
    0
}
unsafe extern "C" fn set_state(c: *mut th::thermal_cooling_device, value: usize) -> i32 {
    let state = unsafe { &*(*c).devdata.cast::<CoolingState>() };
    state.set(value).map_or_else(|e| e.to_errno(), |()| 0)
}
static CDEV_OPS: th::thermal_cooling_device_ops = th::thermal_cooling_device_ops {
    get_max_state: Some(max_state),
    get_cur_state: Some(get_state),
    set_cur_state: Some(set_state),
    ..unsafe { mem::zeroed() }
};

static SCENE: AtomicI32 = AtomicI32::new(0);
static SCREEN: AtomicBool = AtomicBool::new(true);
static BOOST: Storage<Text<127>> = Storage::zeroed();
static BOARD: Storage<Text<127>> = Storage::zeroed();
static CPU_LIMITS: Storage<Text<63>> = Storage::zeroed();
static OPS: chopin_bus::Thermal = chopin_bus::Thermal {
    scene: Some(scene),
    display_notify: Some(display_notify),
};

unsafe extern "C" fn scene() -> i32 {
    SCENE.load(Ordering::Acquire)
}
unsafe extern "C" fn display_notify(on: bool) {
    if SCREEN.swap(on, Ordering::AcqRel) != on {
        // The bus drains callbacks before device_unregister.
        unsafe { notify(DEVICE.load(Ordering::Acquire), c"screen_state") };
    }
}
unsafe fn notify(dev: *mut b::device, name: &CStr) {
    unsafe { b::sysfs_notify(&raw mut (*dev).kobj, ptr::null(), name.as_ptr()) }
}

fn usb_online() -> i32 {
    unsafe {
        let usb = psy::power_supply_get_by_name(c"usb".as_ptr());
        if usb.is_null() {
            return 0;
        }
        let mut val = psy::power_supply_propval { intval: 0 };
        let rc = psy::power_supply_get_property(usb, psy::POWER_SUPPLY_PROP_ONLINE, &mut val);
        psy::power_supply_put(usb);
        i32::from(rc == 0 && val.intval != 0)
    }
}

enum Kind {
    Integer(AtomicI32, bool),
    Degradation(AtomicI32, bool),
    Scene,
    Screen,
    Boost,
    Limits,
    BoardName,
    BoardTemp,
    Usb,
}
use Kind::*;
static ATTRIBUTES: [(&CStr, Kind); 18] = [
    (c"sconfig", Scene),
    (c"balance_mode", Integer(AtomicI32::new(0), true)),
    (c"boost", Boost),
    (c"charge_control", Degradation(AtomicI32::new(0), false)),
    (c"temp_state", Degradation(AtomicI32::new(0), true)),
    (c"voice_receiver_state", Integer(AtomicI32::new(0), false)),
    (c"cpu_limits", Limits),
    (c"screen_state", Screen),
    (c"board_sensor", BoardName),
    (c"board_sensor_temp", BoardTemp),
    (c"charger_temp", Integer(AtomicI32::new(-1), true)),
    (c"usb_online", Usb),
    (
        c"market_download_limit",
        Degradation(AtomicI32::new(0), false),
    ),
    (c"flash_state", Integer(AtomicI32::new(0), false)),
    (c"modem_limit", Degradation(AtomicI32::new(0), false)),
    (c"wifi_limit", Degradation(AtomicI32::new(0), false)),
    (
        c"thermal_max_brightness",
        Degradation(AtomicI32::new(0), false),
    ),
    (c"cpu_nolimit_temp", Integer(AtomicI32::new(0), false)),
];
static ENTRIES: Storage<[b::device_attribute; ATTRIBUTES.len()]> = Storage::zeroed();
static ATTR_PTRS: Storage<[*mut b::attribute; ATTRIBUTES.len() + 1]> = Storage::zeroed();
static GROUP: Storage<b::attribute_group> = Storage::zeroed();
static GROUPS: Storage<[*const b::attribute_group; 2]> = Storage::zeroed();

fn attribute(attr: *mut b::device_attribute) -> Option<&'static (&'static CStr, Kind)> {
    let base = ENTRIES.ptr().cast::<b::device_attribute>();
    ATTRIBUTES
        .iter()
        .enumerate()
        .find(|(i, _)| base.wrapping_add(*i) == attr)
        .map(|(_, a)| a)
}

unsafe fn text<const N: usize>(
    buf: *mut c_char,
    slot: &'static Storage<Text<N>>,
    newline: bool,
) -> isize {
    // SAFETY: all three buffers are smaller than a sysfs page.
    unsafe {
        LOCK.with(|| {
            let bytes = (*slot.ptr()).get();
            ptr::copy_nonoverlapping(bytes.as_ptr(), buf.cast(), bytes.len());
            if newline {
                *buf.add(bytes.len()) = b'\n' as c_char;
            }
            (bytes.len() + usize::from(newline)) as isize
        })
    }
}

unsafe extern "C" fn show(
    _: *mut b::device,
    attr: *mut b::device_attribute,
    buf: *mut c_char,
) -> isize {
    let Some((_, kind)) = attribute(attr) else {
        return -(b::EINVAL as isize);
    };
    unsafe {
        let value = match kind {
            Integer(slot, _) | Degradation(slot, _) => slot.load(Ordering::Acquire),
            Scene => SCENE.load(Ordering::Acquire),
            Screen => i32::from(SCREEN.load(Ordering::Acquire)),
            Usb => usb_online(),
            BoardName => return b::sysfs_emit(buf, c"VIRTUAL-SENSOR\n".as_ptr()) as isize,
            Boost => return text(buf, &BOOST, false),
            Limits => return text(buf, &CPU_LIMITS, true),
            BoardTemp => {
                let n = text(buf, &BOARD, false);
                if n != 0 {
                    return n;
                }
                let Some(mc) = read_zone(thermal::CHASSIS_ZONE) else {
                    return -(b::ENODATA as isize);
                };
                mc
            }
        };
        b::sysfs_emit(buf, c"%d\n".as_ptr(), value) as isize
    }
}

fn update(kind: &Kind, bytes: &[u8]) -> HwResult<bool> {
    match kind {
        Degradation(_, _) if THERMAL_98C => {
            thermal::integer(bytes)?;
            Ok(false)
        }
        Integer(slot, notify) | Degradation(slot, notify) => {
            slot.store(thermal::integer(bytes)?, Ordering::Release);
            Ok(*notify)
        }
        Scene => {
            let scene = thermal::integer(bytes)?;
            // Publish the new scene and immediately restore any retained caps.
            unsafe {
                LOCK.with(|| {
                    SCENE.store(scene, Ordering::Release);
                    (*POLICY.ptr()).skin.scene(scene);
                    (*POLICY.ptr()).refresh(set_cap)
                })
            }?;
            Ok(true)
        }
        Boost => {
            unsafe { LOCK.with(|| (*BOOST.ptr()).set(bytes)) };
            Ok(true)
        }
        BoardTemp => {
            unsafe {
                LOCK.with(|| {
                    (*BOARD.ptr()).set(bytes);
                    (*POLICY.ptr()).skin.board(thermal::integer(bytes).ok());
                    (*POLICY.ptr()).refresh(set_cap)
                })
            }?;
            Ok(false)
        }
        Limits => unsafe {
            LOCK.with(|| {
                (*POLICY.ptr()).request(bytes, set_cap)?;
                (*CPU_LIMITS.ptr()).set(bytes.trim_ascii());
                Ok(false)
            })
        },
        BoardName | Usb | Screen => Err(HwError::Invalid),
    }
}

unsafe extern "C" fn store(
    dev: *mut b::device,
    attr: *mut b::device_attribute,
    buf: *const c_char,
    count: usize,
) -> isize {
    let Some((name, kind)) = attribute(attr) else {
        return -(b::EINVAL as isize);
    };
    let bytes = unsafe { core::slice::from_raw_parts(buf.cast(), count) };
    match update(kind, bytes) {
        Ok(changed) => {
            if changed {
                unsafe { notify(dev, name) };
            }
            count as isize
        }
        Err(e) => e.to_errno() as isize,
    }
}

unsafe fn register() -> Result {
    // SAFETY: module init owns all registration slots. Record each success
    // before the next fallible call so cleanup also handles partial init.
    unsafe {
        let zones = [(c"mtktscpu", &CPU_OPS), (c"mtktsbattery", &BATTERY_OPS)];
        for (slot, (name, ops)) in (*ZONES.ptr()).iter_mut().zip(zones) {
            let tz = kernel::error::from_err_ptr(th::thermal_zone_device_register_with_trips(
                name.as_ptr(),
                ptr::null(),
                0,
                ptr::null_mut(),
                ops,
                ptr::null(),
                0,
                0,
            ))?;
            if tz.is_null() {
                return Err(ENODEV);
            }
            *slot = tz;
            kernel::error::to_result(th::thermal_zone_device_enable(tz))?;
        }
        let mut class = ptr::null();
        for ((slot, name), state) in (*CDEVS.ptr()).iter_mut().zip(COOLING_DEVICES).zip(&STATES) {
            let cdev = kernel::error::from_err_ptr(th::thermal_of_cooling_device_register(
                ptr::null_mut(),
                name.as_ptr(),
                ptr::from_ref(state).cast_mut().cast(),
                &CDEV_OPS,
            ))?;
            if cdev.is_null() {
                return Err(ENODEV);
            }
            *slot = cdev;
            class = (*cdev).device.class;
        }
        if class.is_null() {
            return Err(ENODEV);
        }
        for ((entry, slot), (name, kind)) in (*ENTRIES.ptr())
            .iter_mut()
            .zip((*ATTR_PTRS.ptr()).iter_mut())
            .zip(&ATTRIBUTES)
        {
            entry.attr.name = name.as_ptr();
            entry.show = Some(show);
            // The stock class advertises 0664 even for show-only entries.
            // Screen and USB state come exclusively from their providers.
            entry.attr.mode = if matches!(kind, Boost) || *name == c"charge_control" {
                0o644
            } else {
                0o664
            };
            if !matches!(kind, BoardName | Usb | Screen) {
                entry.store = Some(store);
            }
            *slot = &raw mut entry.attr;
        }
        (*GROUP.ptr()).attrs = ATTR_PTRS.ptr().cast();
        GROUPS.ptr().write([GROUP.ptr(), ptr::null()]);
        let dev = kernel::error::from_err_ptr(b::device_create_with_groups(
            class,
            ptr::null_mut(),
            0,
            ptr::null_mut(),
            GROUPS.ptr().cast(),
            c"thermal_message".as_ptr(),
        ))?;
        if dev.is_null() {
            return Err(ENODEV);
        }
        DEVICE.store(dev, Ordering::Release);
        kernel::error::to_result(chopin_bus::chopin_bus_thermal_register_ops(&OPS))
    }
}

unsafe fn cleanup() {
    unsafe {
        let dev = DEVICE.swap(ptr::null_mut(), Ordering::AcqRel);
        if !dev.is_null() {
            b::device_unregister(dev);
        }
        if let Err(err) = (*POLICY.ptr()).release(set_cap) {
            pr_warn!(
                "chopin-thermal: CPU vote release failed: {}\n",
                err.to_errno()
            );
        }
        for &cdev in (*CDEVS.ptr()).iter().rev() {
            if !cdev.is_null() {
                th::thermal_cooling_device_unregister(cdev);
            }
        }
        for &zone in (*ZONES.ptr()).iter().rev() {
            if !zone.is_null() {
                th::thermal_zone_device_unregister(zone);
            }
        }
    }
}

impl kernel::Module for ChopinThermal {
    fn init(_: &'static ThisModule) -> Result<Self> {
        unsafe {
            LOCK.init(c"chopin_thermal");
            POLICY.ptr().write(Policy::default());
            FreezableWork::init(SAMPLER.ptr(), sample);
            publish();
            if let Err(e) = register() {
                cleanup();
                return Err(e);
            }
            (*PM.ptr()).notifier_call = Some(thaw);
            if let Err(e) = kernel::error::to_result(register_pm_notifier(PM.ptr())) {
                let _ = chopin_bus::chopin_bus_thermal_unregister_ops(&OPS);
                cleanup();
                return Err(e);
            }
            // Hold one reference for this module lifetime, after all fallible setup.
            if THERMAL_98C {
                b::cpu_hotplug_disable();
            }
            RUNNING.store(true, Ordering::Release);
            FreezableWork::queue(SAMPLER.ptr(), 0);
        }
        Ok(Self)
    }
}

impl Drop for ChopinThermal {
    fn drop(&mut self) {
        unsafe {
            if THERMAL_98C {
                b::cpu_hotplug_enable();
            }
            unregister_pm_notifier(PM.ptr());
            LOCK.with(|| RUNNING.store(false, Ordering::Release));
            FreezableWork::drain(SAMPLER.ptr());
            let _ = chopin_bus::chopin_bus_thermal_unregister_ops(&OPS);
            cleanup();
        }
    }
}
