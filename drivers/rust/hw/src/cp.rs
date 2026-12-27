// SPDX-License-Identifier: GPL-2.0-only
//! BQ25970 and SC8551 standalone charge pumps on the two Chopin I²C buses.
#![forbid(unsafe_code)]

use crate::hw_traits::{Delay, HwError, HwResult, I2cBus};

/// Master address on I²C9.
pub const MASTER: u16 = 0x65;
/// Slave address on I²C0.
pub const SLAVE: u16 = 0x66;
const CHG: u8 = 0x0c;
const WDT: u8 = 0x0b;
const ALARM: u8 = 0x0d;
const FAULT_STATUS: u8 = 0x10;
const FAULT: u8 = 0x11;
const ENABLE: u8 = 0x80;

// Protection and alarm thresholds, die monitoring, ADC and 5s watchdog.
const SETTINGS: [(u8, u8, u8); 16] = [
    (0x00, 0xbf, ((4650 - 3500) / 25) as u8),
    (0x01, 0xbf, ((4625 - 3500) / 25) as u8),
    (0x02, 0xff, ((7000 - 2000) / 100) as u8),
    (0x03, 0xff, ((6000 - 2000) / 100) as u8),
    (0x05, 0x07, 2),
    (0x06, 0xff, ((12000 - 5950) / 50) as u8),
    (0x07, 0xff, ((11000 - 6000) / 50) as u8),
    (0x08, 0x8f, ((3750 - 1000) / 250) as u8),
    (0x09, 0xff, (3500 / 50) as u8),
    (0x2a, 0xff, ((75 - 30) * 2) as u8),
    (0x2b, 0xfc, 0x80),
    (0x0c, 0x87, 0x06),
    (0x0b, 0x87, 2),
    (0x0f, 0xc9, 0xc9),
    (0x12, 0x47, 0x47),
    (0x2e, 0x08, 0x08),
];

// K10A SC8551A, ID 0x51. Both stock devices read zero at the BQ-only
// alert thresholds 01/03/07/09/2a. Never use them as writable registers.
// Use the SC8551 protection map for the actual trips. The SC bus OVP
// base is 6000 mV. 0x78 keeps the specified 12 V limit (stock wrote 0x79).
// Keep the interrupt and regulation defaults, and the 5 s watchdog.
const SC8551A: u8 = 0x51;
const SC_SETTINGS: [(u8, u8, u8); 7] = [
    (0x00, 0xbf, ((4650 - 3500) / 25) as u8),
    (0x02, 0xff, ((7000 - 2000) / 100) as u8),
    (0x05, 0x07, 2),
    (0x06, 0xff, ((12000 - 6000) / 50) as u8),
    (0x08, 0x8f, ((3750 - 1000) / 250) as u8),
    (0x2e, 0x08, 0x08),
    (WDT, 0x87, 2),
];

#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
/// One coherent set of pump register and ADC readings.
pub struct Telemetry {
    /// Device ID used for ADC scaling.
    pub part: u8,
    /// Charge enable bit.
    pub enabled: bool,
    /// Converter switching and error bits.
    pub status: u8,
    /// Watchdog configuration and timeout.
    pub watchdog: u8,
    /// Regulation alarm bits.
    pub alarm: u8,
    /// Active or latched protection faults.
    pub fault: u8,
    /// Input current in mA.
    pub ibus: i32,
    /// Bus voltage in mV.
    pub vbus: i32,
    /// Adapter voltage in mV.
    pub vac: i32,
    /// Output voltage in mV.
    pub vout: i32,
    /// Battery voltage in mV.
    pub vbat: i32,
    /// Battery current in mA.
    pub ibat: i32,
    /// Bus thermistor ADC reading.
    pub tbus: i32,
    /// Battery thermistor ADC reading.
    pub tbat: i32,
    /// Die temperature in tenths of a degree Celsius.
    pub tdie: i32,
}

impl Telemetry {
    // Preserve the raw status bits and implement K10A advance warnings
    // from the SC8551A ADC. Never clear a reported hardware fault.
    fn apply_sc_alerts(&mut self) {
        if self.part != SC8551A {
            return;
        }
        self.alarm |= u8::from(self.vbat >= 4625) << 7
            | u8::from(self.ibat >= 6000) << 6
            | u8::from(self.vbus >= 11000) << 5
            | u8::from(self.ibus >= 3500) << 4;
        if self.tdie >= 750 {
            self.fault |= 1;
        }
    }
}

/// Convert a signed-magnitude ADC word to the channel's engineering units.
pub fn adc_value(part: u8, reg: u8, word: u16) -> i32 {
    let mut raw = i32::from(word & 0x7fff);
    if word & 0x8000 != 0 {
        raw = raw.saturating_neg();
    }
    if reg == 0x26 {
        return raw.saturating_mul(5);
    }
    let south = part == 0 || part == 0x51;
    if !south {
        return raw;
    }
    match reg {
        0x16 => raw.saturating_mul(25) / 16,
        0x18 => raw.saturating_mul(15) / 4,
        0x1a => raw.saturating_mul(5),
        0x1c => raw.saturating_mul(5) / 4,
        0x1e => (raw * 503 + raw.signum() * 200) / 400,
        0x20 => raw.saturating_mul(25) / 8,
        _ => raw,
    }
}

/// One independently addressed charge pump.
pub struct Pump<B> {
    bus: B,
    addr: u16,
    part: u8,
    // Until SC8551A has acknowledged an enable, a zero read may be stale.
    pending_enable: bool,
}

impl<B: I2cBus> Pump<B> {
    /// Read and validate the device ID.
    pub fn detect(mut bus: B, addr: u16) -> HwResult<Self> {
        let mut id = [0];
        bus.write_read(addr, &[0x13], &mut id)?;
        match id[0] {
            part @ (0 | 0x10 | 0x16 | 0x51) => Ok(Self {
                bus,
                addr,
                part,
                pending_enable: false,
            }),
            _ => Err(HwError::NoDev),
        }
    }

    fn byte(&mut self, reg: u8) -> HwResult<u8> {
        let mut value = [0];
        self.bus.write_read(self.addr, &[reg], &mut value)?;
        Ok(value[0])
    }

    fn update(&mut self, reg: u8, mask: u8, bits: u8) -> HwResult {
        let next = (self.byte(reg)? & !mask) | (bits & mask);
        self.bus.write(self.addr, &[reg, next])?;
        if self.byte(reg)? & mask != next & mask {
            return Err(HwError::Io);
        }
        Ok(())
    }

    fn channel(&mut self, reg: u8) -> HwResult<i32> {
        let mut bytes = [0; 2];
        self.bus.write_read(self.addr, &[reg], &mut bytes)?;
        Ok(adc_value(self.part, reg, u16::from_be_bytes(bytes)))
    }

    /// Sample status and all nine big-endian ADC channels.
    pub fn sample(&mut self) -> HwResult<Telemetry> {
        let mut sample = Telemetry {
            part: self.part,
            enabled: self.byte(CHG)? & ENABLE != 0,
            status: self.byte(0x0a)?,
            watchdog: self.byte(WDT)?,
            alarm: self.byte(ALARM)?,
            fault: self.byte(FAULT_STATUS)? | self.byte(FAULT)?,
            ibus: self.channel(0x16)?,
            vbus: self.channel(0x18)?,
            vac: self.channel(0x1a)?,
            vout: self.channel(0x1c)?,
            vbat: self.channel(0x1e)?,
            ibat: self.channel(0x20)?,
            tbus: self.channel(0x22)?,
            tbat: self.channel(0x24)?,
            tdie: self.channel(0x26)?,
        };
        sample.apply_sc_alerts();
        Ok(sample)
    }

    /// Pack the alarm above the fault byte for the legacy API.
    pub fn faults(&mut self) -> u32 {
        u32::from(self.byte(FAULT).unwrap_or(0)) | (u32::from(self.byte(ALARM).unwrap_or(0)) << 8)
    }

    /// Request a register reset.
    pub fn reset(&mut self) -> HwResult {
        // RESET is self-clearing. Do not require it to stay set for readback.
        let value = self.byte(WDT)? | 0x80;
        self.bus.write(self.addr, &[WDT, value])
    }

    fn is_southchip(&self) -> bool {
        self.part == 0 || self.part == 0x51
    }

    /// Keep all channels converting while idle for QC and PPS negotiation.
    pub fn enable_adc(&mut self, on: bool) -> HwResult {
        if on {
            self.update(0x15, 0xff, 0)?;
            self.update(0x14, 0xff, 0x80)
        } else {
            self.update(0x14, 0x80, 0)
        }
    }

    /// Both shutdown operations must run, including after aborted PM.
    pub fn suspend(&mut self, blocked: &mut bool) -> HwResult {
        *blocked = true;
        self.disable().and(self.enable_adc(false))
    }

    /// Never publish stale ADC values or trust an uncertain switch state.
    pub fn resume(&mut self, blocked: &mut bool) -> HwResult {
        *blocked = true;
        self.disable()?;
        self.enable_adc(true)?;
        *blocked = false;
        Ok(())
    }

    fn settings(&self) -> &'static [(u8, u8, u8)] {
        if self.part == SC8551A {
            &SC_SETTINGS
        } else {
            &SETTINGS
        }
    }

    fn configure(&mut self) -> HwResult {
        if self.byte(CHG)? & 0xe0 != 0 {
            return Err(HwError::Busy);
        }
        if self.is_southchip() {
            self.update(0x31, 0x01, 0)?; // DIV2
            if self.addr == SLAVE {
                // Dual standalone slave uses the master's VBUS range check.
                self.update(0x35, 0x40, 0x40)?;
            }
        }
        self.enable_adc(true)?;
        for &(reg, mask, bits) in self.settings() {
            self.update(reg, mask, bits)?;
        }
        Ok(())
    }

    /// Stop switching and disarm the idle watchdog.
    pub fn disable(&mut self) -> HwResult {
        let mut result = Err(HwError::Io);
        for _ in 0..3 {
            result = match self.byte(CHG) {
                Ok(v) if v & ENABLE == 0 && !self.pending_enable => Ok(()),
                Ok(_) => self.update(CHG, ENABLE, 0),
                Err(e) => Err(e),
            };
            if result.is_ok() {
                break;
            }
        }
        result?;
        if self.part == SC8551A {
            // Do not disarm the watchdog while conversion may still be live.
            if self.byte(0x0a)? & 4 != 0 {
                return Err(HwError::Busy);
            }
            self.pending_enable = false;
        }
        // Stop an idle watchdog from resetting continuous ADC mode.
        if self.byte(WDT)? & 4 == 0 {
            self.update(WDT, 0x84, 4)?;
        }
        Ok(())
    }

    // The K10A policy waits 30 ms after each CHG_EN write. The SC8551A
    // on this board still returned 0x07 at +205 us and later switched to
    // 0x87. An immediate readback must not send it into idle WDT mode.
    fn start(&mut self, delay: &mut impl Delay) -> HwResult {
        if self.part != SC8551A {
            self.update(CHG, ENABLE, ENABLE)?;
            delay.delay_us(30_000);
            return Ok(());
        }
        let ctrl = self.byte(CHG)?;
        if ctrl & 0xe0 != 0 || self.pending_enable {
            return Err(HwError::Busy);
        }
        // Even a failed bus transfer can leave a request pending. On an
        // error the caller must explicitly cancel it before releasing WDT.
        self.pending_enable = true;
        self.bus.write(self.addr, &[CHG, ctrl | ENABLE])?;
        // This board still read 0x07 after 35.6 ms, yet a different
        // trace showed switching by 131 ms. Re-sample after the stock
        // delay without reissuing CHG_EN or increasing the PPS contract.
        // Only standby/starting can be transient. A fault, lost watchdog,
        // changed configuration or I/O error aborts on the first sample.
        for _ in 0..5 {
            delay.delay_us(30_000);
            let charge = self.byte(CHG)?;
            let state = self.byte(0x0a)?;
            if charge & !ENABLE != ctrl
                || state & !4 != 0
                || self.byte(WDT)? & 0x8f != 2
                || self.byte(ALARM)? & 0x80 != 0
                || self.byte(FAULT_STATUS)? != 0
                || self.byte(FAULT)? != 0
            {
                return Err(HwError::Io);
            }
            if charge & ENABLE != 0 && state == 4 {
                self.pending_enable = false;
                return Ok(());
            }
        }
        Err(HwError::Io)
    }

    /// Configure and verify a settled pump, or put it in standby.
    pub fn enable(&mut self, on: bool, delay: &mut impl Delay) -> HwResult {
        if !on {
            return self.disable();
        }
        self.configure()?;
        if let Err(err) = self.start(delay) {
            let _ = self.disable();
            return Err(err);
        }
        Ok(())
    }
}

#[derive(Clone, Copy)]
/// Limits and mode for a charging session.
pub struct Request {
    /// Requested bus voltage in mV.
    pub mv: i32,
    /// Gauge reference voltage in mV.
    pub vbat: i32,
    /// Use both pumps instead of the slave alone.
    pub dual: bool,
    /// Configure and start before taking the running sample.
    pub start: bool,
    /// Aggregate battery-current ceiling in mA.
    pub max_ibat: i32,
}

#[derive(Debug, PartialEq, Eq)]
/// Combined measurements for the PPS regulator.
pub struct Totals {
    /// Total bus current in mA.
    pub ibus: i32,
    /// Total battery current in mA.
    pub ibat: i32,
    /// Smallest active bus current in mA.
    pub min_ibus: i32,
    reduce: bool,
}

/// Verdict for one pump including the session's aggregate limits.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum PumpHealth {
    /// Continue at the current setpoint.
    Nominal,
    /// Continue switching at a lower PPS setpoint.
    StepDown,
    /// Stop both pumps.
    Fault,
}

impl Totals {
    /// Only successful measurements reach the legacy PPS output.
    pub fn step_down(&self) -> bool {
        self.reduce
    }

    fn evaluate(&self, t: Telemetry, req: Request, running: bool) -> PumpHealth {
        // Alarm bits 6:4 request PPS backoff. Faults (including TSBAT),
        // BAT_OVP_ALM and loss of switching are independent hard stops.
        if t.fault != 0
            || t.alarm & 0x80 != 0
            || t.status & 0xfb != 0
            || t.watchdog & 0x8f != 2
            || t.enabled != running
            || (running && t.status & 4 == 0)
            || !(-100..3750).contains(&t.ibus)
            || !(-200..7000).contains(&t.ibat)
            || !(3400..4460).contains(&t.vbat)
            || !(1..=850).contains(&t.tdie)
            || t.vbus.abs_diff(req.mv) > 250
            || t.vbat.abs_diff(req.vbat) > 150
            || !(0..=950).contains(&(i64::from(t.vbus) - 2 * i64::from(t.vbat)))
            || self.ibat.saturating_add(t.ibat)
                > req.max_ibat.min(if req.dual { 12400 } else { 6000 })
            || (!running
                && (t.ibus > 100
                    || t.ibat > 200
                    || !(-100..=100).contains(&self.ibus.saturating_add(t.ibus))
                    || !(-200..=200).contains(&self.ibat.saturating_add(t.ibat))))
        {
            PumpHealth::Fault
        } else if t.alarm & 0x70 != 0 || t.ibus >= 3500 || t.ibat >= 6000 {
            PumpHealth::StepDown
        } else {
            PumpHealth::Nominal
        }
    }

    fn check(&mut self, t: Telemetry, req: Request, running: bool) -> HwResult {
        match self.evaluate(t, req, running) {
            PumpHealth::Nominal => (),
            PumpHealth::StepDown => self.reduce = true,
            PumpHealth::Fault => return Err(HwError::Range),
        }
        self.ibus = self.ibus.saturating_add(t.ibus);
        self.ibat = self.ibat.saturating_add(t.ibat);
        self.min_ibus = self.min_ibus.min(t.ibus);
        Ok(())
    }
}

fn measure<B: I2cBus>(
    master: &mut Pump<B>,
    slave: &mut Pump<B>,
    req: Request,
    running: bool,
) -> HwResult<Totals> {
    let mut totals = Totals {
        ibus: 0,
        ibat: 0,
        min_ibus: i32::MAX,
        reduce: false,
    };
    if req.dual {
        totals.check(master.sample()?, req, running)?;
    } else if master.byte(CHG)? & ENABLE != 0 {
        return Err(HwError::Range);
    }
    totals.check(slave.sample()?, req, running)?;
    Ok(totals)
}

/// Start or poll the active pumps and stop both on a hard error.
pub fn control<B: I2cBus>(
    master: &mut Pump<B>,
    slave: &mut Pump<B>,
    req: Request,
    delay: &mut impl Delay,
) -> HwResult<Totals> {
    let result = (|| {
        if req.start {
            slave.configure()?;
            if req.dual {
                master.configure()?;
            }
            // Only apply the idle-current limits before enabling switching.
            measure(master, slave, req, false)?;
            if req.dual {
                master.start(delay)?;
                if master.byte(0x0a)? != 4
                    || master.byte(FAULT_STATUS)? != 0
                    || master.byte(FAULT)? != 0
                {
                    return Err(HwError::Range);
                }
            }
            slave.start(delay)?;
        }
        measure(master, slave, req, true)
    })();
    if result.is_err() {
        // Always attempt both, in K10A master-first shutdown order.
        let _ = master.disable();
        let _ = slave.disable();
    }
    result
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::mock::{MockDelay, MockI2c};
    use std::vec;

    const REQ: Request = Request {
        mv: 8500,
        vbat: 4000,
        dual: true,
        start: false,
        max_ibat: 12400,
    };
    const NORMAL: Telemetry = Telemetry {
        part: 0x16,
        enabled: true,
        status: 4,
        watchdog: 2,
        alarm: 0,
        fault: 0,
        ibus: 2000,
        vbus: 8500,
        vac: 8500,
        vout: 4050,
        vbat: 4000,
        ibat: 4000,
        tbus: 0,
        tbat: 0,
        tdie: 350,
    };

    fn pump(addr: u16) -> Pump<MockI2c> {
        let mut bus = MockI2c::default();
        bus.replies.push_back(Ok(vec![NORMAL.part]));
        Pump::detect(bus, addr).unwrap()
    }

    fn sample(p: &mut Pump<MockI2c>, t: Telemetry) {
        for b in [
            if t.enabled { 0x86 } else { 6 },
            t.status,
            t.watchdog,
            t.alarm,
            0,
            t.fault,
        ] {
            p.bus.replies.push_back(Ok(vec![b]));
        }
        for word in [
            t.ibus,
            t.vbus,
            t.vac,
            t.vout,
            t.vbat,
            t.ibat,
            t.tbus,
            t.tbat,
            t.tdie / 5,
        ] {
            p.bus
                .replies
                .push_back(Ok((word as u16).to_be_bytes().to_vec()));
        }
    }

    fn update(p: &mut Pump<MockI2c>, from: u8, to: u8) {
        p.bus
            .replies
            .extend([Ok(vec![from]), Ok(vec![]), Ok(vec![to])]);
    }

    fn shutdown(p: &mut Pump<MockI2c>) {
        p.bus.replies.push_back(Ok(vec![0x86]));
        update(p, 0x86, 6);
        p.bus.replies.push_back(Ok(vec![2]));
        update(p, 2, 6);
    }

    fn assert_off(p: Pump<MockI2c>) {
        assert!(p.bus.replies.is_empty());
        let writes: std::vec::Vec<_> = p.bus.log.into_iter().filter(|e| e.2 == 0).collect();
        assert_eq!(
            writes,
            [(p.addr, vec![CHG, 6], 0), (p.addr, vec![WDT, 6], 0)]
        );
    }

    #[test]
    fn faults_take_priority_over_step_down() {
        let totals = Totals {
            ibus: 0,
            ibat: 0,
            min_ibus: i32::MAX,
            reduce: false,
        };
        let soft = Telemetry {
            alarm: 0x70,
            ..NORMAL
        };
        assert_eq!(totals.evaluate(NORMAL, REQ, true), PumpHealth::Nominal);
        assert_eq!(totals.evaluate(soft, REQ, true), PumpHealth::StepDown);
        assert_eq!(
            totals.evaluate(Telemetry { fault: 1, ..soft }, REQ, true),
            PumpHealth::Fault
        );
    }

    #[test]
    fn soft_limits_request_step_down_without_writes() {
        for (alarm, ibus, ibat, reduce) in [
            (0x10, 2000, 4000, true),
            (0x20, 2000, 4000, true),
            (0x40, 2000, 4000, true),
            (0, 3500, 4000, true),
            (0, 3749, 4000, true),
            (0, 2000, 6000, true),
            (0, 2000, 6999, true),
            (0, 3499, 5999, false),
        ] {
            let (mut m, mut s) = (pump(MASTER), pump(SLAVE));
            sample(
                &mut m,
                Telemetry {
                    alarm,
                    ibus,
                    ibat,
                    ..NORMAL
                },
            );
            sample(&mut s, NORMAL);
            let total = control(&mut m, &mut s, REQ, &mut MockDelay::default()).unwrap();
            assert_eq!(
                total,
                Totals {
                    ibus: ibus + 2000,
                    ibat: ibat + 4000,
                    min_ibus: 2000,
                    reduce,
                }
            );
            for p in [m, s] {
                assert!(p.bus.log.iter().all(|(a, _, len)| *a == p.addr && *len > 0));
            }
        }
    }

    #[test]
    fn live_tsbat_fault_stops_both_even_when_latch_is_clear() {
        let (mut m, mut s) = (pump(MASTER), pump(SLAVE));
        sample(&mut m, NORMAL);
        m.bus.replies[4] = Ok(vec![0x04]);
        shutdown(&mut m);
        shutdown(&mut s);
        assert_eq!(
            control(&mut m, &mut s, REQ, &mut MockDelay::default()),
            Err(HwError::Range)
        );
        assert_eq!(m.bus.log[5].1, [FAULT_STATUS]);
        assert_off(m);
        assert_off(s);
    }

    #[test]
    fn ovp_ocp_tsbat_override_backoff_and_stop_both() {
        for fault in [0x80, 0x40, 0x20, 0x10, 0x08, 0x04, 0x02, 0x01] {
            fatal(Telemetry { fault, ..NORMAL }, REQ);
        }
    }

    fn fatal(t: Telemetry, req: Request) {
        let (mut m, mut s) = (pump(MASTER), pump(SLAVE));
        sample(
            &mut m,
            Telemetry {
                alarm: 0x70,
                ..NORMAL
            },
        );
        sample(&mut s, t);
        shutdown(&mut m);
        shutdown(&mut s);
        assert_eq!(
            control(&mut m, &mut s, req, &mut MockDelay::default()),
            Err(HwError::Range)
        );
        assert_off(m);
        assert_off(s);
    }

    #[test]
    fn hard_limits_and_aggregate_cap_are_independent_of_reduce() {
        for t in [
            Telemetry {
                ibus: 3750,
                ..NORMAL
            },
            Telemetry {
                ibat: 7000,
                ..NORMAL
            },
            Telemetry {
                vbus: 8249,
                ..NORMAL
            },
            Telemetry {
                vbus: 8751,
                ..NORMAL
            },
            Telemetry {
                vbat: 3849,
                ..NORMAL
            },
            Telemetry {
                vbat: 4151,
                ..NORMAL
            },
            Telemetry {
                tdie: 855,
                ..NORMAL
            },
            Telemetry { tdie: 0, ..NORMAL },
            Telemetry {
                alarm: 0x80,
                ..NORMAL
            },
            Telemetry {
                status: 0,
                ..NORMAL
            },
            Telemetry {
                watchdog: 10,
                ..NORMAL
            },
            Telemetry {
                enabled: false,
                ..NORMAL
            },
        ] {
            fatal(t, REQ);
        }
        fatal(
            NORMAL,
            Request {
                max_ibat: 7999,
                ..REQ
            },
        );
    }

    #[test]
    fn transport_failure_still_attempts_both_disables() {
        let (mut m, mut s) = (pump(MASTER), pump(SLAVE));
        m.bus.replies.push_back(Err(HwError::Timeout));
        shutdown(&mut m);
        shutdown(&mut s);
        assert_eq!(
            control(&mut m, &mut s, REQ, &mut MockDelay::default()),
            Err(HwError::Timeout)
        );
        assert_off(m);
        assert_off(s);
    }

    fn configure_replies(p: &mut Pump<MockI2c>) {
        p.bus.replies.push_back(Ok(vec![0]));
        if matches!(p.part, 0 | 0x51) {
            update(p, 1, 0);
            if p.addr == SLAVE {
                update(p, 1, 0x41);
            }
        }
        update(p, 0xff, 0);
        update(p, 0, 0x80);
        for &(_, _, value) in p.settings() {
            update(p, 0, value);
        }
    }

    #[test]
    fn cp_suspend_error_matrix() {
        for switch in [false, true] {
            for adc in [false, true] {
                let mut p = pump(MASTER);
                if switch {
                    p.bus.replies.extend([const { Err(HwError::Busy) }; 3]);
                } else {
                    shutdown(&mut p);
                }
                if adc {
                    p.bus.replies.push_back(Err(HwError::Io));
                } else {
                    update(&mut p, 0x80, 0);
                }
                let mut blocked = false;
                assert_eq!(
                    p.suspend(&mut blocked),
                    if switch {
                        Err(HwError::Busy)
                    } else if adc {
                        Err(HwError::Io)
                    } else {
                        Ok(())
                    }
                );
                assert!(blocked && p.bus.replies.is_empty());
                for fail in 0..=6 {
                    let mut q = pump(MASTER);
                    q.bus.replies.extend([Ok(vec![0]), Ok(vec![4])]);
                    update(&mut q, 1, 0);
                    update(&mut q, 0, 0x80);
                    if fail < 6 {
                        q.bus.replies[2 + fail] = Err(HwError::Io);
                    }
                    assert_eq!(q.resume(&mut blocked).is_ok(), fail == 6);
                    assert_eq!(blocked, fail < 6);
                }
            }
        }
    }

    #[test]
    fn continuous_adc_and_suspend_preserve_other_bits() {
        let mut p = pump(MASTER);
        update(&mut p, 0xff, 0);
        update(&mut p, 0xff, 0x80);
        update(&mut p, 0x83, 3);
        p.enable_adc(true).unwrap();
        p.enable_adc(false).unwrap();
        let writes: std::vec::Vec<_> = p
            .bus
            .log
            .into_iter()
            .filter(|e| e.2 == 0)
            .map(|e| e.1)
            .collect();
        assert_eq!(writes, [[0x15, 0], [0x14, 0x80], [0x14, 3]]);
    }

    #[test]
    fn only_southchip_uses_div2_and_slave_range_registers() {
        for part in [0, 0x51, 0x10, 0x16] {
            for addr in [MASTER, SLAVE] {
                let mut p = pump(addr);
                p.part = part;
                configure_replies(&mut p);
                p.configure().unwrap();
                let south = matches!(part, 0 | 0x51);
                for (reg, value, expected) in
                    [(0x31, 0, south), (0x35, 0x41, south && addr == SLAVE)]
                {
                    assert_eq!(p.bus.log.iter().any(|e| e.1[0] == reg), expected);
                    assert_eq!(p.bus.log.contains(&(addr, vec![reg, value], 0)), expected);
                }
            }
        }
    }

    #[test]
    fn sc8551a_checks_real_trip_registers_on_both_buses() {
        for addr in [MASTER, SLAVE] {
            let mut p = pump(addr);
            p.part = SC8551A;
            configure_replies(&mut p);
            p.configure().unwrap();
            let writes: std::vec::Vec<_> = p
                .bus
                .log
                .iter()
                .filter(|e| e.2 == 0)
                .map(|e| e.1.clone())
                .collect();
            assert!(writes.ends_with(&[
                vec![0, 0x2e],
                vec![2, 0x32],
                vec![5, 2],
                vec![6, 0x78],
                vec![8, 0x0b],
                vec![0x2e, 8],
                vec![WDT, 2],
            ]));
            assert!(!writes
                .iter()
                .any(|w| matches!(w[0], 1 | 3 | 7 | 9 | 0x2a | 0x2b)));
            for i in 0..SC_SETTINGS.len() {
                let mut p = pump(addr);
                p.part = SC8551A;
                configure_replies(&mut p);
                let idx = p.bus.replies.len() - 3 * (SC_SETTINGS.len() - i) + 2;
                p.bus.replies[idx] = Ok(vec![0]);
                assert_eq!(p.enable(true, &mut MockDelay::default()), Err(HwError::Io));
                assert!(!p.bus.log.iter().any(|e| e.2 == 0 && e.1[0] == CHG));
            }
        }
        let mut ti = pump(MASTER);
        configure_replies(&mut ti);
        // A zero readback for BQ's programmable BAT_OVP_ALM is still fatal.
        ti.bus.replies[12] = Ok(vec![0]);
        assert_eq!(ti.enable(true, &mut MockDelay::default()), Err(HwError::Io));
        assert!(ti.bus.log.contains(&(MASTER, vec![1, 0x2d], 0)));
    }

    #[test]
    fn sc8551a_software_alerts_preserve_hardware_faults() {
        let mut t = Telemetry {
            part: SC8551A,
            alarm: 6,
            fault: 0x10,
            vbat: 4624,
            ibat: 5999,
            vbus: 10999,
            ibus: 3499,
            tdie: 749,
            ..NORMAL
        };
        t.apply_sc_alerts();
        assert_eq!((t.alarm, t.fault), (6, 0x10));
        t.vbat += 1;
        t.ibat += 1;
        t.vbus += 1;
        t.ibus += 1;
        t.tdie += 1;
        t.apply_sc_alerts();
        assert_eq!((t.alarm, t.fault), (0xf6, 0x11));
        let mut ti = Telemetry {
            part: 0x16,
            alarm: 0,
            fault: 0,
            ..t
        };
        ti.apply_sc_alerts();
        assert_eq!((ti.alarm, ti.fault), (0, 0));
    }

    #[test]
    fn adc_offsets_are_bounded_at_idle_and_while_switching() {
        let totals = Totals {
            ibus: 0,
            ibat: 0,
            min_ibus: 0,
            reduce: false,
        };
        for running in [false, true] {
            let check = |ibus, ibat| {
                totals.evaluate(
                    Telemetry {
                        ibus,
                        ibat,
                        enabled: running,
                        status: if running { 4 } else { 0 },
                        ..NORMAL
                    },
                    REQ,
                    running,
                )
            };
            assert_eq!(check(-100, -200), PumpHealth::Nominal);
            assert_eq!(check(100, 200), PumpHealth::Nominal);
            assert_eq!(check(-101, 0), PumpHealth::Fault);
            assert_eq!(check(0, -201), PumpHealth::Fault);
            assert_eq!(check(101, 0) == PumpHealth::Nominal, running);
            assert_eq!(check(0, 201) == PumpHealth::Nominal, running);
        }
    }

    #[test]
    fn startup_checks_idle_before_running_current() {
        let (mut m, mut s) = (pump(MASTER), pump(SLAVE));
        for p in [&mut m, &mut s] {
            configure_replies(p);
            sample(
                p,
                Telemetry {
                    enabled: false,
                    status: 0,
                    ibus: 0,
                    ibat: 0,
                    ..NORMAL
                },
            );
            update(p, 6, 0x86);
        }
        m.bus
            .replies
            .extend([Ok(vec![4]), Ok(vec![0]), Ok(vec![0])]);
        sample(&mut m, NORMAL);
        sample(
            &mut s,
            Telemetry {
                ibat: 6000,
                ..NORMAL
            },
        );
        let mut delay = MockDelay::default();
        let t = control(&mut m, &mut s, Request { start: true, ..REQ }, &mut delay).unwrap();
        assert!(t.step_down());
        assert_eq!(delay.elapsed_us, 60_000);
        assert_eq!(t.ibat, 10000);
    }

    #[test]
    fn single_pump_uses_slave_and_checks_master_off() {
        let (mut m, mut s) = (pump(MASTER), pump(SLAVE));
        m.bus.replies.push_back(Ok(vec![6]));
        sample(
            &mut s,
            Telemetry {
                ibat: 6000,
                ..NORMAL
            },
        );
        let t = control(
            &mut m,
            &mut s,
            Request { dual: false, ..REQ },
            &mut MockDelay::default(),
        )
        .unwrap();
        assert!(t.step_down());
        assert_eq!((t.min_ibus, t.ibus, t.ibat), (2000, 2000, 6000));
    }

    #[test]
    fn adc_is_big_endian_signed_magnitude_with_part_specific_scaling() {
        let mut p = pump(MASTER);
        sample(&mut p, NORMAL);
        assert_eq!(p.sample().unwrap(), NORMAL);
        for part in [0, 0x51] {
            for (reg, expected) in [
                (0x16, 625),
                (0x18, 1500),
                (0x1a, 2000),
                (0x1c, 500),
                (0x1e, 503),
                (0x20, 1250),
                (0x26, 2000),
            ] {
                assert_eq!(adc_value(part, reg, 400), expected);
                assert_eq!(adc_value(part, reg, 0x8000 | 400), -expected);
            }
        }
        assert_eq!(adc_value(0x10, 0x16, 0x8001), -1);
    }

    #[test]
    fn unknown_part_and_failed_readback_are_rejected() {
        let mut bus = MockI2c::default();
        bus.replies.push_back(Ok(vec![0xff]));
        assert!(matches!(Pump::detect(bus, MASTER), Err(HwError::NoDev)));
        let mut p = pump(SLAVE);
        update(&mut p, 0x46, 0x46);
        assert_eq!(p.update(CHG, ENABLE, ENABLE), Err(HwError::Io));
        assert_eq!(p.bus.log[2].1, [CHG, 0xc6]);
    }
}
