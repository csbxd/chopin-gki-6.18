// SPDX-License-Identifier: GPL-2.0-only
//! BQ2597x/SC8551 dual standalone charge pumps used by Chopin.
#![deny(unsafe_op_in_unsafe_fn)]

mod api;
#[path = "../../hw/src/cp.rs"]
pub mod cp;
#[path = "../../hw/src/hw_traits.rs"]
pub mod hw_traits;
#[path = "../../kmi/mod.rs"]
mod kmi;

use api::chopin_cp_snapshot;
use core::{mem, ptr};
use hw_traits::{Delay, HwError, HwResult, I2cBus};
use kernel::{bindings as b, error, prelude::*};
use kmi::{
    i2c::{self, i2c_client, i2c_driver},
    power_supply::*,
    sync::{Mutex, Storage},
};

module! {
    type: ChopinCp,
    name: "chopin_cp",
    authors: ["Chopin"],
    description: "BQ2597x dual standalone charge pump",
    license: "GPL",
    alias: [
        "of:N*T*Cti,bq2597x-master", "of:N*T*Cti,bq2597x-masterC*",
        "of:N*T*Cti,bq2597x-slave", "of:N*T*Cti,bq2597x-slaveC*",
        "of:N*T*Cxiaomi,chopin-bq2597x-master",
        "of:N*T*Cxiaomi,chopin-bq2597x-masterC*",
    ],
}

const EBUSY: i32 = -(b::EBUSY as i32);
const ENODEV: i32 = -(b::ENODEV as i32);
const EINVAL: i32 = -(b::EINVAL as i32);
struct Client(*mut i2c_client);
struct Sleep;
impl Delay for Sleep {
    fn delay_us(&mut self, us: u32) {
        unsafe { b::msleep(us.div_ceil(1000)) }
    }
}

impl I2cBus for Client {
    fn write_read(&mut self, addr: u16, tx: &[u8], rx: &mut [u8]) -> HwResult {
        // SAFETY: probe owns this client until publication, then LOCK
        // serializes every transaction with unbind.
        unsafe {
            if (*self.0).addr != addr {
                return Err(HwError::Invalid);
            }
            let rc = match (tx, rx) {
                ([reg], [v]) => {
                    let rc = i2c::i2c_smbus_read_byte_data(self.0, *reg);
                    if rc >= 0 {
                        *v = rc as u8;
                    }
                    rc
                }
                ([reg], bytes @ [_, _]) => {
                    let rc = i2c::i2c_smbus_read_word_data(self.0, *reg);
                    if rc >= 0 {
                        bytes.copy_from_slice(&(rc as u16).to_le_bytes());
                    }
                    rc
                }
                ([reg, value], []) => i2c::i2c_smbus_write_byte_data(self.0, *reg, *value),
                _ => return Err(HwError::Invalid),
            };
            if rc < 0 {
                Err(HwError::Errno(rc))
            } else {
                Ok(())
            }
        }
    }
}

struct Pump {
    client: *mut i2c_client,
    master: bool,
    suspended: bool,
    chip: cp::Pump<Client>,
}

impl Pump {
    // LOCK excludes readers through both writes, even on a disable error.
    fn suspend(&mut self) -> HwResult {
        self.chip.suspend(&mut self.suspended)
    }
}

fn status(result: HwResult) -> i32 {
    result.map_or_else(|err| err.to_errno(), |()| 0)
}

static LOCK: Mutex = Mutex::new();
static PUMPS: Storage<[*mut Pump; 2]> = Storage::zeroed();
static DRIVER: Storage<i2c_driver> = Storage::zeroed();

static MASTER_NAME: &[u8] = b"bq2597x-master\0";
static SLAVE_NAME: &[u8] = b"bq2597x-slave\0";
static PROPS: [power_supply_property; 15] = [
    POWER_SUPPLY_PROP_PRESENT,
    POWER_SUPPLY_PROP_ONLINE,
    POWER_SUPPLY_PROP_STATUS,
    POWER_SUPPLY_PROP_VOLTAGE_NOW,
    POWER_SUPPLY_PROP_CURRENT_NOW,
    POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE,
    POWER_SUPPLY_PROP_TEMP,
    POWER_SUPPLY_PROP_TEMP_AMBIENT,
    POWER_SUPPLY_PROP_TEMP_MIN,
    POWER_SUPPLY_PROP_VOLTAGE_MAX,
    POWER_SUPPLY_PROP_CURRENT_MAX,
    POWER_SUPPLY_PROP_HEALTH,
    POWER_SUPPLY_PROP_MODEL_NAME,
    POWER_SUPPLY_PROP_POWER_NOW,
    POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT,
];
static MASTER_DESC: Storage<power_supply_desc> = Storage::zeroed();
static SLAVE_DESC: Storage<power_supply_desc> = Storage::zeroed();

fn pump(master: bool) -> *mut Pump {
    unsafe { *PUMPS.ptr().cast::<*mut Pump>().add(master as usize) }
}

unsafe extern "C" fn get_property(
    psy: *mut power_supply,
    prop: power_supply_property,
    out: *mut power_supply_propval,
) -> i32 {
    let p = unsafe { power_supply_get_drvdata(psy).cast::<Pump>() };
    if p.is_null() {
        return ENODEV;
    }
    // The registered supply pins drvdata, including during registration.
    let t = match unsafe {
        LOCK.with(|| {
            if (*p).suspended {
                Err(HwError::Busy)
            } else {
                (*p).chip.sample()
            }
        })
    } {
        Ok(v) => v,
        Err(e) => return e.to_errno(),
    };
    let value = match prop {
        POWER_SUPPLY_PROP_PRESENT => 1,
        POWER_SUPPLY_PROP_ONLINE => i32::from(t.enabled),
        POWER_SUPPLY_PROP_STATUS => {
            if t.enabled {
                1
            } else {
                3
            }
        }
        POWER_SUPPLY_PROP_VOLTAGE_NOW => t.vbus.saturating_mul(1000),
        POWER_SUPPLY_PROP_CURRENT_NOW => t.ibus.saturating_mul(1000),
        POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE => t.vbat.saturating_mul(1000),
        POWER_SUPPLY_PROP_TEMP => t.tdie,
        POWER_SUPPLY_PROP_TEMP_AMBIENT => t.tbus,
        POWER_SUPPLY_PROP_TEMP_MIN => t.tbat,
        POWER_SUPPLY_PROP_VOLTAGE_MAX => 12000000,
        POWER_SUPPLY_PROP_CURRENT_MAX => 3750000,
        POWER_SUPPLY_PROP_HEALTH => {
            if t.fault == 0 {
                1
            } else {
                6
            }
        }
        POWER_SUPPLY_PROP_POWER_NOW => t.vbus.saturating_mul(t.ibus),
        POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT => 3750000,
        POWER_SUPPLY_PROP_MODEL_NAME => {
            unsafe {
                (*out).strval = if (*p).master {
                    MASTER_NAME.as_ptr()
                } else {
                    SLAVE_NAME.as_ptr()
                }
                .cast();
            }
            return 0;
        }
        _ => return EINVAL,
    };
    unsafe {
        (*out).intval = value;
    }
    0
}

unsafe extern "C" fn probe(client: *mut i2c_client) -> i32 {
    unsafe {
        let master = (*client).addr == cp::MASTER
            || b::of_device_is_compatible(
                (*client).dev.of_node,
                c"xiaomi,chopin-bq2597x-master".as_ptr(),
            ) != 0;
        if !master && (*client).addr != cp::SLAVE {
            return ENODEV;
        }
        let chip = match cp::Pump::detect(Client(client), (*client).addr) {
            Ok(chip) => chip,
            Err(e) => return e.to_errno(),
        };
        let p = kmi::platform::devm_kzalloc(
            &raw mut (*client).dev,
            mem::size_of::<Pump>(),
            b::GFP_KERNEL,
        )
        .cast::<Pump>();
        if p.is_null() {
            return -(b::ENOMEM as i32);
        }
        p.write(Pump {
            client,
            master,
            suspended: true,
            chip,
        });
        let desc = if master {
            MASTER_DESC.ptr()
        } else {
            SLAVE_DESC.ptr()
        };
        let cfg = power_supply_config {
            fwnode: ptr::null_mut(),
            drv_data: p.cast(),
            attr_grp: ptr::null_mut(),
            supplied_to: ptr::null_mut(),
            num_supplicants: 0,
            no_wakeup_source: false,
            __kabi_reserved1: 0,
        };
        let psy = devm_power_supply_register(&raw mut (*client).dev, desc, &cfg);
        if let Err(e) = error::from_err_ptr(psy) {
            return e.to_errno();
        }
        i2c::i2c_set_clientdata(client, p.cast());
        LOCK.with(|| {
            let slot = PUMPS.ptr().cast::<*mut Pump>().add(master as usize);
            if !(*slot).is_null() {
                return -(b::EBUSY as i32);
            }
            if let Err(e) = (*p).chip.disable() {
                return e.to_errno();
            }
            if let Err(e) = (*p).chip.enable_adc(true) {
                let _ = (*p).chip.enable_adc(false);
                return e.to_errno();
            }
            (*p).suspended = false;
            *slot = p;
            0
        })
    }
}

unsafe extern "C" fn remove(client: *mut i2c_client) {
    unsafe {
        let p = i2c::i2c_get_clientdata(client).cast::<Pump>();
        if p.is_null() {
            return;
        }
        LOCK.with(|| {
            let slot = PUMPS.ptr().cast::<*mut Pump>().add((*p).master as usize);
            if *slot == p {
                *slot = ptr::null_mut();
            }
            let _ = (*p).suspend();
        });
    }
}

unsafe extern "C" fn suspend(dev: *mut b::device) -> i32 {
    unsafe {
        LOCK.with(|| {
            let p = b::dev_get_drvdata(dev).cast::<Pump>();
            if !p.is_null() {
                return status((*p).suspend());
            }
            0
        })
    }
}

unsafe extern "C" fn resume(dev: *mut b::device) -> i32 {
    unsafe {
        LOCK.with(|| {
            let p = b::dev_get_drvdata(dev).cast::<Pump>();
            if !p.is_null() {
                // Keep stale ADC values inaccessible on a failed restart.
                return status((*p).chip.resume(&mut (*p).suspended));
            }
            0
        })
    }
}

static PM: b::dev_pm_ops = b::dev_pm_ops {
    suspend: Some(suspend),
    resume: Some(resume),
    freeze: Some(suspend),
    thaw: Some(resume),
    poweroff: Some(suspend),
    restore: Some(resume),
    ..unsafe { mem::zeroed() }
};

fn with_pump<R>(master: bool, default: R, busy: R, f: impl FnOnce(*mut Pump) -> R) -> R {
    unsafe {
        LOCK.with(|| {
            let p = pump(master);
            if p.is_null() {
                default
            } else if (*p).suspended {
                busy
            } else {
                f(p)
            }
        })
    }
}

#[no_mangle]
pub(crate) extern "C" fn chopin_cp_master(client: *mut i2c_client) -> i32 {
    unsafe {
        LOCK.with(|| {
            let old = pump(true);
            if !old.is_null() && (*old).suspended {
                return EBUSY;
            }
            if !client.is_null() {
                if !old.is_null() && (*old).client != client {
                    return -(b::EBUSY as i32);
                }
                return 0;
            }
            if old.is_null() {
                return 0;
            }
            status((*old).chip.disable())
        })
    }
}

#[no_mangle]
pub(crate) extern "C" fn chopin_cp_adc(part: u8, reg: u8, word: u16) -> i32 {
    cp::adc_value(part, reg, word)
}

#[no_mangle]
pub(crate) extern "C" fn chopin_cp_enable(master: bool, enable: bool) -> i32 {
    with_pump(master, ENODEV, EBUSY, |p| unsafe {
        status((*p).chip.enable(enable, &mut Sleep))
    })
}

#[no_mangle]
pub(crate) unsafe extern "C" fn chopin_cp_get_snapshot(
    master: bool,
    out: *mut chopin_cp_snapshot,
) -> i32 {
    if out.is_null() {
        return EINVAL;
    }
    with_pump(master, ENODEV, EBUSY, |p| unsafe {
        let t = match (*p).chip.sample() {
            Ok(v) => v,
            Err(e) => return e.to_errno(),
        };
        out.write(chopin_cp_snapshot {
            present: true,
            enabled: t.enabled,
            master,
            part: t.part,
            vbus_mv: t.vbus,
            vbat_mv: t.vbat,
            ibus_ma: t.ibus,
            ibat_ma: t.ibat,
            vac_mv: t.vac,
            vout_mv: t.vout,
            tdie_deci_c: t.tdie,
            tbus_deci_c: t.tbus,
            tbat_deci_c: t.tbat,
            alarm: t.alarm,
            fault: t.fault,
            status: t.status,
            watchdog: t.watchdog,
        });
        0
    })
}

#[no_mangle]
pub(crate) extern "C" fn chopin_cp_faults(master: bool) -> u32 {
    with_pump(master, 0, 0, |p| unsafe { (*p).chip.faults() })
}

#[no_mangle]
pub(crate) extern "C" fn chopin_cp_reset(master: bool) -> i32 {
    with_pump(master, ENODEV, EBUSY, |p| unsafe {
        status((*p).chip.reset())
    })
}

#[no_mangle]
pub(crate) extern "C" fn chopin_cp_shutdown() {
    unsafe {
        LOCK.with(|| {
            for master in [true, false] {
                let p = pump(master);
                if !p.is_null() {
                    let _ = (*p).suspend();
                }
            }
        })
    }
}

// SAFETY: LOCK protects both slots and the client lifetimes.
unsafe fn stop() -> HwResult {
    let mut result = Ok(());
    for master in [true, false] {
        let p = pump(master);
        if !p.is_null() {
            result = result.and(if unsafe { (*p).suspended } {
                Err(HwError::Busy)
            } else {
                unsafe { (*p).chip.disable() }
            });
        }
    }
    result
}

#[no_mangle]
pub(crate) unsafe extern "C" fn chopin_cp_control(
    mv: i32,
    vbat: i32,
    dual: bool,
    start: bool,
    max_ibat: i32,
    ibus: *mut i32,
    ibat: *mut i32,
    min_ibus: *mut i32,
    reduce: *mut bool,
) -> i32 {
    unsafe {
        LOCK.with(|| {
            let m = pump(true);
            let s = pump(false);
            if mv == 0 {
                return status(stop());
            }
            if (!m.is_null() && (*m).suspended) || (!s.is_null() && (*s).suspended) {
                return EBUSY;
            }
            if m.is_null()
                || s.is_null()
                || ibus.is_null()
                || ibat.is_null()
                || min_ibus.is_null()
                || reduce.is_null()
            {
                return ENODEV;
            }
            let req = cp::Request {
                mv,
                vbat,
                dual,
                start,
                max_ibat,
            };
            // Distinct device slots, both held until all four outputs commit.
            let t = match cp::control(&mut (*m).chip, &mut (*s).chip, req, &mut Sleep) {
                Ok(t) => t,
                Err(e) => return e.to_errno(),
            };
            *ibus = t.ibus;
            *ibat = t.ibat;
            *min_ibus = t.min_ibus;
            *reduce = t.step_down();
            0
        })
    }
}

struct ChopinCp;
static MATCHES: kmi::platform::Matches<4> = kmi::platform::Matches::new([
    c"ti,bq2597x-master",
    c"ti,bq2597x-slave",
    c"xiaomi,chopin-bq2597x-master",
    c"",
]);

impl kernel::Module for ChopinCp {
    fn init(owner: &'static ThisModule) -> Result<Self> {
        unsafe {
            LOCK.init(c"chopin_cp");

            for (desc, name) in [
                (MASTER_DESC.ptr(), MASTER_NAME),
                (SLAVE_DESC.ptr(), SLAVE_NAME),
            ] {
                (*desc).name = name.as_ptr().cast();
                (*desc).type_ = POWER_SUPPLY_TYPE_MAINS;
                (*desc).properties = PROPS.as_ptr();
                (*desc).num_properties = PROPS.len();
                (*desc).get_property = Some(get_property);
            }
            let d = DRIVER.ptr();
            (*d).probe = Some(probe);
            (*d).remove = Some(remove);
            (*d).shutdown = Some(remove);
            (*d).driver.pm = &PM;
            (*d).driver.name = c"chopin_cp".as_ptr();
            (*d).driver.of_match_table = MATCHES.as_ptr();
            error::to_result(i2c::i2c_register_driver(owner.as_ptr(), d))?;
        }
        Ok(Self)
    }
}
impl Drop for ChopinCp {
    fn drop(&mut self) {
        unsafe {
            chopin_cp_shutdown();
            i2c::i2c_del_driver(DRIVER.ptr());
        }
    }
}
