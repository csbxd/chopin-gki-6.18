// SPDX-License-Identifier: GPL-2.0-only
use super::{kmi, with_data, State};
use core::{
    ffi::{c_char, CStr},
    ptr,
};
use kernel::bindings as b;
use kmi::power_supply::*;
pub(crate) static PROPS: [power_supply_property; 22] = [
    POWER_SUPPLY_PROP_PRESENT,
    POWER_SUPPLY_PROP_HEALTH,
    POWER_SUPPLY_PROP_STATUS,
    POWER_SUPPLY_PROP_VOLTAGE_NOW,
    POWER_SUPPLY_PROP_CURRENT_NOW,
    POWER_SUPPLY_PROP_CURRENT_AVG,
    POWER_SUPPLY_PROP_CAPACITY,
    POWER_SUPPLY_PROP_CAPACITY_LEVEL,
    POWER_SUPPLY_PROP_TEMP,
    POWER_SUPPLY_PROP_CHARGE_FULL,
    POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN,
    POWER_SUPPLY_PROP_CHARGE_COUNTER,
    POWER_SUPPLY_PROP_CYCLE_COUNT,
    POWER_SUPPLY_PROP_TECHNOLOGY,
    POWER_SUPPLY_PROP_AUTHENTIC,
    POWER_SUPPLY_PROP_TIME_TO_EMPTY_NOW,
    POWER_SUPPLY_PROP_TIME_TO_FULL_NOW,
    POWER_SUPPLY_PROP_CURRENT_MAX,
    POWER_SUPPLY_PROP_VOLTAGE_MAX,
    POWER_SUPPLY_PROP_INTERNAL_RESISTANCE,
    POWER_SUPPLY_PROP_STATE_OF_HEALTH,
    POWER_SUPPLY_PROP_MODEL_NAME,
];
pub(crate) static DESC: kmi::sync::Storage<power_supply_desc> = kmi::sync::Storage::zeroed();
pub(crate) static BMS_DESC: kmi::sync::Storage<power_supply_desc> = kmi::sync::Storage::zeroed();
pub(crate) static NAME: &[u8] = b"battery\0";
pub(crate) static BMS_NAME: &[u8] = b"bms\0";
fn put(v: *mut power_supply_propval, x: i32) {
    unsafe { (*v).intval = x }
}
// Select the class at registration. A property callback may run before
// devm_power_supply_register returns its handle.
unsafe extern "C" fn get<const IS_BMS: bool>(
    psy: *mut power_supply,
    p: power_supply_property,
    v: *mut power_supply_propval,
) -> i32 {
    let g = unsafe { power_supply_get_drvdata(psy).cast::<State>() };
    if g.is_null() || v.is_null() {
        return -(kernel::bindings::ENODEV as i32);
    }
    unsafe {
        with_data(g, |data| {
            if !data.gauge.ready && p != POWER_SUPPLY_PROP_AUTHENTIC {
                return -(b::ENODATA as i32);
            }
            let r = &data.gauge.reading;
            match p {
                POWER_SUPPLY_PROP_PRESENT => put(v, 1),
                POWER_SUPPLY_PROP_STATUS => put(v, r.status),
                POWER_SUPPLY_PROP_VOLTAGE_NOW => put(v, r.voltage_mv.saturating_mul(1000)),
                POWER_SUPPLY_PROP_CURRENT_NOW => put(v, r.current.to_psy_ma().saturating_mul(1000)),
                POWER_SUPPLY_PROP_CURRENT_AVG => {
                    put(v, r.average_current.to_psy_ma().saturating_mul(1000))
                }
                POWER_SUPPLY_PROP_CAPACITY => put(v, r.capacity),
                POWER_SUPPLY_PROP_CAPACITY_LEVEL => put(
                    v,
                    if IS_BMS {
                        r.bms_capacity_level()
                    } else {
                        r.capacity_level()
                    },
                ),
                POWER_SUPPLY_PROP_TEMP => put(v, r.temperature_decic),
                POWER_SUPPLY_PROP_CHARGE_FULL => {
                    put(v, r.full_charge_capacity_mah.saturating_mul(1000))
                }
                POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN => put(v, data.design_uah),
                POWER_SUPPLY_PROP_CHARGE_COUNTER => {
                    put(v, r.remaining_capacity_mah.saturating_mul(1000))
                }
                POWER_SUPPLY_PROP_CYCLE_COUNT => put(v, r.cycle_count),
                POWER_SUPPLY_PROP_TECHNOLOGY => put(v, super::gauge::TECHNOLOGY_LIPO),
                POWER_SUPPLY_PROP_HEALTH => put(v, r.health() as i32),
                POWER_SUPPLY_PROP_AUTHENTIC => put(v, r.authentic as i32),

                POWER_SUPPLY_PROP_TIME_TO_EMPTY_NOW | POWER_SUPPLY_PROP_TIME_TO_FULL_NOW => {
                    let seconds = if p == POWER_SUPPLY_PROP_TIME_TO_EMPTY_NOW {
                        r.time_to_empty()
                    } else {
                        r.time_to_full()
                    };
                    let Some(seconds) = seconds else {
                        return -(b::ENODATA as i32);
                    };
                    put(v, seconds);
                }
                POWER_SUPPLY_PROP_CURRENT_MAX => put(v, r.charging_current_ma.saturating_mul(1000)),
                POWER_SUPPLY_PROP_VOLTAGE_MAX => put(v, r.charging_voltage_mv.saturating_mul(1000)),
                POWER_SUPPLY_PROP_INTERNAL_RESISTANCE => return -(b::ENODATA as i32),
                POWER_SUPPLY_PROP_STATE_OF_HEALTH => put(v, r.soh),
                POWER_SUPPLY_PROP_MODEL_NAME => (*v).strval = c"bq27z561".as_ptr(),
                _ => return -(kernel::bindings::EINVAL as i32),
            };
            0
        })
    }
}
unsafe extern "C" fn set(
    psy: *mut power_supply,
    p: power_supply_property,
    v: *const power_supply_propval,
) -> i32 {
    let g = unsafe { power_supply_get_drvdata(psy).cast::<State>() };
    if g.is_null() || v.is_null() {
        return -(kernel::bindings::ENODEV as i32);
    }
    unsafe {
        with_data(g, |data| match p {
            POWER_SUPPLY_PROP_AUTHENTIC => {
                if data.gauge.set_authentic((*v).intval != 0) {
                    0
                } else {
                    -(kernel::bindings::ESTALE as i32)
                }
            }
            _ => -(kernel::bindings::EINVAL as i32),
        })
    }
}
unsafe extern "C" fn writable(_: *mut power_supply, p: power_supply_property) -> i32 {
    if p == POWER_SUPPLY_PROP_AUTHENTIC {
        1
    } else {
        0
    }
}
// Separate attribute lists for the class devices. The standard AUTHENTIC
// property already supplies the writable authentic file on both.
struct Extras<const N: usize> {
    entries: kmi::sync::Storage<[b::device_attribute; N]>,
    attrs: kmi::sync::Storage<[*mut b::attribute; 10]>,
    group: kmi::sync::Storage<b::attribute_group>,
    groups: kmi::sync::Storage<[*const b::attribute_group; 2]>,
}

impl<const N: usize> Extras<N> {
    const fn new() -> Self {
        Self {
            entries: kmi::sync::Storage::zeroed(),
            attrs: kmi::sync::Storage::zeroed(),
            group: kmi::sync::Storage::zeroed(),
            groups: kmi::sync::Storage::zeroed(),
        }
    }

    unsafe fn init(&'static self, names: &[&'static CStr; N]) {
        const { assert!(N < 10) };
        unsafe {
            let attrs = self.attrs.ptr().cast::<*mut b::attribute>();
            for (i, name) in names.iter().enumerate() {
                let e = self.entries.ptr().cast::<b::device_attribute>().add(i);
                (*e).attr.name = name.as_ptr();
                (*e).attr.mode = 0o444;
                (*e).show = Some(show);
                *attrs.add(i) = &raw mut (*e).attr;
            }
            *attrs.add(names.len()) = ptr::null_mut();
            (*self.group.ptr()).attrs = attrs;
            self.groups.ptr().write([self.group.ptr(), ptr::null()]);
        }
    }
}

static BATTERY: Extras<1> = Extras::new();
static BMS: Extras<9> = Extras::new();

pub(super) fn groups(bms: bool) -> *mut *const b::attribute_group {
    if bms {
        BMS.groups.ptr().cast()
    } else {
        BATTERY.groups.ptr().cast()
    }
}

unsafe extern "C" fn show(
    dev: *mut b::device,
    attr: *mut b::device_attribute,
    buf: *mut c_char,
) -> isize {
    unsafe {
        let state = power_supply_get_drvdata(b::dev_get_drvdata(dev).cast()).cast::<State>();
        let name = kmi::ffi::c_bytes((*attr).attr.name);
        with_data(state, |data| {
            if !data.gauge.ready && name != b"chip_ok" {
                return -(b::ENODATA as isize);
            }
            let r = &data.gauge.reading;
            let value = match name {
                b"charge_done" => i32::from(r.charge_done()),
                b"chip_ok" => i32::from(data.gauge.chip_ok()),
                b"capacity_raw" => r.capacity_raw(),
                b"shutdown_delay" => i32::from(r.shutdown_delayed()),
                b"recharge_vbat" => data.pack.recharge_vbat(),
                b"termination_current" => data.pack.termination_current(),
                b"soh" => r.bms_soh(data.design_uah),
                b"soc_decimal" => r.display_decimal(&mut data.bus),
                b"soc_decimal_rate" => r.display_decimal_rate(&mut data.bus),
                b"fastcharge_mode" => i32::from(r.fast_charging()),
                _ => return -(b::EINVAL as isize),
            };
            b::sysfs_emit(buf, c"%d\n".as_ptr(), value) as isize
        })
    }
}

pub(crate) unsafe fn init_desc() {
    unsafe {
        BATTERY.init(&[c"charge_done"]);
        BMS.init(&[
            c"chip_ok",
            c"capacity_raw",
            c"shutdown_delay",
            c"recharge_vbat",
            c"termination_current",
            c"soh",
            c"soc_decimal",
            c"soc_decimal_rate",
            c"fastcharge_mode",
        ]);
        for (d, name) in [(DESC.ptr(), NAME), (BMS_DESC.ptr(), BMS_NAME)] {
            (*d).name = name.as_ptr().cast::<c_char>();
            (*d).type_ = POWER_SUPPLY_TYPE_BATTERY;
            (*d).properties = PROPS.as_ptr();
            (*d).num_properties = PROPS.len();
            (*d).get_property = if d == BMS_DESC.ptr() {
                Some(get::<true>)
            } else {
                Some(get::<false>)
            };
            (*d).set_property = Some(set);
            (*d).property_is_writeable = Some(writable);
        }
    }
}
