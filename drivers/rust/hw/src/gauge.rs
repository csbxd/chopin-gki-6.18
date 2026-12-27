// SPDX-License-Identifier: GPL-2.0-only
//! BQ27Z561 measurements, display policy and AltManufacturerAccess framing.
#![forbid(unsafe_code)]

use crate::hw_traits::{Delay, HwError, HwResult, I2cBus};

/// Gauge address on I²C0.
pub const ADDR: u16 = 0x55;
const REG_TEMP: u8 = 0x06;
const REG_VOLT: u8 = 0x08;
const REG_FLAGS: u8 = 0x0a;
const REG_CURR: u8 = 0x0c;
const REG_RM: u8 = 0x10;
const REG_FCC: u8 = 0x12;
const REG_AVG_CURR: u8 = 0x14;
const REG_TTE: u8 = 0x16;
const REG_TTF: u8 = 0x18;
const REG_CYCLE: u8 = 0x2a;
const REG_SOC: u8 = 0x2c;
const REG_SOH: u8 = 0x2e;
const REG_CHG_VOLT: u8 = 0x30;
const REG_CHG_CURR: u8 = 0x32;
const REG_DESIGN: u8 = 0x3c;
const REG_ALT_MAC: u8 = 0x3e;
const REG_MAC_DATA: u8 = 0x40;
const REG_MAC_CHECKSUM: u8 = 0x60;
const REG_MAC_LENGTH: u8 = 0x61;

const FC: u16 = 1 << 5;
const FD: u16 = 1 << 4;
const DSG: u16 = 1 << 6;
const RCA: u16 = 1 << 9;

/// BQ27Z561 pack current, independent of the power-supply ABI sign.
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub enum BatteryCurrent {
    /// Current into the pack.
    ChargingMa(u32),
    /// Current out of the pack.
    DischargingMa(u32),
    /// No measured current.
    #[default]
    Idle,
}

impl BatteryCurrent {
    /// Positive values indicate charging. Unsigned magnitude also handles i16::MIN.
    pub fn from_bq_raw(raw: i16) -> Self {
        match raw {
            1.. => Self::ChargingMa(raw as u32),
            ..=-1 => Self::DischargingMa(u32::from(raw.unsigned_abs())),
            0 => Self::Idle,
        }
    }

    /// The PMU and power-supply ABI use negative mA for charging.
    pub fn to_psy_ma(self) -> i32 {
        match self {
            Self::ChargingMa(ma) => (ma as i32).wrapping_neg(),
            Self::DischargingMa(ma) => ma as i32,
            Self::Idle => 0,
        }
    }
}

/// Linux power_supply.h values. Android translates the string "Good" to 2.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
#[repr(i32)]
pub enum Health {
    /// Within the pack's operating window.
    Good = 1,
    /// High temperature cutoff.
    Overheat = 2,
    /// Deeply discharged cell.
    Dead = 3,
    /// Voltage above pack limit.
    Overvoltage = 4,
    /// Below charging temperature.
    Cold = 7,
}

/// Linux POWER_SUPPLY_TECHNOLOGY_LIPO for the K10A pack.
pub const TECHNOLOGY_LIPO: i32 = 3;

fn seconds(minutes: i32) -> Option<i32> {
    (0..0xffff)
        .contains(&minutes)
        .then(|| minutes.saturating_mul(60))
}

/// Board and pack configuration in stock BMS units.
pub struct Pack {
    recharge_mv: i32,
    termination_ma: i32,
}

impl Pack {
    /// Read manufacturer data once at probe, before authentication can use the MAC window.
    pub fn read(bus: &mut impl I2cBus, delay: &mut impl Delay, recharge_mv: u32) -> Self {
        let mut name = [0; 8];
        if mac_read(bus, delay, 0x004c, &mut name).is_err() {
            name = [0; 8];
        }
        Self::decode(name, recharge_mv)
    }

    fn decode(name: [u8; 8], recharge_mv: u32) -> Self {
        // Match fg_get_manu_info, including its strict endpoints.
        fn index(c: u8) -> i32 {
            match c {
                b'1'..=b'8' => i32::from(c - b'0'),
                b'B'..=b'Y' => i32::from(c - b'A') + 10,
                b'b'..=b'y' => i32::from(c - b'a') + 36,
                _ => 0,
            }
        }
        let (termination_ma, fallback) = if name.starts_with(b"MI") {
            (30 + 5 * index(name[6]), 4200 + 5 * index(name[7]))
        } else {
            (-200, 4380)
        };
        Self {
            recharge_mv: i32::try_from(recharge_mv)
                .ok()
                .filter(|v| *v > 0)
                .unwrap_or(fallback),
            termination_ma,
        }
    }

    /// Recharge threshold in mV, with board override.
    pub fn recharge_vbat(&self) -> i32 {
        self.recharge_mv
    }
    /// Manufacturer termination current in mA.
    pub fn termination_current(&self) -> i32 {
        self.termination_ma
    }
}

#[derive(Clone, Copy, Default, Debug, PartialEq, Eq)]
/// Last complete measurement and cached control state.
pub struct Reading {
    /// Pack voltage in mV.
    pub voltage_mv: i32,
    /// Instantaneous pack current.
    pub current: BatteryCurrent,
    /// Average pack current.
    pub average_current: BatteryCurrent,
    /// Pack temperature in tenths of a degree Celsius.
    pub temperature_decic: i32,
    /// Smoothed display percentage.
    pub capacity: i32,
    // BQ27Z561 RelativeStateOfCharge, sampled alongside RM and FCC.
    relative_soc: u8,
    /// Remaining capacity in hundredths of a percent of full.
    pub raw_soc: i32,
    /// Learned full capacity in mAh.
    pub full_charge_capacity_mah: i32,
    /// Remaining charge in mAh.
    pub remaining_capacity_mah: i32,
    /// Completed charge cycles.
    pub cycle_count: i32,
    /// State of health percentage.
    pub soh: i32,
    flags: u16,
    /// Time to empty in minutes.
    pub tte_min: i32,
    /// Time to full in minutes.
    pub ttf_min: i32,
    /// Requested charging voltage in mV.
    pub charging_voltage_mv: i32,
    /// Requested charging current in mA.
    pub charging_current_ma: i32,
    /// Design capacity in mAh.
    pub design_capacity_mah: i32,
    /// Learned Qmax in mAh or -1 if unavailable.
    pub qmax_mah: i32,
    /// Last accepted fast-charge mode.
    pub fastcharge: bool,
    /// Hold a depleted pack above zero while voltage permits.
    pub shutdown_delay: bool,
    /// Result of the last userspace verification.
    pub authentic: bool,
    /// Linux power-supply status.
    pub status: i32,
}

impl Reading {
    /// Pack telemetry only. Charger faults are handled by the PMU.
    pub fn health(&self) -> Health {
        match (self.voltage_mv, self.temperature_decic) {
            (4600.., _) => Health::Overvoltage,
            (_, 580..) => Health::Overheat,
            (_, ..=0) => Health::Cold,
            (..=3000, _) => Health::Dead,
            _ => Health::Good,
        }
    }

    /// Linux time to empty in seconds, absent outside discharge.
    pub fn time_to_empty(&self) -> Option<i32> {
        seconds(self.tte_min)
    }
    /// Linux time to full in seconds, absent outside charge.
    pub fn time_to_full(&self) -> Option<i32> {
        seconds(self.ttf_min)
    }
    /// Unsmoothed charge in hundredths of one percent.
    pub fn capacity_raw(&self) -> i32 {
        self.raw_soc
    }
    // A sysfs read may fall between two 10s polls. Keep the live values
    // local so readers cannot advance display smoothing or the PMU limits.
    fn live_relative_soc(&self, bus: &mut impl I2cBus) -> u8 {
        let mut rsoc = [0];
        if bus.write_read(ADDR, &[REG_SOC], &mut rsoc).is_ok() && rsoc[0] <= 100 {
            rsoc[0]
        } else {
            self.relative_soc
        }
    }

    /// The stock decimal is based on a fresh RM/FCC pair when visible.
    /// Skip the two word reads if the UI curve already leads RSOC.
    pub fn display_decimal(&self, bus: &mut impl I2cBus) -> i32 {
        let mut sample = *self;
        sample.relative_soc = self.live_relative_soc(bus);
        if self.capacity > i32::from(sample.relative_soc) {
            return 0;
        }
        if let Ok((rm, fcc)) = read_capacity(bus) {
            sample.raw_soc = rm * 10000 / fcc;
        }
        sample.soc_decimal()
    }

    /// The decimal rate only needs RSOC, even when the fraction is visible.
    pub fn display_decimal_rate(&self, bus: &mut impl I2cBus) -> i32 {
        let mut sample = *self;
        sample.relative_soc = self.live_relative_soc(bus);
        sample.soc_decimal_rate()
    }

    /// The K10A vendor UI must not append a second fractional increment
    /// when the board display curve already leads RelativeStateOfCharge.
    pub fn soc_decimal(&self) -> i32 {
        if self.capacity > i32::from(self.relative_soc) {
            0
        } else {
            self.raw_soc % 100
        }
    }

    /// K10A bq,soc_decimal_rate table, indexed by the chip's RSOC.
    pub fn soc_decimal_rate(&self) -> i32 {
        match self.relative_soc {
            0..=9 => 38,
            10..=19 => 35,
            20..=69 => 33,
            70..=79 => 30,
            80..=89 => 25,
            90..=94 => 20,
            _ => 10,
        }
    }

    /// A delayed UI step must not prolong fast charging past a board
    /// threshold. Never grant more headroom than the displayed value.
    pub fn charge_capacity(&self) -> i32 {
        self.capacity
            .max(board_target(self.raw_soc, self.relative_soc))
    }

    /// Whether low-voltage shutdown is being held off.
    pub fn shutdown_delayed(&self) -> bool {
        self.shutdown_delay
    }

    /// Stock charge_done reflects the hardware flag independently of displayed SOC.
    pub fn charge_done(&self) -> bool {
        self.flags & FC != 0
    }

    /// The BMS class reports learned capacity relative to the board's design value.
    pub fn bms_soh(&self, design_uah: i32) -> i32 {
        let design = if design_uah > 0 {
            design_uah
        } else {
            5_000_000
        };
        (self.full_charge_capacity_mah.saturating_mul(100_000) / design).clamp(1, 100)
    }

    /// Stock BMS fast-charge indicator is based on measured charge current.
    pub fn fast_charging(&self) -> bool {
        matches!(self.current, BatteryCurrent::ChargingMa(ma) if ma > 2500)
    }

    /// Android battery uses check_cap_level(uisoc) in mtk_battery.c.
    pub fn capacity_level(&self) -> i32 {
        match self.capacity {
            100.. => 5,
            80..=99 => 4,
            20..=79 => 3,
            1..=19 => 2,
            0 => 1,
            _ => 0,
        }
    }

    /// The BMS supply reports the gauge flags separately from the UI.
    pub fn bms_capacity_level(&self) -> i32 {
        if self.charge_done() {
            5
        } else if self.flags & RCA != 0 {
            2
        } else if self.flags & FD != 0 {
            1
        } else {
            3
        }
    }

    fn changed(&self, old: &Self) -> bool {
        self.capacity != old.capacity
            || self.status != old.status
            || self.flags != old.flags
            || self.cycle_count != old.cycle_count
            || self.authentic != old.authentic
            || self.fastcharge != old.fastcharge
            || self.temperature_decic / 10 != old.temperature_decic / 10
            || self.voltage_mv.abs_diff(old.voltage_mv) >= 25
            || self.health() != old.health()
            || self.shutdown_delay != old.shutdown_delay
    }
}

fn checksum(data: &[u8]) -> u8 {
    !data.iter().copied().fold(0u8, u8::wrapping_add)
}

// Return only a complete pair, never combine a new RM with a stale FCC.
fn read_capacity(bus: &mut impl I2cBus) -> HwResult<(i32, i32)> {
    let rm = i32::from(word(bus, REG_RM)?);
    let fcc = i32::from(word(bus, REG_FCC)?);
    if rm > 8000 || !(1..=8000).contains(&fcc) {
        return Err(HwError::Range);
    }
    Ok((rm, fcc))
}

fn word(bus: &mut impl I2cBus, reg: u8) -> HwResult<u16> {
    let mut data = [0; 2];
    bus.write_read(ADDR, &[reg], &mut data)?;
    Ok(u16::from_le_bytes(data))
}

fn mac_read(bus: &mut impl I2cBus, delay: &mut impl Delay, cmd: u16, out: &mut [u8]) -> HwResult {
    let [lo, hi] = cmd.to_le_bytes();
    bus.write(ADDR, &[REG_ALT_MAC, lo, hi])?;
    delay.delay_us(4000);
    // Command echo, up to 32 data bytes, checksum, length. An SMBus block
    // cannot carry the last four bytes of this fixed register window.
    let mut block = [0; 36];
    bus.write_read(ADDR, &[REG_ALT_MAC], &mut block)?;
    let len = usize::from(block[35]);
    if !(4..=36).contains(&len)
        || out.len() > len.saturating_sub(4)
        || block[..2] != [lo, hi]
        || checksum(&block[..len.saturating_sub(2)]) != block[34]
    {
        return Err(HwError::Io);
    }
    out.copy_from_slice(&block[2..2 + out.len()]);
    Ok(())
}

fn status(flags: u16, current: BatteryCurrent, capacity: i32) -> i32 {
    // A 100% display can outlive the charger. Actual discharge wins over
    // the smoothed percentage and a lingering full flag after unplug.
    match current {
        BatteryCurrent::DischargingMa(_) => 2,
        BatteryCurrent::Idle if flags & DSG != 0 => 2,
        _ if flags & FC != 0 || capacity == 100 => 4,
        BatteryCurrent::ChargingMa(_) => 1,
        BatteryCurrent::Idle => 3,
    }
}

// battery_ares uses RM/FCC only for the end regions. The middle uses
// register 0x2c. Scaling all values by 1/90 incorrectly pins 99% to 84.61%.
fn board_target(raw: i32, rsoc: u8) -> i32 {
    match raw {
        ..=990 => (raw.saturating_add(89) / 90).max(0),
        991..=9500 => (i32::from(rsoc) + 4).min(99),
        _ => 100,
    }
}

#[derive(Default)]
/// Per-pack measurement, authentication and smoothing history.
pub struct Gauge {
    /// Most recent complete reading.
    pub reading: Reading,
    /// Charger state supplied by the PMU.
    pub charging: bool,
    /// Enable the board's low-voltage shutdown delay.
    pub shutdown_delay_enabled: bool,
    /// True when the last sample was valid.
    pub ready: bool,
    last_soc: Option<i32>,
    last_smooth_ms: u64,
    last_notification: Option<(Reading, u64)>,
    digest: Option<[u8; 32]>,
    digest_read: bool,
}

impl Gauge {
    /// The most recent complete poll included a valid status word.
    pub fn chip_ok(&self) -> bool {
        self.ready
    }

    fn smooth_soc(
        &mut self,
        raw: i32,
        rsoc: u8,
        current: BatteryCurrent,
        now: u64,
        hold: bool,
    ) -> i32 {
        let mut soc = board_target(raw, rsoc).max(i32::from(hold));
        if let Some(last) = self.last_soc {
            let delta = soc.saturating_sub(last);
            let reversed = match current {
                BatteryCurrent::ChargingMa(_) => delta < 0,
                BatteryCurrent::DischargingMa(_) => delta > 0,
                BatteryCurrent::Idle => false,
            };
            if reversed {
                return last;
            }
            if soc.abs_diff(last) > 1 {
                let interval = if raw >= 10000 { 40000 } else { 10000 };
                if now.saturating_sub(self.last_smooth_ms) < interval {
                    return last;
                }
                soc = last.saturating_add(delta.signum());
            }
        }
        if self.last_soc != Some(soc) {
            self.last_soc = Some(soc);
            self.last_smooth_ms = now;
        }
        soc
    }

    fn sample(
        &mut self,
        bus: &mut impl I2cBus,
        delay: &mut impl Delay,
        now: u64,
    ) -> HwResult<Reading> {
        let temp = i32::from(word(bus, REG_TEMP)?);
        let voltage = i32::from(word(bus, REG_VOLT)?);
        let flags = word(bus, REG_FLAGS)?;
        let current = BatteryCurrent::from_bq_raw(word(bus, REG_CURR)? as i16);
        let avg = BatteryCurrent::from_bq_raw(word(bus, REG_AVG_CURR)? as i16);
        let (rm, fcc) = read_capacity(bus)?;
        let mut rsoc = [0u8];
        bus.write_read(ADDR, &[REG_SOC], &mut rsoc)?;
        if !(2000..=4000).contains(&temp)
            || !(1500..=5500).contains(&voltage)
            || rsoc[0] > 100
            || flags == u16::MAX
        {
            return Err(HwError::Range);
        }
        let mut r = Reading {
            voltage_mv: voltage,
            current,
            average_current: avg,
            temperature_decic: temp - 2730,
            flags,
            relative_soc: rsoc[0],
            raw_soc: rm * 10000 / fcc,
            full_charge_capacity_mah: fcc,
            remaining_capacity_mah: rm,
            soh: i32::from(word(bus, REG_SOH)?),
            cycle_count: i32::from(word(bus, REG_CYCLE)?),
            tte_min: i32::from(word(bus, REG_TTE)?),
            ttf_min: i32::from(word(bus, REG_TTF)?),
            charging_voltage_mv: i32::from(word(bus, REG_CHG_VOLT)?),
            charging_current_ma: i32::from(word(bus, REG_CHG_CURR)?),
            design_capacity_mah: i32::from(word(bus, REG_DESIGN)?),
            qmax_mah: -1,
            ..self.reading
        };
        let mut data = [0; 2];
        if mac_read(bus, delay, 0x0075, &mut data).is_ok() {
            r.qmax_mah = i32::from(u16::from_le_bytes(data));
        }
        // Commit the smoothing history only after all required reads succeed.
        let hold = self.shutdown_delay_enabled && voltage > 3300;
        r.capacity = self.smooth_soc(r.raw_soc, rsoc[0], current, now, hold);
        r.shutdown_delay = hold
            && r.raw_soc == 0
            && r.capacity == 1
            && !self.charging
            && !matches!(current, BatteryCurrent::ChargingMa(_))
            && voltage <= 3400;
        r.status = status(flags, current, r.capacity);
        Ok(r)
    }

    /// Sample the three feedback registers for a PPS transaction. Normal
    /// status polling is ten seconds apart, too slow for the pump ADC
    /// cross-check. Do not advance display smoothing or notify from here.
    pub fn pps_reading(&self, bus: &mut impl I2cBus) -> HwResult<Reading> {
        if !self.ready {
            return Err(HwError::Again);
        }
        let temp = i32::from(word(bus, REG_TEMP)?);
        let current = BatteryCurrent::from_bq_raw(word(bus, REG_CURR)? as i16);
        let voltage_mv = i32::from(word(bus, REG_VOLT)?);
        if !(2000..=4000).contains(&temp) || !(1500..=5500).contains(&voltage_mv) {
            return Err(HwError::Range);
        }
        Ok(Reading {
            voltage_mv,
            current,
            temperature_decic: temp - 2730,
            ..self.reading
        })
    }

    /// Refresh the cache and return whether both supplies need notification.
    pub fn refresh(&mut self, bus: &mut impl I2cBus, delay: &mut impl Delay, now: u64) -> bool {
        match self.sample(bus, delay, now) {
            Ok(next) => {
                self.ready = true;
                self.reading = next;
                let notify = self
                    .last_notification
                    .is_none_or(|(old, at)| next.changed(&old) || now.saturating_sub(at) >= 60000);
                if notify {
                    self.last_notification = Some((next, now));
                }
                notify
            }
            Err(_) => {
                self.ready = false;
                self.last_notification.take().is_some()
            }
        }
    }

    /// Commit a fast-charge command and its checksum and length.
    pub fn set_fastcharge(&mut self, bus: &mut impl I2cBus, on: bool) -> HwResult {
        let frame = [
            REG_ALT_MAC,
            if on { 0x3e } else { 0x3f },
            0,
            u8::from(on),
            0,
        ];
        bus.write(ADDR, &frame)?;
        bus.write(ADDR, &[REG_MAC_CHECKSUM, checksum(&frame[1..]), 6])?;
        self.reading.fastcharge = on;
        Ok(())
    }

    /// Send the userspace challenge to the pack and cache its digest.
    pub fn challenge(
        &mut self,
        bus: &mut impl I2cBus,
        delay: &mut impl Delay,
        input: &[u8],
    ) -> HwResult {
        self.set_authentic(false);
        let input = crate::hw_traits::sysfs_text(input);
        if input.len() != 64 {
            return Err(HwError::Invalid);
        }
        let mut data = [0; 33];
        data[0] = REG_MAC_DATA;
        for (byte, pair) in data[1..].iter_mut().zip(input.as_chunks::<2>().0) {
            let nibble = |v: u8| char::from(v).to_digit(16).ok_or(HwError::Invalid);
            *byte = (nibble(pair[0])? * 16 + nibble(pair[1])?) as u8;
        }
        bus.write(ADDR, &[REG_ALT_MAC, 0, 0])?;
        delay.delay_us(2000);
        bus.write(ADDR, &data)?;
        bus.write(ADDR, &[REG_MAC_CHECKSUM, checksum(&data[1..])])?;
        bus.write(ADDR, &[REG_MAC_LENGTH, 0x24])?;
        delay.delay_us(300000);
        let mut digest = [0; 32];
        bus.write_read(ADDR, &[REG_MAC_DATA], &mut digest)?;
        if digest == [0; 32] || digest == data[1..] {
            return Err(HwError::Io);
        }
        self.digest = Some(digest);
        Ok(())
    }

    /// Mark the current digest as consumed by the verifier.
    pub fn read_digest(&mut self) -> Option<[u8; 32]> {
        self.digest_read = self.digest.is_some();
        self.digest
    }

    /// Accept verification only after userspace has retrieved the digest.
    pub fn set_authentic(&mut self, value: bool) -> bool {
        if value && !self.digest_read {
            return false;
        }
        self.reading.authentic = value;
        self.digest = None;
        self.digest_read = false;
        true
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::mock::{MockDelay, MockI2c};
    use std::vec;

    fn qmax() -> [u8; 36] {
        let mut data = [0; 36];
        data[..4].copy_from_slice(&[0x75, 0, 0x88, 0x13]); // 5000 mAh
        data[34] = 0xef;
        data[35] = 6;
        data
    }

    fn frame(raw_current: i16, rm: u16, mv: u16) -> MockI2c {
        let mut bus = MockI2c::default();
        let raw = raw_current as u16;
        for word in [
            2980, mv, 0, raw, raw, rm, 5000, 95, 75, 100, 50, 4400, 2000, 5000,
        ] {
            bus.replies.push_back(Ok(word.to_le_bytes().to_vec()));
        }
        bus.replies.insert(7, Ok(vec![(rm / 50) as u8]));
        bus.replies.extend([Ok(vec![]), Ok(qmax().to_vec())]);
        bus
    }

    fn refresh(g: &mut Gauge, raw: i16, rm: u16, now: u64) -> Reading {
        let mut bus = frame(raw, rm, 3900);
        g.refresh(&mut bus, &mut MockDelay::default(), now);
        assert!(g.ready);
        assert_eq!(bus.log[3], (ADDR, vec![REG_CURR], 2));
        assert!(bus.replies.is_empty());
        g.reading
    }

    #[test]
    fn bq_direction_and_psy_sign_cover_the_signed_register() {
        use BatteryCurrent::*;
        assert_eq!(BatteryCurrent::from_bq_raw(i16::MIN), DischargingMa(32768));
        assert_eq!(BatteryCurrent::from_bq_raw(0), Idle);
        assert_eq!(BatteryCurrent::from_bq_raw(i16::MAX), ChargingMa(32767));
        for raw in i16::MIN..=i16::MAX {
            assert_eq!(
                BatteryCurrent::from_bq_raw(raw).to_psy_ma(),
                -i32::from(raw)
            );
        }
    }

    #[test]
    fn status_and_smooth_soc_use_direction_even_with_stale_flags() {
        use BatteryCurrent::*;
        for (current, expected, low, high) in [
            (ChargingMa(1), 1, 50, 51),
            (DischargingMa(1), 2, 49, 50),
            (Idle, 3, 49, 51),
        ] {
            assert_eq!(status(0, current, 50), expected);
            let full = if matches!(current, DischargingMa(_)) {
                2
            } else {
                4
            };
            assert_eq!(status(FC, current, 50), full);
            for (raw, soc) in [(0, low), (9000, high)] {
                let mut gauge = Gauge {
                    last_soc: Some(50),
                    ..Gauge::default()
                };
                assert_eq!(
                    gauge.smooth_soc(raw, (raw / 100) as u8, current, 10000, false),
                    soc
                );
            }
        }
    }

    #[test]
    fn charging_minus_2500_rises_and_never_drops() {
        let mut g = Gauge::default();
        let r = refresh(&mut g, 2500, 1800, 0);
        assert_eq!(
            (
                r.current.to_psy_ma(),
                r.average_current.to_psy_ma(),
                r.status
            ),
            (-2500, -2500, 1)
        );
        assert_eq!(refresh(&mut g, 2500, 3000, 9999).capacity, r.capacity);
        assert_eq!(refresh(&mut g, 2500, 3000, 10000).capacity, r.capacity + 1);
        assert_eq!(refresh(&mut g, 2500, 0, 50000).capacity, r.capacity + 1);
        assert_eq!(status(DSG, BatteryCurrent::ChargingMa(2500), 50), 1);
    }

    #[test]
    fn discharging_plus_800_drops_and_never_rises() {
        let mut g = Gauge::default();
        let r = refresh(&mut g, -800, 1800, 0);
        assert_eq!(
            (
                r.current.to_psy_ma(),
                r.average_current.to_psy_ma(),
                r.status
            ),
            (800, 800, 2)
        );
        assert_eq!(refresh(&mut g, -800, 1000, 10000).capacity, r.capacity - 1);
        assert_eq!(refresh(&mut g, -800, 5000, 70000).capacity, r.capacity - 1);
    }

    #[test]
    fn bms_uses_pack_current_and_design_capacity() {
        let mut r = refresh(&mut Gauge::default(), 2500, 5000, 0);
        assert!(!r.fast_charging());
        assert!(!r.charge_done());
        assert_eq!(r.capacity_level(), 5);
        r.flags = FC;
        r.current = BatteryCurrent::ChargingMa(2501);
        r.full_charge_capacity_mah = 4500;
        assert!(r.fast_charging() && r.charge_done());
        assert_eq!(r.bms_soh(5_000_000), 90);
        assert_eq!(r.bms_soh(0), 90);
        assert_eq!(r.bms_soh(4_000_000), 100);
    }

    #[test]
    fn full_idle_and_signed_extremes() {
        for raw in [2500, 0, -800] {
            let r = refresh(&mut Gauge::default(), raw, 5000, 0);
            assert_eq!((r.capacity, r.status), (100, if raw < 0 { 2 } else { 4 }));
        }
        assert_eq!(status(FC, BatteryCurrent::ChargingMa(2500), 99), 4);
        assert_eq!(status(0, BatteryCurrent::Idle, 50), 3);
        assert_eq!(status(DSG, BatteryCurrent::Idle, 50), 2);
        assert_eq!(
            refresh(&mut Gauge::default(), i16::MIN, 100, 0)
                .current
                .to_psy_ma(),
            32768
        );
    }

    #[test]
    fn all_display_percentages_respect_direction_and_step_bounds() {
        for last in 0..=100 {
            for raw in (0..=10000).step_by(50) {
                for current in [
                    BatteryCurrent::ChargingMa(2500),
                    BatteryCurrent::DischargingMa(800),
                ] {
                    let mut g = Gauge {
                        last_soc: Some(last),
                        ..Gauge::default()
                    };
                    let soc = g.smooth_soc(raw, (raw / 100) as u8, current, 40000, false);
                    assert!((0..=100).contains(&soc) && soc.abs_diff(last) <= 1);
                    assert!((soc - last) * current.to_psy_ma() <= 0);
                }
            }
        }
    }

    #[test]
    fn gauge_rsoc_drives_midrange_without_rescaling_remaining_charge() {
        for (rm, rsoc, expected) in [
            (495, 9, 11),
            (496, 10, 14),
            (3650, 75, 79),
            (3650, 76, 80),
            (4450, 89, 93),
            (4450, 90, 94),
            (4450, 91, 95),
            (4750, 96, 99),
            (4751, 96, 100),
        ] {
            let mut bus = frame(-800, rm, 4050);
            bus.replies[7] = Ok(vec![rsoc]);
            let mut gauge = Gauge::default();
            assert!(gauge.refresh(&mut bus, &mut MockDelay::default(), 0));
            assert_eq!(bus.log[7], (ADDR, vec![0x2c], 1));
            assert_eq!(gauge.reading.raw_soc, i32::from(rm) * 2);
            assert_eq!(gauge.reading.capacity, expected);
        }
    }

    #[test]
    fn invalid_rsoc_never_publishes_a_partial_sample() {
        for bad in [Err(HwError::Io), Ok(vec![101]), Ok(vec![255])] {
            let mut gauge = Gauge::default();
            let before = refresh(&mut gauge, -500, 4450, 0);
            let mut bus = frame(-500, 3400, 3810);
            bus.replies[7] = bad;
            assert!(gauge.refresh(&mut bus, &mut MockDelay::default(), 10000));
            assert!(!gauge.chip_ok());
            assert_eq!(gauge.reading, before);
            assert_eq!(gauge.last_soc, Some(before.capacity));
            assert_eq!(gauge.last_smooth_ms, 0);
        }
    }

    #[test]
    fn full_slew_delay_and_depleted_pack_hold() {
        let mut g = Gauge {
            shutdown_delay_enabled: true,
            ..Gauge::default()
        };
        let r = refresh(&mut g, 2500, 1500, 0);
        assert_eq!(refresh(&mut g, 2500, 5000, 39999).capacity, r.capacity);
        assert_eq!(refresh(&mut g, 2500, 5000, 40000).capacity, r.capacity + 1);
        let mut g = Gauge {
            shutdown_delay_enabled: true,
            ..Gauge::default()
        };
        for (mv, capacity, shutdown) in [(3350, 1, true), (3300, 0, false)] {
            g.refresh(&mut frame(-100, 0, mv), &mut MockDelay::default(), 0);
            assert_eq!(
                (g.reading.capacity, g.reading.shutdown_delay),
                (capacity, shutdown)
            );
        }
    }

    #[test]
    fn k10a_display_matches_stock_curve_and_decimal_rate() {
        // 4.14 reference cases, including this handset's 4031 mAh FCC.
        for (rm, rsoc, raw, ui, rate) in [
            (3523u16, 88, 8739, 92, 25),
            (3500, 87, 8682, 91, 25),
            (3217, 80, 7980, 84, 25),
            (2717, 68, 6740, 72, 33),
        ] {
            let mut bus = frame(-520, rm, 4050);
            bus.replies[6] = Ok(4031u16.to_le_bytes().to_vec());
            bus.replies[7] = Ok(vec![rsoc]);
            let mut g = Gauge::default();
            assert!(g.refresh(&mut bus, &mut MockDelay::default(), 0));
            let r = g.reading;
            assert_eq!(
                (
                    r.capacity_raw(),
                    r.capacity,
                    r.soc_decimal(),
                    r.soc_decimal_rate()
                ),
                (raw, ui, 0, rate)
            );
            assert_eq!(r.charge_capacity(), ui);
        }
        for (rsoc, rate) in [
            (0, 38),
            (9, 38),
            (10, 35),
            (19, 35),
            (20, 33),
            (69, 33),
            (70, 30),
            (79, 30),
            (80, 25),
            (89, 25),
            (90, 20),
            (94, 20),
            (95, 10),
            (100, 10),
        ] {
            let r = Reading {
                relative_soc: rsoc,
                capacity: i32::from(rsoc),
                raw_soc: 8739,
                ..Reading::default()
            };
            assert_eq!(r.soc_decimal_rate(), rate);
            assert_eq!(r.soc_decimal(), 39);
        }
    }

    #[test]
    fn live_decimal_boundary_does_not_change_policy_or_display() {
        // On the stock phone RSOC 80 -> 79 preceded the next full sample.
        let reading = Reading {
            capacity: 84,
            raw_soc: 7903,
            relative_soc: 80,
            ..Reading::default()
        };
        let mut bus = MockI2c::default();
        for (result, expected) in [
            (Ok(vec![80]), 25),
            (Ok(vec![79]), 30),
            (Ok(vec![255]), 25),
            (Err(HwError::Io), 25),
        ] {
            bus.replies.push_back(result.clone());
            assert_eq!(reading.display_decimal(&mut bus), 0);
            bus.replies.push_back(result);
            assert_eq!(reading.display_decimal_rate(&mut bus), expected);
            assert_eq!(reading.charge_capacity(), 84);
            assert_eq!(reading.capacity, 84);
        }
        assert_eq!(bus.log, vec![(ADDR, vec![0x2c], 1); 8]);
    }

    #[test]
    fn visible_decimal_uses_a_complete_fresh_pair_or_the_last_valid_ratio() {
        let r = Reading {
            capacity: 100,
            raw_soc: 9925,
            relative_soc: 100,
            ..Reading::default()
        };
        for (rm, fcc, expected) in [
            (4981u16, Ok(5000u16), 62),
            (4981, Ok(0), 25),
            (4981, Ok(8001), 25),
            (u16::MAX, Ok(5000), 25),
            (4981, Err(HwError::Io), 25),
        ] {
            let mut bus = MockI2c::default();
            bus.replies.extend([
                Ok(vec![100]),
                Ok(rm.to_le_bytes().to_vec()),
                fcc.map(|n| n.to_le_bytes().to_vec()),
                Ok(vec![100]),
            ]);
            assert_eq!(r.display_decimal(&mut bus), expected);
            assert_eq!(r.display_decimal_rate(&mut bus), 10);
            assert_eq!(
                bus.log,
                vec![
                    (ADDR, vec![0x2c], 1),
                    (ADDR, vec![0x10], 2),
                    (ADDR, vec![0x12], 2),
                    (ADDR, vec![0x2c], 1),
                ]
            );
            assert_eq!(
                (r.capacity, r.raw_soc, r.charge_capacity()),
                (100, 9925, 100)
            );
        }
    }

    #[test]
    fn threshold_crossing_is_not_delayed_by_ui_smoothing() {
        for (previous, rsoc, raw, limit) in
            [(78, 76, 7550, 80), (93, 91, 9050, 95), (98, 96, 9501, 100)]
        {
            let mut g = Gauge {
                last_soc: Some(previous),
                ..Gauge::default()
            };
            let mut r = Reading {
                relative_soc: rsoc,
                raw_soc: raw,
                ..Reading::default()
            };
            r.capacity = g.smooth_soc(raw, rsoc, BatteryCurrent::ChargingMa(1000), 1000, false);
            assert_eq!(r.capacity, previous);
            assert_eq!(r.charge_capacity(), limit);
            r.relative_soc = rsoc - 4;
            r.raw_soc -= 400;
            assert_eq!(r.charge_capacity(), previous);
        }
    }

    #[test]
    fn display_levels_and_bms_flags_are_independent() {
        for (capacity, level) in [
            (0, 1),
            (1, 2),
            (19, 2),
            (20, 3),
            (79, 3),
            (80, 4),
            (99, 4),
            (100, 5),
        ] {
            let r = Reading {
                capacity,
                ..Reading::default()
            };
            assert_eq!(r.capacity_level(), level);
            assert_eq!(r.bms_capacity_level(), 3);
        }
        for (flags, level) in [(FC, 5), (RCA, 2), (FD, 1)] {
            let r = Reading {
                capacity: 65,
                flags,
                ..Reading::default()
            };
            assert_eq!(r.bms_capacity_level(), level);
            assert_eq!(r.capacity_level(), 3);
        }
        assert_eq!(status(FC | DSG, BatteryCurrent::Idle, 100), 2);
        assert_eq!(status(FC, BatteryCurrent::DischargingMa(200), 100), 2);
    }

    #[test]
    fn charging_a_depleted_pack_holds_one_without_a_shutdown_warning() {
        let mut g = Gauge {
            charging: true,
            shutdown_delay_enabled: true,
            ..Gauge::default()
        };
        assert!(g.refresh(&mut frame(200, 0, 3350), &mut MockDelay::default(), 0));
        assert_eq!((g.reading.capacity, g.reading.shutdown_delay), (1, false));
    }

    #[test]
    fn pps_feedback_is_live_and_does_not_change_public_cache() {
        let mut g = Gauge::default();
        let mut bus = MockI2c::default();
        assert_eq!(g.pps_reading(&mut bus), Err(HwError::Again));
        assert!(bus.log.is_empty());
        let previous = refresh(&mut g, -800, 3300, 10000);
        for data in [3120u16, 1322, 4326] {
            bus.replies.push_back(Ok(data.to_le_bytes().to_vec()));
        }
        let live = g.pps_reading(&mut bus).unwrap();
        assert_eq!(
            (
                live.temperature_decic,
                live.current.to_psy_ma(),
                live.voltage_mv
            ),
            (390, -1322, 4326)
        );
        assert_eq!(live.capacity, previous.capacity);
        assert_eq!(
            bus.log,
            [(ADDR, vec![6], 2), (ADDR, vec![12], 2), (ADDR, vec![8], 2)]
        );
        for i in 0..3 {
            let mut bus = MockI2c::default();
            for data in [3120u16, 1322, 4326] {
                bus.replies.push_back(Ok(data.to_le_bytes().to_vec()));
            }
            bus.replies[i] = Err(HwError::Io);
            assert_eq!(g.pps_reading(&mut bus), Err(HwError::Io));
        }
        for data in [3120u16, 1322, 0] {
            bus.replies.push_back(Ok(data.to_le_bytes().to_vec()));
        }
        assert_eq!(g.pps_reading(&mut bus), Err(HwError::Range));
        assert_eq!(g.reading, previous);
        assert_eq!(g.last_smooth_ms, 10000);
    }

    #[test]
    fn qmax_uses_full_window_and_little_endian_payload() {
        let mut bus = frame(0, 1000, 4000);
        let mut delay = MockDelay::default();
        let mut g = Gauge::default();
        assert!(g.refresh(&mut bus, &mut delay, 0));
        assert_eq!(g.reading.qmax_mah, 5000);
        assert_eq!(delay.elapsed_us, 4000);
        assert_eq!(
            &bus.log[15..],
            &[(ADDR, vec![0x3e, 0x75, 0], 0), (ADDR, vec![0x3e], 36)]
        );
    }

    #[test]
    fn malformed_qmax_does_not_poison_the_pack_sample() {
        for (index, value) in [(0, 0x74), (34, 0xf0), (35, 0), (35, 5), (35, 37)] {
            let mut bus = frame(0, 1000, 4000);
            let mut block = qmax();
            block[index] = value;
            *bus.replies.back_mut().unwrap() = Ok(block.to_vec());
            let mut g = Gauge::default();
            assert!(g.refresh(&mut bus, &mut MockDelay::default(), 0));
            assert_eq!(g.reading.qmax_mah, -1);
            assert!(g.ready);
        }
    }

    #[test]
    fn notifications_follow_last_notified_value_validity_and_heartbeat() {
        let mut g = Gauge::default();
        let mut d = MockDelay::default();
        for (ms, mv, current, notify) in [
            (0, 3900, 1, true),
            (1, 3924, 2500, false),
            (2, 3925, 2500, true),
            (3, 3925, -800, true),
            (60002, 3925, -900, false),
            (60003, 3925, -900, true),
        ] {
            assert_eq!(g.refresh(&mut frame(current, 1500, mv), &mut d, ms), notify);
        }
        let before = g.reading;
        let mut bus = frame(-800, 0, 3900);
        bus.replies[14] = Err(HwError::Io);
        assert!(g.refresh(&mut bus, &mut d, 70000));
        assert!(!g.ready);
        assert_eq!(g.reading, before);
        assert!(!g.refresh(&mut MockI2c::default(), &mut d, 80000));
        assert!(g.refresh(&mut frame(-900, 1500, 3925), &mut d, 90000));
        assert_eq!(g.reading, before);
    }

    #[test]
    fn digest_requires_a_fresh_challenge_and_read() {
        let mut g = Gauge::default();
        let mut d = MockDelay::default();
        let mut bus = MockI2c::default();
        bus.replies.extend([
            Ok(vec![]),
            Ok(vec![]),
            Ok(vec![]),
            Ok(vec![]),
            Ok(vec![7; 32]),
        ]);
        let mut input = [0; 70];
        input[..64].fill(b'a');
        input[64] = b'\n';
        g.challenge(&mut bus, &mut d, &input).unwrap();
        assert_eq!(d.elapsed_us, 302000);
        assert_eq!(bus.log[1].1[1..], [0xaa; 32]);
        assert_eq!(bus.log[2].1, [0x60, 0xbf]);
        assert_eq!(bus.log[3].1, [0x61, 0x24]);
        assert!(!g.set_authentic(true));
        assert_eq!(g.read_digest(), Some([7; 32]));
        assert!(g.set_authentic(true));
        assert!(g.reading.authentic);
        assert_eq!(g.read_digest(), None);
        assert_eq!(
            g.challenge(&mut bus, &mut d, &[b'x'; 64]),
            Err(HwError::Invalid)
        );
        assert!(!g.reading.authentic);
        assert!(!g.set_authentic(true));
    }

    #[test]
    fn reject_echo_and_empty_digest() {
        for byte in [0xaa, 0] {
            let mut g = Gauge::default();
            let mut bus = MockI2c::default();
            bus.replies.extend([
                Ok(vec![]),
                Ok(vec![]),
                Ok(vec![]),
                Ok(vec![]),
                Ok(vec![byte; 32]),
            ]);
            assert_eq!(
                g.challenge(&mut bus, &mut MockDelay::default(), &[b'A'; 64]),
                Err(HwError::Io)
            );
            assert_eq!(g.read_digest(), None);
        }
    }

    #[test]
    fn fastcharge_commits_only_after_tail_write() {
        let mut g = Gauge::default();
        let mut bus = MockI2c::default();
        bus.replies
            .extend([Ok(vec![]), Ok(vec![]), Ok(vec![]), Err(HwError::Timeout)]);
        g.set_fastcharge(&mut bus, true).unwrap();
        assert_eq!(bus.log[0].1, [0x3e, 0x3e, 0, 1, 0]);
        assert_eq!(bus.log[1].1, [0x60, 0xc0, 6]);
        assert_eq!(g.set_fastcharge(&mut bus, false), Err(HwError::Timeout));
        assert!(g.reading.fastcharge);
    }

    #[test]
    fn linux_health_and_time_units() {
        for (mv, temp, health) in [
            (4300, 250, Health::Good),
            (4600, 250, Health::Overvoltage),
            (3800, 580, Health::Overheat),
            (3700, 0, Health::Cold),
            (3000, 200, Health::Dead),
        ] {
            assert_eq!(
                Reading {
                    voltage_mv: mv,
                    temperature_decic: temp,
                    ..Reading::default()
                }
                .health(),
                health
            );
        }
        assert_eq!((Health::Good as i32, TECHNOLOGY_LIPO), (1, 3));
        for (minutes, expected) in [
            (0, Some(0)),
            (12, Some(720)),
            (65534, Some(3932040)),
            (65535, None),
        ] {
            let r = Reading {
                tte_min: minutes,
                ttf_min: minutes,
                ..Reading::default()
            };
            assert_eq!(r.time_to_full(), expected);
            assert_eq!(r.time_to_empty(), expected);
        }
    }

    #[test]
    fn manufacturer_mac_requires_valid_echo_length_and_checksum() {
        let mut frame = [0u8; 36];
        frame[0] = 0x4c;
        frame[2..10].copy_from_slice(b"MIxxxx5B");
        frame[34] = checksum(&frame[..34]);
        frame[35] = 36;
        for corrupt in [None, Some(0), Some(34), Some(35)] {
            let mut reply = frame;
            if let Some(i) = corrupt {
                reply[i] = 0;
            }
            let mut bus = MockI2c::default();
            bus.replies.extend([Ok(vec![]), Ok(reply.to_vec())]);
            let pack = Pack::read(&mut bus, &mut MockDelay::default(), 4380);
            assert_eq!(bus.log[0], (ADDR, vec![REG_ALT_MAC, 0x4c, 0], 0));
            assert_eq!(
                pack.termination_current(),
                if corrupt.is_some() { -200 } else { 55 }
            );
        }
    }

    #[test]
    fn stock_bms_attributes() {
        let pack = Pack::decode(*b"MIxxxx5B", 0);
        assert_eq!(
            (pack.termination_current(), pack.recharge_vbat()),
            (55, 4255)
        );
        assert_eq!(Pack::decode(*b"MIxxxx5B", 4380).recharge_vbat(), 4380);
        assert_eq!(Pack::decode([0; 8], 0).termination_current(), -200);
        let mut g = Gauge::default();
        assert!(!g.chip_ok());
        g.ready = true;
        g.reading.raw_soc = 42;
        g.reading.shutdown_delay = true;
        assert!(g.chip_ok() && g.reading.shutdown_delayed());
        assert_eq!(g.reading.capacity_raw(), 42);
    }
}
