// SPDX-License-Identifier: GPL-2.0-only
//! Linux SMBus, gauge, pump and PD supply adapters.
use super::*;
use hw_traits::{Delay, HwError, HwResult, I2cBus};
use pmu::{Backend, Contract, Property, Pump, Runtime, Telemetry, PMU, XM};

#[derive(Default)]
pub(super) struct Bus {
    pub client: *mut i2c_client,
    pub xm: *mut i2c_client,
    pub suspended: bool,
    pub xm_suspended: bool,
}
impl I2cBus for Bus {
    fn write_read(&mut self, addr: u16, tx: &[u8], rx: &mut [u8]) -> HwResult {
        let (client, suspended) = match addr {
            PMU => (self.client, self.suspended),
            XM => (self.xm, self.xm_suspended),
            _ => return Err(HwError::NoDev),
        };
        if client.is_null() {
            return Err(HwError::NoDev);
        }
        if suspended {
            return Err(HwError::Busy);
        }
        // SAFETY: probe and removal publish and retire each client under LOCK.
        let rc = unsafe {
            match (tx, rx.len()) {
                ([reg], 1) => i2c_smbus_read_byte_data(client, *reg),
                ([reg], 2) => i2c_smbus_read_word_data(client, *reg),
                ([reg, value], 0) => i2c_smbus_write_byte_data(client, *reg, *value),
                _ => return Err(HwError::Invalid),
            }
        };
        check(rc).map_err(HwError::Errno)?;
        rx.copy_from_slice(&rc.to_le_bytes()[..rx.len()]);
        Ok(())
    }
}
impl Delay for Bus {
    fn delay_us(&mut self, us: u32) {
        sleep(us as usize)
    }
}
#[derive(Default)]
pub(super) struct Linux;
fn sample(master: bool) -> Io<Pump> {
    let mut p = cp::chopin_cp_snapshot::default();
    check(unsafe { cp::chopin_cp_get_snapshot(master, &mut p) })?;
    Ok(Pump {
        master: p.master,
        enabled: p.enabled,
        present: p.present,
        part: p.part,
        vbus_mv: p.vbus_mv,
        vbat_mv: p.vbat_mv,
        ibus_ma: p.ibus_ma,
        ibat_ma: p.ibat_ma,
        tdie_deci_c: p.tdie_deci_c,
        alarm: p.alarm,
        fault: p.fault,
        status: p.status,
        watchdog: p.watchdog,
    })
}
impl Telemetry for Linux {
    fn now(&self) -> u64 {
        now()
    }
    fn session(&self) -> u32 {
        session()
    }
    fn pump_sample(&self, master: bool) -> Io<Pump> {
        sample(master)
    }
}
impl Telemetry for Bus {
    fn now(&self) -> u64 {
        now()
    }
    fn session(&self) -> u32 {
        session()
    }
    fn pump_sample(&self, master: bool) -> Io<Pump> {
        sample(master)
    }
}
impl Backend for Bus {
    fn pump_enable(&self, master: bool, on: bool) -> i32 {
        unsafe { cp::chopin_cp_enable(master, on) }
    }
    fn set_charging(&self, on: bool) -> i32 {
        unsafe { chopin_gauge_set_charging_state(on) }
    }
    fn set_fast(&self, on: bool) -> i32 {
        unsafe { chopin_gauge_set_fastcharge_mode(on) }
    }
    fn request_poll(&self) {
        queue(&POLL, 0)
    }
    fn sync_brightness(&self, values: [u32; 5]) {
        flash::sync_brightness(values)
    }
    fn arm_timeout(&self, ms: u32) {
        queue(&flash::TIMEOUT, ms)
    }
}
fn read_zone(name: &'static CStr) -> Option<i32> {
    use kmi::thermal::{thermal_zone_get_temp, thermal_zone_get_zone_by_name};

    // Resolve providers on each sample, outside the PMU hardware lock.
    unsafe {
        let zone = thermal_zone_get_zone_by_name(name.as_ptr());
        if zone.is_null() || b::IS_ERR(zone.cast()) {
            return None;
        }
        let mut mc = 0;
        let rc = thermal_zone_get_temp(zone, &mut mc);
        (rc == 0 && mc >= 0).then_some(mc)
    }
}

impl Runtime for Linux {
    type Bus = Bus;
    type Supply = Source;
    fn hw<T>(&self, f: impl FnOnce(&mut Hardware) -> T) -> T {
        hw(f)
    }
    fn source(&self) -> Io<Source> {
        Source::get()
    }
    fn battery(&self, pps: bool) -> Io<pmu::Battery> {
        read_battery(pps)
    }
    fn soc_temp_mc(&self) -> Option<i32> {
        if !THERMAL_98C {
            return None;
        }
        read_zone(c"mtktscpu").or_else(|| soc_thermal::peak(read_zone))
    }
    fn confirm_soc_cool(&self) -> Option<i32> {
        // mtktscpu also publishes AP/35 C fallbacks when all LVTS reads fail.
        // Only recheck the eight die sensors when about to lift a hot cutoff.
        soc_thermal::peak(read_zone)
    }
    fn scene(&self) -> i32 {
        unsafe { bus::chopin_bus_thermal_scene() }
    }
    fn info(&self) -> pmu::Info {
        info()
    }
    fn identity(&self) -> Io<(u16, u16)> {
        let (mut vid, mut pid) = (0, 0);
        check(unsafe { pd::chopin_tcpm_get_source_cap_ext(&mut vid, &mut pid) })?;
        Ok((vid, pid))
    }
    fn revoke(&self, seq: u32) {
        unsafe { pd::chopin_tcpm_revoke_pps(seq) }
    }
    fn refresh(&self, seq: u32, mi: bool) -> Io {
        check(unsafe { pd::chopin_tcpm_request_source_caps(seq, mi) })
    }
    fn vendor(&self, seq: u32, header: u32, words: &[u32], resp: &mut [u32; 7]) -> Io<usize> {
        let mut n = 7;
        check(unsafe {
            pd::chopin_tcpm_send_uvdm(
                header,
                words.as_ptr(),
                words.len() as i32,
                resp.as_mut_ptr(),
                &mut n,
                seq,
            )
        })?;
        Ok(n as usize)
    }
}
pub(super) struct Source(*mut power_supply);
impl Drop for Source {
    fn drop(&mut self) {
        unsafe { power_supply_put(self.0) }
    }
}
impl Source {
    fn get() -> Io<Self> {
        unsafe { checked(power_supply_get_by_name(PD_NAME.ptr().cast())).map(Self) }
    }
    fn read(&self, prop: power_supply_property) -> Io<i32> {
        let mut v = power_supply_propval { intval: 0 };
        unsafe {
            check(power_supply_get_property(self.0, prop, &mut v))?;
            Ok(v.intval)
        }
    }
}
impl pmu::Source for Source {
    fn contract(&self) -> Io<Contract> {
        Ok(Contract {
            online: self.read(POWER_SUPPLY_PROP_ONLINE)?,
            kind: self.read(POWER_SUPPLY_PROP_USB_TYPE)?,
            mv: self.read(POWER_SUPPLY_PROP_VOLTAGE_NOW)? / 1000,
            ma: self.read(POWER_SUPPLY_PROP_CURRENT_NOW)? / 1000,
            lo: self.read(POWER_SUPPLY_PROP_VOLTAGE_MIN)? / 1000,
            hi: self.read(POWER_SUPPLY_PROP_VOLTAGE_MAX)? / 1000,
            max: self.read(POWER_SUPPLY_PROP_CURRENT_MAX)? / 1000,
        })
    }

    fn online(&self) -> Io<i32> {
        self.read(POWER_SUPPLY_PROP_ONLINE)
    }
    fn set(&self, prop: Property, value: i32) -> Io {
        let p = match prop {
            Property::Online => POWER_SUPPLY_PROP_ONLINE,
            Property::Current => POWER_SUPPLY_PROP_CURRENT_NOW,
            Property::Voltage => POWER_SUPPLY_PROP_VOLTAGE_NOW,
        };
        check(unsafe {
            power_supply_set_property(self.0, p, &power_supply_propval { intval: value })
        })
    }
}
